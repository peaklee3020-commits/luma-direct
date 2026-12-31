#pragma once
#include "../native/shared/common.hpp"
#include <array>
#include <cstdio>
#include <thread>

// Only the test pair knows these invented, session-local IDs. The fourth
// screen has the first one's ID and dimensions, but a new colour signature.
namespace bridge {
using namespace luma;
using namespace std::chrono_literals;
constexpr unsigned mainId = 35, sideId = 741, otherId = 0xf000002a;
constexpr std::array route{mainId, sideId, otherId, mainId};
struct YUV {
    int y, u, v;
};
constexpr YUV base[] = {{99, 102, 185}, {142, 84, 79}, {88, 187, 101}, {163, 141, 158}};
constexpr YUV tile(unsigned step, bool right, bool bottom) {
    auto c = base[step];
    return {c.y + (right ? 20 : -20) + (bottom ? 10 : -10), c.u + (bottom ? 16 : -16),
            c.v + (right ? 10 : -10)};
}
inline luma::Size dimensions(unsigned edge, unsigned step) {
    return route.at(step) == otherId ? luma::Size{1920, 1080} : virtualCanvas(edge);
}
inline LDDisplayList directory(unsigned edge, unsigned step) {
    const auto size = virtualCanvas(edge);
    return {
        3,
        route.at(step),
        0,
        {{mainId, size.w, size.h, LD_DISPLAY_MAIN}, {sideId, size.w, size.h, 0}, {otherId, 1920, 1080, 0}}};
}
inline LDEvent waitFor(LDSession* session, unsigned kind) {
    const auto until = Clock::now() + 30s;
    while (Clock::now() < until) {
        LDEvent e{};
        while (ld_poll(session, &e)) {
            if (e.kind == kind)
                return e;
            if (e.kind == LD_END || e.kind == LD_RECONNECTING) {
                fprintf(stderr, "Bridge ended while waiting for event %u: %s\n", kind, e.text);
                abort();
            }
        }
        std::this_thread::sleep_for(2ms);
    }
    fprintf(stderr, "Bridge timed out waiting for event %u\n", kind);
    abort();
}
struct Pair {
    Connection link;
    LDConfig cfg;
    unsigned edge;
    Pair(int argc, char** argv) {
        assert(argc == 5);
        setbuf(stdout, nullptr);
        auto port = unsigned(atoi(argv[1]));
        assert(port >= 50000 && port < 59000);
        const auto tcp = std::string(argv[2]) == "tcp";
        assert(tcp || std::string(argv[2]) == "quic");
        edge = unsigned(atoi(argv[3]));
        assert(edge == 2560 || edge == 3840);
        const auto canvas = virtualCanvas(edge);
        assert(canvas.w == edge && canvas.h == (edge == 2560 ? 1440u : 2160u));
#ifdef _WIN32
        constexpr bool host = false;
#else
        constexpr bool host = true;
#endif
        cfg = config(host ? LD_MAC : LD_WINDOWS, edge == 2560 ? 1 : 2, 0, LD_AVC,
                     LD_MAP | (tcp ? unsigned(LD_TCP_ONLY) : 0u));
        // An explicit localhost-only listener, no discovery, no reverse
        // listener. The viewer's client_bind follows the loopback target.
        const auto peer = "127.0.0.1:" + std::to_string(port);
        link =
            std::make_shared<Link>(ld_connect_bound(host, host ? "" : peer.c_str(), host ? port : 0, argv[4],
                                                    cfg, nullptr, LD_PIN, host ? "127.0.0.1" : nullptr));
        assert(link->s);
        if (host) {
            waitFor(link->s, LD_READY);
            puts("READY");
            waitFor(link->s, LD_APPROVE);
            ld_approve(link->s);
        }
        cfg = waitFor(link->s, LD_LIVE).config;
        auto st = ld_stats(link->s);
        assert(st.modern && st.transport == (tcp ? 2u : 1u) && ld_supports_displays(link->s));
        assert(cfg.platform == (host ? LD_WINDOWS : LD_MAC) && cfg.max_edge == edge);
        assert(cfg.flags & LD_MAP);
        assert(!(cfg.flags & (LD_AUDIO | LD_CLIP | LD_FILES)));
    }
};
} // namespace bridge
