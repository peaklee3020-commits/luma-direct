#pragma once
#include "nearby.hpp"
#include <cstdio>
#include <string_view>

namespace luma::ui {
constexpr unsigned maxTiles = 8;
enum class Filter { All, Lan, Vpn, Trusted, Recent, Online };
constexpr std::array<const char*, 6> filters = {"全部设备", "局域网", "VPN", "已信任", "最近", "在线"};
struct Tile {
    int x, y, w, h;
};
struct Layout {
    // Logical coordinates with origin at top left. Keep two stable columns
    // and bound the native controls even if an overlay has hundreds of peers.
    int width, height, navWidth, gutter, x, mainWidth, right, gap, grid, rows, tileWidth, tileHeight;
    Layout(int w = 1100, int h = 708) : width(w), height(h) {
        navWidth = std::clamp(w / 5, 220, 240);
        gutter = w < 990 ? 18 : w < 1120 ? 24 : 32;
        x = navWidth + gutter;
        mainWidth = w - navWidth - gutter * 2;
        right = w - gutter;
        gap = w < 980 ? 12 : w < 1100 ? 16 : 22;
        grid = h < 626 ? 210 : 236;
        int space = h - grid - 76;
        rows = std::clamp((space + gap) / (132 + gap), 1, int(maxTiles) / 2);
        tileWidth = (mainWidth - gap) / 2;
        tileHeight = std::clamp((space - gap * (rows - 1)) / rows, 116, 158);
    }
    int localTop() const { return height - 307; }
    int header() const { return grid - 128; }
    unsigned capacity() const { return rows * 2u; }
    Tile tile(unsigned n) const {
        return {x + int(n % 2) * (tileWidth + gap), grid + int(n / 2) * (tileHeight + gap), tileWidth,
                tileHeight};
    }
};
// Native session labels start with the network endpoint. Browser sessions
// put it after the grant name (which may itself contain separators). Never
// turn a grant name, access link or transport label into a device record.
inline std::string sessionEndpoint(std::string value) {
    constexpr std::string_view sep = " · ";
    if (value.starts_with("WebRTC · ")) {
        auto end = value.rfind(sep);
        if (end == std::string::npos || end <= 6)
            return {};
        value.erase(0, end + sep.size());
    } else if (auto end = value.find(sep); end != std::string::npos)
        value.resize(end);
    auto ip = endpointKey(std::move(value));
    if (ip.size() > 96 || ip.find_first_not_of("0123456789abcdef.:%[]") != std::string::npos ||
        ip.find_first_of(".:") == std::string::npos)
        return {};
    return ip;
}
struct Device {
    LanItem source;
    bool trusted = false, recent = false;
    bool incoming = false, outgoing = false;
    bool operator==(const Device&) const = default;
    bool connected() const { return incoming || outgoing; }
    bool live() const { return connected() || source.authenticated || (source.online && !trusted); }
    std::string status() const { return connected() ? "已连接" : availability(source, trusted); }
};
class Directory {
    std::vector<Device> records;
    std::vector<size_t> matches;
    Filter preset = Filter::All;
    std::string query, incoming, outgoing;
    bool web = false;
    unsigned current = 0, perPage = maxTiles;
    static std::string lower(std::string s) {
        for (char& c : s)
            if (c >= 'A' && c <= 'Z')
                c = char(c - 'A' + 'a');
        return s;
    }
    void rebuild() {
        matches.clear();
        for (size_t i = 0; i < records.size(); ++i) {
            auto& r = records[i];
            if ((preset == Filter::Lan && (r.source.overlay || r.source.provider != "局域网")) ||
                (preset == Filter::Vpn && !r.source.overlay) || (preset == Filter::Trusted && !r.trusted) ||
                (preset == Filter::Recent && !r.recent) || (preset == Filter::Online && !r.live()))
                continue;
            if (!query.empty() && lower(r.source.label + " " + r.source.ip + " " + r.source.provider + " " +
                                        (r.source.platform == LD_MAC ? "macOS " : "") + r.status())
                                          .find(query) == std::string::npos)
                continue;
            matches.push_back(i);
        }
        current = std::min(current, pages() - 1);
    }

  public:
    // Call before refresh. New sessions bring their cards to the first page.
    void setConnections(const std::string& from, const std::string& to) {
        auto in = sessionEndpoint(from), out = sessionEndpoint(to);
        if ((!in.empty() && in != incoming) || (!out.empty() && out != outgoing))
            current = 0;
        incoming = std::move(in);
        outgoing = std::move(out);
        web = from.starts_with("WebRTC · ");
    }
    void refresh(const std::vector<LanItem>& live, const std::vector<std::string>& recent,
                 const std::vector<std::string>& trusted, const Adapters& local = localAdapters()) {
        records.clear();
        auto remember = [&](const std::string& value, bool trust) {
            auto ip = endpointKey(value);
            if (ip.empty() || isLocalTarget(ip, local))
                return;
            auto it =
                std::find_if(records.begin(), records.end(), [&](auto& d) { return d.source.ip == ip; });
            if (it == records.end()) {
                LanItem row;
                row.ip = ip;
                row.provider = trust ? "已信任" : "最近";
                row.label = trust ? "信任设备" : "最近连接";
                records.push_back({row});
                it = std::prev(records.end());
            }
            if (trust) {
                it->trusted = true;
                if (it->source.provider == "最近") {
                    it->source.label = "信任设备";
                    it->source.provider = "已信任";
                }
            } else
                it->recent = true;
        };
        for (auto& s : live) {
            if (!s.ip.empty() && !isLocalTarget(s.ip, local))
                records.push_back({s});
        }
        for (auto& ip : recent)
            remember(ip, false);
        for (auto& ip : trusted)
            remember(ip, true);
        // A live incoming connection requires neither an advertisement
        // nor a saved credential. This state must not enter either store.
        auto attach = [&](const std::string& ip, bool receiving) {
            if (ip.empty() || isLocalTarget(ip, local))
                return;
            auto it = std::find_if(records.begin(), records.end(),
                                   [&](const auto& r) { return r.source.ip == ip; });
            if (it == records.end()) {
                auto& row = records.emplace_back().source;
                row.ip = ip;
                row.label = receiving ? (web ? "浏览器" : "控制端") : "远程桌面";
                row.provider = web && receiving ? "WebRTC" : "直连";
                it = std::prev(records.end());
            }
            if (receiving)
                it->incoming = true;
            else
                it->outgoing = true;
        };
        if (!incoming.empty() || !outgoing.empty()) {
            attach(incoming, true);
            attach(outgoing, false);
            std::stable_partition(records.begin(), records.end(),
                                  [](const auto& r) { return r.connected(); });
        }
        rebuild();
    }
    void filter(Filter f, std::string s) {
        s = lower(std::move(s));
        if (preset == f && s == query)
            return;
        preset = f;
        query = std::move(s);
        current = 0;
        rebuild();
    }
    Filter selected() const { return preset; }
    bool searching() const { return !query.empty(); }
    unsigned count() const { return unsigned(matches.size()); }
    unsigned total() const { return unsigned(records.size()); }
    unsigned online() const {
        return unsigned(
            std::count_if(records.begin(), records.end(), [](const Device& d) { return d.live(); }));
    }
    unsigned page() const { return current; }
    unsigned pages() const { return std::max(1u, (count() + perPage - 1) / perPage); }
    void advance(int n) { current = unsigned(std::clamp(int(current) + n, 0, int(pages()) - 1)); }
    void capacity(unsigned cap, const std::string& selectedAddress = {}) {
        cap = std::clamp(cap, 1u, maxTiles);
        if (perPage == cap)
            return;
        auto anchor = current * perPage;
        for (unsigned slot = 0; !selectedAddress.empty() && slot < perPage; ++slot) {
            if (auto item = at(slot); item && item->source.ip == selectedAddress) {
                anchor += slot;
                break;
            }
        }
        perPage = cap;
        current = std::min(anchor / perPage, pages() - 1);
    }
    const Device* at(unsigned slot) const {
        unsigned i = current * perPage + slot;
        return slot < perPage && i < count() ? &records[matches[i]] : nullptr;
    }
    const Device* find(const std::string& ip) const {
        auto it =
            std::find_if(records.begin(), records.end(), [&](const Device& d) { return d.source.ip == ip; });
        return it == records.end() ? nullptr : &*it;
    }
    bool contains(const LanItem& choice) const {
        return std::any_of(records.begin(), records.end(), [&](auto& r) { return r.source == choice; });
    }
};
inline std::string bytesLabel(uint64_t value) {
    const char* unit[] = {"B", "KB", "MB", "GB", "TB"};
    unsigned i = 0;
    double amount = double(value);
    while (i < 4 && amount >= 1024.) {
        amount /= 1024.;
        ++i;
    }
    char out[48]{};
    std::snprintf(out, sizeof out, i ? "%.1f %s" : "%.0f %s", amount, unit[i]);
    return out;
}
struct FilePanel {
    LDFileInfo info{};
    unsigned flags;
    bool host;
    FilePanel(LDFileInfo i, unsigned f, bool h) : info(i), flags(f), host(h) {}
    bool available() const { return (flags & (LD_CLIP | LD_FILES | LD_VIEW_ONLY)) == (LD_CLIP | LD_FILES); }
    bool canAct() const {
        return available() && (info.state == LD_FILES_AVAILABLE || (!host && info.state == LD_FILES_OFFERED));
    }
    bool canCancel() const {
        return available() && info.state >= LD_FILES_PREPARING && info.state <= LD_FILES_RECEIVING;
    }
    bool incoming() const {
        return info.state == LD_FILES_AVAILABLE || info.state == LD_FILES_RECEIVING ||
               info.state == LD_FILES_RECEIVED || info.state == LD_FILES_SAVED;
    }
    int progress() const {
        if (info.state == LD_FILES_SENT || info.state == LD_FILES_RECEIVED ||
            info.state == LD_FILES_CUT_READY || info.state == LD_FILES_MOVED || info.state == LD_FILES_KEPT ||
            info.state == LD_FILES_SAVED || info.state == LD_FILES_SUPERSEDED)
            return 100;
        if (!info.total_bytes)
            return 0;
        return int(100. * std::min(info.done_bytes, info.total_bytes) / info.total_bytes);
    }
    const char* action() const { return info.state == LD_FILES_AVAILABLE ? "接收并复制" : "发往远端"; }
    const char* status() const {
        if (!available())
            return "文件传输未启用";
        switch (info.state) {
        case LD_FILES_PREPARING:
            return "正在整理文件";
        case LD_FILES_OFFERED:
            return host ? "等待对方接收" : "文件已就绪";
        case LD_FILES_AVAILABLE:
            return "有文件待接收";
        case LD_FILES_SENDING:
            return "正在发送";
        case LD_FILES_RECEIVING:
            return "正在接收";
        case LD_FILES_SENT:
            return "已发送，可在对方粘贴";
        case LD_FILES_RECEIVED:
            return "已接收，可直接粘贴";
        case LD_FILES_CUT_READY:
            return "等待对方完成移动";
        case LD_FILES_MOVED:
            return "已移动，原件已备份";
        case LD_FILES_KEPT:
            return "移动未确认，原件保留";
        case LD_FILES_SAVED:
            return "文件已保存，未写入剪贴板";
        case LD_FILES_SUPERSEDED:
            return "已发送，剪贴板已更新";
        case LD_FILES_CANCELED:
            return "传输已取消";
        case LD_FILES_FAILED:
            return "传输失败，请重新复制";
        default:
            return "等待复制文件";
        }
    }
    std::string details() const {
        if (flags & LD_VIEW_ONLY)
            return "仅查看模式不会同步剪贴板或文件。";
        if (!available())
            return "两端都需开启双向剪贴板和文件传输。";
        if (info.state == LD_FILES_MOVED)
            return "备份位置  下载 / Luma Direct / 剪切备份";
        if (info.state == LD_FILES_KEPT)
            return "请核对两端文件，原件保留在原位置。";
        if (info.state == LD_FILES_SAVED) {
#ifdef _WIN32
            return "在资源管理器打开 %LOCALAPPDATA%\\Luma Direct 找回文件。";
#else
            return "在访达中前往 ~/Library/Application Support/Luma Direct 找回文件。";
#endif
        }
        if (info.state == LD_FILES_SUPERSEDED)
            return "需要再次粘贴这批文件时，请重新复制。";
        if (!info.entries)
            return "在任一端复制文件或文件夹，另一端即可粘贴。";
        return std::to_string(info.entries) + " 项   ·   " + bytesLabel(info.done_bytes) + " / " +
               bytesLabel(info.total_bytes);
    }
    std::string title() const {
        if (!available() || !info.entries)
            return {};
        return std::string(info.name, std::find(info.name, info.name + sizeof info.name, '\0'));
    }
    bool run(LDSession* session, bool cancel = false) const {
        if (!session)
            return false;
        if (cancel)
            return canCancel() && ld_file_cancel(session);
        return canAct() &&
               (info.state == LD_FILES_AVAILABLE ? ld_file_accept(session) : ld_file_paste(session));
    }
};
} // namespace luma::ui
