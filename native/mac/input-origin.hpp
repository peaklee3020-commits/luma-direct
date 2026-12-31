#pragma once
#import <AppKit/AppKit.h>
#include "../shared/luma.h"

@protocol LDSharedEvents <NSObject>
- (void)handleSharedEvent:(NSEvent*)event;
- (void)cancelHomeButtonForSession:(LDSession*)session;
- (BOOL)routeHomeButton:(BOOL)down
                     at:(NSPoint)point
           windowNumber:(NSInteger)number
                session:(LDSession*)session;
@end

namespace luma {
// Application-local routing hint, never used to grant access. A viewer input
// delivered to this same app would otherwise re-enter its outgoing session.
inline constexpr int64_t remoteInputTag = 0x4c554d4144505231;
inline bool fromRemote(NSEvent* event) {
    switch (event.type) {
    case NSEventTypeKeyDown:
    case NSEventTypeKeyUp:
    case NSEventTypeFlagsChanged:
    case NSEventTypeLeftMouseDown:
    case NSEventTypeLeftMouseUp:
    case NSEventTypeRightMouseDown:
    case NSEventTypeRightMouseUp:
    case NSEventTypeOtherMouseDown:
    case NSEventTypeOtherMouseUp:
    case NSEventTypeMouseMoved:
    case NSEventTypeLeftMouseDragged:
    case NSEventTypeRightMouseDragged:
    case NSEventTypeOtherMouseDragged:
    case NSEventTypeScrollWheel: {
        CGEventRef raw = event.CGEvent;
        return raw && CGEventGetIntegerValueField(raw, kCGEventSourceUserData) == remoteInputTag;
    }
    default:
        return false;
    }
}
// Quartz and AppKit both use global points. Only the direction of y
// changes, relative to the main display (also for negative desktop origins).
inline NSPoint appKitPoint(CGPoint point, CGFloat primaryHeight) {
    return NSMakePoint(point.x, primaryHeight - point.y);
}
// On the main queue, before posting a left click. Forward only a topmost
// Luma control. Other apps, the title bar and other buttons stay on Quartz.
inline void cancelHomeButton(LDSession* session) {
    id owner = NSApp.delegate;
    if ([owner respondsToSelector:@selector(cancelHomeButtonForSession:)])
        [(id<LDSharedEvents>)owner cancelHomeButtonForSession:session];
}
inline bool routeHomeButton(LDSession* session, bool down, CGPoint cursor) {
    id owner = NSApp.delegate;
    if (![owner respondsToSelector:@selector(routeHomeButton:at:windowNumber:session:)])
        return false;
    NSPoint point = appKitPoint(cursor, CGRectGetHeight(CGDisplayBounds(CGMainDisplayID())));
    NSInteger number = [NSWindow windowNumberAtPoint:point belowWindowWithWindowNumber:0];
    return [(id<LDSharedEvents>)owner routeHomeButton:down at:point windowNumber:number session:session];
}

// Own both edges of an intercepted click, including a release over another
// window. A Quartz press must always get its matching Quartz release.
class HomeButtonPair {
    bool owned = false;

  public:
    bool reset() {
        bool wasOwned = owned;
        owned = false;
        return wasOwned;
    }
    template <typename Route> bool consume(bool down, Route&& route) {
        if (down == owned)
            return owned;
        if (down) {
            owned = route();
            return owned;
        }
        owned = false;
        route();
        return true;
    }
};
} // namespace luma
