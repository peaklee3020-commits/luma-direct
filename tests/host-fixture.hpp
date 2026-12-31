#pragma once
// Test-only application harness. Both sockets are restricted to localhost.
// The linked host has no implementation of capture or OS input injection.
#include "../native/shared/access.hpp"
#include <thread>
#include <cstdio>
#include <cstdlib>
#include <string_view>
namespace host_fixture {
using namespace luma;
using namespace std::chrono_literals;
inline uint32_t port = 0;
inline std::string phrase, target;
inline std::atomic<unsigned> starts = 0;
inline Vault viewer;
inline void setup(const char* p) {
    port = unsigned(atoi(p));
    assert(port >= 50000 && port < 60000);
    phrase = "UI 临时验证 / " + std::to_string(ld_pin()) + " ";
    target = "127.0.0.1:" + std::to_string(port + 1);
    viewer.reset(ld_vault_open(nullptr, 0));
}
// Exercise the app's transport policy on both sides after remapping any
// synthetic dashboard address. Never bind a listener on a real adapter.
inline LDSession* loopbackLink(uint32_t host, const char* peer, uint32_t localPort, const char* pin,
                               LDConfig cfg, const LDVault* vault, uint32_t method) {
    if (!peer || (!host && !*peer) || (*peer && !std::string_view(peer).starts_with("127.0.0.1:")))
        std::abort();
    return ld_connect_preferred(host, peer, localPort, pin, cfg, vault, method, host ? "127.0.0.1" : nullptr);
}
inline LDSession* localHost(uint32_t host, const char* peer, uint32_t, const char* pin, LDConfig cfg,
                            const LDVault* vault, uint32_t method) {
    assert(host == 1 && target == peer && method == LD_PIN);
    cfg.flags &= ~(LD_AUDIO | LD_CLIP);
    return loopbackLink(1, peer, port, pin, cfg, vault, method);
}
inline Connection login(unsigned mode, unsigned flags = 0) {
    auto address = "127.0.0.1:" + std::to_string(port);
#ifdef _WIN32
    unsigned platform = LD_MAC;
#else
    unsigned platform = LD_WINDOWS;
#endif
    auto cfg = config(platform, 0, 5, LD_AVC, LD_MAP | flags);
    auto value = mode == LD_TRUSTED ? "" : phrase.c_str();
    auto c = std::make_shared<Link>(loopbackLink(0, address.c_str(), port + 1, value, cfg, viewer.get(), mode));
    assert(c->s);
    return c;
}
template <class F> void until(F ready, const char* step) {
    auto end = Clock::now() + 10s;
    while (!ready()) {
        if (Clock::now() > end) {
            fprintf(stderr, "Timed out at %s\n", step);
            abort();
        }
#ifdef _WIN32
        Sleep(10);
#else
        @autoreleasepool {
            [NSRunLoop.currentRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:.012]];
        }
#endif
    }
}
inline void event(Connection c, unsigned type) {
    until(
        [&] {
            LDEvent e{};
            while (ld_poll(c->s, &e)) {
                if (e.kind == LD_INFO)
                    continue;
                if (e.kind != type)
                    fprintf(stderr, "Expected %u, got %u %s\n", type, e.kind, e.text);
                assert(e.kind == type);
                return true;
            }
            return false;
        },
        "client event");
}
inline void joined(Connection c, unsigned count, unsigned flags = 0) {
    event(c, LD_LIVE);
    until([&] { return starts.load() == count; }, "synthetic host start");
    assert(ld_stats(c->s).transport == ((flags & LD_TCP_ONLY) ? 2u : 1u));
}
inline void accepted(Connection c) {
    event(c, LD_ENROLLED);
    assert(ld_vault_enroll(c->s, viewer.get()));
    assert(!deviceLabel(viewer, 0).empty());
}
} // namespace host_fixture
