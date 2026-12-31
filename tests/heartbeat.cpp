// Exercise the production LanPicker path with deterministic fake C API
// results. This program links no network, credentials, or desktop services.
#include "../native/shared/dashboard.hpp"
#include <cassert>
#include <cstdio>
#include <set>

struct LDVault {};
struct LDDirectory {};
struct LDLan {};
struct LDPresence {};
struct LDHeartbeat {};

namespace {
unsigned cycle;
std::set<std::string> queried;
constexpr auto trustedIp = "100.91.2.7";
constexpr auto serviceIp = "100.91.2.8";
constexpr auto recentIp = "192.168.1.39";
} // namespace

extern "C" {
LDDirectory* ld_directory_open() {
    return new LDDirectory;
}
void ld_directory_close(LDDirectory* p) {
    delete p;
}
LDLan* ld_lan_open() {
    return new LDLan;
}
void ld_lan_close(LDLan* p) {
    delete p;
}
LDPresence* ld_presence_open(const LDVault*) {
    return new LDPresence;
}
void ld_presence_close(LDPresence* p) {
    delete p;
}
LDHeartbeat* ld_heartbeat_open() {
    return new LDHeartbeat;
}
void ld_heartbeat_close(LDHeartbeat* p) {
    delete p;
}
uint32_t ld_presence_poll(LDPresence*) {
    return cycle == 1;
}
size_t ld_addresses(char* out, size_t cap) {
    return size_t(std::snprintf(out, cap, "192.168.1.20\tEthernet\n100.91.2.10\tNetBird\n"));
}
size_t ld_vault_peer(const LDVault*, uint32_t i, uint8_t* out, size_t cap) {
    return i ? 0 : size_t(std::snprintf(reinterpret_cast<char*>(out), cap, "%s:49327", trustedIp));
}
uint32_t ld_vault_system(const LDVault*, uint32_t) {
    return LD_MAC;
}
size_t ld_lan_read(LDLan*, LDNearby* entries, size_t capacity) {
    assert(capacity >= 2);
    entries[0] = {0xc0a80124, 3245, LD_MAC, 0};
    entries[1] = {0xc0a80114, 9335, LD_WINDOWS, 0}; // this host
    return 2;
}
size_t ld_directory_read(LDDirectory*, LDPeer* peers, size_t capacity) {
    assert(capacity >= 4);
    peers[0] = {"100.91.2.7", "trusted", 1, 1};
    peers[1] = {"100.91.2.8", "silent host", 1, 1};
    peers[2] = {"100.91.2.9", "responding host", 2, 0};
    peers[3] = {"100.91.2.10", "this host", 1, 1};
    return 4;
}
void ld_heartbeat_poll(LDHeartbeat*, LDHeartbeatEntry* entries, size_t count) {
    queried.clear();
    for (size_t i = 0; i < count; ++i) {
        auto& e = entries[i];
        const std::string ip(e.ip);
        assert(queried.insert(ip).second);
        e.state = cycle ? LD_UNANSWERED : LD_CHECKING;
        if ((cycle == 1 && ip != serviceIp) || (cycle == 3 && ip == serviceIp)) {
            e.state = LD_RESPONDING;
            e.platform = LD_WINDOWS;
            e.flags = LD_TCP_ONLY;
        }
    }
}
}

int main() {
    static_assert(sizeof(LDHeartbeatEntry) == 76 && offsetof(LDHeartbeatEntry, state) == 64);
    using namespace luma;
    LDVault vault{};
    LanPicker picker;
    ui::Directory display;
    const std::vector<std::string> recent = {recentIp,      "192.168.1.39:49327", "192.168.1.39:56001",
                                             "100.91.2.10", "192.168.1.36",       "[fd00::2]:55880"};
    picker.watchKnown(&vault);
    picker.watchRecent(recent);
    display.filter(ui::Filter::Online, "");
    auto refresh = [&] {
        assert(picker.refresh());
        assert(
            (queried == std::set<std::string>{"192.168.1.36", "192.168.1.39", "100.91.2.8", "100.91.2.9"}));
        display.refresh(picker.rows, recent, {trustedIp});
        assert(display.total() == 7);
        assert(!display.find("100.91.2.10") && !display.find("192.168.1.20"));
        assert(!display.find("192.168.1.39:56001")->live());
        assert(!display.find("[fd00::2]:55880")->live());
        assert(display.online() == display.count());
    };
    refresh();
    assert(!display.online() && display.find(serviceIp)->source.checking);
    cycle = 1;
    refresh();
    assert(display.online() == 4 && !display.find(serviceIp)->live());
    assert(display.find(trustedIp)->source.authenticated);
    assert(display.find("100.91.2.9")->live() && display.find("100.91.2.9")->source.tcp);
    assert(display.find(recentIp)->live() && display.find(recentIp)->recent);
    assert(!picker.refresh());
    cycle = 2;
    refresh();
    assert(!display.online() && !display.find(trustedIp)->source.authenticated);
    cycle = 3;
    refresh();
    assert(display.online() == 1 && display.at(0)->source.ip == serviceIp);
    assert(!display.find(trustedIp)->live());
    // Simulate an unavailable authenticated watcher. Even a responding
    // VPN address must never be reclassified using a public heartbeat.
    picker.watch.reset();
    cycle = 1;
    refresh();
    assert(!display.find(trustedIp)->live() && !display.find(trustedIp)->source.checked);
    assert(display.online() == 3);
    puts("PASS Luma replies drive online count, timeout, recovery and trust isolation across LAN, VPN and "
         "history");
}
