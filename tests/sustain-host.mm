// A generated text desktop with an authenticated, local-only packet fixture.
#define main localQuality
#include "desktop-text.mm"
#undef main
#include "sustain-transport.hpp"
int main(int argc, char** argv) {
    @autoreleasepool {
        const auto mode = sustain::mode(argc, argv);
        const bool routed = mode == sustain::Mode::routed;
        setbuf(stdout, nullptr);
        const auto port = unsigned(atoi(argv[1])), duration = unsigned(atoi(argv[3])),
                   outages = unsigned(atoi(argv[4]));
        assert(duration >= 24 && duration <= 3600);
        auto peer = "127.0.0.1:" + std::to_string(port + 2);
        auto cfg =
            config(LD_MAC, test_canvas::profile, test_canvas::mbps, LD_AVC, LD_MAP | LD_ADAPTIVE | LD_SHARP);
        auto c = sustain::open(mode, true, peer.c_str(), port, argv[2], cfg);
        quality::wait(c, LD_READY);
        auto base = textPage();
        // A separate scroll pane has continuous rows and no overlay. The
        // regular editor below includes a blinking caret and sparse glyphs,
        // so the predictor should not rely on it as a positive motion case.
        auto pane = base;
        constexpr int left = quality::px(192), width = quality::px(1024) / 64 * 64;
        constexpr int top = quality::px(32), height = quality::px(640);
        static_assert(top + height + quality::px(2 * 180) <= H && left + width <= W);
        for (int y = 0; y < H; ++y) {
            for (int x = left; x < left + width; ++x) {
                // A faint, row-specific texture also moves through blank
                // space between lines. Each row has one contiguous copy.
                auto& px = pane[y * W + x];
                px = (px & 0xfffffff0u) | ((y + x + (y / 16) * (x % 7)) & 15);
            }
        }
        quality::wait(c, LD_APPROVE);
        ld_approve(c->s);
        cfg = quality::wait(c, LD_LIVE).config;
        assert(cfg.platform == LD_WINDOWS && (cfg.flags & LD_SHARP));
        assert(cfg.max_edge == W && quality::w == W && quality::h == H);
        printf("Validated %d x %d primary source, %u fps target\n", W, H, cfg.fps);
        auto p = base;
        unsigned exact = 0, paused = 0, recovered = 0, down = 0, up = 0, seen = 0, statsSamples = 0;
        sustain::Routes routes;
        unsigned gestures = 0;
        std::atomic<unsigned> video = 0, keys = 0;
        Encoder enc([&](const Bytes& b, unsigned codec, bool key) {
            if (ld_video(c->s, b.data(), b.size(), W, H, codec, key)) {
                ++video;
                if (key)
                    ++keys;
            }
        });
        assert(enc.prepare({W, H}, cfg));
        const auto begin = Clock::now();
        for (unsigned i = 0; i < duration * 60; ++i) {
            @autoreleasepool {
                auto slot = begin + std::chrono::microseconds(i * 1000000ull / 60);
                std::this_thread::sleep_until(slot);
                LDEvent event{};
                while (ld_poll(c->s, &event)) {
                    if (routed)
                        assert(event.kind != LD_LIVE && event.kind != LD_RECONNECTING &&
                               event.kind != LD_RESUMED);
                    if (event.kind == LD_RECONNECTING) {
                        ++paused;
                        printf("host reconnect start %u\n", i);
                    }
                    if (event.kind == LD_RESUMED) {
                        ++recovered;
                        printf("host rejoined %u\n", i);
                    }
                    if (event.kind == LD_END) {
                        fprintf(stderr, "early disconnect %s\n", event.text);
                        abort();
                    }
                }
                if (routed)
                    routes.observe(ld_stats(c->s));
                Media m;
                while (ld_receive(c->s, &m, 0) == 1) {
                    if (routed && (m.input.kind == LD_KEY || m.input.kind == LD_BUTTON)) {
                        // A distinct key down/up and one click per switch.
                        // Validate order as well as totals before acknowledging.
                        const auto step = gestures % 4, sequence = gestures / 4;
                        assert(sequence < outages * 2);
                        assert(m.input.kind == (step < 2 ? LD_KEY : LD_BUTTON));
                        assert(m.input.x == (step < 2 ? int(4 + sequence) : 1));
                        assert(m.input.y == int(1 - step % 2));
                        ++gestures;
                        if (step == 3) {
                            const uint8_t receipt = 'A' + sequence;
                            assert(ld_copy_send(c->s, LD_TEXT, &receipt, 1));
                        }
                    }
                    if (m.input.kind == LD_BUTTON) {
                        if (m.input.y)
                            ++down;
                        else
                            ++up;
                    }
                }
                if (i % 60 == 59) {
                    auto s = ld_stats(c->s);
                    assert(s.modern && s.transport == (routed && s.route == 4 ? 2u : 1u));
                    if (s.viewer_fps && s.viewer_decoded && s.viewer_work_us)
                        ++statsSamples;
                    seen = std::max(seen, s.viewer_fps);
                    printf("sample t=%u send=%u show=%u generated=%u decode=%u work_us=%u rtt=%u target=%u "
                           "kbps=%u loss=%u reset=%u pause=%u\n",
                           i / 60 + 1, s.fps, s.viewer_fps, s.viewer_generated, s.viewer_decoded,
                           s.viewer_work_us, s.rtt_ms, s.target_kbps, s.kbps, s.dropped, s.rejoins,
                           s.recovering);
                }
                // Deliberately miss two frames during coherent scrolling.
                // The viewer can fill one interval without modifying the base.
                // Also run a coherent motion interval after the first
                // reconnect. Warmup must not be the only chance to test
                // prediction in a multi-minute run.
                const auto phase = i % 900;
                if ((phase < 180 && (phase % 45 == 30 || phase % 45 == 31)) ||
                    (phase >= 180 && i < 1800 && (i % 300 == 165 || i % 300 == 166)))
                    continue;
                if (Clock::now() > slot + 16ms)
                    continue;
                unsigned demand = 0;
                while (Clock::now() < slot + 6ms) {
                    if (enc.ready() && (demand = ld_wants_frame(c->s)))
                        break;
                    std::this_thread::sleep_for(2ms);
                }
                if (!demand)
                    continue;
                if (phase < 180) {
                    for (int y = top; y < top + height; ++y) {
                        memcpy(p.data() + y * W + left, pane.data() + (y + quality::px(2 * phase)) * W + left,
                               width * 4);
                    }
                } else {
                    quality::draw(p, base, i);
                }
                if (demand != 2 && enc.rgb(c->s, (const uint8_t*)p.data(), W * 4, W, H))
                    ++exact;
                else {
                    auto pb = picture(p);
                    assert(enc.submit(pb, CMTimeMake(i, 60), demand == 2, ld_stats(c->s).target_kbps));
                    CVPixelBufferRelease(pb);
                }
            }
        }
        enc.flush();
        auto stats = ld_stats(c->s);
        printf("result rejoined=%u/%u; clicks=%u/%u; IDR=%u; RGB=%u; H264=%u; active samples=%u\n", recovered,
               paused, down, up, keys.load(), exact, video.load(), statsSamples);
        const unsigned reconnects = routed ? 0u : outages;
        assert(recovered == reconnects && paused == reconnects && stats.rejoins == reconnects);
        const auto expected = routed ? outages * 2 : std::getenv("LUMA_SUSTAIN_EXPIRE") ? 0u : outages;
        assert(down == expected && up == expected && keys >= 1 + reconnects);
        if (routed) {
            assert(gestures == expected * 4 && routes.changes == expected && routes.current == 0);
            assert(stats.switches == expected && stats.transport == 1 && stats.route == 0);
        }
        assert(stats.viewer_fps && statsSamples > duration / 3 && seen > 18 && exact > duration * 5);
        c->cancel();
        std::this_thread::sleep_for(300ms);
    }
    return 0;
}
