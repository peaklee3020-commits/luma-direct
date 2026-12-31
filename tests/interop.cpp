// Cross-process test for the native ABI, compiled for both targets. Loopback
// only. No capture or OS injection. The media payload is a byte-pattern probe.
#include "../native/shared/common.hpp"
#include "../native/shared/keyboard.hpp"
#include "keyboard-interop.hpp"
#include <thread>
#include <cstdio>
#include <cstdlib>
using namespace luma;
using namespace std::chrono_literals;
#ifdef _WIN32
constexpr unsigned local = LD_WINDOWS;
#else
constexpr unsigned local = LD_MAC;
#endif
static LDEvent waitFor(Connection c, unsigned expected) {
    auto end = Clock::now() + 14s;
    while (Clock::now() < end) {
        LDEvent e{};
        if (ld_poll(c->s, &e)) {
            printf("event %u: %s\n", e.kind, e.text);
            if (e.kind == expected)
                return e;
            assert(e.kind != LD_END);
        }
        std::this_thread::sleep_for(4ms);
    }
    fprintf(stderr, "Timeout waiting for %u\n", expected);
    abort();
}
int main(int argc, char** argv) {
    setbuf(stdout, nullptr);
    if (argc != 5 && argc != 6)
        return 1;
    bool server = std::string(argv[1]) == "host";
    unsigned port = unsigned(atoi(argv[2]));
    if (port < 50000 || port >= 59000 || (argc == 6 && std::string(argv[5]) != "listen"))
        return 1;
    bool tcp = std::string(argv[3]) == "tcp";
    auto cfg = config(local, 0, 0, LD_AVC, LD_MAP | LD_SHARP | (tcp ? unsigned(LD_TCP_ONLY) : 0));
    std::string peer = "127.0.0.1:" + std::to_string(server ? port + 1 : port);
    // Preserve an older viewer's explicitly chosen source in the punch case.
    // A direct viewer has no reverse listener, even in the listen-only test.
    const bool direct = argc == 6;
    const bool routed = std::getenv("LUMA_ROUTED") != nullptr;
    auto connect = routed ? ld_connect_preferred : ld_connect_bound;
    auto c = std::make_shared<Link>(
        server ? connect(1, direct ? "" : peer.c_str(), port, argv[4], cfg, nullptr, LD_PIN, "127.0.0.1")
               : connect(0, peer.c_str(), direct ? 0 : port + 1, argv[4], cfg, nullptr, LD_PIN, nullptr));
    assert(c->s);
    // High DPI, desktop black bars and release after dragging out of view.
    int x = -1, y = -1;
    auto rect = letterbox(1280, 800, 1920, 1080);
    assert(rect.x == 0 && rect.y == 40 && rect.w == 1280 && rect.h == 720);
    assert(!translate(rect, 640, 10, false, x, y));
    assert(translate(rect, 0, 40, false, x, y) && x == 0 && y == 0);
    assert(translate(rect, 1279, 759, false, x, y) && x == 65535 && y == 65535);
    assert(translate(rect, 1600, -100, true, x, y) && x == 65535 && y == 0);
    assert(!translate(rect, 1280, 760, false, x, y));
    auto tall = letterbox(800, 1280, 1080, 1920);
    assert(tall.x == 40 && tall.y == 0 && tall.w == 720 && tall.h == 1280);
    assert(translate(tall, 40, 0, false, x, y) && x == 0 && y == 0);
    assert(!translate(tall, 39, 1, false, x, y));
    for (int width = 200; width < 1920; width += 7) {
        auto bounds = letterbox(width, 900, 2560, 1440);
        assert(bounds.x == 0 || bounds.y == 0);
        assert(translate(bounds, bounds.x, bounds.y, false, x, y) && x == 0 && y == 0);
        assert(translate(bounds, bounds.x + bounds.w - 1, bounds.y + bounds.h - 1, false, x, y) &&
               x == 65535 && y == 65535);
    }
    Held held;
    held.track({LD_KEY, 227, 1});
    held.track({LD_BUTTON, 1, 1});
    held.track({LD_BUTTON, 5, 1});
    int released = 0;
    held.release([&](LDInput i) {
        assert(!i.y);
        ++released;
    });
    held.release([&](LDInput) { abort(); });
    assert(released == 3);
    for (auto k : codes) {
        assert(fromScan(toScan(k.hid)) == int(k.hid));
        if (k.mac >= 0)
            assert(fromMac(toMac(k.hid)) == int(k.hid));
    }
    if (server) {
        waitFor(c, LD_READY);
        waitFor(c, LD_APPROVE);
        assert(!ld_wants_frame(c->s));
        ld_approve(c->s);
    }
    auto live = waitFor(c, LD_LIVE);
    assert(ld_stats(c->s).transport == (tcp ? 2 : 1));
    if (routed && !tcp && std::getenv("LUMA_EXPECT_ROUTED")) {
        auto net = ld_stats(c->s);
        assert(net.route == 0 && net.routes == 1 && net.origin_rtt_us && net.route_rtt_us);
    }
    if (ld_stats(c->s).modern && live.config.platform != local)
        exerciseKeys(c, server, local);
    Bytes pattern(65536);
    for (unsigned i = 0; i < pattern.size(); ++i)
        pattern[i] = uint8_t(i * 19);
    pattern[0] = pattern[1] = pattern[2] = 0;
    pattern[3] = 1;
    pattern[4] = 0x65;
    Bytes photo(1920 * 1080 * 4);
    for (unsigned i = 0; i < photo.size(); ++i)
        photo[i] = uint8_t(i % 37);
    for (unsigned i = 0; i < 80; ++i) {
        pattern[5] = uint8_t(i);
        if (server) {
            auto limit = Clock::now() + 2s;
            while (!ld_wants_frame(c->s)) {
                assert(Clock::now() < limit);
                std::this_thread::sleep_for(1ms);
            }
            assert(ld_video(c->s, pattern.data(), pattern.size(), 1920, 1080, LD_AVC, true));
            if (i == 3) {
                assert(bool(live.config.flags & LD_SHARP) == !tcp);
                std::this_thread::sleep_for(60ms);
                ld_still(c->s, photo.data(), 1920 * 4, 1920, 1080);
            }
            Media input;
            for (int tries = 0; tries < 4; ++tries) {
                int r = ld_receive(c->s, &input, 900);
                if (r == 1)
                    break;
                assert(!r);
            }
            assert(input.input.kind == LD_KEY && input.input.y == int(i % 2));
            int expected = live.config.platform == local ? 227 : local == LD_WINDOWS ? 224 : 226;
            assert(input.input.x == expected);
        } else {
            Media video;
            for (int tries = 0; tries < 4; ++tries) {
                int r = ld_receive(c->s, &video, 900);
                if (r == 1)
                    break;
                assert(!r);
            }
            assert(video.len == pattern.size() && memcmp(video.data, pattern.data(), video.len) == 0);
            if (i == 3 && !tcp) {
                Media still;
                assert(ld_receive(c->s, &still, 1000) == 1);
                assert(still.codec == LD_BGRA && still.len == photo.size() &&
                       !memcmp(still.data, photo.data(), photo.size()));
                puts("PASS exact 1080p BGRA");
            }
            c->input(LD_KEY, 227, int(i % 2));
        }
    }
    if (!server)
        std::this_thread::sleep_for(150ms);
    else {
        auto now = Clock::now();
        waitFor(c, LD_END);
        double elapsed = std::chrono::duration<double>(Clock::now() - now).count();
        printf("disconnect (including client delay): %.3fs\n", elapsed);
        assert(elapsed < 2.);
    }
    printf("PASS %s %s %s %s\n", local == LD_MAC ? "mac" : "win", argv[1], argv[3],
           direct ? "direct" : "explicit source");
    c->cancel();
    return 0;
}
