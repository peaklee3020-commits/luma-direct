#pragma once
#include "virtual-display-win.hpp"
#include "primary-desktop.hpp"
#include <atomic>

namespace luma::vdd {
namespace ccd {
using Path = DISPLAYCONFIG_PATH_INFO;
using Entry = DISPLAYCONFIG_MODE_INFO;
inline uint64_t luid(LUID value) {
    return (uint64_t(uint32_t(value.HighPart)) << 32) | value.LowPart;
}
inline Endpoint key(const Path& path) {
    return {luid(path.sourceInfo.adapterId), path.sourceInfo.id, path.targetInfo.id};
}
inline bool aware(const Path& path) {
    return path.flags & DISPLAYCONFIG_PATH_SUPPORT_VIRTUAL_MODE;
}
inline UINT32 sourceIndex(const Path& path) {
    return aware(path) ? path.sourceInfo.sourceModeInfoIdx : path.sourceInfo.modeInfoIdx;
}
inline UINT32 targetIndex(const Path& path) {
    return aware(path) ? path.targetInfo.targetModeInfoIdx : path.targetInfo.modeInfoIdx;
}
inline std::wstring connector(const Path& path) {
    auto& target = path.targetInfo;
    DISPLAYCONFIG_TARGET_DEVICE_NAME name{};
    name.header = {DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME, sizeof(name), target.adapterId, target.id};
    if (DisplayConfigGetDeviceInfo(&name.header))
        return {};
    return name.monitorDevicePath;
}

struct Snapshot {
    std::vector<Path> paths;
    std::vector<Entry> modes;
    Desktop desktop;
    bool query(UINT32 scope) {
        const UINT32 flags = scope | QDC_VIRTUAL_MODE_AWARE;
        for (int i = 0; i < 3; ++i) {
            UINT32 count = 0, entries = 0;
            if (GetDisplayConfigBufferSizes(flags, &count, &entries) || !count || !entries || count > 4096 ||
                entries > 8192)
                return false;
            paths.resize(count);
            modes.resize(entries);
            auto status = QueryDisplayConfig(flags, &count, paths.data(), &entries, modes.data(), nullptr);
            if (status == ERROR_INSUFFICIENT_BUFFER)
                continue;
            if (status != ERROR_SUCCESS)
                return false;
            paths.resize(count);
            modes.resize(entries);
            return !paths.empty();
        }
        return false;
    }
    bool decode() {
        for (auto& path : paths) {
            auto& source = path.sourceInfo;
            auto& target = path.targetInfo;
            auto s = sourceIndex(path), t = targetIndex(path);
            if (!(path.flags & DISPLAYCONFIG_PATH_ACTIVE) || s >= modes.size() || t >= modes.size() ||
                luid(source.adapterId) != luid(target.adapterId) ||
                modes[s].infoType != DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE || modes[s].id != source.id ||
                modes[t].infoType != DISPLAYCONFIG_MODE_INFO_TYPE_TARGET || modes[t].id != target.id ||
                luid(modes[s].adapterId) != luid(source.adapterId) ||
                luid(modes[t].adapterId) != luid(target.adapterId))
                return false;
            auto& src = modes[s].sourceMode;
            auto& signal = modes[t].targetMode.targetVideoSignalInfo;
            auto rate = target.refreshRate.Denominator ? target.refreshRate : signal.vSyncFreq;
            unsigned hz = rate.Denominator
                              ? unsigned((uint64_t(rate.Numerator) + rate.Denominator / 2) / rate.Denominator)
                              : 0;
            Mode mode{int(src.position.x),
                      int(src.position.y),
                      src.width,
                      src.height,
                      hz,
                      unsigned(src.pixelFormat),
                      unsigned(target.rotation),
                      unsigned(target.scanLineOrdering),
                      unsigned(target.scaling)};
            desktop.push_back({key(path), connector(path), mode, signal.activeSize.cx, signal.activeSize.cy,
                               rate.Numerator, rate.Denominator, aware(path)});
        }
        return !desktop.empty();
    }
    // Discard orphaned old panel/desktop timings. Preserve every mode index
    // shared by unmodified paths, including their virtual desktop entries.
    bool compact() {
        std::vector<Entry> keep;
        std::vector<UINT32> index(modes.size(), DISPLAYCONFIG_PATH_MODE_IDX_INVALID);
        bool valid = true;
        auto move = [&](UINT32 n, UINT32 missing) {
            if (n == missing)
                return n;
            if (n >= modes.size()) {
                valid = false;
                return missing;
            }
            if (index[n] == DISPLAYCONFIG_PATH_MODE_IDX_INVALID) {
                index[n] = UINT32(keep.size());
                keep.push_back(modes[n]);
            }
            return index[n];
        };
        for (auto& p : paths) {
            auto& source = p.sourceInfo;
            auto& target = p.targetInfo;
            if (aware(p)) {
                source.sourceModeInfoIdx =
                    move(source.sourceModeInfoIdx, DISPLAYCONFIG_PATH_SOURCE_MODE_IDX_INVALID);
                target.targetModeInfoIdx =
                    move(target.targetModeInfoIdx, DISPLAYCONFIG_PATH_TARGET_MODE_IDX_INVALID);
                target.desktopModeInfoIdx =
                    move(target.desktopModeInfoIdx, DISPLAYCONFIG_PATH_DESKTOP_IMAGE_IDX_INVALID);
            } else {
                source.modeInfoIdx = move(source.modeInfoIdx, DISPLAYCONFIG_PATH_MODE_IDX_INVALID);
                target.modeInfoIdx = move(target.modeInfoIdx, DISPLAYCONFIG_PATH_MODE_IDX_INVALID);
            }
        }
        modes.swap(keep);
        return valid;
    }
    bool configure(const Request& request, const Path& parked) {
        if (request.desktop.size() != paths.size())
            return false;
        Entry primary{};
        for (size_t i = 0; i < paths.size(); ++i) {
            auto& path = paths[i];
            auto& desired = request.desktop[i];
            auto index = sourceIndex(path);
            if (index >= modes.size() || desired.key != key(path))
                return false;
            auto& entry = modes[index];
            entry.sourceMode.position = {desired.mode.x, desired.mode.y};
            if (!desired.primary())
                continue;
            entry.sourceMode.width = desired.mode.width;
            entry.sourceMode.height = desired.mode.height;
            primary = entry;
            auto& target = path.targetInfo;
            target.scaling = DISPLAYCONFIG_SCALING_PREFERRED;
            if (aware(path)) {
                path.sourceInfo.cloneGroupId = DISPLAYCONFIG_PATH_CLONE_GROUP_INVALID;
                target.desktopModeInfoIdx = DISPLAYCONFIG_PATH_DESKTOP_IMAGE_IDX_INVALID;
            }
            if (!request.mirror) {
                // Windows chooses a timing for a mode actually enumerated
                // by this panel. All other panel timings stay explicit.
                target.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
                target.refreshRate = {request.rate, request.rate ? 1u : 0u};
                target.scanLineOrdering = request.rate ? DISPLAYCONFIG_SCANLINE_ORDERING_PROGRESSIVE
                                                       : DISPLAYCONFIG_SCANLINE_ORDERING_UNSPECIFIED;
            } else if (!aware(path)) {
                return false;
            }
        }
        if (request.mirror) {
            if (primary.infoType != DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE || !aware(parked) ||
                key(parked) != *request.mirror || (parked.flags & DISPLAYCONFIG_PATH_ACTIVE) ||
                !parked.targetInfo.targetAvailable)
                return false;
            // With explicit source modes, a virtual clone is defined by
            // identical source position, dimensions and pixel format. Keep
            // the physical panel's signal and path priority. Windows scales
            // that output while the new path scans out the full desktop.
            auto mirror = parked;
            mirror.flags |= DISPLAYCONFIG_PATH_ACTIVE;
            primary.adapterId = mirror.sourceInfo.adapterId;
            primary.id = mirror.sourceInfo.id;
            mirror.sourceInfo.cloneGroupId = DISPLAYCONFIG_PATH_CLONE_GROUP_INVALID;
            mirror.sourceInfo.sourceModeInfoIdx = UINT32(modes.size());
            mirror.targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
            mirror.targetInfo.rotation = DISPLAYCONFIG_ROTATION_IDENTITY;
            mirror.targetInfo.scaling = DISPLAYCONFIG_SCALING_IDENTITY;
            mirror.targetInfo.refreshRate = {request.rate, 1};
            mirror.targetInfo.scanLineOrdering = DISPLAYCONFIG_SCANLINE_ORDERING_PROGRESSIVE;
            paths.push_back(mirror);
            modes.push_back(primary);
        }
        return compact();
    }
};
} // namespace ccd

class PrimaryDesktop {
    const std::atomic<bool>& stop;
    ccd::Path standby{};

  public:
    using Snapshot = ccd::Snapshot;
    explicit PrimaryDesktop(const std::atomic<bool>& stop) : stop(stop) {}
    bool cancelled() const { return stop.load(); }
    std::wstring owner() const { return Windows{}.owner(); }
    void wait() const { Sleep(30); }
    Snapshot read() const {
        Snapshot screen;
        if (!screen.query(QDC_ONLY_ACTIVE_PATHS) || !screen.decode())
            return {};
        return screen;
    }
    bool visible(const Desktop& desktop) const {
        if (size_t(GetSystemMetrics(SM_CMONITORS)) != desktop.size())
            return false;
        for (auto& path : desktop) {
            auto& mode = path.mode;
            auto handle = MonitorFromPoint({mode.x, mode.y}, MONITOR_DEFAULTTONULL);
            MONITORINFOEXW info{};
            info.cbSize = sizeof(info);
            if (!handle || !GetMonitorInfoW(handle, &info) ||
                bool(info.dwFlags & MONITORINFOF_PRIMARY) != path.primary() ||
                info.rcMonitor.left != mode.x || info.rcMonitor.top != mode.y ||
                info.rcMonitor.right != mode.right() || info.rcMonitor.bottom != mode.bottom())
                return false;
        }
        return true;
    }
    std::vector<unsigned> nativeRates(const Snapshot&, unsigned w, unsigned h, unsigned fps) const {
        MONITORINFOEXW info{};
        info.cbSize = sizeof(info);
        DEVMODEW current{};
        current.dmSize = sizeof(current);
        if (!GetMonitorInfoW(MonitorFromPoint({0, 0}, MONITOR_DEFAULTTONULL), &info) ||
            !(info.dwFlags & MONITORINFOF_PRIMARY) ||
            !EnumDisplaySettingsExW(info.szDevice, ENUM_CURRENT_SETTINGS, &current, 0))
            return {};
        std::vector<unsigned> rates;
        for (DWORD i = 0; i < 16384; ++i) {
            DEVMODEW mode{};
            mode.dmSize = sizeof(mode);
            if (!EnumDisplaySettingsExW(info.szDevice, i, &mode, 0))
                break;
            if (mode.dmPelsWidth != w || mode.dmPelsHeight != h || mode.dmBitsPerPel != 32 ||
                mode.dmDisplayOrientation != current.dmDisplayOrientation ||
                (mode.dmDisplayFlags & DM_INTERLACED))
                continue;
            auto hz = unsigned(mode.dmDisplayFrequency);
            if (std::find(rates.begin(), rates.end(), hz) == rates.end())
                rates.push_back(hz);
        }
        if (rates.empty())
            return {};
        std::vector<unsigned> choices;
        for (auto rate : {fps, 60u, unsigned(current.dmDisplayFrequency)})
            if (rate > 1 && std::find(rates.begin(), rates.end(), rate) != rates.end() &&
                std::find(choices.begin(), choices.end(), rate) == choices.end())
                choices.push_back(rate);
        choices.push_back(0); // Permit the panel's preferred fractional refresh rate.
        return choices;
    }
    std::optional<Endpoint> parked(const Snapshot&, const std::wstring& id) {
        detail::Identity identity(id);
        Snapshot all;
        if (identity.id.empty() || !all.query(QDC_ALL_PATHS))
            return {};
        auto name = adapterName(id);
        std::optional<Endpoint> result;
        for (auto& path : all.paths) {
            auto& src = path.sourceInfo;
            DISPLAYCONFIG_ADAPTER_NAME adapter{};
            adapter.header = {DISPLAYCONFIG_DEVICE_INFO_GET_ADAPTER_NAME, sizeof(adapter), src.adapterId, 0};
            if (!identity.paths.empty() && DisplayConfigGetDeviceInfo(&adapter.header) == ERROR_SUCCESS &&
                adapter.adapterDevicePath[0]) {
                if (std::none_of(identity.paths.begin(), identity.paths.end(),
                                 [&](auto& path) { return same(path, adapter.adapterDevicePath); }))
                    continue;
            } else {
                DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
                source.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(source), src.adapterId,
                                 src.id};
                if (name.empty() || DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS ||
                    !same(source.viewGdiDeviceName, name))
                    continue;
            }
            if (path.flags & DISPLAYCONFIG_PATH_ACTIVE)
                return {}; // Never commandeer an existing extended desktop.
            if (!path.targetInfo.targetAvailable || !ccd::aware(path) ||
                ccd::luid(src.adapterId) != ccd::luid(path.targetInfo.adapterId))
                continue;
            if (result && *result != ccd::key(path))
                return {}; // Ambiguous multiple outputs on a single adapter.
            result = ccd::key(path);
            standby = path;
        }
        return result;
    }
    bool set(const Snapshot& before, const Request* request, bool validate) const {
        Snapshot desired = before;
        if (request && !desired.configure(*request, standby))
            return false;
        // No database writes, no global clone preset, no permission for
        // Windows to adjust the caller's explicit unrelated display modes.
        UINT32 flags =
            SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_VIRTUAL_MODE_AWARE | (validate ? SDC_VALIDATE : SDC_APPLY);
        return SetDisplayConfig(UINT32(desired.paths.size()), desired.paths.data(),
                                UINT32(desired.modes.size()), desired.modes.data(), flags) == ERROR_SUCCESS;
    }
};
} // namespace luma::vdd
