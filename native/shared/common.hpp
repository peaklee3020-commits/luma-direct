#pragma once
#include "luma.h"
#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace luma {
using Bytes = std::vector<uint8_t>;
using Clock = std::chrono::steady_clock;
using Error = std::function<void(std::string)>;

// Keep the newest decoded picture visible during direct manipulation.
// A high-rate hover must not shorten a button/key's response window.
class Interaction {
    std::atomic<Clock::rep> until{0};

  public:
    void record(unsigned kind, Clock::time_point now = Clock::now()) {
        if (kind == LD_RESET) {
            until.store(0, std::memory_order_relaxed);
            return;
        }
        auto grace = std::chrono::milliseconds(kind == LD_MOVE ? 65 : 135);
        auto next = (now + grace).time_since_epoch().count();
        auto prior = until.load(std::memory_order_relaxed);
        while (prior < next && !until.compare_exchange_weak(prior, next, std::memory_order_relaxed)) {
        }
    }
    bool active(Clock::time_point now = Clock::now()) const {
        return now.time_since_epoch().count() < until.load(std::memory_order_relaxed);
    }
};

// Capture callbacks, input and decoder workers keep their own lease. The Rust
// thread stops immediately on disconnect, its handle lives until the last user.
enum class VideoPath { Unknown, Hardware, Software, D3D11, OpenH264, MediaFoundation };
#ifdef _WIN32
struct HostDisplay;
#endif
struct Link {
    LDSession* const s;
    std::atomic<bool> stop{false}, redraw{false}, muted{false};
    // 0 not negotiated, 1 ready, 2 temporarily unavailable.
    std::atomic<unsigned> soundState{0}, soundPackets{0}, audioSeq{0};
    // Only a successful presentation can release the viewer's screen-switch input barrier.
    std::atomic<unsigned> displayedSource{0};
#ifdef __APPLE__
    std::atomic<unsigned> displayedRevision{0};
    // Main queue only. A true result asks for Finder's file-only variant of X or V.
    std::function<bool(int)> finderCommand;
#endif
    std::atomic<uint32_t> width{0}, height{0}, codec{0}, presented{0};
    std::atomic<bool> smoothing{false}, gameMode{false}, exact{false}, presentationPaused{false};
#ifdef _WIN32
    // Configured on the UI thread for the one viewer that owns the
    // negotiated clipboard. The worker alone reads or writes content.
    void (*pasteKey)(LDSession*, LDInput) = nullptr;
    // Hints are static labels only, never clipboard payloads or filenames.
    std::atomic<const char*> clipboardHint{nullptr};
    std::atomic<bool> clipboardRefresh{false};
    // Shared only by capture and input for this inbound connection.
    std::mutex displayMutex;
    std::shared_ptr<HostDisplay> display;
    // Per-viewer diagnostics. Switching conversion does not renegotiate the stream.
    std::atomic<bool> compatibility{false}, filtered{false};
    std::atomic<unsigned> textureBytes{0};
    std::atomic<unsigned> skippedVideo{0}, videoFallbacks{0};
#endif
    std::atomic<unsigned> captured{0}, decoded{0}, generated{0}, replaced{0}, motionCost{0};
    // Aggregated by the UI thread. Codec, capture and playback threads only
    // increment counters; no logging or desktop data leaves the process.
    struct Frequencies {
        unsigned captured = 0, decoded = 0, presented = 0, generated = 0;
    } hz, previous;
    Clock::time_point measured = Clock::now();
    void sampleRates() {
        auto now = Clock::now();
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - measured).count();
        if (ms < 900)
            return;
        Frequencies current{captured.load(), decoded.load(), presented.load(), generated.load()};
        auto fps = [&](unsigned n, unsigned p) { return unsigned((uint64_t(n - p) * 1000 + ms / 2) / ms); };
        hz = {fps(current.captured, previous.captured), fps(current.decoded, previous.decoded),
              fps(current.presented, previous.presented), fps(current.generated, previous.generated)};
        previous = current;
        measured = now;
    }
    mutable Interaction interaction;
    bool allowMotion() const {
        return smoothing.load() && !gameMode.load() && !presentationPaused.load() && !stop.load() &&
               !interaction.active();
    }
    std::atomic<VideoPath> path{VideoPath::Unknown};
    explicit Link(LDSession* session) : s(session) {}
    void cancel() {
        if (!stop.exchange(true))
            ld_stop(s);
    }
    ~Link() {
        cancel();
        ld_free(s);
    }
    void input(uint32_t kind, int x = 0, int y = 0) const {
        if (stop)
            return;
        interaction.record(kind);
        if (gameMode.load()) {
            if (kind == LD_KEY)
                kind = LD_RAW_KEY;
            if (kind == LD_BUTTON)
                kind = LD_RAW_BUTTON;
            if (kind == LD_WHEEL)
                kind = LD_RAW_WHEEL;
        }
#ifdef _WIN32
        if (kind == LD_KEY && x == 25 && y && pasteKey) {
            pasteKey(s, {kind, x, y});
            return;
        }
#endif
        ld_input(s, {kind, x, y});
    }
    void setGameMode(bool enabled) {
        if (gameMode.exchange(enabled) != enabled)
            input(LD_RESET);
    }
    void decodedFrame() {
        ++decoded;
        ld_presentation(s, 1, 0);
    }
    void presentedFrame(Clock::time_point received = {}, bool synthetic = false) {
        ++presented;
        if (synthetic) {
            ++generated;
            ld_presentation(s, 3, 0);
        } else {
            auto us = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - received).count();
            ld_presentation(s, 2, unsigned(std::clamp<int64_t>(us, 0, 10000000)));
        }
    }
    void dimensions(uint32_t w, uint32_t h, uint32_t c) {
        width = w;
        height = h;
        codec = c;
    }
};
using Connection = std::shared_ptr<Link>;
// An explicit TCP choice from an older install takes precedence. Neither
// flag set is the default, including upgrades from the old UDP preference.
struct NetworkMode {
    uint32_t flags;
    const char* title;
    const char* hint;
};
inline constexpr NetworkMode networkModes[] = {
    {0, "自动 · UDP 优先", "验证后用 STUN 查公网映射，TCP 或组网中继兜底。"},
    {LD_UDP_ONLY, "仅 UDP 直连", "验证后用 STUN 查公网映射，不走 TCP 或已知中继。"},
    {LD_TCP_ONLY, "仅 TCP", "本机共享仍接受 UDP、TCP 和浏览器连接。"},
};
inline constexpr unsigned networkIndex(uint32_t flags) {
    return (flags & LD_TCP_ONLY) ? 2u : (flags & LD_UDP_ONLY) ? 1u : 0u;
}
inline constexpr const NetworkMode& networkMode(uint32_t flags) {
    return networkModes[networkIndex(flags)];
}
inline constexpr uint32_t networkPreference(bool tcpOnly, bool udpOnly) {
    return tcpOnly ? unsigned(LD_TCP_ONLY) : udpOnly ? unsigned(LD_UDP_ONLY) : 0u;
}
inline const char* transportLabel(uint32_t transport, uint32_t route = 0) {
    if (transport == 1 || transport == 2) {
        if (route == 4)
            return "TCP 兜底";
        if (route == 5)
            return transport == 1 ? "UDP · 组网中继" : "TCP · 组网中继";
    }
    switch (transport) {
    case 1:
        return "UDP";
    case 2:
        return "TCP";
    case 3:
        return "WebRTC";
    default:
        return "";
    }
}
inline const char* pathRttLabel(const LDStats& s) {
    if (!s.path_rtt_ms)
        return "";
    if (s.route == 4 && s.transport == 2)
        return "QUIC 数据包往返";
    return s.transport == 1 ? "QUIC 往返" : "";
}
// LIVE and RESUMED name the peer used for authentication. After a path
// change that address remains the identity for the device card and history.
inline const char* alternateRoute(const LDStats& s) {
    if (s.transport == 1 || s.transport == 2) {
        if (s.route == 4)
            return "TCP 兜底";
        if (s.route == 5)
            return "组网中继";
    }
    if (s.transport != 1)
        return "";
    switch (s.route) {
    case 1:
        return "局域网直连 · 自动选路";
    case 2:
        return "组网直连 · 自动选路";
    case 3:
        return "公网直连 · Luma 自动打洞";
    default:
        return "";
    }
}
inline std::string routeCaption(const LDStats& s, const std::string& original) {
    if (auto name = alternateRoute(s); *name) {
        if (s.route == 4)
            return name;
        return std::string(name) + " · " + transportLabel(s.transport);
    }
    return original;
}
inline std::string routeDetails(const LDStats& s) {
    if (s.transport != 1 && s.transport != 2)
        return {};
    std::string line = alternateRoute(s);
    auto append = [&](const std::string& text) {
        if (!line.empty())
            line += " · ";
        line += text;
    };
    if (!s.route && s.netbird)
        append(s.netbird == 2 ? "NetBird 中继" : "NetBird P2P");
    if ((s.transport != 1 && s.route != 4 && s.route != 5) || !s.routes)
        return line;
    if (!s.route)
        append("自动选路 · 沿用原路");
    append(std::to_string(s.routes) + " 条可用");
    auto rtt = [&](const char* label, uint32_t us) {
        if (!us)
            return;
        const auto tenths = (uint64_t(us) + 50) / 100;
        auto value = tenths ? std::to_string(tenths / 10) + "." + std::to_string(tenths % 10) : "<0.1";
        append(label + value + " ms");
    };
    rtt("原路 RTT ", s.origin_rtt_us);
    rtt("当前 RTT ", s.route_rtt_us);
    if (s.switches)
        append("已切换 " + std::to_string(s.switches) + " 次");
    return line;
}
inline std::string recoveryNotice(const LDStats& s, bool hosting, bool recent) {
    if (s.recovering)
        return "正在重连  ·  第 " + std::to_string(std::max(1u, s.attempt)) + " 次尝试  ·  " +
               (hosting ? "已释放按键" : "画面暂停");
    if (s.modern && s.silence_ms >= 1450)
        return "网络暂时无响应，等待恢复…";
    if (s.first_percent)
        return std::string(hosting ? "正在发送首帧  ·  " : "正在接收首帧  ·  ") +
               std::to_string(s.first_percent) + "%";
    if (!recent || !s.rejoins)
        return {};
    auto protocol = transportLabel(s.transport, s.route);
    std::string info = *protocol ? std::string("已恢复 ") + protocol + " 连接" : "连接已恢复";
    if (!hosting && s.replayed)
        info += "  ·  补发 " + std::to_string(s.replayed) + " 条输入";
    if (!hosting && s.expired)
        info += "  ·  跳过 " + std::to_string(s.expired) + " 条过期输入";
    return info;
}

struct Media : LDMedia {
    Media() : LDMedia{} {}
    Media(const Media&) = delete;
    ~Media() { ld_release(this); }
};
struct Size {
    unsigned w, h;
};
inline Size fitSize(unsigned w, unsigned h, unsigned maxEdge) {
    auto scale = std::min(1.0, double(maxEdge) / std::max({w, h, 1u}));
    auto even = [&](unsigned v) { return std::max(16u, unsigned(v * scale / 2 + .5) * 2); };
    return {even(w), even(h)};
}
struct Rect {
    double x, y, w, h;
};
inline Rect letterbox(double width, double height, unsigned w, unsigned h) {
    if (!w || !h || width <= 0 || height <= 0)
        return {};
    // Force the fitted axis to match exactly. Subtracting scale*w using
    // a fused multiply-add can leave a tiny positive margin, rejecting x=0.
    if (width * h <= height * w) {
        const double fitted = width * h / w;
        return {0, (height - fitted) / 2, width, fitted};
    }
    const double fitted = height * w / h;
    return {(width - fitted) / 2, 0, fitted, height};
}
inline bool translate(const Rect& r, double x, double y, bool clamp, int& u, int& v) {
    if (r.w < 1 || r.h < 1)
        return false;
    if (!clamp && (x < r.x || x >= r.x + r.w || y < r.y || y >= r.y + r.h))
        return false;
    auto normal = [](double p, double span) {
        return (int)std::lround(std::clamp(p / std::max(1., span - 1.), 0., 1.) * 65535);
    };
    u = normal(x - r.x, r.w);
    v = normal(y - r.y, r.h);
    return true;
}

struct Profile {
    unsigned maxEdge, fps, mbps;
};
inline constexpr Profile profiles[] = {{1920, 60, 40},  {2560, 60, 64},  {3840, 60, 100}, {1920, 120, 35},
                                       {2560, 120, 55}, {3840, 120, 90}, {1280, 30, 5}};
// This is a preference summary. The live session may negotiate an older peer.
inline constexpr bool desktopColorRequested(Profile profile, bool enabled, bool tcpOnly) {
    return enabled && profile.fps <= 60 && (!tcpOnly || profile.maxEdge >= 2560);
}
// These are exact desktop modes, not arbitrary monitor sizes supplied by a peer.
inline constexpr Size virtualCanvas(unsigned edge) {
    switch (edge) {
    case 2560:
        return {2560, 1440};
    case 3840:
        return {3840, 2160};
    default:
        return {};
    }
}
inline LDConfig config(unsigned platform, unsigned profile, unsigned rate, unsigned codec, unsigned flags) {
    const auto p = profiles[profile < std::size(profiles) ? profile : 0u];
    return {platform, p.maxEdge, p.fps, rate ? rate : p.mbps, codec, flags};
}

inline std::vector<std::pair<std::string, std::string>> interfaces() {
    char buf[16384]{};
    std::string s(buf, ld_addresses(buf, sizeof buf));
    std::vector<std::pair<std::string, std::string>> out;
    for (size_t i = 0; i < s.size();) {
        auto end = s.find('\n', i);
        auto line = s.substr(i, end - i);
        auto tab = line.find('\t');
        if (tab != std::string::npos)
            out.emplace_back(line.substr(0, tab), line.substr(tab + 1));
        if (end == std::string::npos)
            break;
        i = end + 1;
    }
    return out;
}

struct Nal {
    const uint8_t* data;
    size_t len;
};
inline std::vector<Nal> splitAnnexB(const uint8_t* bytes, size_t size) {
    std::vector<Nal> out;
    size_t start = size;
    for (size_t i = 0; i + 2 < size;) {
        if (bytes[i] == 0 && bytes[i + 1] == 0 && bytes[i + 2] == 1) {
            size_t end = i;
            while (end > start && bytes[end - 1] == 0)
                --end;
            if (end > start)
                out.push_back({bytes + start, end - start});
            if (out.size() > 4096)
                return {};
            start = i + 3;
            i = start;
        } else {
            ++i;
        }
    }
    if (start < size)
        out.push_back({bytes + start, size - start});
    return out;
}
inline unsigned nalKind(Nal n, unsigned codec) {
    return codec == LD_HEVC ? ((n.data[0] >> 1) & 63) : (n.data[0] & 31);
}
inline int parameterIndex(unsigned type, unsigned codec) {
    if (codec == LD_HEVC)
        return type >= 32 && type <= 34 ? int(type - 32) : -1;
    return type == 7 ? 0 : type == 8 ? 1 : -1;
}
inline void appendAnnex(Bytes& dst, Nal nal) {
    dst.insert(dst.end(), {0, 0, 0, 1});
    dst.insert(dst.end(), nal.data, nal.data + nal.len);
}
inline void appendLength(Bytes& dst, Nal nal) {
    auto n = uint32_t(nal.len);
    for (int i = 24; i >= 0; i -= 8)
        dst.push_back(uint8_t(n >> i));
    dst.insert(dst.end(), nal.data, nal.data + nal.len);
}
inline bool toAnnexB(const uint8_t* src, size_t n, size_t lengthBytes, Bytes& out) {
    if (!lengthBytes || lengthBytes > 4)
        return false;
    while (n >= lengthBytes) {
        size_t len = 0;
        for (size_t j = 0; j < lengthBytes; ++j)
            len = (len << 8) | *src++;
        n -= lengthBytes;
        if (!len || len > n)
            return false;
        appendAnnex(out, {src, len});
        src += len;
        n -= len;
    }
    return !n;
}

// Track only events produced by this session. Always release on focus loss,
// disconnect and transport failure, including a modifier held during a drag.
struct Held {
    bool keys[232]{};
    bool buttons[6]{};
    void track(LDInput i) {
        if (i.kind == LD_KEY && unsigned(i.x) < 232)
            keys[i.x] = i.y != 0;
        if (i.kind == LD_BUTTON && unsigned(i.x) < 6)
            buttons[i.x] = i.y != 0;
    }
    template <class F> void release(F emit) {
        for (int i = 1; i < 6; ++i)
            if (buttons[i]) {
                buttons[i] = false;
                emit(LDInput{LD_BUTTON, i, 0});
            }
        for (int i = 4; i < 232; ++i)
            if (keys[i]) {
                keys[i] = false;
                emit(LDInput{LD_KEY, i, 0});
            }
    }
};
} // namespace luma
