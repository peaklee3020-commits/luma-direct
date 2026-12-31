#include "codec.hpp"
#include "display-stream.hpp"
#include "decode-order.hpp"
#include "decode-paths.hpp"
#include "display-win.hpp"
#include "virtual-display.hpp"
#include "display-wait.hpp"
#include "../shared/motion.hpp"
namespace luma {
namespace {
using namespace std::chrono_literals;
enum class Outcome { done, nextEncoder, resetDesktop, selectDisplay, useGdi };
struct Path {
    unsigned codec;
    bool hardware;
    bool d3d;
};
// This object outlives every individual MFT and duplication surface. Display
// names and handles stay on this computer. Only session-local IDs go on wire.
class CaptureDisplays {
    const Connection& link;
    const VirtualDisplay& virtualScreen;
    displays::Directory screens;
    displays::Layout observed;
    bool supported;
    uint32_t requested = 0, working = 0;
    Clock::time_point pollAt{}, scanAt{}, desktopAt{};

  public:
    CaptureDisplays(const Connection& link, const VirtualDisplay& screen)
        : link(link), virtualScreen(screen), supported(ld_supports_displays(link->s)) {}
    ~CaptureDisplays() { pause(); }
    void pause() {
        std::lock_guard guard(link->displayMutex);
        link->display.reset();
    }
    const displays::Monitor& active() const { return screens.active(); }
    bool prepare() {
        auto layout = displays::enumerate(observed, supported);
        auto main = std::find_if(layout.monitors.begin(), layout.monitors.end(),
                                 [](auto& monitor) { return monitor.flags & LD_DISPLAY_MAIN; });
        if (main == layout.monitors.end() ||
            !screens.update(layout, virtualScreen.failureFlag(main->area.width(), main->area.height())))
            return false;
        observed = std::move(layout);
        if (requested)
            screens.select(std::exchange(requested, 0));
        else if (!supported)
            screens.select(screens.main().id);
        scanAt = Clock::now() + 1s;
        return true;
    }
    bool publish() const {
        if (!supported)
            return true;
        auto list = screens.published();
        return ld_publish_displays(link->s, &list) != 0;
    }
    bool changed() {
        const auto now = Clock::now();
        if (now >= desktopAt) {
            desktopAt = now + 200ms;
            if (!desktopActive())
                return true;
        }
        if (supported && now >= pollAt) {
            pollAt = now + 8ms;
            requested = ld_take_display(link->s);
            // Even an unavailable target must be acknowledged with the
            // actual directory and a fresh keyframe of the retained source.
            if (requested)
                return true;
        }
        if (now < scanAt)
            return false;
        auto prior = screens.current();
        auto source = active();
        if (!prepare() || !active().sameSource(source))
            return true;
        if (prior.desktop != screens.current().desktop) {
            // A different screen changed the virtual desktop extent. Update
            // normalization without resetting the selected monitor's MFT.
            std::lock_guard guard(link->displayMutex);
            if (link->display)
                link->display->desktop = screens.current().desktop;
        }
        if (prior != screens.current() && !publish())
            return true;
        return false;
    }
    void firstFrame(bool interactive) {
        working = active().id;
        std::lock_guard guard(link->displayMutex);
        if (interactive && !link->stop)
            link->display = std::make_shared<HostDisplay>(active(), screens.current().desktop);
    }
    bool restore() {
        auto id = working != active().id && screens.find(working) ? working : screens.main().id;
        if (id == active().id)
            return false;
        screens.select(id);
        return true;
    }
};

Outcome runCapture(Connection link, LDConfig cfg, Device& device, Screen& screen, Path path,
                   CaptureDisplays& screens, bool& started) {
    Size size = screen.dimensions();
    Bitstream bitstream(path.codec);
    unsigned submitted = 0, completed = 0;
    Clock::time_point lastOutput = Clock::now();
    Transform encoder(true, [&](IMFSample* sample, Size) {
        Bytes b;
        bool key = false;
        if (!bitstream.access(sample, b, key))
            return false;
        ++completed;
        lastOutput = Clock::now();
        if (!started && !key)
            return completed < 6;
        if (!link->stop && ld_video(link->s, b.data(), b.size(), size.w, size.h, path.codec, key)) {
            link->dimensions(size.w, size.h, path.codec);
            link->exact = false;
            if (!started) {
                screens.firstFrame(!(cfg.flags & LD_VIEW_ONLY));
                started = true;
            }
        }
        return true;
    });
    if (!encoder.open(device, size, cfg, path.codec, path.hardware, path.d3d))
        return Outcome::nextEncoder;
    link->path = encoder.path(path.hardware);
    bitstream.updateHeader(encoder.header());
    auto hz = path.hardware && !screen.usesGdi() ? cfg.fps : std::min(60u, cfg.fps);
    auto interval = std::chrono::microseconds(1000000 / hz);
    auto next = Clock::now(), last = next;
    const auto firstDeadline = next + 1000ms;
    bool pending = screen.available(), initial = true, announced = false, sharp = false;
    const bool web = ld_stats(link->s).transport == 3;
    unsigned refine = 0;
    while (!link->stop) {
        if (screens.changed()) {
            screens.pause();
            return Outcome::selectDisplay;
        }
        if (encoder.asynchronous() && !encoder.pump())
            return Outcome::nextEncoder;
        auto now = Clock::now();
        if ((submitted > completed || !encoder.ready()) && now - lastOutput > 2500ms)
            return Outcome::nextEncoder;
        // Some MFTs require several frames to prime. Once the first
        // output arrives, keep the steady-state backlog small.
        const unsigned maxPending = completed ? 3u : 6u;
        if (now < next || !encoder.ready() || submitted >= completed + maxPending) {
            Sleep(1);
            continue;
        }
        auto changed = screen.acquire(pending ? 0 : (encoder.asynchronous() && submitted > completed ? 1 : 8),
                                      cfg.flags & LD_VIEW_ONLY);
        if (screen.usesGdi())
            next = now + interval;
        if (changed < 0)
            return Outcome::resetDesktop;
        if (changed > 0) {
            ++link->captured;
            if (pending)
                ++link->replaced;
            pending = true;
            sharp = (cfg.flags & LD_SHARP) != 0;
            refine = web && sharp ? 0 : 2;
        }
        if (initial && !pending) {
            if (now >= firstDeadline)
                return screen.usesGdi() ? Outcome::resetDesktop : Outcome::useGdi;
            continue;
        }
        if (!announced) {
            if (!screens.publish()) {
                Sleep(20);
                continue;
            }
            announced = true;
        }
        unsigned demand = ld_wants_frame(link->s);
        if (!demand) {
            Sleep(1);
            continue;
        }
        now = Clock::now();
        if (started && !pending && demand != 2) {
            if (completed && now - last < (web && sharp ? 120ms : 160ms))
                continue;
            if (completed && !refine) {
                if (sharp && completed == submitted) {
                    screen.sendStill(link->s);
                    sharp = false;
                }
                continue;
            }
            if (refine)
                --refine;
        }
        if (started && !web && sharp && cfg.fps <= 60 && completed && completed == submitted && demand != 2 &&
            screen.sendStill(link->s, true)) {
            link->exact = true;
            last = now;
            pending = sharp = false;
            refine = 0;
            if (!screen.usesGdi())
                next = std::max(next + interval, now + interval / 2);
            continue;
        }
        auto sample = screen.makeSample(encoder.direct());
        if (!sample)
            return Outcome::nextEncoder;
        if (completed == submitted)
            lastOutput = now;
        ++submitted;
        bool forceKey = initial || demand == 2 || (!started && completed > 0);
        if (!encoder.feed(sample.Get(), forceKey, ld_stats(link->s).target_kbps))
            return Outcome::nextEncoder;
        pending = false;
        initial = false;
        last = now;
        if (!screen.usesGdi())
            next = std::max(next + interval, now + interval / 2);
    }
    return Outcome::done;
}
} // namespace
void capture(Connection link, LDConfig cfg, Error error) {
    MediaRuntime runtime;
    if (!runtime) {
        error("无法启动 Media Foundation，请安装媒体功能包");
        return;
    }
    screen::DisplayPower power;
    screen::DisplayWait wait;
    while (!link->stop && !desktopActive())
        wait.pause(link);
    if (link->stop)
        return;
    VirtualDisplay virtualScreen(cfg, link);
    CaptureDisplays screens(link, virtualScreen);
    unsigned resets = 0;
    bool useGdi = false;
    while (!link->stop) {
        if (!desktopActive() || !screens.prepare()) {
            screens.pause();
            wait.pause(link);
            continue;
        }
        Device device;
        device.init(&screens.active());
        Screen desktop(device);
        if (!desktop.init(cfg.max_edge, screens.active(), std::exchange(useGdi, false) || resets >= 3)) {
            if (++resets >= 5 && (screens.restore() || virtualScreen.fallback()))
                resets = 0;
            wait.pause(link);
            continue;
        }
        std::vector<Path> paths;
        if (cfg.codec == LD_HEVC || (cfg.codec == LD_AUTO && cfg.platform == LD_MAC)) {
            paths.push_back({LD_HEVC, true, true});
            paths.push_back({LD_HEVC, true, false});
        }
        paths.push_back({LD_AVC, true, true});
        paths.push_back({LD_AVC, true, false});
        paths.push_back({LD_AVC, false, false});
        auto outcome = Outcome::nextEncoder;
        for (auto path : paths) {
            if (link->stop)
                return;
            bool started = false;
            outcome = runCapture(link, cfg, device, desktop, path, screens, started);
            // runCapture owns the MFT. Its destructor flushes outstanding
            // work before any replacement directory or pixels are published.
            screens.pause();
            if (started)
                wait.reset();
            if (started || outcome == Outcome::selectDisplay)
                resets = 0;
            if (outcome == Outcome::done)
                return;
            if (outcome != Outcome::nextEncoder)
                break;
        }
        if (outcome == Outcome::selectDisplay)
            continue;
        if (outcome == Outcome::useGdi) {
            useGdi = true;
            continue;
        }
        if (outcome == Outcome::resetDesktop && ++resets < 5) {
            wait.pause(link);
            continue;
        }
        // Some encoders have lower limits than CCD. Retry the original
        // desktop once after all 2K/4K hardware and software paths fail.
        if (screens.restore() || virtualScreen.fallback()) {
            resets = 0;
            continue;
        }
        if (outcome == Outcome::nextEncoder) {
            error("编码器或采集设备不可用，请尝试 1080p H.264 并检查媒体功能包");
            return;
        }
        wait.pause(link);
    }
}

void playback(Connection link, LDConfig cfg, HWND window, Error error) {
    MediaRuntime runtime;
    if (!runtime) {
        error("无法启动 Media Foundation，请安装媒体功能包");
        return;
    }
    Device device;
    device.init();
    Renderer renderer(device, window);
    DisplayStream display;
    // Only this worker calls receive_video, so a revision can change only
    // across that call. A local selection may begin during an async decode.
    auto pending = [&] { return display.pending || (display.source && ld_displays(link->s).pending); };
    auto motion = [&] {
        return link->allowMotion() && link->displayedSource == display.source && !pending();
    };
    Size visible{};
    unsigned format = 0, attempt = 0;
    bool open = false;
    Clock::time_point last = Clock::now();
    struct HeldFrame {
        Sample sample;
        Size coded{};
        Clock::time_point received{};
        explicit operator bool() const { return sample.Get() != nullptr; }
    };
    DecoderQueue waiting;
    VideoReference reference;
    SlowFrames<HeldFrame> pace(link);
    GapFrames<HeldFrame> gaps;
    // Keep decoding reference frames while parked. One decoder lease is
    // enough to resume a static desktop without a second full-size copy.
    HeldFrame parked;
    bool paused = false;
    auto present = [&](const HeldFrame& frame) {
        if (pending())
            return true;
        const bool defer = link->presentationPaused;
        if (!defer && !renderer.show(frame.sample.Get(), frame.coded, visible)) {
            ++link->skippedVideo;
            return false;
        }
        if (defer || link->presentationPaused) {
            parked = frame;
            return true;
        }
        if (!pending()) {
            link->displayedSource = display.source;
            link->filtered = renderer.filtered();
            link->presentedFrame(frame.received);
        }
        return true;
    };
    auto flush = [&] {
        if (!pace.flush(present))
            return false;
        if (link->presentationPaused) {
            if (!paused) {
                paused = true;
                pace.reset();
                gaps = GapFrames<HeldFrame>{};
            }
            return true;
        }
        bool repaint = link->redraw.exchange(false);
        if (paused || parked) {
            paused = false;
            if (parked) {
                auto latest = std::exchange(parked, HeldFrame{});
                // Do not report time spent hidden as decoder latency.
                latest.received = Clock::now();
                return present(latest);
            }
            // BGRA refinements borrow the transport buffer. Don't pin it
            // while hidden, ask for a new reference on restore instead.
            if (link->displayedSource == display.source)
                renderer.repaint();
            ld_request_key(link->s);
        } else if (repaint && link->displayedSource == display.source && !renderer.repaint() &&
                   renderer.requestRefresh()) {
            ld_request_key(link->s);
        }
        link->filtered = renderer.filtered();
        return true;
    };
    DecodePath route{};
    Clock::time_point lastDecoded{};
    Transform decoder(false, [&](IMFSample* sample, Size coded) {
        if (pending())
            return true;
        auto decoded = waiting.take(sample);
        if (!decoded)
            return false; // missing or ambiguous timestamps, reopen at an IDR
        if (decoded->skipped) {
            pace.reset();
            gaps.reset();
        }
        auto received = decoded->received;
        auto usable = decoded->skipped && !decoded->key ? nullptr : sample;
        if (!reference.accepts(usable, decoded->key, [&] { ld_request_key(link->s); })) {
            ++link->skippedVideo;
            pace.reset();
            gaps.reset();
            last = Clock::now();
            return true;
        }
        link->decodedFrame();
        if (decoded->superseded)
            return true;
        // A driver can accept low-latency mode but still keep a long queue.
        // Reuse the normal recovery path at an IDR. Never drop a reference
        // from a running GOP or fail the software path on a timing heuristic.
        if (format == LD_AVC && route.monitor && !link->presentationPaused && waiting.backlogged())
            return false;
        link->exact = false;
        last = Clock::now();
        if (link->presentationPaused) {
            parked = {Sample(sample), coded, received};
            return true;
        }
        parked = {};
        paused = false;
        if (motion())
            gaps.record(HeldFrame{Sample(sample), coded, received}, visible, true);
        else
            gaps.reset();
        // Keep the gap predictor armed for an actual network stall. Avoid
        // reading back a 4K surface to delay an already late real picture.
        auto interval = last - std::exchange(lastDecoded, last);
        if (!canDeferPicture(visible, format, last - received, interval)) {
            pace.reset();
            return present({Sample(sample), coded, received});
        }
        auto middle = pace.prepare(
            visible, [&](NVPicture& out) { return renderer.readNV12(sample, coded, visible, out); });
        if (middle) {
            if (motion() && renderer.showGenerated(*middle, visible) && !link->presentationPaused) {
                link->presentedFrame({}, true);
                pace.defer({Sample(sample), coded, received});
                return true;
            }
        }
        return present({Sample(sample), coded, received});
    });
    auto resetDecoder = [&] {
        parked = {};
        pace.reset();
        gaps.reset();
        open = false;
        waiting.clear();
        decoder.close();
    };
    auto fallback = [&] {
        resetDecoder();
        ++link->videoFallbacks;
        ++attempt;
        ld_request_key(link->s);
    };
    auto syncSource = [&] {
        auto list = ld_displays(link->s);
        auto revision = ld_display_revision(link->s);
        if (display.pending && !list.pending && display.revision == revision)
            // The requested monitor disappeared before selection. Our
            // previous decoder has already been retired, even if the
            // original screen is static and its revision is unchanged.
            ld_request_key(link->s);
        if (display.observe(list, revision)) {
            // Drop every lease before closing the MFT. Do not count an
            // intentional screen change as a decoder failure.
            link->displayedSource = 0;
            resetDecoder();
            paused = false;
            attempt = 0;
            visible = {};
            format = 0;
        }
    };
    while (!link->stop) {
        syncSource();
        if (renderer.setCompatibility(link->compatibility.load())) {
            pace.reset();
            gaps.reset();
            if (format == LD_RGB)
                link->redraw = true;
            if (open)
                ld_request_key(link->s);
        }
        if (!display.pending && !flush()) {
            fallback();
            continue;
        }
        if (open) {
            if ((decoder.asynchronous() && !decoder.pump()) ||
                route.stalled(!waiting.empty(), decoder.ready(), Clock::now() - last)) {
                fallback();
                continue;
            }
            if (!decoder.ready()) {
                Sleep(1);
                continue;
            }
        }
        Media f;
        int result = ld_receive_video(
            link->s, &f, gaps.wait(pace.wait(open && decoder.asynchronous() && !waiting.empty() ? 1 : 35)),
            motion());
        if (result < 0)
            return;
        syncSource();
        if (display.pending)
            continue;
        if (!flush()) {
            fallback();
            continue;
        }
        if (!result) {
            if (link->presentationPaused)
                continue;
            gaps.tick(
                motion(),
                [&](const HeldFrame& f, NVPicture& out) {
                    return renderer.readNV12(f.sample.Get(), f.coded, visible, out);
                },
                [&](const NVPicture& p, const HeldFrame&) {
                    if (!motion() || !renderer.showGenerated(p, visible) || link->presentationPaused)
                        return false;
                    link->presentedFrame({}, true);
                    return true;
                },
                [&](const HeldFrame& f) {
                    if (!pending() && !link->presentationPaused)
                        renderer.show(f.sample.Get(), f.coded, visible);
                });
            continue;
        }
        auto received = Clock::now();
        if (f.codec >= LD_BGRA) {
            if (f.codec == LD_PREDICTED && !motion())
                continue;
            pace.reset();
            gaps.reset();
            // A v6 desktop can begin with a complete RGB reference before
            // any H.264 decoder exists. Do not reuse a prior transport's
            // outstanding samples or coded dimensions on this path.
            if (f.codec == LD_RGB && f.key) {
                resetDecoder();
                visible = {f.width, f.height};
                format = LD_RGB;
                attempt = 0;
                link->dimensions(f.width, f.height, LD_RGB);
            }
            if ((open || format == LD_RGB) && f.width == visible.w && f.height == visible.h) {
                if (link->presentationPaused) {
                    if (f.codec < LD_PREDICTED) {
                        parked = {};
                        paused = true;
                        waiting.supersede();
                        last = Clock::now();
                        link->decodedFrame();
                    }
                    continue;
                }
                if (pending())
                    continue;
                if (!renderer.showStill(f)) {
                    if (f.key)
                        ld_request_key(link->s);
                    continue;
                }
                parked = {};
                paused = false;
                waiting.supersede();
                last = Clock::now();
                const bool synthetic = f.codec == LD_PREDICTED;
                if (f.codec == LD_RGB)
                    link->textureBytes = renderer.textureBytes();
                link->filtered = renderer.filtered();
                link->exact = !synthetic;
                if (f.codec < LD_PREDICTED)
                    link->decodedFrame();
                if (f.codec != LD_RESTORE && !link->presentationPaused && !pending()) {
                    if (!synthetic)
                        link->displayedSource = display.source;
                    link->presentedFrame(received, synthetic);
                }
            }
            continue;
        }
        if (f.width != visible.w || f.height != visible.h || f.codec != format) {
            resetDecoder();
            attempt = 0;
            visible = {f.width, f.height};
            format = f.codec;
        }
        if (!open) {
            if (!f.key)
                continue;
            const auto paths = decoderPaths(visible, format);
            for (; attempt < std::size(paths); ++attempt) {
                auto p = paths[attempt];
                if (decoder.open(device, visible, cfg, format, p.hardware, p.d3d)) {
                    route = p;
                    link->path = decoder.path(p.hardware);
                    open = true;
                    break;
                }
            }
            if (!open) {
                error(format == LD_HEVC ? "无法解码 HEVC，请选择 H.264 后重连"
                                        : "无法解码 H.264，请检查 Windows 媒体功能包");
                return;
            }
            reference = {};
            waiting.clear();
            link->dimensions(f.width, f.height, f.codec);
            auto deadline = Clock::now() + std::min(route.deadline(), 1000ms);
            while (!decoder.ready() && Clock::now() < deadline && !link->stop) {
                if (!decoder.pump())
                    break;
                if (!decoder.ready())
                    Sleep(1);
            }
        }
        Sample sample = sampleWithBytes(f.data, f.len);
        if (!sample) {
            error("视频帧内存分配失败");
            return;
        }
        if (waiting.empty())
            last = Clock::now();
        if (!waiting.push(received, f.key != 0, decoder.nextTimestamp()) ||
            !decoder.feed(sample.Get(), f.key, 0))
            fallback();
    }
}
} // namespace luma
