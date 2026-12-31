// Exercise the desktop ABI entirely on loopback. The in-memory vault does
// not touch the OS keystore, network directory, input, or system clipboard.
#include "../native/shared/access.hpp"
#include "../native/shared/nearby.hpp"
#include <cassert>
#include <thread>
using namespace luma;
using namespace std::chrono_literals;

static bool event(Connection c, unsigned target, Vault& store) {
    auto by = Clock::now() + 8s;
    LDEvent e{};
    bool enrolled = false;
    do {
        while (ld_poll(c->s, &e)) {
            if (e.kind == LD_ENROLLED) {
                assert(!enrolled && ld_vault_enroll(c->s, store.get()));
                enrolled = true;
            }
            if (e.kind == target)
                return enrolled;
            assert(e.kind != LD_APPROVE && e.kind != LD_END && e.kind != LD_RECONNECTING);
        }
        std::this_thread::sleep_for(2ms);
    } while (Clock::now() < by);
    abort();
}
static void reload(Vault& v) {
    SecretBuffer buf;
    size_t n = ld_vault_encode(v.get(), buf.data, sizeof(buf.data));
    assert(n && n <= sizeof(buf.data));
    v.reset(ld_vault_open(buf.data, n));
    assert(v);
}

int main(int argc, const char* argv[]) {
    assert(argc == 2);
    auto port = unsigned(std::atoi(argv[1]));
    assert(port >= 50000 && port < 60000);
    auto endpoint = "127.0.0.1:" + std::to_string(port);
    Vault home(ld_vault_open(nullptr, 0)), client(ld_vault_open(nullptr, 0));
    assert(ld_vault_configure(home.get(), LD_ACCESS_PERSONAL, "042672"));
    for (bool trusted : {false, true}) {
        unsigned flags = LD_MAP | (trusted ? unsigned(LD_TCP_ONLY) : 0u);
        auto desktop = config(LD_MAC, 0, 40, LD_AVC, flags);
        Connection h = std::make_shared<Link>(
            ld_connect_bound(1, "", port, "47332182", desktop, home.get(), LD_PIN, "127.0.0.1"));
        assert(h->s);
        event(h, LD_READY, home);
        if (trusted) {
            // Visibility is off. The authenticated status reply still works.
            LanSignal signal;
            std::unique_ptr<LDPresence, decltype(&ld_presence_close)> presence(ld_presence_open(client.get()),
                                                                               ld_presence_close);
            assert(presence && !ld_presence_poll(presence.get()));
            auto by = Clock::now() + 5s;
            while (Clock::now() < by && !ld_presence_poll(presence.get())) {
                signal.advertise(LD_MAC, flags, home.get(), false, "127.0.0.1", "");
                assert(!signal.sent);
                std::this_thread::sleep_for(15ms);
            }
            assert(ld_presence_poll(presence.get()) == 1);
        }
        Connection v = std::make_shared<Link>(ld_connect(
            0, endpoint.c_str(), port + 1, trusted ? "" : "042672", config(LD_WINDOWS, 0, 40, LD_AVC, flags),
            client.get(), trusted ? LD_TRUSTED : (LD_PASSWORD | LD_REQUEST)));
        assert(v->s);
        assert(event(h, LD_LIVE, home) == !trusted);
        assert(event(v, LD_LIVE, client) == !trusted);
        assert(ld_stats(h->s).transport == (trusted ? 2u : 1u));
        assert(ld_vault_system(client.get(), 0) == LD_MAC && ld_vault_system(home.get(), 0) == 0);
        assert(trustedPeers(client) == std::vector<std::string>{endpoint});
        v->cancel();
        event(h, LD_END, home);
        reload(home);
        reload(client);
    }
    assert(ld_vault_remove(client.get(), 0) && trustedPeers(client).empty());
    puts("PASS pinned UDP + 6-digit password, trusted presence without public discovery, reload and "
         "one-click TCP");
}
