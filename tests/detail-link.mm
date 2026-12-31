// Synthetic text and pointer updates. The actual native sessions, VideoToolbox
// encoder and decoder run around a loopback-only path. A slow viewer can be
// emulated by holding each real RGB or video lease for its own minimum time.
#define main oldTextFixture
#include "desktop-text.mm"
#undef main
#include "quality-common.hpp"
#include <deque>

namespace {
#include "reading-page.hpp"
struct Source {
    unsigned tick;
    Clock::time_point captured;
};
struct Results {
    unsigned exact = 0;
    uint64_t error = 0, channels = 0;
    std::vector<double> age;
    void summarize(const char* mode) {
        assert(!age.empty() && channels);
        std::sort(age.begin(), age.end());
        printf("stage=%s count=%zu exact=%u mae=%.3f p50=%.2f p95=%.2f max=%.2f\n", mode, age.size(), exact,
               double(error) / channels, age[age.size() / 2], age[(age.size() * 95 - 1) / 100], age.back());
    }
};
// The opening reference may take several seconds on a thin link. Start one
// second after the first presentation, keeping subsequent stalls and work in
// both the presentation rate and the capture-to-presentation distribution.
struct Steady {
    Clock::time_point first{}, start{}, last{}, from{}, to{};
    double busyMs = 0;
    std::vector<double> ages, work;
    void record(Clock::time_point captured, Clock::time_point now, bool rgb, double age, double ms) {
        if (first == Clock::time_point{})
            first = now;
        if (now - first < 1s)
            return;
        if (ages.empty()) {
            start = now;
            from = captured;
        } else {
            // Compare N-1 presentation intervals with the same N-1 leases.
            busyMs += ms;
        }
        last = now;
        to = captured;
        ages.push_back(age);
        if (rgb)
            work.push_back(ms);
    }
    void summarize() {
        if (ages.size() < 2 || last <= start || to <= from)
            return;
        std::sort(ages.begin(), ages.end());
        std::sort(work.begin(), work.end());
        const double span = std::chrono::duration<double>(last - start).count();
        const double intervals = ages.size() - 1;
        printf("steady_fps=%.2f offered_fps=%.2f seconds=%.2f count=%zu rgb=%zu rgb_work_min=%.2f "
               "rgb_work_p50=%.2f mean_work_ms=%.2f mean_gap_ms=%.2f p50=%.2f p95=%.2f\n",
               intervals / span, intervals / std::chrono::duration<double>(to - from).count(), span,
               ages.size(), work.size(), work.empty() ? 0 : work.front(),
               work.empty() ? 0 : work[work.size() / 2], busyMs / intervals,
               (span * 1000 - busyMs) / intervals, ages[ages.size() / 2], ages[(ages.size() * 95 - 1) / 100]);
    }
};
int phase(unsigned tick) {
    return int((tick / 360) % 2);
}
void paint(Page& frame, const Page& base, unsigned tick, const ReadingPage* reading) {
    if (reading)
        return reading->paint(frame, base, tick);
    quality::draw(frame, base, phase(tick) ? int(tick % 180) : 0);
    caret(frame, int(tick));
}
} // namespace

int main(int argc, char** argv) {
    @autoreleasepool {
        setbuf(stdout, nullptr);
        assert(argc == 5 || argc == 6);
        const unsigned port = atoi(argv[1]), seconds = atoi(argv[2]), hold = atoi(argv[3]),
                       ceiling = atoi(argv[4]) ? atoi(argv[4]) : test_canvas::mbps,
                       rgbHold = argc == 6 ? unsigned(atoi(argv[5])) : 0;
        const bool tcp = std::getenv("LUMA_DETAIL_TCP"), video = std::getenv("LUMA_DETAIL_VIDEO"),
                   mixed = std::getenv("LUMA_DETAIL_MIXED");
        assert(port > 1024 && port < 65533 && seconds >= 12 && seconds <= 90 && hold <= 80 && ceiling >= 2 &&
               ceiling <= test_canvas::mbps && rgbHold <= 80);
        auto address = "127.0.0.1:" + std::to_string(port + 2);
        auto pin = std::to_string(ld_pin());
        LDConfig cfg{LD_MAC, W, 60, ceiling, LD_AVC, LD_ADAPTIVE | LD_SHARP};
        if (tcp)
            cfg.flags |= LD_TCP_ONLY;
        if (video)
            cfg.flags &= ~LD_SHARP;
        auto h = std::make_shared<Link>(
            ld_connect_bound(1, address.c_str(), port, pin.c_str(), cfg, nullptr, LD_PIN, "127.0.0.1"));
        quality::wait(h, LD_READY);
        cfg.platform = LD_WINDOWS;
        auto v = std::make_shared<Link>(ld_start(0, address.c_str(), port + 1, pin.c_str(), cfg));
        assert(h->s && v->s);
        quality::wait(h, LD_APPROVE);
        ld_approve(h->s);
        cfg = quality::wait(h, LD_LIVE).config;
        assert(quality::wait(v, LD_LIVE).config.max_edge == W && bool(cfg.flags & LD_SHARP) != video);
        assert(ld_stats(h->s).transport == (tcp ? 2u : 1u) && ld_stats(h->s).modern);
        auto article = std::getenv("LUMA_DETAIL_ARTICLE") ? std::make_unique<ReadingPage>() : nullptr;
        const auto* offset = std::getenv("LUMA_DETAIL_LEAD");
        const unsigned lead = offset ? unsigned(atoi(offset)) : 0;
        assert(lead < 360 && (!lead || (article && !mixed)));
        Page base = textPage();
        if (std::getenv("LUMA_DETAIL_BORDER"))
            quality::border(base);
        Page src = base, expected = base;
        std::deque<Source> submitted;
        std::mutex mutex;
        Results results[2];
        Steady steady;
        std::atomic<bool> done = false;
        bool firstExact = false;
        double firstMs = 0;
        bool sawProgress = false;
        std::atomic<unsigned> outstanding = 0, keys = 0;
        Encoder enc([&](const Bytes& b, unsigned codec, bool key) {
            assert(keys || key);
            if (key)
                ++keys;
            if (!ld_video(h->s, b.data(), b.size(), W, H, codec, key)) {
                for (auto& side : {h, v}) {
                    auto stats = ld_stats(side->s);
                    fprintf(stderr, "drop=%u pending=%u window=%u recovery=%u silence=%u\n", stats.dropped,
                            stats.pending, stats.window, stats.recovering, stats.silence_ms);
                    LDEvent e{};
                    while (ld_poll(side->s, &e)) {
                        if (e.kind == LD_END)
                            fprintf(stderr, "session ended: %s\n", e.text);
                    }
                }
                abort();
            }
        });
        assert(enc.prepare({W, H}, cfg));
        std::thread viewer([&] {
            @autoreleasepool {
                Page video(W * H);
                Decoder dec([&](CVPixelBufferRef pixel) {
                    const auto read = kCVPixelBufferLock_ReadOnly;
                    assert(CVPixelBufferLockBaseAddress(pixel, read) == noErr);
                    auto stride = CVPixelBufferGetBytesPerRowOfPlane(pixel, 0);
                    assert(stride == CVPixelBufferGetBytesPerRowOfPlane(pixel, 1));
                    color::convert((const uint8_t*)CVPixelBufferGetBaseAddressOfPlane(pixel, 0),
                                   (const uint8_t*)CVPixelBufferGetBaseAddressOfPlane(pixel, 1), stride,
                                   video.data(), W, H);
                    CVPixelBufferUnlockBaseAddress(pixel, read);
                });
                while (!done || outstanding) {
                    @autoreleasepool {
                        Media frame;
                        int status = ld_receive(v->s, &frame, 50);
                        assert(status >= 0);
                        if (!status)
                            continue;
                        assert(frame.width == W && frame.height == H);
                        auto got = Clock::now();
                        Source item;
                        {
                            std::lock_guard guard(mutex);
                            assert(!submitted.empty());
                            item = submitted.front();
                            submitted.pop_front();
                        }
                        paint(expected, base, item.tick, article.get());
                        if (firstMs == 0)
                            firstExact = frame.codec == LD_RGB && frame.key;
                        auto& result = results[phase(item.tick)];
                        auto pixels = video.data();
                        if (frame.codec == LD_RGB) {
                            assert(frame.len == expected.size() * 4 &&
                                   !memcmp(frame.data, expected.data(), frame.len));
                            pixels = (uint32_t*)frame.data;
                            ++result.exact;
                        } else {
                            assert(frame.codec == LD_AVC && dec.feed(frame));
                        }
                        // Fixed sampling grid on non-background text. Compare
                        // each delivered picture against its own capture tick.
                        for (int y = quality::px(40); y < quality::px(1000); y += 11)
                            for (int x = quality::px(246); x < quality::px(1100); x += 7) {
                                auto offset = y * W + x;
                                if ((expected[offset] & 0xffffff) == 0x161616)
                                    continue;
                                for (unsigned b = 0; b < 24; b += 8) {
                                    result.error += std::abs(int(expected[offset] >> b & 255) -
                                                             int(pixels[offset] >> b & 255));
                                    ++result.channels;
                                }
                            }
                        const auto floor = std::chrono::milliseconds(frame.codec == LD_RGB ? rgbHold : hold);
                        if (floor.count()) {
                            const auto deadline = got + floor;
                            // A single long sleep can overshoot 22 ms by several
                            // milliseconds on macOS. Approach the RGB deadline in
                            // shorter sleeps without spinning or changing AVC timing.
                            if (frame.codec == LD_RGB) {
                                auto now = Clock::now();
                                while (deadline - now > 1ms) {
                                    std::this_thread::sleep_until(now + (deadline - now) * 4 / 5);
                                    now = Clock::now();
                                }
                            }
                            std::this_thread::sleep_until(deadline);
                        }
                        v->decodedFrame();
                        v->presentedFrame(got);
                        const auto now = Clock::now();
                        assert(now - got >= floor);
                        const double age =
                            std::chrono::duration<double, std::milli>(now - item.captured).count();
                        steady.record(item.captured, now, frame.codec == LD_RGB, age,
                                      std::chrono::duration<double, std::milli>(now - got).count());
                        if (firstMs == 0)
                            firstMs = age;
                        result.age.push_back(age);
                        --outstanding;
                    }
                }
            }
        });
        auto begin = Clock::now();
        for (unsigned i = 0; i < 60 * seconds; ++i) {
            @autoreleasepool {
                auto slot = begin + std::chrono::microseconds(i * 1000000ull / 60);
                std::this_thread::sleep_until(slot);
                if (i % 60 == 59) {
                    auto s = ld_stats(h->s);
                    sawProgress |= s.first_percent != 0;
                    printf("t=%u fps=%u show=%u rtt=%u path=%u work=%u target=%u kbps=%u pending=%u limit=%u "
                           "blocked=%u keys=%u\n",
                           i / 60 + 1, s.fps, s.viewer_fps, s.rtt_ms, s.path_rtt_ms, s.viewer_work_us,
                           s.target_kbps, s.kbps, s.pending, s.window, s.blocked_ms, keys.load());
                    assert(!s.dropped && !s.rejoins && !s.recovering);
                }
                if (Clock::now() > slot + 16ms || !enc.ready())
                    continue;
                auto demand = ld_wants_frame(h->s);
                if (!demand)
                    continue;
                {
                    std::lock_guard guard(mutex);
                    submitted.push_back({lead + i, Clock::now()});
                    ++outstanding;
                }
                paint(src, base, lead + i, article.get());
                if (!video && !(mixed && i >= 180 && i < 300) &&
                    (demand == 2 ? enc.firstRGB(h->s, (const uint8_t*)src.data(), W * 4, W, H)
                                 : enc.rgb(h->s, (const uint8_t*)src.data(), W * 4, W, H)))
                    continue;
                auto pb = picture(src);
                assert(enc.submit(pb, CMTimeMake(i, 60), demand == 2, ld_stats(h->s).target_kbps));
                CVPixelBufferRelease(pb);
            }
        }
        enc.flush();
        done = true;
        viewer.join();
        assert(!outstanding);
        printf("dimensions=%dx%d seconds=%u hold=%u cap=%u first_exact=%u transport=%s rgb_hold=%u\n", W, H,
               seconds, hold, ceiling, firstExact, tcp ? "TCP" : "QUIC", rgbHold);
        printf("initial_ms=%.2f progress_observed=%u\n", firstMs, sawProgress);
        results[0].summarize("caret");
        results[1].summarize("scroll");
        steady.summarize();
        if (mixed)
            assert(firstExact && keys && results[0].exact && results[1].exact);
        if (std::getenv("LUMA_REQUIRE_OPENING")) {
            assert(firstExact && sawProgress);
            assert(results[1].exact == results[1].age.size());
            assert(results[1].exact >= seconds / 12 * 6 * 40);
        }
        if (std::getenv("LUMA_REQUIRE_EXACT")) {
            assert(firstExact);
            assert(results[0].exact * 10 >= results[0].age.size() * 9);
        }
        if (std::getenv("LUMA_REQUIRE_EXACT") || std::getenv("LUMA_REQUIRE_SCROLL")) {
            assert(results[1].exact * 10 >= results[1].age.size() * 9);
            assert(results[1].exact > 30u * (seconds / 12) * 6);
        }
    }
}
