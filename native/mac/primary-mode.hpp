#pragma once
#include "displays.hpp"

// A requested resolution belongs to the existing desktop. Never offer a
// newly allocated, unmirrored desktop as a substitute for the user's main one.
namespace luma::screens {
class PrimaryMode {
    struct Release {
        void operator()(CGDisplayModeRef mode) const { CGDisplayModeRelease(mode); }
    };
    using Mode = std::unique_ptr<std::remove_pointer_t<CGDisplayModeRef>, Release>;
    struct Position {
        DisplayID id;
        CGRect bounds;
    };
    struct Saved {
        DisplayID primary{};
        Mode mode;
        CGRect bounds{};
        std::vector<Position> others;
    } original;
    VirtualMonitor helper;
    // All desktop configuration and retirement checks run on the main queue.
    static inline DisplayID retiring = 0;
    RetinaMode target{};
    unsigned fps = 0;
    enum class Path { None, Native, Connecting, Mirrored, Headless } path = Path::None;
    unsigned checks = 0;
    bool verified = false;
    Mode applied;
    std::vector<Position> arranged;

    // A cancelled or partially prepared transaction must never reach WindowServer.
    // App-only changes also expire if the process terminates unexpectedly.
    static bool configure(auto run) {
        CGDisplayConfigRef tx = nullptr;
        if (CGBeginDisplayConfiguration(&tx) || !tx)
            return false;
        if (!run(tx)) {
            CGCancelDisplayConfiguration(tx);
            return false;
        }
        return CGCompleteDisplayConfiguration(tx, kCGConfigureForAppOnly) == kCGErrorSuccess;
    }
    static bool sameMode(CGDisplayModeRef a, CGDisplayModeRef b) {
        return a && b && CGDisplayModeGetIODisplayModeID(a) == CGDisplayModeGetIODisplayModeID(b) &&
               CGDisplayModeGetPixelWidth(a) == CGDisplayModeGetPixelWidth(b) &&
               CGDisplayModeGetPixelHeight(a) == CGDisplayModeGetPixelHeight(b) &&
               CGDisplayModeGetWidth(a) == CGDisplayModeGetWidth(b) &&
               CGDisplayModeGetHeight(a) == CGDisplayModeGetHeight(b) &&
               std::abs(CGDisplayModeGetRefreshRate(a) - CGDisplayModeGetRefreshRate(b)) < .01;
    }
    // Explicitly enumerate panel modes before considering a software mirror.
    // Never change an existing mirror group or request an unsafe timing.
    bool setNative() {
        auto options = (__bridge CFDictionaryRef)
            @{(__bridge NSString*)kCGDisplayShowDuplicateLowResolutionModes : @YES};
        auto all = CGDisplayCopyAllDisplayModes(original.primary, options);
        if (!all)
            return false;
        CGDisplayModeRef selected = nullptr;
        double best = -1;
        for (CFIndex i = 0; i < CFArrayGetCount(all); ++i) {
            auto m = (CGDisplayModeRef)CFArrayGetValueAtIndex(all, i);
            if (!target.matches(m) || !CGDisplayModeIsUsableForDesktopGUI(m))
                continue;
            double hz = CGDisplayModeGetRefreshRate(m);
            if (hz > 0 && hz < 49)
                continue;
            auto score = std::min(hz > 0 ? hz : 60., double(fps));
            if (score > best) {
                best = score;
                selected = m;
            }
        }
        bool ok = selected && unchanged() && configure([&](auto tx) {
                      return CGConfigureDisplayWithDisplayMode(tx, original.primary, selected, nullptr) ==
                             kCGErrorSuccess;
                  });
        CFRelease(all);
        return ok;
    }
    bool unchanged() const {
        auto p = original.primary;
        return p && CGMainDisplayID() == p && CGDisplayIsActive(p) > 0 && !CGDisplayIsInMirrorSet(p) &&
               CGRectEqualToRect(original.bounds, CGDisplayBounds(p)) &&
               sameMode(original.mode.get(), Mode(CGDisplayCopyDisplayMode(p)).get());
    }
    static std::vector<Position> remaining(DisplayID p, DisplayID renderer) {
        std::vector<Position> others;
        for (auto s : online())
            if (s.id != p && s.id != renderer)
                others.push_back({s.id, CGDisplayBounds(s.id)});
        return others;
    }
    static bool matches(const std::vector<Position>& original, const std::vector<Position>& current,
                        bool checkPosition) {
        return original.size() == current.size() &&
               std::all_of(original.begin(), original.end(), [&](auto a) {
                   return std::any_of(current.begin(), current.end(), [&](auto b) {
                       return a.id == b.id &&
                              (checkPosition ? CGRectEqualToRect(a.bounds, b.bounds)
                                             : CGSizeEqualToSize(a.bounds.size, b.bounds.size));
                   });
               });
    }
    bool attach(CGDisplayModeRef mode) {
        auto v = helper.displayID();
        if (!unchanged() || !target.matches(mode) || CGDisplayIsActive(v) <= 0 || CGDisplayIsInMirrorSet(v) ||
            !matches(original.others, remaining(original.primary, v), false))
            return false;
        // The physical screen must follow the larger framebuffer. Reversing
        // these roles would mirror 1080p onto a 2K output without new detail.
        return configure([&](auto tx) {
            // Let WindowServer slide any temporarily displaced neighbors
            // back when it removes the gap. poll() verifies the final origins.
            return !CGConfigureDisplayMirrorOfDisplay(tx, original.primary, v) &&
                   !CGConfigureDisplayOrigin(tx, v, 0, 0) &&
                   !CGConfigureDisplayWithDisplayMode(tx, v, mode, nullptr);
        });
    }
    bool hasPair() const {
        auto renderer = helper.displayID();
        return renderer && CGDisplayIsOnline(original.primary) > 0 && CGDisplayIsOnline(renderer) > 0 &&
               CGDisplayMirrorsDisplay(original.primary) == renderer && !CGDisplayMirrorsDisplay(renderer);
    }
    bool atTarget() const {
        auto id = source();
        if (!id || CGMainDisplayID() != id || CGDisplayIsActive(id) <= 0 || CGDisplayIsAsleep(id))
            return false;
        if (!CGRectEqualToRect(CGDisplayBounds(id), original.bounds))
            return false;
        if (path == Path::Mirrored) {
            if (!hasPair())
                return false;
        } else if (path != Path::Native || CGDisplayIsInMirrorSet(id)) {
            return false;
        }
        Mode m(CGDisplayCopyDisplayMode(id));
        return target.matches(m.get());
    }
    void restoreNative() {
        const auto p = original.primary;
        if (CGMainDisplayID() != p || CGDisplayIsInMirrorSet(p) || CGDisplayIsActive(p) <= 0)
            return;
        Mode now(CGDisplayCopyDisplayMode(p));
        if (verified && !sameMode(now.get(), applied.get()))
            return; // Keep changes made by the person at the Mac.
        auto current = remaining(p, 0);
        bool layout = verified ? matches(arranged, current, true) : matches(original.others, current, false);
        configure([&](auto tx) {
            if (CGConfigureDisplayWithDisplayMode(tx, p, original.mode.get(), nullptr))
                return false;
            if (layout) {
                if (CGConfigureDisplayOrigin(tx, p, 0, 0))
                    return false;
                for (const auto& other : original.others) {
                    if (CGConfigureDisplayOrigin(tx, other.id, int32_t(other.bounds.origin.x),
                                                 int32_t(other.bounds.origin.y)))
                        return false;
                }
            }
            return true;
        });
    }

  public:
    enum class Result { Waiting, Ready, Unavailable };
    PrimaryMode() = default;
    PrimaryMode(const PrimaryMode&) = delete;
    PrimaryMode& operator=(const PrimaryMode&) = delete;
    ~PrimaryMode() { close(); }
    static DisplayID retiringID() {
        if (retiring && CGDisplayIsOnline(retiring) <= 0 && CGMainDisplayID() != retiring)
            retiring = 0;
        return retiring;
    }
    DisplayID helperID() const { return helper.displayID(); }
    bool standalone() const { return path == Path::Headless; }
    DisplayID source() const {
        return path == Path::Mirrored || standalone() ? helperID() : original.primary;
    }
    bool changed() const { return path == Path::Native || path == Path::Mirrored || standalone(); }
    bool valid() const {
        if (!standalone())
            return verified && atTarget();
        auto id = helperID();
        return verified && id && id == CGMainDisplayID() && CGDisplayIsActive(id) &&
               !CGDisplayIsInMirrorSet(id) && noOtherOutput(id);
    }

    // An asleep monitor is still online. Only an affirmative empty topology
    // permits creation of a standalone desktop. Never extend a locked one.
    static bool noOtherOutput(DisplayID owned = 0) {
        DisplayID ids[64]{};
        uint32_t count = 0;
        if (CGGetOnlineDisplayList(64, ids, &count) != kCGErrorSuccess)
            return false;
        return !count || (owned && count == 1 && ids[0] == owned);
    }
    bool beginHeadless(unsigned edge, unsigned rate) {
        if (path != Path::None || retiringID() || !noOtherOutput())
            return false;
        auto size = virtualCanvas(edge);
        if (size.w)
            target = {{size.w / 2, size.h / 2}, 2};
        else
            target = {edge == 1280 ? Size{1280, 720} : Size{1920, 1080}, 1};
        if (!helper.create(target, rate, true))
            return false;
        path = Path::Headless;
        return true;
    }
    Result pollHeadless() {
        auto id = helperID();
        if (!standalone() || !id || !noOtherOutput(id))
            return Result::Unavailable;
        if (id != CGMainDisplayID() || CGDisplayIsActive(id) <= 0 || CGDisplayIsAsleep(id))
            return Result::Waiting;
        Mode current(CGDisplayCopyDisplayMode(id));
        if (target.matches(current.get())) {
            verified = true;
            return Result::Ready;
        }
        // Some macOS versions initially attach the 1x mode. Only our own
        // standalone output can be resized outside a mirror transaction.
        if (!checks) {
            Mode mode(helper.copyRequestedMode(target, true));
            if (mode && noOtherOutput(id)) {
                ++checks;
                if (!configure([&](auto tx) {
                        return !CGConfigureDisplayWithDisplayMode(tx, id, mode.get(), nullptr);
                    }))
                    return Result::Unavailable;
            }
        }
        return Result::Waiting;
    }

    Result begin(Size desired, unsigned rate) {
        if (path != Path::None || !desired.w || !desired.h || virtualCanvas(desired.w).h != desired.h)
            return Result::Unavailable;
        auto p = CGMainDisplayID();
        if (!p || CGDisplayIsActive(p) <= 0 || CGDisplayIsAsleep(p))
            return Result::Unavailable;
        original.primary = p;
        original.mode.reset(CGDisplayCopyDisplayMode(p));
        original.bounds = CGDisplayBounds(p);
        if (!original.mode || CGRectIsEmpty(original.bounds))
            return Result::Unavailable;
        // Reuse a sufficient framebuffer, including a larger native backing
        // that ScreenCaptureKit can reduce to the negotiated edge.
        auto size = pixels(p);
        if (std::max(size.w, size.h) >= desired.w)
            return Result::Ready;
        target = RetinaMode::forDesktop(original.bounds.size);
        if (!target.points.w || CGDisplayRotation(p) != 0 ||
            CGDisplayModeGetWidth(original.mode.get()) != target.points.w ||
            CGDisplayModeGetHeight(original.mode.get()) != target.points.h)
            return Result::Unavailable;
        // A desktop already at 2x cannot gain detail from a second, identical
        // renderer. Stream its actual pixels without upscaling to the preset.
        if (size.w >= target.backing().w && size.h >= target.backing().h)
            return Result::Ready;
        if (CGDisplayIsInMirrorSet(p))
            return Result::Unavailable;
        fps = rate;
        original.others = remaining(p, 0);
        if (setNative()) {
            path = Path::Native;
            return Result::Waiting;
        }
        if (unchanged() && helper.create(target, fps)) {
            path = Path::Connecting;
            return Result::Waiting;
        }
        return Result::Unavailable;
    }
    Result poll() {
        if (path == Path::Connecting) {
            Mode mode(helper.copyRequestedMode(target));
            if (!mode)
                return Result::Waiting;
            if (!attach(mode.get()))
                return Result::Unavailable;
            path = Path::Mirrored;
            return Result::Waiting;
        }
        if (!changed())
            return Result::Unavailable;
        // Check both logical screens and active framebuffer again after the
        // WindowServer has had a chance to settle. A commit alone isn't proof.
        if (!atTarget()) {
            checks = 0;
            return Result::Waiting;
        }
        if (++checks < 2)
            return Result::Waiting;
        arranged = remaining(original.primary, helperID());
        if (!matches(original.others, arranged, true))
            return Result::Unavailable;
        applied.reset(CGDisplayCopyDisplayMode(source()));
        if (!applied)
            return Result::Unavailable;
        verified = true;
        return Result::Ready;
    }
    void close() {
        if (path == Path::Native)
            restoreNative();
        // Removing the mirror source directly lets WindowServer restore the
        // pre-session desktop in one step. Explicitly unmirroring first
        // briefly creates an extended desktop and steals secondary windows.
        if (helperID())
            retiring = helperID();
        path = Path::None;
        helper.close();
        original = {};
        checks = 0;
        verified = false;
        applied.reset();
        arranged.clear();
    }
};
} // namespace luma::screens
