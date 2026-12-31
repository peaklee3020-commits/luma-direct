#pragma once
#include "platform.hpp"
#include "display-layout.hpp"

namespace luma::displays {
inline Bounds bounds(RECT r) {
    return {int(r.left), int(r.top), int(r.right), int(r.bottom)};
}
inline Bounds desktopBounds() {
    const int x = GetSystemMetrics(SM_XVIRTUALSCREEN), y = GetSystemMetrics(SM_YVIRTUALSCREEN);
    return {x, y, x + GetSystemMetrics(SM_CXVIRTUALSCREEN), y + GetSystemMetrics(SM_CYVIRTUALSCREEN)};
}
inline bool attached(const Monitor& m) {
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    return GetMonitorInfoW(reinterpret_cast<HMONITOR>(m.handle), &info) &&
           m.area == bounds(info.rcMonitor) && sameDevice(m.name, info.szDevice);
}
inline BOOL CALLBACK collect(HMONITOR handle, HDC, LPRECT, LPARAM user) {
    auto& list = *reinterpret_cast<std::vector<Monitor>*>(user);
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    if (!GetMonitorInfoW(handle, &info))
        return FALSE;
    unsigned flags = info.dwFlags & MONITORINFOF_PRIMARY ? LD_DISPLAY_MAIN : 0;
    list.push_back({info.szDevice, reinterpret_cast<uintptr_t>(handle), bounds(info.rcMonitor), flags});
    return TRUE;
}
inline bool virtualName(std::wstring name) {
    for (auto& ch : name)
        ch = wchar_t(std::towupper(ch));
    for (auto marker : {L"VIRTUAL", L"IDDSAMPLE", L"IDD SAMPLE", L"PARSEC VDD", L"虚拟显示"})
        if (name.find(marker) != std::wstring::npos)
            return true;
    return false;
}
// Query only the active Windows paths. USB/DisplayLink and Miracast can
// drive physical monitors, so indirect wiring on its own is inconclusive.
inline void identifyVirtual(std::vector<Monitor>& monitors) {
    UINT32 count = 0, modes = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &count, &modes) == ERROR_SUCCESS && count &&
        modes && count <= 256 && modes <= 1024) {
        std::vector<DISPLAYCONFIG_PATH_INFO> paths(count);
        std::vector<DISPLAYCONFIG_MODE_INFO> data(modes);
        if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &count, paths.data(), &modes, data.data(), nullptr) ==
            ERROR_SUCCESS) {
            for (UINT32 i = 0; i < count; ++i) {
                auto& path = paths[i];
                if (path.targetInfo.outputTechnology != DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INDIRECT_VIRTUAL)
                    continue;
                DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
                source.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(source),
                                 path.sourceInfo.adapterId, path.sourceInfo.id};
                if (DisplayConfigGetDeviceInfo(&source.header) == ERROR_SUCCESS)
                    for (auto& m : monitors)
                        if (sameDevice(m.name, source.viewGdiDeviceName))
                            m.flags |= LD_DISPLAY_VIRTUAL;
            }
        }
    }
    // Some third-party drivers emulate ordinary HDMI or an indirect cable.
    for (DWORD i = 0;; ++i) {
        DISPLAY_DEVICEW adapter{};
        adapter.cb = sizeof(adapter);
        if (!EnumDisplayDevicesW(nullptr, i, &adapter, 0))
            break;
        if (!(adapter.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP))
            continue;
        for (auto& m : monitors) {
            if (!sameDevice(m.name, adapter.DeviceName) || (m.flags & LD_DISPLAY_VIRTUAL))
                continue;
            DISPLAY_DEVICEW target{};
            target.cb = sizeof(target);
            if (virtualName(adapter.DeviceString) || virtualName(adapter.DeviceID) ||
                (EnumDisplayDevicesW(adapter.DeviceName, 0, &target, 0) && virtualName(target.DeviceString)))
                m.flags |= LD_DISPLAY_VIRTUAL;
        }
    }
}
inline Layout enumerate(const Layout& prior, bool identify) {
    Layout layout;
    layout.desktop = desktopBounds();
    if (!EnumDisplayMonitors(nullptr, nullptr, collect, reinterpret_cast<LPARAM>(&layout.monitors)) ||
        layout.desktop != desktopBounds())
        return {};
    if (identify) {
        // Avoid calling into every display driver on each unchanged poll.
        bool changed = prior.monitors.size() != layout.monitors.size();
        for (auto& m : layout.monitors) {
            auto& previous = prior.monitors;
            auto old = std::find_if(previous.begin(), previous.end(), [&](const Monitor& known) {
                return m.handle == known.handle && sameDevice(m.name, known.name);
            });
            if (old == previous.end())
                changed = true;
            else
                m.flags |= old->flags & LD_DISPLAY_VIRTUAL;
        }
        if (changed)
            identifyVirtual(layout.monitors);
    }
    return layout;
}
} // namespace luma::displays
