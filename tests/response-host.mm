// A generated editor, one hidden test viewer and a loopback-only session.
// An acknowledged release changes eight pixels in a stationary header. No
// access to the system desktop, keyboard, files or clipboard is necessary.
#define main localTextFixture
#include "desktop-text.mm"
#undef main
#include "quality-common.hpp"

int main(int argc, char** argv) {
    @autoreleasepool {
        assert(argc == 4);
        setbuf(stdout, nullptr);
        const auto port = unsigned(atoi(argv[1])), requested = unsigned(atoi(argv[3]));
        assert(requested > 0 && requested <= 100);
        auto cfg =
            config(LD_MAC, test_canvas::profile, test_canvas::mbps, LD_AVC, LD_MAP | LD_ADAPTIVE | LD_SHARP);
        auto peer = std::getenv("LUMA_RESPONSE_SHAPED") ? "127.0.0.1:" + std::to_string(port + 2) : "";
        if (std::getenv("LUMA_DETAIL_TCP"))
            cfg.flags |= LD_TCP_ONLY;
        auto c = std::make_shared<Link>(
            ld_connect_bound(1, peer.c_str(), port, argv[2], cfg, nullptr, LD_PIN, "127.0.0.1"));
        assert(c->s);
        quality::wait(c, LD_READY);
        auto base = textPage();
        if (std::getenv("LUMA_DETAIL_BORDER"))
            quality::border(base);
        quality::wait(c, LD_APPROVE);
        ld_approve(c->s);
        cfg = quality::wait(c, LD_LIVE).config;
        assert(cfg.platform == LD_WINDOWS && cfg.max_edge == W && (cfg.flags & LD_SHARP));
        auto p = base;
        unsigned pressed = 0, released = 0, changes = 0, exact = 0, exactChanges = 0;
        Encoder enc([&](const Bytes& b, unsigned codec, bool key) {
            ld_video(c->s, b.data(), b.size(), W, H, codec, key);
        });
        assert(enc.prepare({W, H}, cfg));
        const auto begin = Clock::now();
        bool end = false;
        for (unsigned i = 0; !end && i < 60 * 45; ++i) {
            @autoreleasepool {
                auto slot = begin + std::chrono::microseconds(i * 1000000ull / 60);
                std::this_thread::sleep_until(slot);
                LDEvent event{};
                while (ld_poll(c->s, &event)) {
                    if (event.kind == LD_END)
                        end = true;
                    assert(event.kind != LD_RECONNECTING);
                }
                if (end)
                    break;
                Media m;
                while (ld_receive(c->s, &m, 0) == 1) {
                    if (m.input.kind != LD_BUTTON)
                        continue;
                    assert(m.input.x == 1);
                    if (m.input.y) {
                        assert(pressed == released);
                        ++pressed;
                    } else {
                        assert(pressed == released + 1);
                        ++released;
                    }
                }
                if (Clock::now() > slot + 16ms || !enc.ready())
                    continue;
                auto need = ld_wants_frame(c->s);
                if (!need)
                    continue;
                quality::draw(p, base, i % quality::count);
                std::fill_n(p.begin(), 8, 0xffa63000u + released);
                bool rgb = need == 2 ? enc.firstRGB(c->s, (const uint8_t*)p.data(), W * 4, W, H)
                                     : enc.rgb(c->s, (const uint8_t*)p.data(), W * 4, W, H);
                if (rgb)
                    ++exact;
                else {
                    auto pb = picture(p);
                    assert(enc.submit(pb, CMTimeMake(i, 60), need == 2, ld_stats(c->s).target_kbps));
                    CVPixelBufferRelease(pb);
                }
                if (changes != released) {
                    assert(changes + 1 == released);
                    changes = released;
                    exactChanges += rgb;
                }
            }
        }
        enc.flush();
        printf("Host %dx%d exact frames=%u first change exact=%u/%u buttons=%u/%u\n", W, H, exact,
               exactChanges, changes, pressed, released);
        assert(end && pressed == requested && released == requested && changes == requested &&
               exact > requested);
        c->cancel();
    }
}
