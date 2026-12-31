#pragma once
#include "access.hpp"
#include "binding.hpp"
#include <array>
#include <algorithm>
#include <cstring>

namespace luma {
// Discovery uses bare IPs. Treat an explicit default port as the same
// endpoint in history, while retaining distinct nonstandard destinations.
inline std::string endpointKey(std::string address) {
    const auto start = address.find_first_not_of(" \t\r\n");
    if (start == std::string::npos)
        return {};
    address = address.substr(start, address.find_last_not_of(" \t\r\n") - start + 1);
    for (auto& c : address)
        if (c >= 'A' && c <= 'F')
            c = char(c + ('a' - 'A'));
    if (address.ends_with(":49327")) {
        if (address.front() == '[' && address.ends_with("]:49327"))
            address = address.substr(1, address.size() - 8);
        else if (address.find(':') == address.rfind(':'))
            address.resize(address.size() - 6);
    }
    if (address.starts_with("::ffff:") && address.find('.') != std::string::npos)
        address.erase(0, 7);
    return address;
}
inline bool isLocalTarget(const std::string& address, const Adapters& adapters = localAdapters()) {
    const auto ip = endpointKey(address);
    if (ip == "::1" || ip == "0:0:0:0:0:0:0:1" ||
        (ip.starts_with("127.") && ip.find(':') == std::string::npos))
        return true;
    return std::any_of(adapters.begin(), adapters.end(), [&](const auto& item) { return item.first == ip; });
}
// The inbound listener owns LD_PORT. A direct client never listens in
// reverse unless this exact target was explicitly chosen for hole punching.
inline unsigned connectionPort(bool host, const std::string& peer, const std::string& punch) {
    if (host)
        return LD_PORT;
    auto target = endpointKey(punch);
    return !target.empty() && target == endpointKey(peer) ? 49326u : 0u;
}
inline std::string lanAlias(unsigned platform, unsigned tag) {
    return (platform == LD_WINDOWS ? std::string("Windows") : std::string("Mac")) + " · " +
           std::to_string(tag);
}
struct LanSignal {
    unsigned tag = 0;
    Clock::time_point next{};
    bool sent = false;
    std::unique_ptr<LDResponder, decltype(&ld_responder_close)> service{nullptr, ld_responder_close};
    void reset() { *this = LanSignal{}; }
    void advertise(unsigned platform, unsigned flags, const LDVault* vault, bool visible,
                   const std::string& local, const std::string& target) {
        auto now = Clock::now();
        const bool publish = now >= next;
        if (publish)
            next = now + std::chrono::milliseconds(900);
        if (!tag)
            tag = 1000 + ld_pin() % 9000;
#if defined(LUMA_UI_TEST) || defined(LUMA_VAULT_TEST)
        (void)platform;
        (void)flags;
        (void)local;
        (void)target;
        (void)vault;
        sent = visible;
#else
        if (!service)
            service.reset(ld_responder_open(local.c_str(), target.c_str(), visible));
        auto transmitted = ld_responder_poll(service.get(), vault, platform, tag, flags, publish);
        if (publish)
            sent = transmitted > 0;
#endif
    }
};
struct LanItem {
    std::string ip, name;
    bool tcp = false;
    bool overlay = false;
    unsigned platform = 0;
    bool online = false, viewOnly = false;
    std::string label, provider;
    bool authenticated = false;
    bool checking = false, checked = false;
    bool requiresAuthentication = false;
    bool operator==(const LanItem&) const = default;
};
inline LanItem localItem(const LDNearby& i) {
    auto ip = std::to_string(i.ip >> 24) + "." + std::to_string((i.ip >> 16) & 255) + "." +
              std::to_string((i.ip >> 8) & 255) + "." + std::to_string(i.ip & 255);
    auto label = lanAlias(i.platform, i.alias);
    return {ip, label + "    " + ip, false, false, i.platform, false, false, label, "局域网"};
}
inline LanItem overlayItem(const LDPeer& p) {
    // The overlay directory proves neither that Luma is running nor that
    // a free incoming slot exists, even if the VPN itself is connected.
    std::string provider = p.provider == 1 ? "NetBird" : "Tailscale";
    std::string label = p.label[0] ? p.label : provider + " 节点";
    return {p.ip, provider + "    " + p.ip + "    " + label, false, true, 0, false, false, label, provider};
}
inline void applyHeartbeat(LanItem& row, const LDHeartbeatEntry& result) {
    if (row.requiresAuthentication || row.authenticated || row.ip.size() >= sizeof result.ip ||
        std::memcmp(row.ip.c_str(), result.ip, row.ip.size() + 1))
        return;
    row.checking = result.state == LD_CHECKING;
    row.checked = !row.checking;
    row.online = result.state == LD_RESPONDING &&
                 (result.platform == LD_MAC || result.platform == LD_WINDOWS) &&
                 !(result.flags & ~(LD_TCP_ONLY | LD_VIEW_ONLY));
    if (row.online)
        row.platform = result.platform;
    row.tcp = row.online && (result.flags & LD_TCP_ONLY);
    row.viewOnly = row.online && (result.flags & LD_VIEW_ONLY);
}
inline std::string availability(const LanItem& row, bool trusted) {
    if (row.authenticated)
        return "在线 · 已信任";
    if (row.checking)
        return "检测中…";
    if (trusted || !row.online) {
        if (!row.checked)
            return trusted ? "未检测 · 已信任" : "未检测";
        return trusted ? "未响应 · 已信任" : "未响应";
    }
    if (row.viewOnly)
        return "在线 · 仅查看";
    return row.tcp ? "在线 · 仅 TCP" : "在线 · 支持 UDP";
}
class LanPicker {
    std::unique_ptr<LDDirectory, decltype(&ld_directory_close)> directory{nullptr, ld_directory_close};
    std::unique_ptr<LDLan, decltype(&ld_lan_close)> browser{nullptr, ld_lan_close};

    std::vector<std::string> recent;
#if !defined(LUMA_UI_TEST) && !defined(LUMA_VAULT_TEST)
    std::unique_ptr<LDHeartbeat, decltype(&ld_heartbeat_close)> heartbeat{nullptr, ld_heartbeat_close};
    Clock::time_point watchStarted{};

    // Keep the order stable as a host starts or stops responding. A reply
    // updates the candidate, never creates a peer or authorizes access.
    void checkServices(std::vector<LanItem>& candidates) {
        auto include = [&](const std::string& endpoint, bool trust) -> LanItem& {
            auto address = endpointKey(endpoint);
            auto match = std::find_if(candidates.begin(), candidates.end(),
                                      [&](const auto& row) { return row.ip == address; });
            if (match != candidates.end())
                return *match;
            auto& row = candidates.emplace_back();
            row.ip = address;
            row.label = trust ? "信任设备" : "最近连接";
            row.provider = trust ? "已信任" : "最近";
            return row;
        };
        for (const auto& address : recent)
            include(address, false);
        // For stored credentials require a fresh authenticated challenge,
        // even when the same address also appears in a public directory.
        const auto mask = watch ? ld_presence_poll(watch.get()) : 0u;
        for (size_t i = 0; i < saved.size(); ++i) {
            auto& row = include(saved[i].first, true);
            row.requiresAuthentication = true;
            row.platform = saved[i].second;
            row.online = row.authenticated = (mask & (1u << i)) != 0;
            row.checking = watch && !row.online && Clock::now() - watchStarted < std::chrono::seconds(2);
            row.checked = watch && !row.checking;
        }
        if (!candidates.empty()) {
            const auto local = localAdapters();
            std::erase_if(candidates,
                          [&](const LanItem& row) { return row.ip.empty() || isLocalTarget(row.ip, local); });
        }
        if (!heartbeat)
            return;
        std::vector<LDHeartbeatEntry> requests;
        std::vector<size_t> indices;
        const auto total = std::min<size_t>(320, candidates.size());
        requests.reserve(total);
        indices.reserve(total);
        for (size_t i = 0; i < candidates.size() && requests.size() < 320; ++i) {
            const auto& row = candidates[i];
            if (row.requiresAuthentication || row.authenticated || row.checking || row.checked ||
                row.ip.size() >= sizeof(LDHeartbeatEntry::ip))
                continue;
            // A recent nonstandard port is a separate endpoint. Its IP's
            // default service must not make this entry appear reachable.
            if (row.ip.front() == '[' ||
                (row.ip.find(':') != std::string::npos && row.ip.find(':') == row.ip.rfind(':')))
                continue;
            auto& request = requests.emplace_back();
            std::memcpy(request.ip, row.ip.c_str(), row.ip.size() + 1);
            indices.push_back(i);
        }
        ld_heartbeat_poll(heartbeat.get(), requests.data(), requests.size());
        for (size_t i = 0; i < indices.size(); ++i)
            applyHeartbeat(candidates[indices[i]], requests[i]);
    }
#endif

  public:
    std::vector<LanItem> rows;
    void watchRecent(const std::vector<std::string>& history) { recent = history; }
    std::unique_ptr<LDPresence, decltype(&ld_presence_close)> watch{nullptr, ld_presence_close};
    std::vector<std::pair<std::string, unsigned>> saved;
    const LDVault* watching = nullptr;
    uint64_t observedVersion = 0;
    void watchKnown(const LDVault* vault) {
        if (vault == watching && observedVersion == savedVaultVersion)
            return;
        watching = vault;
        observedVersion = savedVaultVersion;
        saved.clear();
        watch.reset();
#if !defined(LUMA_UI_TEST) && !defined(LUMA_VAULT_TEST)
        if (!vault)
            return;
        for (unsigned i = 0; i < 16; i++) {
            uint8_t buffer[128]{};
            auto n = ld_vault_peer(vault, i, buffer, sizeof(buffer));
            if (!n)
                break;
            saved.emplace_back(std::string(reinterpret_cast<char*>(buffer), n), ld_vault_system(vault, i));
        }
        if (!saved.empty()) {
            watch.reset(ld_presence_open(vault));
            watchStarted = Clock::now();
        }
#endif
    }
    LanPicker() {
#if !defined(LUMA_UI_TEST) && !defined(LUMA_VAULT_TEST)
        browser.reset(ld_lan_open());
        directory.reset(ld_directory_open());
        heartbeat.reset(ld_heartbeat_open());
#endif
    }
    bool valid() const {
#if defined(LUMA_UI_TEST) || defined(LUMA_VAULT_TEST)
        return true;
#else
        return bool(browser) || bool(directory);
#endif
    }
    bool refresh() {
        std::array<LDNearby, 48> items{};
#if defined(LUMA_UI_TEST) || defined(LUMA_VAULT_TEST)
        items[0] = {0xc0a80124u, 3245, LD_MAC, 0};
        items[1] = {0xc0a80125u, 8571, LD_WINDOWS, LD_TCP_ONLY | LD_VIEW_ONLY};
        size_t count = 2;
#else
        size_t count = browser ? ld_lan_read(browser.get(), items.data(), items.size()) : 0;
#endif
        std::vector<LanItem> next;
        for (size_t n = 0; n < count; ++n)
            next.push_back(localItem(items[n]));
        std::array<LDPeer, 256> peers{};
#if defined(LUMA_UI_TEST) || defined(LUMA_VAULT_TEST)
        peers[0] = {"100.90.12.35", "studio", 1, 1};
        size_t total = 1;
#else
        size_t total = ld_directory_read(directory.get(), peers.data(), peers.size());
#endif
        for (size_t j = 0; j < total; ++j) {
            const auto& p = peers[j];
            std::string ip = p.ip;
            if (std::any_of(next.begin(), next.end(), [&](const auto& found) { return found.ip == ip; }))
                continue;
            next.push_back(overlayItem(p));
        }
#if defined(LUMA_UI_TEST) || defined(LUMA_VAULT_TEST)
        applyHeartbeat(next[0], {"192.168.1.36", LD_RESPONDING, LD_MAC, 0});
        applyHeartbeat(next[1], {"192.168.1.37", LD_RESPONDING, LD_WINDOWS, LD_TCP_ONLY | LD_VIEW_ONLY});
        applyHeartbeat(next[2], {"100.90.12.35", LD_UNANSWERED, 0, 0});
#else
        checkServices(next);
#endif
        for (auto& row : next)
            row.name = row.label + "    " + row.ip + "    " + row.provider + " · " +
                       availability(row, row.authenticated);
        if (next == rows)
            return false;
        rows = std::move(next);
        return true;
    }
};
} // namespace luma
