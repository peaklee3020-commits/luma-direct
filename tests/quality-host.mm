// Compile the identical CoreText fixture and the production VideoToolbox
// encoder without accessing screens, credentials, clipboard or input devices.
#define main localTextTest
#include "desktop-text.mm"
#undef main
#include "quality-common.hpp"
int main(int argc, char** argv) {
    @autoreleasepool {
        assert(argc == 4);
        setbuf(stdout, nullptr);
        auto port = unsigned(atoi(argv[1]));
        bool sharp = atoi(argv[3]) != 0;
        auto address = "127.0.0.1:" + std::to_string(port + 1);
        auto cfg =
            config(LD_MAC, test_canvas::profile, test_canvas::mbps, LD_AVC, sharp ? unsigned(LD_SHARP) : 0u);
        auto host = std::make_shared<Link>(ld_start(1, address.c_str(), port, argv[2], cfg));
        quality::wait(host, LD_READY);
        auto reference = textPage();
        quality::write("target/quality-page.bgra", reference.data());
        quality::wait(host, LD_APPROVE);
        ld_approve(host->s);
        auto live = quality::wait(host, LD_LIVE);
        cfg = live.config;
        assert(cfg.platform == LD_WINDOWS && !!(cfg.flags & LD_SHARP) == sharp);
        assert(cfg.max_edge == W && cfg.mbps == test_canvas::mbps && cfg.fps == 60);
        std::atomic<unsigned> video = 0;
        unsigned exact = 0, low = 0, attempts = 0;
        std::string trace;
        Encoder enc([&](const Bytes& b, unsigned c, bool key) {
            assert(ld_video(host->s, b.data(), b.size(), W, H, c, key));
            ++video;
        });
        assert(enc.prepare({W, H}, cfg));
        auto p = reference;
        auto start = Clock::now();
        for (int i = 0; i < quality::count; ++i) {
            @autoreleasepool {
                quality::draw(p, reference, i);
                auto begin = start + std::chrono::microseconds(i * 1000000 / 60);
                std::this_thread::sleep_until(begin);
                const auto end = Clock::now() + 2400ms;
                unsigned need;
                while (!enc.ready() || !(need = ld_wants_frame(host->s))) {
                    assert(Clock::now() < end);
                    std::this_thread::sleep_for(1ms);
                }
                if (Clock::now() > begin + 16ms)
                    ++low;
                bool canUpdate = sharp && !enc.needsKey();
                if (canUpdate)
                    ++attempts;
                if (canUpdate && (need == 2 ? enc.firstRGB(host->s, (const uint8_t*)p.data(), 4 * W, W, H)
                                            : enc.rgb(host->s, (const uint8_t*)p.data(), 4 * W, W, H))) {
                    trace += 'R';
                    ++exact;
                } else {
                    trace += need == 2 ? 'K' : canUpdate ? 'V' : '-';
                    auto pb = picture(p);
                    assert(enc.submit(pb, CMTimeMake(i, 60), need == 2, cfg.mbps * 1000));
                    CVPixelBufferRelease(pb);
                }
            }
        }
        enc.flush();
        auto duration = std::chrono::duration<double>(Clock::now() - start).count();
        printf("Mac %dx%d -> Windows: %u video, %u RGB, %.2f fps incl. pacing, %u slots >16ms late, hw %d\n",
               W, H, video.load(), exact, quality::count / duration, low, int(enc.hardware()));
        if (sharp)
            printf("RGB probes %u, budget %u kbps, K=key V=AVC R=RGB -=busy\n%s\n", attempts,
                   ld_stats(host->s).target_kbps, trace.c_str());
        assert(video + exact == quality::count);
        auto deadline = Clock::now() + 3s;
        while (ld_stats(host->s).pending && Clock::now() < deadline)
            std::this_thread::sleep_for(4ms);
        std::this_thread::sleep_for(200ms);
    }
    return 0;
}
