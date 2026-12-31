// Explicit local-only acceptance check. This changes the live main screen for
// several seconds and restores it. No capture, external window inspection or input.
#import <AppKit/AppKit.h>
#include "../native/mac/primary-mode.hpp"
#include <cstdio>
using namespace luma;
using namespace luma::screens;
static void waitForEvents(double secs) {
    auto end = CFAbsoluteTimeGetCurrent() + secs;
    do {
        @autoreleasepool {
            auto e = [NSApp nextEventMatchingMask:NSEventMaskAny
                                        untilDate:[NSDate dateWithTimeIntervalSinceNow:.02]
                                           inMode:NSDefaultRunLoopMode
                                          dequeue:YES];
            if (e)
                [NSApp sendEvent:e];
        }
    } while (CFAbsoluteTimeGetCurrent() < end);
}
static void logMode(const char* label, DisplayID p, DisplayID v) {
    auto main = CGMainDisplayID();
    printf("%s main=%c logical=%zu NS=%ld\n", label,
           main == p   ? 'P'
           : main == v ? 'V'
                       : 'O',
           online().size(), (long)NSScreen.screens.count);
    for (auto id : {p, v}) {
        if (!id)
            continue;
        auto md = CGDisplayCopyDisplayMode(id);
        auto b = CGDisplayBounds(id);
        auto m = CGDisplayMirrorsDisplay(id);
        printf(" %c active=%d online=%d mirrored=%d mirrorOf=%c at %.0f,%.0f size %.0fx%.0f",
               id == p ? 'P' : 'V', int(CGDisplayIsActive(id)), int(CGDisplayIsOnline(id)),
               int(CGDisplayIsInMirrorSet(id)),
               !m       ? '-'
               : m == v ? 'V'
               : m == p ? 'P'
                        : 'O',
               b.origin.x, b.origin.y, b.size.width, b.size.height);
        if (md) {
            printf(" mode %zux%zu pix %zux%zu %.0fHz", CGDisplayModeGetWidth(md), CGDisplayModeGetHeight(md),
                   CGDisplayModeGetPixelWidth(md), CGDisplayModeGetPixelHeight(md),
                   CGDisplayModeGetRefreshRate(md));
            CGDisplayModeRelease(md);
        }
        printf("\n");
    }
    fflush(stdout);
}
// A single-mode fixture, independent of Luma's 2K/4K monitor identities.
// A multi-mode device forced down to 1080p using CGDisplaySetDisplayMode
// may return to its default mode whenever macOS adds/removes another screen.
static id<LDVirtualMonitor> testSecondary() {
    auto d = (id<LDMonitorDescriptor>)[[NSClassFromString(@"CGVirtualDisplayDescriptor") alloc] init];
    d.queue = dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0);
    d.name = @"Luma test fixture";
    d.vendorID = 0x5271;
    d.productID = 0x1234;
    d.serialNum = 0x1b1c5486;
    if ([d respondsToSelector:@selector(setSerialNumber:)])
        d.serialNumber = d.serialNum;
    d.maxPixelsWide = 1920;
    d.maxPixelsHigh = 1080;
    d.sizeInMillimeters = CGSizeMake(520, 292);
    d.whitePoint = CGPointMake(.3127, .3290);
    d.redPrimary = CGPointMake(.640, .330);
    d.greenPrimary = CGPointMake(.300, .600);
    d.bluePrimary = CGPointMake(.150, .060);
    auto c = (id<LDMonitorConfiguration>)[[NSClassFromString(@"CGVirtualDisplaySettings") alloc] init];
    auto m = [(id<LDMonitorMode>)[NSClassFromString(@"CGVirtualDisplayMode") alloc] initWithWidth:1920
                                                                                           height:1080
                                                                                      refreshRate:60];
    if (!d || !c || !m)
        return nil;
    c.hiDPI = 0;
    c.modes = @[ m ];
    auto v = [(id<LDVirtualMonitor>)[NSClassFromString(@"CGVirtualDisplay") alloc] initWithDescriptor:d];
    return [v applySettings:c] ? v : nil;
}
static bool attached(NSWindow* marker, DisplayID id) {
    auto screen = marker.screen;
    NSNumber* number = screen.deviceDescription[@"NSScreenNumber"];
    return number && number.unsignedIntValue == id && NSContainsRect(screen.frame, marker.frame);
}
int main(int argc, const char* argv[]) {
    @autoreleasepool {
        const bool withSide = argc == 4 && std::string_view(argv[1]) == "--temporary-main-and-side";
        if (argc != 4 || (!withSide && std::string_view(argv[1]) != "--temporary-main"))
            return 77;
        auto target = virtualCanvas(unsigned(atoi(argv[2])));
        auto hz = unsigned(atoi(argv[3]));
        if (!target.w || (hz != 60 && hz != 120))
            return 78;
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
        [NSApp finishLaunching];
        auto before = CGMainDisplayID();
        auto rect = CGDisplayBounds(before);
        auto old = pixels(before);
        if (!before || CGDisplayIsInMirrorSet(before) || !CGDisplayIsActive(before) ||
            CGDisplayIsAsleep(before) || online().size() != 1)
            return 79;
        // A second, independent desktop belonging to the test process
        // stands in for a connected secondary panel. No user data is read.
        __attribute__((objc_precise_lifetime)) id<LDVirtualMonitor> side = nil;
        const unsigned count = withSide ? 2 : 1;
        DisplayID second = 0;
        CGRect secondaryBounds{};
        if (withSide) {
            @autoreleasepool {
                side = testSecondary();
            }
            if (!side)
                return 81;
            second = side.displayID;
            for (int i = 0; i < 33 && CGDisplayIsActive(second) <= 0; ++i)
                waitForEvents(.06);
            waitForEvents(.18);
            secondaryBounds = CGDisplayBounds(second);
            if (online().size() != 2 || !second || CGMainDisplayID() != before ||
                secondaryBounds.size.width != 1920 || secondaryBounds.size.height != 1080 ||
                CGDisplayIsInMirrorSet(second))
                return 82;
        }
        auto marker = [[NSPanel alloc]
            initWithContentRect:NSMakeRect(200, 200, 16, 16)
                      styleMask:NSWindowStyleMaskBorderless | NSWindowStyleMaskNonactivatingPanel
                        backing:NSBackingStoreBuffered
                          defer:NO];
        marker.alphaValue = .01;
        marker.ignoresMouseEvents = YES;
        marker.hasShadow = NO;
        marker.hidesOnDeactivate = NO;
        [marker orderFrontRegardless];
        waitForEvents(.12);
        if (!attached(marker, before))
            return 80;
        NSPanel* other = nil;
        if (withSide) {
            auto screen = NSScreen.screens.lastObject;
            if ([screen.deviceDescription[@"NSScreenNumber"] unsignedIntValue] != second)
                return 83;
            other = [[NSPanel alloc] initWithContentRect:NSMakeRect(200, 200, 96, 48)
                                               styleMask:marker.styleMask
                                                 backing:NSBackingStoreBuffered
                                                   defer:NO
                                                  screen:screen];
            other.alphaValue = .01;
            other.ignoresMouseEvents = YES;
            other.hasShadow = NO;
            other.hidesOnDeactivate = NO;
            [other orderFrontRegardless];
            waitForEvents(.5);
            if (!attached(other, second))
                return 84;
        }
        auto logSide = [&](const char* point) {
            if (!withSide)
                return;
            auto b = CGDisplayBounds(second);
            printf("%s secondary (%.0f %.0f) %.0fx%.0f panel (%.0f %.0f), on screen=%d mode=%u\n", point,
                   b.origin.x, b.origin.y, b.size.width, b.size.height, other.frame.origin.x,
                   other.frame.origin.y, attached(other, second), pixels(second).w);
        };
        auto markerFrame = marker.frame;
        auto sideFrame = withSide ? other.frame : NSZeroRect;
        logSide("before");
        logMode("initial", before, 0);
        PrimaryMode session;
        auto state = session.begin(target, hz);
        auto helper = session.helperID();
        if (state == PrimaryMode::Result::Waiting)
            state = session.poll();
        for (int i = 0; i < 34 && state == PrimaryMode::Result::Waiting; ++i) {
            waitForEvents(.08);
            if (i < 7 && withSide)
                logSide("during setup");
            state = session.poll();
            if (i == 4 || i == 16)
                logMode("settling", before, helper);
        }
        waitForEvents(.42);
        logMode("active", before, helper);
        auto live = online();
        auto mode = pixels(CGMainDisplayID());
        bool same = attached(marker, CGMainDisplayID()) && NSEqualRects(marker.frame, markerFrame);
        auto expected = old;
        if (std::max(old.w, old.h) < target.w && old.w < 2 * rect.size.width)
            expected = {unsigned(2 * rect.size.width), unsigned(2 * rect.size.height)};
        auto output = fitSize(mode.w, mode.h, target.w);
        printf("layout %.0fx%.0f pt at %.1fx, backing %ux%u, capture %ux%u for requested edge %u\n",
               marker.screen.frame.size.width, marker.screen.frame.size.height,
               marker.screen.backingScaleFactor, mode.w, mode.h, output.w, output.h, target.w);
        bool correct = state == PrimaryMode::Result::Ready && (!session.changed() || session.valid()) &&
                       live.size() == count && mode.w == expected.w && mode.h == expected.h &&
                       CGRectEqualToRect(CGDisplayBounds(CGMainDisplayID()), rect) &&
                       CGSizeEqualToSize(marker.screen.frame.size, rect.size) &&
                       (!session.changed() || marker.screen.backingScaleFactor == 2) &&
                       NSScreen.screens.count == count && same;
        auto list = Directory().refresh(live, 0, 0);
        correct = correct && list.count == count && list.displays[0].flags == LD_DISPLAY_MAIN &&
                  list.active == list.displays[0].id && list.displays[0].width == mode.w &&
                  list.displays[0].height == mode.h;
        if (withSide) {
            auto bounds = CGDisplayBounds(second);
            bool intact = attached(other, second) && !CGDisplayIsInMirrorSet(second) &&
                          CGRectEqualToRect(secondaryBounds, bounds) &&
                          NSEqualRects(other.frame, sideFrame) &&
                          !CGRectIntersectsRect(bounds, CGDisplayBounds(CGMainDisplayID())) &&
                          list.displays[1].flags == 0;
            printf("secondary %.0fx%.0f remains independent=%d test panel retained=%d\n", bounds.size.width,
                   bounds.size.height, intact, attached(other, second));
            correct &= intact;
        }
        printf("correct=%d original test panel follows main=%d verified mirror=%d\n", correct, same,
               !!helper && CGDisplayMirrorsDisplay(before) == helper);
        logSide("active");
        session.close();
        logSide("immediate");
        waitForEvents(.4);
        for (int i = 0; i < 24 && (online().size() != count || (helper && CGDisplayIsOnline(helper) > 0));
             i++)
            waitForEvents(.08);
        logSide("after");
        logMode("after", before, helper);
        auto p = pixels(before);
        bool restored = CGMainDisplayID() == before && CGRectEqualToRect(CGDisplayBounds(before), rect) &&
                        !CGDisplayIsInMirrorSet(before) && p.w == old.w && p.h == old.h &&
                        attached(marker, before) && NSEqualRects(marker.frame, markerFrame) &&
                        online().size() == count && NSScreen.screens.count == count &&
                        (!helper || CGDisplayIsOnline(helper) <= 0);
        if (withSide) {
            bool sideBack = attached(other, second) && NSEqualRects(other.frame, sideFrame) &&
                            CGRectEqualToRect(CGDisplayBounds(second), secondaryBounds);
            printf("secondary original position and panel=%d\n", sideBack);
            [other orderOut:nil];
            side = nil;
            waitForEvents(.32);
            restored &= sideBack && CGMainDisplayID() == before && online().size() == 1 &&
                        CGDisplayIsOnline(second) <= 0;
        }
        printf("restored=%d original panel on main=%d\n", restored, attached(marker, before));
        [marker orderOut:nil];
        return correct && restored ? 0 : 1;
    }
}
