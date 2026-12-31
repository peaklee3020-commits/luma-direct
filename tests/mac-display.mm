// Virtual hardware checks only create a temporary companion display when
// explicitly invoked. Never sample another app, change display arrangements,
// or send keyboard or mouse input.
#import <AppKit/AppKit.h>
#import "../native/mac/displays.hpp"
#include <cstdio>
using namespace luma;
using namespace luma::screens;
static void unit() {
    Directory table;
    auto initial =
        table.refresh({{22, {1440, 2560}, false}, {9, {2560, 1440}, true}, {31, {1920, 1080}, false}}, 0, 0);
    assert(initial.count == 3 && initial.displays[0].flags == LD_DISPLAY_MAIN);
    const auto main = initial.displays[0].id, side = table.token(22), last = table.token(31);
    assert(main && side && last && side != last && initial.active == main);
    assert(table.display(last) == 31 && table.display(0) == 0 && table.display(999999) == 0);
    auto b = table.refresh({{22, {1440, 2560}, false}, {31, {1920, 1080}, false}, {9, {2560, 1440}, true}},
                           side, 0);
    assert(b.active == side && b.displays[0].id == main && !b.displays[1].flags && !b.displays[2].flags);
    auto a = table.refresh({{9, {1920, 1080}, true}, {0, {}, false}}, side, LD_DISPLAY_UNAVAILABLE);
    assert(a.count == 1 && a.active == main && (a.displays[0].flags & LD_DISPLAY_UNAVAILABLE));
    assert(!table.display(side));
    a = table.refresh({{9, {1920, 1080}, true}, {22, {3840, 2160}, false}}, side, 0);
    assert(table.token(22) != side && a.active == main);
    auto chosen = table.token(22);
    std::vector<Source> many;
    for (unsigned i = 1; i <= 30; i++)
        many.push_back({i, {1920, 1080}, i == 27});
    a = table.refresh(many, chosen, 0);
    assert(a.count == LD_MAX_DISPLAYS && a.displays->flags == LD_DISPLAY_MAIN &&
           table.display(a.displays->id) == 27 && table.display(a.active) == 22);
    assert(table.refresh({}, 0, 0).count == 0);
    CGRect bounds = CGRectMake(-2560, -50, 2560, 1440);
    assert(CGPointEqualToPoint(point(bounds, 0, 0), CGPointMake(-2560, -50)));
    assert(CGPointEqualToPoint(point(bounds, 65535, 65535), CGPointMake(-1, 1389)));
    assert(CGPointEqualToPoint(clip(bounds, {500, 0}), CGPointMake(-1, 0)));
    assert(CGPointEqualToPoint(clip(bounds, {-3000, -120}), CGPointMake(-2560, -50)));
    assert(!virtualCanvas(1920).w && !virtualCanvas(2048).w);
    assert(virtualCanvas(2560).h == 1440 && virtualCanvas(3840).h == 2160);
    for (auto h : {1080u, 1200u}) {
        auto mode = RetinaMode::forDesktop(CGSizeMake(1920, h));
        assert(mode.points.w == 1920 && mode.points.h == h);
        auto backing = mode.backing();
        assert(backing.w == 3840 && backing.h == 2 * h);
        for (auto edge : {2560u, 3840u}) {
            auto stream = fitSize(backing.w, backing.h, edge);
            assert(stream.w == edge && stream.h == edge * h / 1920);
        }
    }
    assert(!RetinaMode::forDesktop(CGSizeMake(0, 1080)).points.w);
    assert(!RetinaMode::forDesktop(CGSizeMake(1920, 1080.25)).points.w);
    assert(!RetinaMode::forDesktop(CGSizeMake(65536, 1080)).points.w);
    puts("PASS 2x backing, same point layout, 16:9 and 16:10 proportional output");
    puts("PASS main first, only original desktops, unplug fallback, session IDs, portrait and negative "
         "origins");
}
static void verify(unsigned width, unsigned hz) {
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyProhibited];
    [NSApp finishLaunching];
    const auto before = online();
    auto primary = CGMainDisplayID();
    auto old = CGDisplayBounds(primary);
    auto target = RetinaMode::forDesktop(old.size);
    auto backing = target.backing();
    assert(virtualCanvas(width).w && target.points.w && !before.empty());
    auto deadline = [] { return Clock::now() + std::chrono::seconds(4); };
    auto wait = [] {
        auto e = [NSApp nextEventMatchingMask:NSEventMaskAny
                                    untilDate:[NSDate dateWithTimeIntervalSinceNow:.03]
                                       inMode:NSDefaultRunLoopMode
                                      dequeue:YES];
        if (e)
            [NSApp sendEvent:e];
    };
    CGDirectDisplayID created = 0;
    @autoreleasepool {
        VirtualMonitor monitor;
        assert(monitor.create(target, hz));
        created = monitor.displayID();
        assert(created && created != primary);
        bool found = false, configured = false;
        auto end = deadline();
        while (Clock::now() < end && !found) {
            wait();
            if (!configured) {
                auto mode = monitor.copyRequestedMode(target);
                if (!mode)
                    continue;
                assert(CGDisplaySetDisplayMode(created, mode, nullptr) == kCGErrorSuccess);
                CGDisplayModeRelease(mode);
                configured = true;
                continue;
            }
            for (auto s : online())
                if (s.id == created && s.size.w == backing.w && s.size.h == backing.h && !s.primary)
                    found = true;
        }
        assert(found && CGMainDisplayID() == primary && CGRectEqualToRect(old, CGDisplayBounds(primary)));
        auto mode = CGDisplayCopyDisplayMode(created);
        const auto bounds = CGDisplayBounds(created);
        assert(CGSizeEqualToSize(bounds.size, old.size) && target.matches(mode) &&
               !CGDisplayIsInMirrorSet(created));
        printf("PASS virtual %ux%u, desktop %.0fx%.0f, requested %u Hz, reported %.1f, extended, physical "
               "mode unchanged\n",
               backing.w, backing.h, bounds.size.width, bounds.size.height, hz,
               mode ? CGDisplayModeGetRefreshRate(mode) : 0.);
        if (mode)
            CGDisplayModeRelease(mode);
    }
    auto end = deadline();
    while (Clock::now() < end && CGDisplayIsOnline(created) > 0)
        wait();
    assert(CGDisplayIsOnline(created) <= 0 && primary == CGMainDisplayID() &&
           CGRectEqualToRect(old, CGDisplayBounds(primary)));
    auto after = online();
    assert(after.size() == before.size());
    for (auto& s : before)
        assert(std::any_of(after.begin(), after.end(), [&](auto const& t) {
            return s.id == t.id && s.size.w == t.size.w && s.size.h == t.size.h;
        }));
    puts("PASS virtual removed and original active displays retained");
}
int main(int argc, char** argv) {
    @autoreleasepool {
        unit();
        if (argc == 4 && std::string_view(argv[1]) == "--temporary-monitor")
            verify(unsigned(atoi(argv[2])), unsigned(atoi(argv[3])));
    }
}
