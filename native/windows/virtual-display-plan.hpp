#pragma once
#include <algorithm>
#include "virtual-display-id.hpp"
#include <string>
#include <string_view>
#include <vector>

namespace luma::vdd {
struct Mode {
    int x = 0, y = 0;
    unsigned width = 0, height = 0, hz = 0, bits = 0, rotation = 0, flags = 0, scaling = 0;
    bool operator==(const Mode&) const = default;
    bool attached() const { return width && height; }
    int right() const { return x + int(width); }
    int bottom() const { return y + int(height); }
    bool touches(Mode other) const {
        int w = std::min(right(), other.right()) - std::max(x, other.x);
        int h = std::min(bottom(), other.bottom()) - std::max(y, other.y);
        return (w == 0 && h > 0) || (h == 0 && w > 0);
    }
};
struct Output {
    std::wstring name;
    Mode mode;
    bool owned = false, knownVirtual = false, primary = false, cloned = false, visible = false;
    bool operator==(const Output&) const = default;
};
struct Topology {
    std::vector<Output> outputs;
    const Output* managed() const {
        const Output* found = nullptr;
        for (const auto& o : outputs)
            if (o.owned) {
                if (found)
                    return nullptr;
                found = &o;
            }
        return found;
    }
    // Require an independent secondary source and an existing desktop.
    // An uncertain GDI-to-adapter mapping can never authorize a mode change.
    const Output* editable() const {
        auto o = managed();
        if (!o || o->name.empty() || o->primary || o->cloned ||
            (o->mode.attached() && !o->mode.x && !o->mode.y))
            return nullptr;
        std::vector<Mode> connected, remaining;
        for (const auto& other : outputs) {
            if (&other == o)
                continue;
            if (same(other.name, o->name) || (other.mode.attached() && !other.visible))
                return nullptr;
            if (other.mode.attached())
                (other.primary ? connected : remaining).push_back(other.mode);
        }
        if (connected.size() != 1)
            return nullptr;
        // Never detach or move a screen that bridges two physical monitors.
        for (size_t i = 0; i < connected.size(); ++i) {
            for (size_t j = remaining.size(); j-- > 0;) {
                if (connected[i].touches(remaining[j])) {
                    connected.push_back(remaining[j]);
                    remaining.erase(remaining.begin() + j);
                }
            }
        }
        return remaining.empty() ? o : nullptr;
    }
};

// Called ONLY by the installer for a newly registered instance. Wait for
// plug-and-play to finish exposing its output before parking it once.
template <class System> bool park(System& os, const std::wstring& id) {
    if (!rootInstance(id))
        return false;
    unsigned detached = 0;
    bool applied = false;
    for (unsigned i = 0; i < 80; ++i) {
        if (i)
            os.wait();
        auto screen = os.read(id);
        auto o = screen.editable();
        if (o && !o->mode.attached()) {
            if (applied || ++detached >= 10)
                return true;
            continue;
        }
        detached = 0;
        if (o && o->visible && !applied) {
            // Parking can only detach the new, independent display. Recheck
            // its identity after validation in case GDI recycled the name.
            if (!os.detach(o->name, true))
                return false;
            auto check = os.read(id);
            auto current = check.editable();
            if (!current || *current != *o || !os.detach(o->name, false))
                return false;
            applied = true;
        }
    }
    return false;
}

} // namespace luma::vdd
