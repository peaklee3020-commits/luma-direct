#pragma once
#include "common.hpp"
#include <optional>

namespace luma {
using Adapters = std::vector<std::pair<std::string, std::string>>;
struct BindOption {
    std::string key, title;
};
#if defined(LUMA_UI_TEST) || defined(LUMA_VAULT_TEST)
inline std::string testBinding;
inline std::string bindingKey() {
    return testBinding;
}
inline bool saveBinding(const std::string& key) {
    testBinding = key;
    return true;
}
inline Adapters localAdapters() {
    return {{"192.168.1.20", "Ethernet"}, {"100.64.0.10", "NetBird"}};
}
#else
std::string bindingKey();
bool saveBinding(const std::string& key);
inline Adapters localAdapters() {
    return interfaces();
}
#endif

inline std::vector<BindOption> bindingOptions(const std::string& saved, const Adapters& entries = localAdapters()) {
    std::vector<BindOption> opts{{"auto", "自动 · NetBird → Tailscale → 局域网"},
                                 {"", "全部可用网卡"},
                                 {"netbird", "NetBird · 自动跟随组网地址"},
                                 {"tailscale", "Tailscale · 自动跟随组网地址"}};
    for (const auto& [ip, name] : entries) {
        bool ipv4 = ip.find(':') == std::string::npos;
        bool ambiguous = std::count_if(entries.begin(), entries.end(), [&](const auto& entry) {
                             return entry.second == name && entry.first.find(':') == std::string::npos;
                         }) != 1;
        // Interface numbers of VPN tunnels on macOS may be reused after reboot.
        // Never bind a different tunnel based on its temporary utun number.
        bool byName = ipv4 && !ambiguous && !name.empty() && !name.starts_with("utun") &&
                      !name.starts_with("tun") && !name.starts_with("tap");
        auto key = byName ? "nic:" + name : "ip:" + ip;
        opts.push_back({key, name + "   ·   " + ip + (byName ? "" : "   ·   固定地址")});
    }
    if (!saved.empty() &&
        std::none_of(opts.begin(), opts.end(), [&](const auto& o) { return o.key == saved; }))
        opts.push_back({saved, "暂未连接   ·   " + saved.substr(saved.find(':') + 1)});
    return opts;
}

// An empty string means the user explicitly selected all addresses. nullopt
// means a chosen interface isn't available yet and must never open a wildcard.
template <typename Lookup>
std::optional<std::string> resolveBinding(const std::string& key, const Adapters& entries, Lookup provider) {
    if (key.empty())
        return std::string{};
    if (key == "auto") {
        auto first = provider(1);
        auto second = provider(2);
        auto current = [&](const std::string& ip) {
            return !ip.empty() &&
                   std::any_of(entries.begin(), entries.end(), [&](const auto& i) { return i.first == ip; });
        };
        if (first == "?")
            return std::nullopt;
        if (current(first))
            return first;
        if (second == "?")
            return std::nullopt;
        if (current(second))
            return second;
        auto lan = provider(0);
        if (current(lan))
            return lan;
        return std::nullopt;
    }
    std::string address;
    if (key == "netbird" || key == "tailscale")
        address = provider(key == "netbird" ? 1u : 2u);
    else if (key.starts_with("ip:"))
        address = key.substr(3);
    else if (key.starts_with("nic:")) {
        std::optional<std::string> match;
        for (const auto& [ip, name] : entries) {
            if (name != key.substr(4) || ip.find(':') != std::string::npos)
                continue;
            if (match)
                return std::nullopt;
            match = ip;
        }
        return match;
    }
    if (!address.empty() &&
        std::any_of(entries.begin(), entries.end(), [&](const auto& i) { return i.first == address; }))
        return address;
    return std::nullopt;
}
inline std::string localProvider(unsigned source) {
#if defined(LUMA_UI_TEST) || defined(LUMA_VAULT_TEST)
    return std::string(source == 1 ? "100.64.0.10" : "");
#else
    char ip[48]{};
    return std::string(ip, ld_provider_local(source, ip, sizeof(ip)));
#endif
}
inline std::optional<std::string> resolveBinding(const std::string& key) {
    if (key.empty())
        return std::string{};
    return resolveBinding(key, localAdapters(), localProvider);
}
inline std::string networkTitle(const std::string& key) {
    if (key == "auto")
        return "自动选择的网卡";
    if (key == "netbird")
        return "NetBird";
    if (key == "tailscale")
        return "Tailscale";
    return key.substr(key.find(':') + 1);
}
// One persisted key drives the sidebar, the access dialog and HTTPS links.
// Store the key with each row: interface order can change while a menu is open.
struct ShareChoice {
    std::string key, ip, label;
    bool operator==(const ShareChoice&) const = default;
};
inline std::vector<ShareChoice> shareMenu() {
    const auto entries = localAdapters();
    const auto saved = bindingKey();
    const auto options = bindingOptions(saved, entries);
    std::string ips[] = {localProvider(0), localProvider(1), localProvider(2)};
    auto lookup = [&](unsigned n) { return ips[n]; };
    std::vector<ShareChoice> menu;
    for (const auto& opt : options) {
        const auto& key = opt.key;
        auto ip = resolveBinding(key, entries, lookup).value_or("");
        std::string title;
        if (key.empty()) {
            if (!entries.empty())
                ip = entries.front().first;
            title = "全部网卡";
        } else if (key == "auto")
            title = "自动 · NetBird 优先";
        else if ((key == "netbird" || key == "tailscale") && !ip.empty())
            title = networkTitle(key) + " · 自动跟随";
        else if (key.starts_with("ip:"))
            title = ip.empty() ? key.substr(3) : opt.title.substr(0, opt.title.find("   ·")) + " · 固定 IP";
        else
            title = networkTitle(key);
        auto text = ip.empty() ? title + " · 等待网络" : ip + " · " + title;
        menu.push_back({key, ip, std::move(text)});
    }
    return menu;
}
} // namespace luma
