#pragma once
#include "../shared/common.hpp"
#include <array>

namespace luma::displayUI {
using std::to_wstring;
using std::wstring;
inline wstring profileName(unsigned edge) {
    switch (edge) {
    case 1280:
        return L"720p";
    case 1920:
        return L"1080p";
    case 2560:
        return L"2K (1440p)";
    case 3840:
        return L"4K";
    default:
        return {};
    }
}
inline wstring pixels(unsigned w, unsigned h) {
    return to_wstring(w) + L" × " + to_wstring(h);
}
inline unsigned count(const LDDisplayList& list) {
    return std::min(list.count, unsigned(LD_MAX_DISPLAYS));
}
inline unsigned indexOf(const LDDisplayList& list, unsigned id) {
    for (unsigned i = 0; id && i < count(list); ++i)
        if (list.displays[i].id == id)
            return i;
    return count(list);
}
inline wstring name(const LDDisplayList& list, unsigned index) {
    if (index >= count(list))
        return {};
    auto kind = [](const LDDisplay& d) {
        return d.flags & LD_DISPLAY_VIRTUAL ? LD_DISPLAY_VIRTUAL : d.flags & LD_DISPLAY_MAIN;
    };
    const auto type = kind(list.displays[index]);
    wstring label = type == LD_DISPLAY_VIRTUAL ? L"虚拟屏" : type == LD_DISPLAY_MAIN ? L"主屏" : L"副屏";
    unsigned total = 0, ordinal = 0;
    for (unsigned i = 0; i < count(list); ++i)
        if (kind(list.displays[i]) == type) {
            ++total;
            if (i <= index)
                ++ordinal;
        }
    return total > 1 ? label + L" " + to_wstring(ordinal) : label;
}

// The directory contains source pixels. Only the decoder knows what the
// negotiated video actually delivered.
inline wstring sourceLabel(const LDDisplayList& list, unsigned index) {
    if (index >= count(list))
        return {};
    const auto& d = list.displays[index];
    return name(list, index) + L" · 渲染源 " + pixels(d.width, d.height);
}

// Keep the active and requested tabs visible in a narrow window. The menu
// always offers the full list. Button order follows the host's directory.
struct Tabs {
    std::array<unsigned, 5> indices{};
    unsigned count = 0;
    bool has(unsigned index) const {
        auto end = indices.begin() + count;
        return std::find(indices.begin(), end, index) != end;
    }
};
inline Tabs tabs(const LDDisplayList& list, unsigned slots) {
    Tabs result;
    if (count(list) < 2)
        return result;
    auto add = [&](unsigned i) {
        if (result.count < slots && result.count < result.indices.size() && i < count(list) && !result.has(i))
            result.indices[result.count++] = i;
    };
    add(indexOf(list, list.active));
    add(indexOf(list, list.pending));
    for (auto flag : {LD_DISPLAY_MAIN, LD_DISPLAY_VIRTUAL})
        for (unsigned i = 0; i < count(list); ++i)
            if (list.displays[i].flags & flag)
                add(i);
    for (unsigned i = 0; i < count(list); ++i)
        add(i);
    std::sort(result.indices.begin(), result.indices.begin() + result.count);
    return result;
}

inline wstring resolution(Profile cap, Size received, Size shown, bool native, const LDDisplayList& list) {
    wstring result;
    auto line = [&](const wstring& value) {
        if (!result.empty())
            result += L"\r\n";
        result += value;
    };
    if (cap.maxEdge) {
        auto title = profileName(cap.maxEdge);
        line(L"本次画质上限    " + (title.empty() ? title : title + L" · ") + L"长边 " +
             to_wstring(cap.maxEdge) + L" 像素");
        line(L"帧率与码率上限    " + to_wstring(cap.fps) + L" FPS · " + to_wstring(cap.mbps) + L" Mbps");
    }
    const auto active = indexOf(list, list.active);
    if (active < count(list)) {
        const auto& d = list.displays[active];
        line(L"共享屏幕    " + sourceLabel(list, active));
        if (d.flags & LD_DISPLAY_NEEDS_DRIVER)
            line(L"主屏保持原分辨率。可在 Windows 共享端安装虚拟显示驱动。");
        else if (d.flags & LD_DISPLAY_UNAVAILABLE)
            line(L"无法应用所选分辨率，正在使用远端主屏的实际分辨率。");
    }
    if (list.pending) {
        auto target = name(list, indexOf(list, list.pending));
        line((target.empty() ? L"正在切换屏幕" : L"正在切换到" + target) + wstring(L"，键鼠输入已暂停。"));
    }
    if (!received.w || !received.h) {
        line(L"正在等待首帧…");
        return result;
    }
    auto edge = std::max(received.w, received.h);
    auto video = L"实际接收视频    " + pixels(received.w, received.h) + L" 像素";
    if (!list.pending && active < count(list) && edge == cap.maxEdge) {
        const auto& d = list.displays[active];
        auto expected = fitSize(d.width, d.height, cap.maxEdge);
        if (std::max(d.width, d.height) > edge && expected.w == received.w && expected.h == received.h)
            video += L" · 按档位等比缩小";
    }
    line(video);
    if (shown.w && shown.h) {
        // In 1:1 mode the child surface can extend outside the viewer.
        // Clipping it changes how much is visible, not the pixel scale.
        const auto target = native ? edge : std::max(shown.w, shown.h);
        const auto tenths = (uint64_t(target) * 1000 + edge / 2) / edge;
        auto scale = to_wstring(tenths / 10);
        if (tenths % 10)
            scale += L"." + to_wstring(tenths % 10);
        line(L"当前显示区域    " + pixels(shown.w, shown.h) + L" 像素 · 缩放 " + scale + L"%");
        if (native && (shown.w < received.w || shown.h < received.h))
            line(L"沿边缘移动鼠标可平移。按 F6 查看全图。");
        else if (!native && target != edge)
            line(wstring(target < edge ? L"窗口已缩小画面。" : L"窗口已放大画面。") +
                 L"按 F6 以 1:1 查看原始像素。");
    }
    if (!list.pending && edge < cap.maxEdge)
        line(L"接收分辨率低于上限，请核对共享屏幕的分辨率。");
    return result;
}
} // namespace luma::displayUI
