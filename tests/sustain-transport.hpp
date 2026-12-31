#pragma once
#include "quality-common.hpp"

namespace sustain {
enum class Mode { legacy, strict, routed };

inline Mode mode(int argc, char** argv) {
    if (argc == 5)
        return Mode::legacy;
    assert(argc == 6);
    if (!strcmp(argv[5], "strict"))
        return Mode::strict;
    assert(!strcmp(argv[5], "routed"));
    return Mode::routed;
}

inline luma::Connection open(Mode mode, bool host, const char* peer, unsigned port, const char* pin,
                             LDConfig cfg) {
    auto local = host ? "127.0.0.1" : nullptr;
    LDSession* s;
    if (mode == Mode::legacy) {
        s = host ? ld_connect_bound(1, peer, port, pin, cfg, nullptr, LD_PIN, local)
                 : ld_start(0, peer, port, pin, cfg);
    } else {
        // LD_CLIP carries only in-memory input acknowledgements. No native
        // pasteboard observer, file transfer or OS injection is installed.
        assert(!(cfg.flags & (LD_TCP_ONLY | LD_UDP_ONLY)));
        cfg.flags |= mode == Mode::strict ? LD_UDP_ONLY : LD_CLIP;
        s = ld_connect_preferred(host, peer, port, pin, cfg, nullptr, LD_PIN, local);
    }
    assert(s);
    return std::make_shared<luma::Link>(s);
}

// The Python gateway timestamps these lines against its actual UDP drops.
// On loopback the only possible alternative to route zero is the spare TCP.
struct Routes {
    unsigned changes = 0;
    unsigned current = 0;

    bool observe(const LDStats& s) {
        assert(!s.recovering && !s.rejoins && !s.replayed && !s.expired);
        if (s.route == current)
            return false;
        assert(s.modern && s.route == (current ? 0u : 4u));
        assert(s.transport == (s.route == 4 ? 2u : 1u));
        current = s.route;
        ++changes;
        printf("route-change %u %u native-switches=%u rtt=%u ms\n", changes, current, s.switches, s.rtt_ms);
        assert(s.switches == changes);
        return true;
    }
};
} // namespace sustain
