#pragma once
// Shared with the Windows installer. This header does not depend on the
// streaming core, link state or the driver installation implementation.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <cfgmgr32.h>
#include "virtual-display-plan.hpp"

namespace luma::vdd {
namespace detail {
// The installer can run without the app's per-monitor DPI manifest. Keep
// GDI mode sizes and monitor rectangles in the same physical coordinate space.
struct PhysicalPixels {
    using SetContext = DPI_AWARENESS_CONTEXT(WINAPI*)(DPI_AWARENESS_CONTEXT);
    SetContext set = reinterpret_cast<SetContext>(
        GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetThreadDpiAwarenessContext"));
    DPI_AWARENESS_CONTEXT old = set ? set(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE) : nullptr;
    ~PhysicalPixels() {
        if (old)
            set(old);
    }
};

inline std::wstring value(const std::wstring& key, const wchar_t* name, DWORD type = RRF_RT_REG_SZ) {
    HKEY opened{};
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, key.c_str(), 0, KEY_QUERY_VALUE | KEY_WOW64_64KEY, &opened) !=
        ERROR_SUCCESS)
        return {};
    wchar_t text[512]{};
    DWORD size = sizeof(text);
    auto result = RegGetValueW(opened, nullptr, name, type, nullptr, text, &size);
    RegCloseKey(opened);
    if (result != ERROR_SUCCESS)
        return {};
    return text;
}

// Ask Config Manager for this particular adapter's interface paths. They
// are opaque strings, not a source of device instance IDs by parsing.
inline std::vector<std::wstring> interfaces(std::wstring id) {
    std::vector<std::wstring> names;
    auto module = LoadLibraryExW(L"cfgmgr32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!module)
        return names;
    auto list = reinterpret_cast<decltype(&CM_Get_Device_Interface_ListW)>(
        GetProcAddress(module, "CM_Get_Device_Interface_ListW"));
    // GUID_DEVINTERFACE_DISPLAY_ADAPTER, from ntddvdeo.h.
    GUID guid{0x5b45201d, 0xf2f2, 0x4f3b, {0x85, 0xbb, 0x30, 0xff, 0x1f, 0x95, 0x35, 0x99}};
    wchar_t paths[4096]{};
    if (list && list(&guid, id.data(), paths, 4096, CM_GET_DEVICE_INTERFACE_LIST_PRESENT) == CR_SUCCESS)
        for (auto p = paths; *p; p += wcslen(p) + 1)
            names.emplace_back(p);
    FreeLibrary(module);
    return names;
}

struct Identity {
    std::wstring id, videoKey;
    std::vector<std::wstring> paths;
    explicit Identity(const std::wstring& instance) {
        if (!rootInstance(instance))
            return;
        auto key = L"SYSTEM\\CurrentControlSet\\Enum\\" + instance;
        if (!same(value(key, L"HardwareID", RRF_RT_REG_MULTI_SZ), hardwareId) ||
            !same(value(key, L"ClassGUID"), L"{4D36E968-E325-11CE-BFC1-08002BE10318}"))
            return;
        id = instance;
        paths = interfaces(id);
        // A parked source may have no active CCD path. Match its exact
        // per-instance VideoID against EnumDisplayDevices' DeviceKey.
        auto video = value(key + L"\\Device Parameters", L"VideoID");
        if (video.empty()) {
            auto driver = value(key, L"Driver");
            if (!driver.empty())
                video = value(L"SYSTEM\\CurrentControlSet\\Control\\Class\\" + driver, L"VideoID");
        }
        if (video.size() == 38 && video.front() == L'{' && video.back() == L'}')
            videoKey = L"\\Registry\\Machine\\System\\CurrentControlSet\\Control\\Video\\" + video + L"\\";
    }
    bool matches(const DISPLAY_DEVICEW& d) const {
        return !id.empty() && (same(id, d.DeviceID) ||
                               (!videoKey.empty() &&
                                same(std::wstring_view(d.DeviceKey).substr(0, videoKey.size()), videoKey)));
    }
};

inline bool identify(Topology& screen, const Identity& identity) {
    // Include inactive sources only when resolving a parked instance.
    UINT32 flags = identity.paths.empty() ? QDC_ONLY_ACTIVE_PATHS : QDC_ALL_PATHS;
    for (int pass = 0; pass < 3; ++pass) {
        UINT32 n = 0, m = 0;
        if (GetDisplayConfigBufferSizes(flags, &n, &m) || !n || !m || n > 4096 || m > 8192)
            return false;
        std::vector<DISPLAYCONFIG_PATH_INFO> paths(n);
        std::vector<DISPLAYCONFIG_MODE_INFO> modes(m);
        auto rc = QueryDisplayConfig(flags, &n, paths.data(), &m, modes.data(), nullptr);
        if (rc == ERROR_INSUFFICIENT_BUFFER)
            continue;
        if (rc != ERROR_SUCCESS)
            return false;
        std::vector<unsigned> active(screen.outputs.size());
        std::vector<bool> otherAdapter(screen.outputs.size());
        for (UINT32 i = 0; i < n; ++i) {
            auto& path = paths[i];
            auto& source = path.sourceInfo;
            DISPLAYCONFIG_SOURCE_DEVICE_NAME name{};
            name.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(name), source.adapterId,
                           source.id};
            if (DisplayConfigGetDeviceInfo(&name.header) != ERROR_SUCCESS)
                continue;
            for (size_t j = 0; j < screen.outputs.size(); ++j) {
                auto& o = screen.outputs[j];
                if (!same(o.name, name.viewGdiDeviceName))
                    continue;
                if (path.flags & DISPLAYCONFIG_PATH_ACTIVE) {
                    ++active[j];
                    o.knownVirtual |=
                        path.targetInfo.outputTechnology == DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INDIRECT_VIRTUAL;
                }
                if (identity.paths.empty())
                    continue;
                DISPLAYCONFIG_ADAPTER_NAME adapter{};
                adapter.header = {DISPLAYCONFIG_DEVICE_INFO_GET_ADAPTER_NAME, sizeof(adapter),
                                  source.adapterId, 0};
                if (DisplayConfigGetDeviceInfo(&adapter.header) == ERROR_SUCCESS &&
                    adapter.adapterDevicePath[0]) {
                    bool found =
                        std::any_of(identity.paths.begin(), identity.paths.end(),
                                    [&](const auto& p) { return same(p, adapter.adapterDevicePath); });
                    if (found)
                        o.owned = true;
                    else
                        otherAdapter[j] = true;
                }
            }
        }
        for (size_t j = 0; j < screen.outputs.size(); ++j) {
            auto& o = screen.outputs[j];
            // Never mutate a recycled registry mapping that contradicts
            // the exact PnP interface of the current display source.
            if (otherAdapter[j])
                o.owned = false;
            o.cloned = active[j] != unsigned(o.mode.attached());
        }
        return true;
    }
    return false;
}

inline bool readMode(Output& o) {
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    if (!EnumDisplaySettingsExW(o.name.c_str(), ENUM_CURRENT_SETTINGS, &mode, 0) || !mode.dmPelsWidth ||
        !mode.dmPelsHeight || mode.dmPelsWidth > 65535 || mode.dmPelsHeight > 65535 ||
        mode.dmPosition.x < -65535 || mode.dmPosition.x > 65535 || mode.dmPosition.y < -65535 ||
        mode.dmPosition.y > 65535)
        return false;
    o.mode = {int(mode.dmPosition.x),
              int(mode.dmPosition.y),
              unsigned(mode.dmPelsWidth),
              unsigned(mode.dmPelsHeight),
              unsigned(mode.dmDisplayFrequency),
              unsigned(mode.dmBitsPerPel),
              unsigned(mode.dmDisplayOrientation),
              unsigned(mode.dmDisplayFlags),
              unsigned(mode.dmDisplayFixedOutput)};
    auto monitor = MonitorFromPoint({mode.dmPosition.x, mode.dmPosition.y}, MONITOR_DEFAULTTONULL);
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    o.visible = monitor && GetMonitorInfoW(monitor, &info) && same(o.name, info.szDevice) &&
                info.rcMonitor.left == o.mode.x && info.rcMonitor.top == o.mode.y &&
                info.rcMonitor.right == o.mode.right() && info.rcMonitor.bottom == o.mode.bottom() &&
                bool(info.dwFlags & MONITORINFOF_PRIMARY) == o.primary;
    return true;
}

} // namespace detail

struct Windows {
    std::wstring owner() const { return detail::value(registryKey, L"InstanceId"); }
    Topology read(const std::wstring& id) const {
        detail::Identity identity(id);
        Topology screen;
        for (DWORD i = 0;; ++i) {
            DISPLAY_DEVICEW device{};
            device.cb = sizeof(device);
            if (!EnumDisplayDevicesW(nullptr, i, &device, 0))
                break;
            if (!device.DeviceName[0] || (device.StateFlags & DISPLAY_DEVICE_MIRRORING_DRIVER))
                continue;
            Output o;
            o.name = device.DeviceName;
            o.owned = identity.matches(device);
            o.primary = (device.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE) != 0;
            o.knownVirtual = same(device.DeviceID, L"Root\\MttVDD") || same(device.DeviceID, L"MttVDD") ||
                             same(device.DeviceID, L"Root\\IddSampleDriver") ||
                             same(device.DeviceString, L"Virtual Display Driver");
            if ((device.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) && !detail::readMode(o))
                return {};
            screen.outputs.push_back(std::move(o));
        }
        if (!detail::identify(screen, identity))
            return {};
        return screen;
    }
    // Only the first-install parking workflow uses this GDI function.
    // It cannot activate a new, empty extended desktop. The session uses
    // temporary, validated CCD configurations in primary-desktop-win.hpp.
    bool detach(const std::wstring& name, bool validate) const {
        if (name.empty())
            return false;
        DEVMODEW mode{};
        mode.dmSize = sizeof(mode);
        mode.dmFields = DM_POSITION | DM_PELSWIDTH | DM_PELSHEIGHT;
        DWORD flags = validate ? CDS_TEST : CDS_UPDATEREGISTRY;
        return ChangeDisplaySettingsExW(name.c_str(), &mode, nullptr, flags, nullptr) ==
               DISP_CHANGE_SUCCESSFUL;
    }
    void wait() const { Sleep(40); }
};

inline std::wstring adapterName(const std::wstring& instanceId) {
    detail::PhysicalPixels dpi;
    auto screen = Windows{}.read(instanceId);
    auto o = screen.managed();
    return o ? o->name : std::wstring{};
}
inline bool parkNewAdapter(const std::wstring& instanceId) {
    detail::PhysicalPixels dpi;
    Windows os;
    return park(os, instanceId);
}
} // namespace luma::vdd
