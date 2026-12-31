#pragma once
#include "../shared/common.hpp"
#include "primary-desktop-win.hpp"
namespace luma {
class VirtualDisplay {
    // Disconnect cleanup must finish before another worker can borrow the
    // same device. The lock covers the lease, not the capture hot path.
    inline static std::mutex gate;
    std::unique_lock<std::mutex> guard{gate, std::defer_lock};
    vdd::PrimaryDesktop os;
    vdd::Lease<vdd::PrimaryDesktop> lease{os};
    Size requested{};
    unsigned failure = 0;

  public:
    VirtualDisplay(LDConfig cfg, const Connection& link) : os(link->stop) {
        auto size = virtualCanvas(cfg.max_edge);
        if (!size.w || link->stop || !ld_supports_displays(link->s))
            return;
        requested = size;
        // A user may already have a mirror group or another nontrivial
        // layout at the requested size. Leave that topology entirely alone.
        MONITORINFOEXW info{};
        info.cbSize = sizeof(info);
        if (GetMonitorInfoW(MonitorFromPoint({0, 0}, MONITOR_DEFAULTTONULL), &info) &&
            (info.dwFlags & MONITORINFOF_PRIMARY) &&
            unsigned(info.rcMonitor.right - info.rcMonitor.left) == size.w &&
            unsigned(info.rcMonitor.bottom - info.rcMonitor.top) == size.h)
            return;
        if (!guard.try_lock()) {
            failure = LD_DISPLAY_UNAVAILABLE;
            return;
        }
        auto result = lease.start(size.w, size.h, cfg.fps);
        if (result != vdd::Result::ready)
            failure = result == vdd::Result::needsDriver ? LD_DISPLAY_NEEDS_DRIVER : LD_DISPLAY_UNAVAILABLE;
    }
    VirtualDisplay(const VirtualDisplay&) = delete;
    VirtualDisplay& operator=(const VirtualDisplay&) = delete;
    bool fallback() {
        if (failure || !lease.fallback())
            return false;
        failure = LD_DISPLAY_UNAVAILABLE;
        return true;
    }
    unsigned failureFlag(unsigned width, unsigned height) const {
        if (failure || !requested.w)
            return failure;
        return width == requested.w && height == requested.h ? 0 : LD_DISPLAY_UNAVAILABLE;
    }
};
} // namespace luma
