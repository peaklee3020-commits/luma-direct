// Loopback WebRTC host for the Chrome test. Never captures a screen, opens an
// audio device, injects input, or loads a user's saved access settings.
#include "../native/windows/soft.hpp"
#include "browser-refresh.hpp"
#include "browser-input.hpp"
#include "../native/windows/yuv.hpp"
#include <fstream>

using namespace luma;
using namespace std::chrono_literals;
constexpr unsigned width = 1920, height = 1080, fps = 60;

// Encode a closed GOP once using the app's real software encoder. Repeating
// the GOP keeps the network test independent of CPU speed under emulation.
static std::vector<Bytes> fixture(LDConfig cfg, std::vector<uint32_t>& detail) {
    MediaRuntime media;
    SoftwareAVC encoder;
    assert(media && encoder.setup(true, {width, height}, cfg));
    Bytes nv12(width * height * 3 / 2, 128);
    std::vector<Bytes> frames;
    for (unsigned i = 0; i < fps; ++i) {
        for (unsigned y = 0; y < height; ++y) {
            auto row = nv12.data() + y * width;
            memset(row, 30 + (y / 120) * 15, width);
            memset(row + 28 * i, 228, 192);
        }
        if (!i && !detail.empty()) {
            // The moving bar returns to the left edge at this keyframe. Use
            // a chroma pattern so wrong red/blue ordering is detectable.
            auto uv = nv12.data() + width * height;
            for (unsigned n = 0; n < width * height / 2; n += 2) {
                uv[n] = (n % width) / 16 % 2 ? 168 : 96;
                uv[n + 1] = 148;
            }
            color::convert(nv12.data(), uv, width, detail.data(), width, height);
            std::ofstream out("target/browser-reference.bgra", std::ios::binary);
            out.write(reinterpret_cast<const char*>(detail.data()), detail.size() * 4);
            assert(out.good());
        }
        auto sample = sampleWithBytes(nv12.data(), nv12.size());
        assert(sample);
        auto encoded = encoder.process(sample.Get(), !i, cfg.mbps * 1000);
        assert(encoded);
        UINT32 key = 0;
        encoded->GetUINT32(MFSampleExtension_CleanPoint, &key);
        assert(bool(key) == !i);
        ComPtr<IMFMediaBuffer> buffer;
        BYTE* data = nullptr;
        DWORD length = 0;
        assert(SUCCEEDED(encoded->ConvertToContiguousBuffer(&buffer)));
        assert(SUCCEEDED(buffer->Lock(&data, nullptr, &length)) && length);
        frames.emplace_back(data, data + length);
        buffer->Unlock();
    }
    return frames;
}

struct Inputs {
    BrowserInputProbe probe{LD_WINDOWS};
    unsigned source = 0;
    unsigned mouse = 0, key = 0, ime = 0;
    bool centered = false;
    void receive(LDInput input, bool view) {
        if (input.kind == LD_RESET)
            return;
        assert(!view);
        if (probe.consume(input))
            return;
        auto edge = [&](unsigned& count) {
            assert(count < 2 && input.y == (count == 0));
            ++count;
        };
        if (input.kind == LD_BUTTON && input.x == 1)
            edge(mouse);
        else if (input.kind == LD_KEY && input.x == 4)
            edge(key);
        else if (input.kind == LD_IME)
            ++ime;
        else {
            assert(input.kind == LD_MOVE);
            centered |= abs(input.x - 32768) < 180 && abs(input.y - 32768) < 180;
        }
    }
};

static int exercise(const Vault& vault, const std::vector<Bytes>& frames, LDConfig cfg, bool view,
                    bool rejoin, const std::vector<uint32_t>& detail);

int main(int argc, char** argv) {
    // The driver reads the temporary grant from a dedicated anonymous pipe.
    if (argc != 2 || (strcmp(argv[1], "view") && strcmp(argv[1], "control")) ||
        GetFileType(GetStdHandle(STD_OUTPUT_HANDLE)) != FILE_TYPE_PIPE)
        return 2;
    const bool view = !strcmp(argv[1], "view");
    LDConfig cfg{LD_WINDOWS, width,  fps,
                 16,         LD_AVC, LD_MAP | LD_AUDIO | LD_ADAPTIVE | LD_SHARP | LD_FILES | LD_CLIP};
    std::vector<uint32_t> detail(view && getenv("LUMA_BROWSER_DETAIL") ? width * height : 0);
    auto frames = fixture(cfg, detail);
    Vault vault(ld_vault_open(nullptr, 0));
    assert(vault && ld_web_add(vault.get(), "Loopback", view));
    int code = exercise(vault, frames, cfg, view, false, detail);
    if (!code && !view && getenv("LUMA_BROWSER_RECOVER")) {
        std::this_thread::sleep_for(350ms);
        return exercise(vault, frames, cfg, view, true, detail);
    }
    return code;
}

static int exercise(const Vault& vault, const std::vector<Bytes>& frames, LDConfig cfg, bool view,
                    bool rejoin, const std::vector<uint32_t>& detail) {
    // Use a dedicated native port so this cannot collide with a desktop session.
    BrowserRefresh refresh(view);
    auto session = ld_connect_bound(1, "", 59327, std::to_string(ld_pin()).c_str(), cfg,
                                    refresh.initial(vault), LD_PIN, "127.0.0.1");
    assert(session);
    Link link(session);
    bool ready = false, live = false;
    auto paused = Clock::time_point{};
    bool sentDetail = false;
    unsigned index = 0, sent = 0, audio = 0, shown = 0, decoded = 0;
    Inputs inputs;
    auto start = Clock::now(), videoAt = start, audioAt = start;
    const auto duration = getenv("LUMA_BROWSER_SOAK_SECONDS");
    int soak = duration && !view ? std::clamp(atoi(duration), 0, 3600) : 0;
    while (Clock::now() - start < 40s + std::chrono::seconds(soak)) {
        LDEvent event{};
        while (ld_poll(session, &event)) {
            assert(event.kind != LD_APPROVE && event.kind != LD_RECONNECTING);
            if (event.kind == LD_READY) {
                assert(!ready);
                ready = true;
                refresh.ready(session, vault);
                if (rejoin)
                    continue;
                char token[65]{};
                assert(ld_web_token(vault.get(), 0, token, sizeof token) == 64);
                printf("TOKEN %s\n", token);
                fflush(stdout);
                SecureZeroMemory(token, sizeof token);
            }
            if (event.kind == LD_LIVE) {
                assert(ready && !live && ld_stats(session).transport == 3);
                assert(event.config.codec == LD_AVC && event.config.max_edge == width);
                assert(event.config.fps == fps && bool(event.config.flags & LD_VIEW_ONLY) == view);
                assert(bool(event.config.flags & LD_AUDIO) == !view);
                assert(!(event.config.flags & (LD_FILES | LD_CLIP)));
                assert(event.config.flags & LD_SHARP);
                inputs.source = event.config.platform;
                live = true;
                videoAt = audioAt = Clock::now();
            }
            if (event.kind == LD_END) {
                refresh.checkEnd(event);
                inputs.probe.check(!view && !rejoin, inputs.source);
                fprintf(stderr,
                        "Windows WebRTC %s: %u frames, %u Opus, %u mouse, %u key, %u IME, "
                        "peak displayed/decode %u/%u fps\n",
                        view     ? "view"
                        : rejoin ? "rejoin"
                                 : "control",
                        sent, audio, inputs.mouse, inputs.key, inputs.ime, shown, decoded);
                assert(live && sent > 40 && shown && decoded && (view ? audio == 0 : audio > 40));
                if (rejoin)
                    assert(!inputs.mouse && !inputs.key && !inputs.ime);
                else
                    assert(view ||
                           (inputs.centered && inputs.mouse == 2 && inputs.key == 2 && inputs.ime == 1));
                return 0;
            }
        }
        if (live) {
            refresh.tick(session);
            for (;;) {
                Media msg;
                if (ld_receive(session, &msg, 0) != 1)
                    break;
                inputs.receive(msg.input, view);
            }
            auto stats = ld_stats(session);
            shown = std::max(shown, stats.viewer_fps);
            decoded = std::max(decoded, stats.viewer_decoded);
            auto now = Clock::now();
            if (!view && now >= audioAt) {
                // Opus 48 kHz, stereo, 10 ms of digitally generated silence.
                constexpr uint8_t silence[] = {0xf4, 0xff, 0xfe};
                audio += ld_audio_send(session, audio, silence, sizeof silence) != 0;
                audioAt = std::max(now, audioAt + 10ms);
            }
            if (!detail.empty() && paused != Clock::time_point{} && now - paused < 3500ms) {
                if (!sentDetail && now - paused >= 500ms) {
                    ld_still(session, reinterpret_cast<const uint8_t*>(detail.data()), width * 4, width,
                             height);
                    sentDetail = true;
                }
            } else if (now >= videoAt) {
                if (auto request = ld_wants_frame(session)) {
                    if (request == 2)
                        index = 0;
                    auto& frame = frames[index];
                    if (ld_video(session, frame.data(), frame.size(), width, height, LD_AVC, !index)) {
                        ++sent;
                        if (sent > 50 && !index && paused == Clock::time_point{} && !detail.empty())
                            paused = now;
                        index = (index + 1) % frames.size();
                    }
                }
                videoAt = std::max(now, videoAt + std::chrono::microseconds(1000000 / fps));
            }
        }
        std::this_thread::sleep_for(1ms);
    }
    fprintf(stderr, "Windows WebRTC timed out (ready=%d, live=%d)\n", ready, live);
    return 1;
}
