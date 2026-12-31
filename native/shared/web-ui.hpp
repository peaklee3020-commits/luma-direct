#pragma once
#include "web-links.hpp"

namespace luma::ui {
inline std::string browserFeedback(const LDStats& s, bool viewOnly) {
    std::string info = viewOnly ? "浏览器仅查看" : "浏览器可控制";
    if (!s.viewer_fps && !s.viewer_decoded)
        return info + "  ·  等待浏览器回传播放数据";
    if (s.viewer_fps)
        info += "  ·  显示 " + std::to_string(s.viewer_fps) + " FPS";
    if (s.viewer_decoded)
        info += "  ·  解码 " + std::to_string(s.viewer_decoded) + " FPS";
    if (s.viewer_work_us && s.viewer_decoded) {
        auto tenths = (uint64_t(s.viewer_work_us) + 50) / 100;
        info += "  ·  平均解码 ";
        info += tenths ? std::to_string(tenths / 10) + "." + std::to_string(tenths % 10) + " ms" : "<0.1 ms";
    }
    return info;
}

// Presentation model for the two native link managers. Only non-secret fields
// enter the selection state. A URL is materialized on explicit copy only.
struct WebForm {
    enum Action : unsigned { Enable = 1, Disable, Rotate, Remove, Renew };
    static constexpr unsigned limit = 8;
    Vault& vault;
    bool restricted;
    std::vector<WebRow> rows;
    std::vector<std::string> addresses;
    unsigned selection{}, site{};
    std::string fingerprint;
    explicit WebForm(Vault& active, bool viewOnly = false) : vault(active), restricted(viewOnly) {
        reload(0);
        refreshAddresses();
    }
    void reload(unsigned index) {
        rows = webRows(vault);
        selection = rows.empty() ? 0 : std::min(index, unsigned(rows.size() - 1));
        fingerprint = webFingerprint(vault);
    }
    void refreshAddresses() {
        auto old = site < addresses.size() ? addresses[site] : std::string{};
        addresses = webAddresses();
        auto i = std::find(addresses.begin(), addresses.end(), old);
        site = i == addresses.end() ? 0 : unsigned(i - addresses.begin());
    }
    bool available() const { return selection < rows.size(); }
    bool enabled() const { return available() && rows[selection].enabled; }
    bool full() const { return rows.size() >= limit; }
    bool canCopy() const { return enabled() && site < addresses.size(); }
    std::string title(size_t index) const {
        if (index >= rows.size())
            return "暂无链接";
        auto& entry = rows[index];
        return std::to_string(index + 1) + "   " + (entry.enabled ? "已启用" : "已停用") +
               (entry.viewOnly ? " · 仅查看   " : " · 可控制   ") + entry.name;
    }
    std::string details() const {
        if (!available())
            return "输入名称并创建链接后，可在这里管理。";
        auto& entry = rows[selection];
        if (!entry.enabled)
            return "已停用 · 重新启用后原链接可用";
        if (entry.viewOnly)
            return "已启用 · 仅查看屏幕";
        return restricted ? "允许控制 · 本机当前限制为仅查看" : "已启用 · 允许键鼠控制";
    }
    std::string count() const {
        return "访问链接    " + std::to_string(rows.size()) + " / " + std::to_string(limit);
    }
    std::string shareHint() const {
        if (addresses.empty())
            return "等待选定网卡上线，连接后请刷新地址。";
        if (!available())
            return "创建链接后可复制到剪贴板。";
        if (!enabled())
            return "当前链接已停用，请先启用。";
        return "证书未包含新 IP 时，请重新签发并核对指纹。";
    }
    bool add(const std::string& name, bool allowControl) {
        if (full() || name.empty() || name.size() > 103 || name.find('\0') != std::string::npos ||
            !addWebLink(vault, name, !allowControl))
            return false;
        reload(unsigned(rows.size()));
        return true;
    }
    bool edit(Action action) {
        if (!available() || !editWebLink(vault, selection, unsigned(action)))
            return false;
        reload(selection);
        return true;
    }
    static const char* confirm(Action action) {
        switch (action) {
        case Rotate:
            return "重新生成后，旧链接立即失效。请重新复制并发送新链接。";
        case Remove:
            return "删除后，此链接将永久失效，无法恢复。";
        case Renew:
            return "如果证书未包含新 IP，请重新签发。证书指纹会改变，链接密钥保持不变。";
        default:
            return "";
        }
    }
    static const char* success(Action action) {
        switch (action) {
        case Enable:
            return "已启用。持有链接的人可以在共享时连接。";
        case Disable:
            return "已停用。此链接暂时无法连接。";
        case Rotate:
            return "已重新生成，旧链接已失效。请重新复制链接。";
        case Remove:
            return "已删除，旧链接已失效。";
        case Renew:
            return "已重新签发证书。请核对新指纹。";
        }
        return "";
    }
    template <typename Write> bool copy(Write write) const {
        if (!canCopy())
            return false;
        auto url = webUrl(vault, selection, addresses[site]);
        if (url.empty())
            return false;
        struct Erase {
            std::string& text;
            ~Erase() {
                volatile char* p = text.data();
                for (size_t i = 0; i < text.size(); ++i)
                    p[i] = 0;
            }
        } erase{url};
        return write(url);
    }
};
} // namespace luma::ui
