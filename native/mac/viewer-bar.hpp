#pragma once
#include "display-tabs.hpp"
// Local controls live above the video surface. They neither resize the
// stream nor participate in the canvas's remote coordinate conversion.
@interface LDViewerBar : NSView
@property (nonatomic) BOOL active;
@property (nonatomic, readonly) LDDisplayTabs* displays;
- (instancetype)initWithOwner:(id)owner;
- (void)placeIn:(NSRect)bounds;
- (void)reveal;
- (void)dismiss;
- (BOOL)consume:(NSEvent*)event relative:(BOOL)relative;
@end

@implementation LDViewerBar {
    Action *_park, *_exit, *_pressed;
    NSTimer* _timeout;
    NSUInteger _localButtons;
    CGFloat _edge;
    BOOL _hover;
}
- (instancetype)initWithOwner:(id)owner {
    if (!(self = [super initWithFrame:NSMakeRect(0, 0, 230, 44)]))
        return nil;
    self.hidden = YES;
    _displays = [[LDDisplayTabs alloc] initWithOwner:owner];
    self.wantsLayer = YES;
    self.layer.backgroundColor = [hex(0x18181b) colorWithAlphaComponent:.96].CGColor;
    self.layer.borderColor = [NSColor.whiteColor colorWithAlphaComponent:.2].CGColor;
    self.layer.borderWidth = 1;
    self.layer.cornerRadius = 13;
    _park = button(self, NSMakeRect(6, 6, 100, 32), @"最小化", owner, @selector(minimizeViewer:), 0x38383e,
                   0xffffff);
    _exit =
        button(self, NSMakeRect(112, 6, 112, 32), @"退出全屏", owner, @selector(full:), 0x38383e, 0xffffff);
    _park.symbol = @"minus";
    _exit.symbol = @"arrow.down.right.and.arrow.up.left";
    _park.toolTip = @"⌘M 收起本地远程窗口，保持连接";
    _exit.toolTip = @"F11 返回窗口模式";
    return self;
}
- (void)placeIn:(NSRect)bounds {
    if (_displays.hidden) {
        if (_displays.superview)
            [_displays removeFromSuperview];
    } else if (!_displays.superview)
        [self addSubview:_displays];
    [_displays setFrameOrigin:NSMakePoint(230, 7)];
    [self setFrameSize:NSMakeSize(230 + (_displays.hidden ? 0 : NSWidth(_displays.frame) + 6), 44)];
    // Leave space for the native menu and title bar when the pointer
    // reaches the top of a fullscreen space, including notched displays.
    _edge = MAX(32, MAX(self.window.screen.safeAreaInsets.top, NSApp.mainMenu.menuBarHeight)) + 10;
    [self setFrameOrigin:NSMakePoint(round(NSMidX(bounds) - NSWidth(self.bounds) / 2),
                                     NSMaxY(bounds) - _edge - 24 - NSHeight(self.bounds))];
}
- (void)armTimeout {
    [_timeout invalidate];
    __weak LDViewerBar* weak = self;
    _timeout = [NSTimer scheduledTimerWithTimeInterval:2.6
                                               repeats:NO
                                                 block:^(NSTimer*) {
                                                   [weak dismiss];
                                                 }];
}
- (void)reveal {
    if (!_active)
        return;
    self.hidden = NO;
    if (!_hover && !_localButtons)
        [self armTimeout];
}
- (void)dismiss {
    [_timeout invalidate];
    _timeout = nil;
    _hover = NO;
    _park.hovered = _exit.hovered = NO;
    _pressed.highlighted = NO;
    _pressed = nil;
    self.hidden = YES;
    // A local down owns the corresponding up even after leaving fullscreen.
}
- (void)setActive:(BOOL)value {
    _active = value;
    if (!value)
        [self dismiss];
}
- (BOOL)consume:(NSEvent*)event relative:(BOOL)relative {
    if (!_active && !_localButtons)
        return NO;
    auto type = event.type;
    bool down = type == NSEventTypeLeftMouseDown || type == NSEventTypeRightMouseDown ||
                type == NSEventTypeOtherMouseDown;
    bool up =
        type == NSEventTypeLeftMouseUp || type == NSEventTypeRightMouseUp || type == NSEventTypeOtherMouseUp;
    bool drag = type == NSEventTypeLeftMouseDragged || type == NSEventTypeRightMouseDragged ||
                type == NSEventTypeOtherMouseDragged;
    if (!down && !up && !drag && type != NSEventTypeMouseMoved && type != NSEventTypeScrollWheel)
        return NO;
    NSUInteger bit = (down || up || drag) ? NSUInteger(1) << (event.buttonNumber & 63) : 0;
    if (down)
        _localButtons &= ~bit;
    if (relative && !self.hidden)
        [self dismiss];
    if (!_active || relative || self.window.attachedSheet) {
        BOOL local = (_localButtons & bit) != 0;
        if (up)
            _localButtons &= ~bit;
        return local;
    }
    if (self.hidden && !_localButtons) {
        if (type != NSEventTypeMouseMoved)
            return NO;
        CGFloat top = NSMaxY(self.superview.bounds);
        NSPoint point = event.locationInWindow;
        if (point.x >= NSMinX(self.frame) && point.x <= NSMaxX(self.frame) && point.y >= top - _edge &&
            point.y <= top)
            [self reveal];
        return NO;
    }
    NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
    BOOL inside = !self.hidden && NSPointInRect(p, self.bounds);
    Action* hit = !inside                         ? nil
                  : NSPointInRect(p, _park.frame) ? _park
                  : NSPointInRect(p, _exit.frame)
                      ? _exit
                      : [_displays actionAt:[_displays convertPoint:p fromView:self]];
    if (type == NSEventTypeMouseMoved) {
        if (_hover != inside) {
            _hover = inside;
            if (inside)
                [_timeout invalidate];
            else if (!self.hidden)
                [self armTimeout];
        }
        return inside;
    }
    if (type == NSEventTypeScrollWheel)
        return inside;
    if (down && inside) {
        _localButtons |= bit;
        [_timeout invalidate];
        if (type == NSEventTypeLeftMouseDown)
            _pressed = hit;
    }
    if (!(_localButtons & bit))
        return NO; // A drag started on the desktop must release there too.
    if (bit == 1)
        _pressed.highlighted = !up && _pressed == hit;
    if (up) {
        _localButtons &= ~bit;
        BOOL fire = bit == 1 && hit && hit == _pressed && hit.enabled;
        if (bit == 1)
            _pressed = nil;
        if (!_localButtons && !self.hidden) {
            _hover = inside;
            if (!inside)
                [self armTimeout];
        }
        if (fire)
            [hit sendAction:hit.action to:hit.target];
    }
    return YES;
}
@end

@class LDViewerWindow;
@protocol LDViewerWindowActions <NSWindowDelegate>
- (void)minimizeViewer:(id)sender;
- (void)parkViewer:(LDViewerWindow*)window;
@end

enum class LDPlayerAction { None, Exit, Park };
enum class LDPlayerPhase { Windowed, EntryRequested, Entering, Fullscreen, ExitRequested, Exiting };

@interface LDViewerWindow : NSWindow
@property (nonatomic, weak) LDCanvas* canvas;
@property (nonatomic, strong) LDViewerBar* viewerBar;
- (void)park;
- (void)parkInDock;
- (void)cancelPending;
- (void)willEnter;
- (void)didEnter;
- (void)willExit;
- (void)didExit;
- (void)exitFailed;
@end

@implementation LDViewerWindow {
    LDPlayerPhase _phase;
    LDPlayerAction _pending;
    NSUInteger _generation;
    BOOL _retried;
}
- (void)sendEvent:(NSEvent*)event {
    if (event.window == self && [_viewerBar consume:event relative:_canvas.relative])
        return;
    [super sendEvent:event];
    if (_canvas.relative && !_viewerBar.hidden)
        [_viewerBar dismiss];
}
- (void)miniaturize:(id)sender {
    if (!self.attachedSheet && !self.miniaturized)
        [(id<LDViewerWindowActions>)self.delegate minimizeViewer:self];
}
- (void)performMiniaturize:(id)sender {
    [self miniaturize:sender];
}
- (void)parkInDock {
    [super miniaturize:nil];
}
- (void)cancelPending {
    ++_generation;
    _retried = NO;
    _pending = LDPlayerAction::None;
    if (_phase == LDPlayerPhase::ExitRequested)
        _phase = LDPlayerPhase::Fullscreen;
    if (_phase == LDPlayerPhase::EntryRequested)
        _phase = LDPlayerPhase::Windowed;
}
- (void)requestTransition:(LDPlayerPhase)phase sender:(id)sender {
    _phase = phase;
    NSUInteger ticket = ++_generation;
    [super toggleFullScreen:sender];
    // An unanswered request gets one recovery attempt. Once willEnter or
    // willExit arrives, only AppKit's completion owns the transition.
    if (_phase != phase)
        return;
    __weak LDViewerWindow* weak = self;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 750 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
      auto window = weak;
      if (!window || window->_generation != ticket || window->_phase != phase)
          return;
      if (phase == LDPlayerPhase::EntryRequested)
          [window didExit];
      else
          [window exitFailed];
    });
}
- (void)drainPending {
    if (_pending == LDPlayerAction::None)
        return;
    if (_phase == LDPlayerPhase::Windowed) {
        BOOL park = _pending == LDPlayerAction::Park;
        [self cancelPending];
        if (park)
            [(id<LDViewerWindowActions>)self.delegate parkViewer:self];
    } else if (_phase == LDPlayerPhase::Fullscreen) {
        [self requestTransition:LDPlayerPhase::ExitRequested sender:nil];
    }
}
- (void)drainAfterTransition {
    NSUInteger ticket = ++_generation;
    if (_pending == LDPlayerAction::None)
        return;
    __weak LDViewerWindow* weak = self;
    dispatch_async(dispatch_get_main_queue(), ^{
      auto window = weak;
      if (window && window->_generation == ticket)
          [window drainPending];
    });
}
- (void)park {
    _pending = LDPlayerAction::Park;
    [self drainPending];
}
- (void)toggleFullScreen:(id)sender {
    if (_phase == LDPlayerPhase::Windowed) {
        [self requestTransition:LDPlayerPhase::EntryRequested sender:sender];
    } else if (_phase == LDPlayerPhase::EntryRequested || _phase == LDPlayerPhase::Entering ||
               _phase == LDPlayerPhase::Fullscreen) {
        if (_pending == LDPlayerAction::None)
            _pending = LDPlayerAction::Exit;
        [self drainPending];
    }
}
- (void)willEnter {
    _phase = LDPlayerPhase::Entering;
}
- (void)didEnter {
    _phase = LDPlayerPhase::Fullscreen;
    _viewerBar.active = YES;
    if (_pending == LDPlayerAction::None && !_canvas.relative)
        [_viewerBar reveal];
    [self drainAfterTransition];
}
- (void)willExit {
    _phase = LDPlayerPhase::Exiting;
    _viewerBar.active = NO;
}
- (void)didExit {
    _phase = LDPlayerPhase::Windowed;
    _viewerBar.active = NO;
    [self drainAfterTransition];
}
- (void)exitFailed {
    _phase = LDPlayerPhase::Fullscreen;
    if (_pending != LDPlayerAction::None && !_retried) {
        _retried = YES;
        [self drainAfterTransition];
        return;
    }
    [self cancelPending];
    _viewerBar.active = YES;
    if (!_canvas.relative)
        [_viewerBar reveal];
}
@end
