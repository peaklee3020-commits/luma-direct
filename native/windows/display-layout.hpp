#pragma once
#include "../shared/common.hpp"
#include <cwctype>
#include <string_view>

namespace luma::displays {
// Monitor coordinates are physical desktop pixels. Right and bottom are
// exclusive. A monitor may be left of, above, or separated from the primary.
struct Bounds {
    int left = 0, top = 0, right = 0, bottom = 0;
    int width() const { return right - left; }
    int height() const { return bottom - top; }
    bool contains(int x, int y) const { return x >= left && x < right && y >= top && y < bottom; }
    bool contains(Bounds b) const {
        return left <= b.left && top <= b.top && right >= b.right && bottom >= b.bottom;
    }
    bool operator==(const Bounds&) const = default;
};

inline bool sameDevice(std::wstring_view a, std::wstring_view b) {
    if (a == b)
        return true;
    return std::equal(a.begin(), a.end(), b.begin(), b.end(),
                      [](wchar_t x, wchar_t y) { return std::towupper(x) == std::towupper(y); });
}
struct Monitor {
    std::wstring name;
    uintptr_t handle = 0;
    Bounds area;
    uint32_t flags = 0, id = 0;
    bool operator==(const Monitor&) const = default;
    bool sameSource(const Monitor& m) const {
        return id == m.id && handle == m.handle && area == m.area && sameDevice(name, m.name);
    }
};
struct Layout {
    std::vector<Monitor> monitors;
    Bounds desktop;
    bool operator==(const Layout&) const = default;
};

// Opaque, session-local IDs. Keep a surviving screen's ID across reordering
// and mode changes. Never let a stale request select a reused list index.
class Directory {
    Layout layout;
    uint32_t serial = 0;
    uint32_t selected = 0;

  public:
    const Monitor* find(uint32_t id) const {
        for (auto& m : layout.monitors)
            if (id == m.id)
                return &m;
        return nullptr;
    }
    const Monitor& active() const { return *find(selected); }
    const Monitor& main() const { return layout.monitors.front(); }
    const Layout& current() const { return layout; }
    void select(uint32_t id) {
        if (find(id))
            selected = id;
    }
    bool update(Layout next, unsigned failure) {
        auto& list = next.monitors;
        // Windows may call the shared primary surface by the indirect
        // adapter's name. It is still one desktop. Never expose a helper
        // output (including a failed, accidentally extended clone) as a tab.
        std::erase_if(list, [](const Monitor& m) {
            return (m.flags & LD_DISPLAY_VIRTUAL) && !(m.flags & LD_DISPLAY_MAIN);
        });
        if (list.empty() || next.desktop.width() <= 0 || next.desktop.height() <= 0)
            return false;
        unsigned primary = 0;
        for (auto& m : list) {
            if (m.name.empty() || !m.handle || !next.desktop.contains(m.area) || m.area.width() < 16 ||
                m.area.height() < 16 || m.area.width() > 16384 || m.area.height() > 16384)
                return false;
            m.flags &= LD_DISPLAY_MAIN;
            primary += bool(m.flags & LD_DISPLAY_MAIN);
            m.id = 0;
            for (auto& old : layout.monitors)
                if (m.handle == old.handle && sameDevice(m.name, old.name)) {
                    m.id = old.id;
                    break;
                }
        }
        // During a topology update EnumDisplayMonitors can return a partial
        // layout. Wait for a coherent snapshot before changing capture.
        if (primary != 1)
            return false;
        std::sort(list.begin(), list.end(), [&](const Monitor& a, const Monitor& b) {
            auto rank = [&](const Monitor& m) {
                if (m.flags & LD_DISPLAY_MAIN)
                    return 0;
                return m.id ? 1 : 2;
            };
            if (rank(a) != rank(b))
                return rank(a) < rank(b);
            if (a.id != b.id)
                return a.id < b.id;
            return a.name < b.name;
        });
        if (list.size() > LD_MAX_DISPLAYS) {
            // Keep the selected display reachable after a primary change.
            if (selected)
                for (size_t i = LD_MAX_DISPLAYS; i < list.size(); ++i)
                    if (list[i].id == selected)
                        std::swap(list[i], list[LD_MAX_DISPLAYS - 1]);
            list.resize(LD_MAX_DISPLAYS);
        }
        for (size_t i = 0; i < list.size(); ++i) {
            auto& m = list[i];
            for (size_t j = 0; j < i; ++j)
                if (sameDevice(m.name, list[j].name) || m.handle == list[j].handle)
                    return false;
            if (!m.id)
                m.id = ++serial;
        }
        list.front().flags |= failure & (LD_DISPLAY_UNAVAILABLE | LD_DISPLAY_NEEDS_DRIVER);
        layout = std::move(next);
        if (!find(selected))
            selected = main().id;
        return true;
    }
    LDDisplayList published() const {
        LDDisplayList list{};
        list.active = selected;
        for (auto& m : layout.monitors)
            list.displays[list.count++] = {m.id, unsigned(m.area.width()), unsigned(m.area.height()),
                                           m.flags};
        return list;
    }
};
} // namespace luma::displays

namespace luma {
// A new instance is installed under Link::displayMutex only after the first
// keyframe for this source has been accepted by the transport.
struct HostDisplay {
    displays::Monitor monitor;
    displays::Bounds desktop;

    bool absolute(LDInput& input) const {
        auto area = monitor.area;
        if (input.kind != LD_MOVE || unsigned(input.x) > 65535 || unsigned(input.y) > 65535 ||
            !desktop.contains(area) || area.width() <= 0 || area.height() <= 0)
            return false;
        auto axis = [](int value, int origin, int span, int whole) {
            // Input endpoints are inclusive. Aim at the centre of the chosen
            // pixel so a monitor boundary cannot spill onto its neighbour.
            int64_t pixel = origin + (int64_t(value) * (span - 1) + 32767) / 65535;
            auto encoded = ((pixel * 2 + 1) * 32768) / whole;
            if (whole > 65536) {
                auto edge = [&](int p) { return (int64_t(p) * 65536 + whole - 1) / whole; };
                auto first = edge(origin), last = edge(origin + span) - 1;
                if (first > last)
                    return -1;
                encoded = std::clamp(encoded, first, last);
            }
            return int(encoded);
        };
        input.x = axis(input.x, area.left - desktop.left, area.width(), desktop.width());
        input.y = axis(input.y, area.top - desktop.top, area.height(), desktop.height());
        return input.x >= 0 && input.y >= 0;
    }
};
} // namespace luma
