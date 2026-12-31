// Authenticated loopback only, no ScreenCaptureKit, audio, keychain or input.
// The receiver is the Windows executable extracted from the release installer.
#define main otherVideoTests
#include "stream.mm"
#undef main
#include "scroll.hpp"

int main(int argc, char** argv) {
    @autoreleasepool {
        assert(argc == 3);
        setbuf(stdout, nullptr);
        auto cfg = config(LD_MAC, 0, 18, LD_AVC, LD_MAP | LD_ADAPTIVE);
        unsigned port = atoi(argv[1]);
        assert(port >= 50000 && port < 60000);
        auto host =
            std::make_shared<Link>(ld_connect_bound(1, "", port, argv[2], cfg, nullptr, LD_PIN, "127.0.0.1"));
        assert(host->s);
        until(host, LD_READY);
        auto request = until(host, LD_APPROVE);
        assert(!(request.config.flags & (LD_AUDIO | LD_CLIP | LD_CAN_TRUST)));
        ld_approve(host->s);
        cfg = until(host, LD_LIVE).config;
        assert(cfg.platform == LD_WINDOWS && cfg.fps == 60 && cfg.max_edge == 1920);
        assert(ld_stats(host->s).transport == 1);
        scrolling::Page page;
        constexpr unsigned duration = LUMA_TEST_HD_SECONDS;
        constexpr unsigned slots = duration * 60;
        std::atomic<uint64_t> bytes{0};
        std::atomic<unsigned> sent{0}, skipped{0};
        Encoder encoder([&](const Bytes& packet, unsigned codec, bool key) {
            assert(codec == LD_AVC);
            if (key)
                printf("HD IDR at frame %u: %zu bytes\n", sent.load(), packet.size());
            if (ld_video(host->s, packet.data(), packet.size(), 1920, 1080, codec, key)) {
                ++sent;
                bytes += packet.size();
            } else
                ++skipped;
        });
        assert(encoder.prepare({1920, 1080}, cfg));
        const auto start = Clock::now();
        for (unsigned i = 0; i < slots; ++i) {
            @autoreleasepool {
                auto pixel = page.next(i);
                auto due = start + std::chrono::microseconds(i * 1000000ull / 60);
                std::this_thread::sleep_until(due);
                unsigned wanted = 0;
                while (Clock::now() < due + 15ms) {
                    if (encoder.ready() && (wanted = ld_wants_frame(host->s)))
                        break;
                    std::this_thread::sleep_for(2ms);
                }
                if (wanted == 2)
                    printf("HD key frame requested at slot %u\n", i);
                if (i % 60 == 59) {
                    LDEvent event{};
                    while (ld_poll(host->s, &event)) {
                        assert(event.kind != LD_END && event.kind != LD_RECONNECTING &&
                               event.kind != LD_APPROVE && event.kind != LD_READY);
                    }
                    auto info = ld_stats(host->s);
                    printf("HD host at %us: sent %u, target %u, outstanding %u/%u, blocked %u ms\n",
                           i / 60 + 1, sent.load(), info.target_kbps, info.pending, info.window,
                           info.blocked_ms);
                }
                if (wanted)
                    assert(
                        encoder.submit(pixel, CMTimeMake(i, 60), wanted == 2, ld_stats(host->s).target_kbps));
                CVPixelBufferRelease(pixel);
            }
        }
        encoder.flush();
        printf("HD host sent %u/%u frames via QUIC at %.2f FPS, %.2f Mbps, encoder HW %d, rejected %u\n",
               sent.load(), slots, sent.load() / double(duration), bytes.load() * 8.0 / (duration * 1e6),
               encoder.hardware(), skipped.load());
        // Keep the session alive while the installed viewer reports final counters.
        std::this_thread::sleep_for(2400ms);
        host->cancel();
        assert(sent > 120);
    }
    return 0;
}
