#pragma once
#include "access.hpp"
#include "binding.hpp"
namespace luma {
inline constexpr unsigned webPort = 49329;
struct WebRow {
    std::string name;
    bool enabled, viewOnly;
};
inline std::vector<WebRow> webRows(const Vault& active) {
    std::vector<WebRow> rows;
    if (active) {
        LDWebInfo info{};
        for (uint32_t i = 0; i < 8 && ld_web_info(active.get(), i, &info); ++i)
            rows.push_back({info.name, bool(info.enabled), bool(info.view_only)});
    }
    return rows;
}
inline std::string webFingerprint(const Vault& active) {
    if (!active)
        return {};
    char bytes[96]{};
    auto n = ld_web_fingerprint(active.get(), bytes, sizeof(bytes));
    return std::string(bytes, n);
}
inline bool addWebLink(Vault& active, const std::string& name, bool viewOnly) {
    if (!active)
        return false;
    auto next = copyVault(active);
    return next && ld_web_add(next.get(), name.c_str(), viewOnly) && commit(active, std::move(next));
}
inline bool editWebLink(Vault& active, unsigned index, unsigned action) {
    if (!active)
        return false;
    auto next = copyVault(active);
    return next && ld_web_change(next.get(), index, action) && commit(active, std::move(next));
}
inline std::vector<std::string> webAddresses() {
    auto ip = resolveBinding(bindingKey());
    if (!ip)
        return {};
    if (!ip->empty())
        return {*ip};
    std::vector<std::string> result;
    for (const auto& item : localAdapters()) {
        if (std::find(result.begin(), result.end(), item.first) == result.end())
            result.push_back(item.first);
    }
    return result;
}
inline std::string webOrigin(std::string ip) {
    if (ip.empty())
        return {};
    if (ip.find(':') != std::string::npos)
        ip = "[" + ip + "]";
    return "https://" + ip + ":" + std::to_string(webPort);
}
inline std::string webUrl(const Vault& active, unsigned index, const std::string& ip) {
    auto allowed = webAddresses();
    if (!active || std::find(allowed.begin(), allowed.end(), ip) == allowed.end())
        return {};
    LDWebInfo info{};
    if (!ld_web_info(active.get(), index, &info) || !info.enabled)
        return {};
    SecretBuffer token;
    auto n = ld_web_token(active.get(), index, reinterpret_cast<char*>(token.data), sizeof(token.data));
    if (n != 64)
        return {};
    std::string url = webOrigin(ip) + "/#";
    url.append(reinterpret_cast<const char*>(token.data), n);
    return url;
}
} // namespace luma
