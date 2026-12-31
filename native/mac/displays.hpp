#pragma once
#import <Foundation/Foundation.h>
#import <CoreGraphics/CoreGraphics.h>
#include "../shared/common.hpp"
#include <array>
#include <string_view>

// The virtual-display SPI is not present in the public CoreGraphics headers.
// Resolve its entry points at runtime and keep physical capture independent.
// No permanent changes to the user's display arrangement or mirror set.
@protocol LDMonitorDescriptor <NSObject>
@property (nonatomic) uint32_t vendorID, productID, serialNum, serialNumber, maxPixelsWide, maxPixelsHigh;
@property (nonatomic, strong) NSString* name;
@property (nonatomic) CGSize sizeInMillimeters;
@property (nonatomic) CGPoint whitePoint, redPrimary, greenPrimary, bluePrimary;
@property (nonatomic, strong) dispatch_queue_t queue;
@end
@protocol LDMonitorMode <NSObject>
- (instancetype)initWithWidth:(uint32_t)width height:(uint32_t)height refreshRate:(double)rate;
@end
@protocol LDMonitorConfiguration <NSObject>
@property (nonatomic) uint32_t hiDPI;
@property (nonatomic, strong) NSArray* modes;
@end
@protocol LDVirtualMonitor <NSObject>
- (instancetype)initWithDescriptor:(id)descriptor;
- (BOOL)applySettings:(id)settings;
@property (nonatomic, readonly) CGDirectDisplayID displayID;
@end

namespace luma::screens {
using DisplayID = CGDirectDisplayID;

// The requested stream edge limits the encoder. WindowServer must keep the
// host's layout in points, even if its new backing exceeds that edge.
struct RetinaMode {
    Size points{};
    unsigned scale = 2;

    static RetinaMode forDesktop(CGSize bounds) {
        if (!(bounds.width >= 16 && bounds.height >= 16 && bounds.width <= 3840 && bounds.height <= 3840) ||
            std::floor(bounds.width) != bounds.width || std::floor(bounds.height) != bounds.height)
            return {};
        return {{unsigned(bounds.width), unsigned(bounds.height)}};
    }
    Size backing() const { return {points.w * scale, points.h * scale}; }
    bool matches(CGDisplayModeRef mode) const {
        auto size = backing();
        return mode && CGDisplayModeGetWidth(mode) == points.w && CGDisplayModeGetHeight(mode) == points.h &&
               CGDisplayModeGetPixelWidth(mode) == size.w && CGDisplayModeGetPixelHeight(mode) == size.h;
    }
};

class VirtualMonitor {
    id<LDVirtualMonitor> screen = nil;
    static bool has(Class type, std::initializer_list<SEL> methods) {
        if (!type)
            return false;
        return std::all_of(methods.begin(), methods.end(),
                           [=](SEL s) { return [type instancesRespondToSelector:s]; });
    }

  public:
    VirtualMonitor() = default;
    VirtualMonitor(const VirtualMonitor&) = delete;
    VirtualMonitor& operator=(const VirtualMonitor&) = delete;
    DisplayID displayID() const { return screen ? screen.displayID : 0; }
    void close() { screen = nil; }
    // A 4K helper may start at 1080p. Select the backing *without* applying
    // it here. The mirror, origin and resolution must change in a single
    // transaction so WindowServer doesn't temporarily resize a third desktop.
    CGDisplayModeRef copyRequestedMode(RetinaMode target, bool primary = false) const {
        auto d = displayID();
        if (!d || (d == CGMainDisplayID()) != primary || CGDisplayIsActive(d) <= 0 ||
            CGDisplayIsInMirrorSet(d))
            return nullptr;
        auto current = CGDisplayCopyDisplayMode(d);
        if (target.matches(current))
            return current;
        if (current)
            CGDisplayModeRelease(current);
        auto options = (__bridge CFDictionaryRef)
            @{(__bridge NSString*)kCGDisplayShowDuplicateLowResolutionModes : @YES};
        auto all = CGDisplayCopyAllDisplayModes(d, options);
        if (!all)
            return nullptr;
        CGDisplayModeRef selected = nullptr;
        for (CFIndex i = 0; i < CFArrayGetCount(all); ++i) {
            auto mode = (CGDisplayModeRef)CFArrayGetValueAtIndex(all, i);
            if (target.matches(mode)) {
                CFRetain(mode);
                selected = mode;
                break;
            }
        }
        CFRelease(all);
        return selected;
    }
    bool create(RetinaMode target, unsigned fps, bool standalone = false) {
        auto size = target.backing();
        if (screen || !size.w || !size.h)
            return false;
        auto descriptor = NSClassFromString(@"CGVirtualDisplayDescriptor");
        auto mode = NSClassFromString(@"CGVirtualDisplayMode");
        auto config = NSClassFromString(@"CGVirtualDisplaySettings");
        auto display = NSClassFromString(@"CGVirtualDisplay");
        if (!has(descriptor,
                 {
                     @selector(setQueue:), @selector(setVendorID:), @selector(setProductID:),
                         @selector(setSerialNum:), @selector(setName:), @selector(setSizeInMillimeters:),
                         @selector(setMaxPixelsWide:), @selector(setMaxPixelsHigh:),
                         @selector(setWhitePoint:), @selector(setRedPrimary:), @selector(setGreenPrimary:),
                         @selector(setBluePrimary:)
                 }) ||
            !has(mode, { @selector(initWithWidth:height:refreshRate:) }) ||
            !has(config, { @selector(setHiDPI:), @selector(setModes:) }) || !has(display, {
                @selector(initWithDescriptor:), @selector(displayID), @selector(applySettings:)
            }))
            return false;
        @try {
            auto d = (id<LDMonitorDescriptor>)[[descriptor alloc] init];
            d.queue = dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0);
            d.name = standalone ? @"Luma Direct" : @"Luma Direct · HiDPI";
            d.vendorID = 0x32ad;
            d.productID = size.w;
            // Use a distinct identity so macOS does not restore an older 1x layout.
            const auto serial =
                (standalone ? 0x53000000u : 0x4d000000u) | (target.points.w << 12) | target.points.h;
            d.serialNum = serial;
            if ([d respondsToSelector:@selector(setSerialNumber:)])
                d.serialNumber = serial;
            d.maxPixelsWide = size.w;
            d.maxPixelsHigh = size.h;
            const auto density = 110. * target.scale;
            d.sizeInMillimeters = CGSizeMake(size.w * 25.4 / density, size.h * 25.4 / density);
            d.whitePoint = CGPointMake(.3127, .3290);
            d.redPrimary = CGPointMake(.640, .330);
            d.greenPrimary = CGPointMake(.300, .600);
            d.bluePrimary = CGPointMake(.150, .060);
            auto c = (id<LDMonitorConfiguration>)[[config alloc] init];
            auto m = [(id<LDMonitorMode>)[mode alloc] initWithWidth:target.points.w
                                                             height:target.points.h
                                                        refreshRate:fps > 60 ? 120. : 60.];
            if (!m || !d || !c)
                return false;
            c.hiDPI = target.scale == 2;
            c.modes = @[ m ];
            auto v = [(id<LDVirtualMonitor>)[display alloc] initWithDescriptor:d];
            if (!v || ![v applySettings:c] || !v.displayID)
                return false;
            screen = v;
            return true;
        } @catch (NSException*) {
            close();
            return false;
        }
    }
};
struct Source {
    DisplayID id{};
    Size size{};
    bool primary = false;
};
inline Size pixels(DisplayID id, double* refresh = nullptr) {
    auto mode = CGDisplayCopyDisplayMode(id);
    if (refresh)
        *refresh = mode ? CGDisplayModeGetRefreshRate(mode) : 0;
    // Some virtual displays are online with no CGDisplayMode snapshot.
    // They use 1:1 logical pixels. Keep normal HiDPI sources in backing pixels.
    const auto rect = CGDisplayBounds(id);
    Size s{};
    if (mode) {
        s = {unsigned(CGDisplayModeGetPixelWidth(mode)), unsigned(CGDisplayModeGetPixelHeight(mode))};
        CGDisplayModeRelease(mode);
    }
    if (!s.w || !s.h)
        s = {unsigned(CGDisplayPixelsWide(id)), unsigned(CGDisplayPixelsHigh(id))};
    if ((!s.w || !s.h) && !CGRectIsEmpty(rect))
        s = {unsigned(rect.size.width), unsigned(rect.size.height)};
    if (rect.size.width != rect.size.height && (rect.size.width > rect.size.height) != (s.w > s.h))
        std::swap(s.w, s.h);
    return s;
}
inline std::vector<Source> online() {
    std::array<DisplayID, 64> ids{};
    uint32_t n = 0;
    if (CGGetActiveDisplayList(uint32_t(ids.size()), ids.data(), &n) != kCGErrorSuccess)
        return {};
    const auto primary = CGMainDisplayID();
    std::vector<Source> result;
    for (unsigned i = 0; i < n; i++) {
        auto id = ids[i];
        if (!id || CGDisplayMirrorsDisplay(id) != kCGNullDirectDisplay || CGDisplayIsAsleep(id))
            continue;
        auto s = pixels(id);
        if (s.w >= 16 && s.h >= 16 && s.w <= 32768 && s.h <= 32768)
            result.push_back({id, s, id == primary});
    }
    return result;
}
inline CGPoint point(CGRect r, int x, int y) {
    return {r.origin.x + (r.size.width - 1) * std::clamp(x, 0, 65535) / 65535.,
            r.origin.y + (r.size.height - 1) * std::clamp(y, 0, 65535) / 65535.};
}
inline CGPoint clip(CGRect r, CGPoint p) {
    return {std::clamp(p.x, r.origin.x, CGRectGetMaxX(r) - 1),
            std::clamp(p.y, r.origin.y, CGRectGetMaxY(r) - 1)};
}
class Directory {
    struct Entry {
        DisplayID display;
        uint32_t token;
    };
    std::vector<Entry> known;
    uint32_t next = 1;

  public:
    uint32_t token(DisplayID d) const {
        for (auto row : known)
            if (row.display == d)
                return row.token;
        return 0;
    }
    DisplayID display(uint32_t t) const {
        for (auto row : known)
            if (row.token == t)
                return row.display;
        return 0;
    }
    LDDisplayList refresh(std::vector<Source> sources, uint32_t chosen, unsigned failure) {
        std::vector<Entry> active;
        LDDisplayList out{};
        auto order = [&](const Source& s) {
            if (s.primary)
                return 0;
            return sources.size() > LD_MAX_DISPLAYS && chosen && token(s.id) == chosen ? 1 : 2;
        };
        std::stable_sort(sources.begin(), sources.end(),
                         [&](auto& a, auto& b) { return order(a) < order(b); });
        for (auto src : sources) {
            if (!src.id || !src.size.w || !src.size.h ||
                std::any_of(active.begin(), active.end(),
                            [&](const Entry& e) { return e.display == src.id; }))
                continue;
            auto label = token(src.id);
            if (!label)
                label = next++;
            active.push_back({src.id, label});
            auto flags = src.primary ? (LD_DISPLAY_MAIN | failure) : 0u;
            out.displays[out.count++] = {label, src.size.w, src.size.h, flags};
            if (label == chosen)
                out.active = label;
            if (out.count == LD_MAX_DISPLAYS)
                break;
        }
        known = std::move(active);
        if (!out.active && out.count)
            out.active = out.displays[0].id;
        return out;
    }
};
} // namespace luma::screens
