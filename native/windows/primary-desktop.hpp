#pragma once
#include "virtual-display-plan.hpp"
#include <cstdint>
#include <optional>
#include <utility>

namespace luma::vdd {
// Only the host knows these CCD identifiers. GDI names and array indices
// can both change when Windows creates a clone group.
struct Endpoint {
    uint64_t adapter = 0;
    unsigned source = 0, target = 0;
    bool operator==(const Endpoint&) const = default;
};
struct Surface {
    Endpoint key;
    std::wstring connector;
    Mode mode; // Desktop pixels, distinct from the panel's scan-out timing.
    unsigned panelWidth = 0, panelHeight = 0, numerator = 0, denominator = 0;
    bool virtualAware = false;
    bool operator==(const Surface&) const = default;
    bool primary() const { return !mode.x && !mode.y; }
};
using Desktop = std::vector<Surface>;
inline const Surface* find(const Desktop& desktop, Endpoint id) {
    for (auto& path : desktop)
        if (path.key == id)
            return &path;
    return nullptr;
}
inline bool overlaps(Mode a, Mode b) {
    return a.right() > b.x && b.right() > a.x && a.bottom() > b.y && b.bottom() > a.y;
}
inline bool independent(const Desktop& desktop) {
    if (desktop.empty() || desktop.size() > 64)
        return false;
    unsigned main = 0;
    for (size_t i = 0; i < desktop.size(); ++i) {
        auto& path = desktop[i];
        auto m = path.mode;
        if (!m.attached() || m.width > 32767 || m.height > 32767 || m.x < -32768 || m.x > 32767 ||
            m.y < -32768 || m.y > 32767 || m.right() > 32767 || m.bottom() > 32767)
            return false;
        main += path.primary();
        for (size_t j = 0; j < i; ++j)
            if (path.key == desktop[j].key || overlaps(m, desktop[j].mode))
                return false;
    }
    return main == 1;
}

// Keep independent secondary displays at their existing resolution, rate
// and rotation. A group touching the moving right/bottom edge follows that
// edge as a unit. Reject layouts where that would break another seam.
inline Desktop resizePrimary(const Desktop& original, unsigned width, unsigned height) {
    if (!width || !height || width > 16384 || height > 16384 || !independent(original))
        return {};
    Desktop next = original;
    size_t main = 0;
    while (!original[main].primary())
        ++main;
    auto before = original[main].mode;
    auto& after = next[main].mode;
    after.width = width;
    after.height = height;
    std::vector<bool> seen(original.size());
    seen[main] = true;
    for (size_t start = 0; start < original.size(); ++start) {
        if (seen[start])
            continue;
        std::vector<size_t> group{start};
        seen[start] = true;
        int dx = 0, dy = 0;
        for (size_t i = 0; i < group.size(); ++i) {
            auto m = original[group[i]].mode;
            if (m.touches(before)) {
                if (m.x == before.right())
                    dx = after.right() - before.right();
                if (m.y == before.bottom())
                    dy = after.bottom() - before.bottom();
            }
            for (size_t j = 0; j < original.size(); ++j)
                if (!seen[j] && m.touches(original[j].mode)) {
                    seen[j] = true;
                    group.push_back(j);
                }
        }
        for (size_t i : group) {
            auto& m = next[i].mode;
            m.x += dx;
            m.y += dy;
            if (original[i].mode.touches(before) && !m.touches(after))
                return {};
        }
    }
    return independent(next) ? next : Desktop{};
}

struct Request {
    Desktop desktop; // Still exactly one entry per original desktop.
    std::optional<Endpoint> mirror;
    unsigned rate = 0;
    bool matches(const Desktop& actual) const {
        if (actual.size() != desktop.size() + mirror.has_value())
            return false;
        for (auto& path : desktop) {
            auto found = find(actual, path.key);
            if (!found)
                return false;
            if (!path.primary()) {
                if (*found != path)
                    return false;
                continue;
            }
            auto& src = found->mode;
            if (!found->primary() || found->connector != path.connector || src.width != path.mode.width ||
                src.height != path.mode.height || src.bits != path.mode.bits ||
                src.rotation != path.mode.rotation)
                return false;
            if (mirror) {
                auto extra = find(actual, *mirror);
                // A detached, extended or 1080p guest is never a successful
                // high-resolution mirror, even if SetDisplayConfig returned OK.
                if (!extra || !extra->primary() || !extra->virtualAware || !found->virtualAware ||
                    extra->mode.width != src.width || extra->mode.height != src.height ||
                    extra->mode.bits != src.bits || extra->panelWidth != src.width ||
                    extra->panelHeight != src.height || path.panelWidth != found->panelWidth ||
                    path.panelHeight != found->panelHeight || found->mode.hz != path.mode.hz ||
                    (rate && extra->mode.hz != rate && extra->mode.hz + 1 != rate))
                    return false;
            } else if (rate && src.hz != rate && src.hz + 1 != rate) {
                return false;
            }
        }
        return true;
    }
    // A failed modeset can briefly leave just part of the requested layout
    // active. Never overwrite a hotplug or an unrelated user edit on rollback.
    bool attributable(const Desktop& before, const Desktop& current) const {
        if (current.size() != before.size() &&
            (!mirror || current.size() != before.size() + 1 || !find(current, *mirror)))
            return false;
        for (auto& old : before) {
            auto now = find(current, old.key);
            auto expected = find(desktop, old.key);
            if (!now || !expected || now->connector != old.connector)
                return false;
            if (!old.primary()) {
                if (*now != old && *now != *expected)
                    return false;
            } else if (!now->primary() || now->mode.rotation != old.mode.rotation ||
                       now->mode.bits != old.mode.bits)
                return false;
        }
        return true;
    }
};

enum class Result { ready, needsDriver, unavailable };
template <class System> class Lease {
    System& os;
    typename System::Snapshot before;
    Desktop applied;
    std::wstring owner;
    bool uncertain = false;

    bool stillOwned() const { return owner.empty() || same(owner, os.owner()); }
    bool restore() {
        if (applied.empty())
            return true;
        // Re-read immediately before committing the validated snapshot. A
        // changed fingerprint belongs to the local user, never to this lease.
        bool submitted = false;
        for (int i = 0; i < 10; ++i) {
            if (i)
                os.wait();
            auto current = os.read().desktop;
            if (current.empty())
                continue;
            if (current == before.desktop) {
                applied.clear();
                return true;
            }
            if (current != applied || !stillOwned())
                return false;
            if (submitted || !os.set(before, nullptr, true))
                continue;
            auto verified = os.read().desktop;
            if (verified.empty())
                continue;
            if (verified != applied || !stillOwned())
                return false;
            submitted = os.set(before, nullptr, false);
        }
        return false;
    }
    bool attempt(const Request& request) {
        if (os.cancelled() || !os.set(before, &request, true))
            return false;
        if (os.read().desktop != before.desktop || !stillOwned() || os.cancelled()) {
            uncertain = true;
            return false;
        }
        const bool ok = os.set(before, &request, false);
        for (int i = 0; i < 12; ++i) {
            if (i)
                os.wait();
            auto current = os.read().desktop;
            if (current.empty())
                continue;
            if (current == before.desktop) {
                if (!ok)
                    return false;
                continue;
            }
            if ((!applied.empty() && applied != current) || !request.attributable(before.desktop, current)) {
                uncertain = true;
                return false;
            }
            applied = std::move(current);
            if (!ok || os.cancelled() || !request.matches(applied))
                break;
            if (os.visible(request.desktop))
                return true;
        }
        uncertain = applied.empty() || !restore();
        return false;
    }

  public:
    explicit Lease(System& os) : os(os) {}
    Lease(const Lease&) = delete;
    Lease& operator=(const Lease&) = delete;
    ~Lease() { restore(); }
    bool fallback() { return !applied.empty() && restore(); }

    Result start(unsigned w, unsigned h, unsigned fps) {
        if (!((w == 2560 && h == 1440) || (w == 3840 && h == 2160)) || !before.desktop.empty() ||
            os.cancelled())
            return Result::unavailable;
        before = os.read();
        auto next = resizePrimary(before.desktop, w, h);
        if (next.empty() || !os.visible(before.desktop))
            return Result::unavailable;
        if (before.desktop == next)
            return Result::ready;
        Request request{std::move(next), std::nullopt, 0};
        for (auto rate : os.nativeRates(before, w, h, fps)) {
            request.rate = rate;
            if (attempt(request))
                return Result::ready;
            if (uncertain || os.cancelled())
                return Result::unavailable;
        }
        for (auto& path : before.desktop)
            if (path.primary() && !path.virtualAware)
                return Result::unavailable;
        owner = os.owner();
        if (owner.empty())
            return Result::needsDriver;
        if (!rootInstance(owner))
            return Result::unavailable;
        request.mirror = os.parked(before, owner);
        if (!request.mirror)
            return Result::unavailable;
        for (auto& path : before.desktop)
            if (path.key.adapter == request.mirror->adapter)
                return Result::unavailable;
        for (unsigned rate : {fps, 60u}) {
            request.rate = rate;
            if (attempt(request))
                return Result::ready;
            if (uncertain || os.cancelled() || rate == 60)
                break;
        }
        return Result::unavailable;
    }
};
} // namespace luma::vdd
