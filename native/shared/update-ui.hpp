#pragma once
#include "update.hpp"
namespace luma::updates {
inline constexpr char currentVersion[] = "0.4.17";

inline bool shouldCheck(uint64_t now, uint64_t last, bool enabled, const Snapshot& s) {
    return !s.working() && s.phase != Phase::Ready && due(now, last, enabled);
}

struct PanelText {
    std::string title, detail, action;
    bool enabled = true;
};

inline PanelText describe(const Snapshot& s, bool busy) {
    switch (s.phase) {
    case Phase::Idle:
        return {"检查新版本", "从 GitHub Releases 检查稳定版，手动确认后才会升级。", "检查更新"};
    case Phase::Checking:
        return {"正在检查新版本…", "正在连接 GitHub Releases。", "检查中", false};
    case Phase::Current:
        return {"已是最新版本", "已检查 GitHub 上的最新稳定版。", "重新检查"};
    case Phase::Available:
    case Phase::Ready: {
        std::string title = s.phase == Phase::Ready ? "已准备好安装 " : "发现新版本 ";
        title += s.info.version;
        if (s.info.size && s.phase == Phase::Available)
            title += "  ·  " + std::to_string((s.info.size + 999999) / 1000000) + " MB";
        if (busy)
            return {title, "远程桌面、来访连接或共享设置正在使用。请在空闲后升级。", "升级并重启", false};
        return {title,
                s.phase == Phase::Ready ? "已验证更新，重启后将继续使用原来的设置和信任设备。"
                                        : "校验安装包后重启，保留原有设置和信任设备。",
                "升级并重启"};
    }
    case Phase::Downloading:
        return {s.received ? "正在下载  " + std::to_string(s.percent()) + "%" : "正在验证发布签名…",
                "下载完成后会核对安装包内容。关闭此窗口可取消升级。", "下载中", false};
    case Phase::Preparing:
        return {"正在准备安装…", "正在检查安装位置和新版本。关闭此窗口可取消升级。", "准备中", false};
    case Phase::Failed:
        return {"未能完成更新", explain(s.failure), "重新检查"};
    }
    return {};
}
inline const char* badge(const Snapshot& s) {
    if (s.available())
        return "有新版";
    if (s.working())
        return s.phase == Phase::Checking ? "检查中" : "更新中";
    return "检查更新";
}
} // namespace luma::updates
