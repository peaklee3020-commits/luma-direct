#define LUMA_UI_TEST
#include "../native/shared/binding.hpp"
#include <cassert>
#include <cstdio>
using namespace luma;
int main() {
    auto options = bindingOptions("ip:100.90.8.3");
    assert(options.front().key == "auto" && options[1].key.empty());
    assert(options.back().key == "ip:100.90.8.3");
    assert(saveBinding("netbird") && bindingKey() == "netbird");
    auto lookup = [](const Adapters& net, std::string key, std::string provider = "") {
        return resolveBinding(key, net, [&](unsigned) { return provider; });
    };
    Adapters initial{{"192.168.1.2", "en0"}, {"100.64.0.9", "utun100"}};
    auto pick = [&](std::string a, std::string b) {
        return resolveBinding("auto", initial, [&](unsigned source) {
            return source == 1 ? a : source == 2 ? b : std::string("192.168.1.2");
        });
    };
    assert(pick("100.64.0.9", "192.168.1.2").value() == "100.64.0.9");
    assert(pick("", "100.64.0.9").value() == "100.64.0.9");
    assert(pick("", "").value() == "192.168.1.2");
    assert(!pick("?", "100.64.0.9"));
    assert(lookup(initial, "").value().empty());
    assert(lookup(initial, "netbird", "100.64.0.9").value() == "100.64.0.9");
    assert(!lookup(initial, "netbird", "100.64.0.10"));
    assert(!lookup(initial, "netbird"));
    assert(!lookup(initial, "bad-id"));
    assert(!lookup(initial, "ip:100.64.0.10"));
    assert(lookup(initial, "ip:100.64.0.9").value() == "100.64.0.9");
    assert(lookup(initial, "nic:en0").value() == "192.168.1.2");
    Adapters changed{{"192.168.1.45", "en0"}, {"100.64.0.10", "utun1024"}};
    assert(!lookup(changed, "ip:100.64.0.9"));
    assert(lookup(changed, "netbird", "100.64.0.10").value() == "100.64.0.10");
    assert(lookup(changed, "nic:en0").value() == "192.168.1.45");
    changed.emplace_back("192.168.3.25", "en0");
    assert(!lookup(changed, "nic:en0"));
    auto menu=shareMenu();
    assert(menu.size()>=6 && menu[0].key=="auto" && menu[0].ip=="100.64.0.10");
    assert(menu[1].key.empty() && !menu[1].ip.empty());
    assert(menu[2].key=="netbird" && menu[2].ip=="100.64.0.10");
    assert(menu[2].ip==menu[5].ip && menu[2].label!=menu[5].label);
    assert(menu[0].ip == menu[2].ip && menu[0].label != menu[2].label);
    assert(menu[3].ip.empty() && menu[3].key=="tailscale");
    assert(menu[4].ip=="192.168.1.20" && menu[4].key=="nic:Ethernet");
    assert(saveBinding(menu[4].key) && resolveBinding(bindingKey())==menu[4].ip);
    assert(saveBinding("ip:100.64.0.12"));
    auto offline=shareMenu();
    assert(offline.back().key==bindingKey() && offline.back().ip.empty());
    puts("PASS sidebar IP, HTTPS address and share binding use the same selected adapter");
    puts("PASS persistent network selection, VPN readiness and no wildcard fallback");
}
