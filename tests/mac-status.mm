// No NSStatusBar, application delegate, user preferences, windows or event injection.
#define LUMA_UI_TEST 1
#include "../native/mac/status-item.hpp"
#include <cassert>
#include <cstdio>

@interface FixtureSurface : NSObject <LDStatusSurface>
@property (nonatomic, strong) NSButton* button;
@property (nonatomic, strong) NSMenu* menu;
@property (nonatomic, getter=isVisible) BOOL visible;
@end
@implementation FixtureSurface
- (instancetype)init {
    if ((self = [super init])) {
        _visible = YES;
        _button = [[NSButton alloc] initWithFrame:NSMakeRect(0, 0, 22, 22)];
    }
    return self;
}
@end

@interface FixtureOwner : NSObject <LumaStatusActions>
@property (nonatomic) SEL selected;
@end
@implementation FixtureOwner
- (void)showHome:(id)sender {
    _selected = _cmd;
}
- (void)showViewer:(id)sender {
    _selected = _cmd;
}
- (void)share:(id)sender {
    _selected = _cmd;
}
- (void)stopSharing:(id)sender {
    _selected = _cmd;
}
- (void)disconnectGuest:(id)sender {
    _selected = _cmd;
}
- (void)disconnect:(id)sender {
    _selected = _cmd;
}
- (void)terminate:(id)sender {
    _selected = _cmd;
}
@end

static void check(NSMenu* menu, FixtureOwner* owner, NSString* title, SEL expected, BOOL enabled) {
    auto item = [menu itemWithTitle:title];
    assert(item && item.target == owner && item.action == expected && item.enabled == enabled);
    assert(item.image.isTemplate && item.image.valid);
    assert(!item.keyEquivalent.length);
    if (!enabled)
        return;
    // Exercise the real target and selector without running a global application event loop.
    owner.selected = nil;
    auto call = [NSInvocation invocationWithMethodSignature:[owner methodSignatureForSelector:item.action]];
    call.selector = item.action;
    __unsafe_unretained id sender = item;
    [call setArgument:&sender atIndex:2];
    [call invokeWithTarget:item.target];
    assert(owner.selected == expected);
}

static void menuStates(NSAppearanceName appearance) {
    auto owner = [FixtureOwner new];
    auto mock = [FixtureSurface new];
    __block int removed = 0;
    auto tray = [[LumaStatusItem alloc] initWithOwner:owner
                                              surface:mock
                                               remove:^{
                                                 ++removed;
                                               }];
    auto menu = mock.menu;
    assert(tray.available && menu && !menu.autoenablesItems && !mock.button.window);
    assert(![menu itemAtIndex:0].enabled && ![menu itemAtIndex:0].action);
    [tray waitingForVault];
    assert([mock.button.toolTip containsString:@"钥匙串"] &&
           [[menu itemAtIndex:0].title containsString:@"未共享"]);
    check(menu, owner, @"显示主页", @selector(showHome:), NO);
    check(menu, owner, @"开始共享", @selector(share:), NO);
    check(menu, owner, @"退出 Luma Direct", @selector(terminate:), YES);
    [[NSAppearance appearanceNamed:appearance] performAsCurrentDrawingAppearance:^{
      for (unsigned state = 0; state < 64; ++state) {
          BOOL hosting = state & 1, live = !!(state & 2), connected = !!(state & 4),
               connecting = !!(state & 8), paused = !!(state & 16), ready = !!(state & 32);
          auto update = ^{
            [tray updateHosting:hosting
                           live:live
                      connected:connected
                     connecting:connecting
                         paused:paused
                          ready:ready];
          };
          update();
          auto icon = mock.button.image;
          assert(icon.isTemplate && icon.valid && icon.size.width > 8 && icon.size.height > 8);
          assert(mock.button.imagePosition == NSImageLeft && [mock.button.title isEqual:@"Luma"]);
          auto badge = tray.badge;
          assert(badge.length == (live || connected ? 2 : 0));
          if (live && connected)
              assert([badge isEqual:@"双向"]);
          else if (live)
              assert([badge isEqual:@"共享"]);
          else if (connected)
              assert([badge isEqual:@"已连"]);
          assert(tray.menu == mock.menu);
          assert([mock.button.toolTip isEqualToString:mock.button.accessibilityLabel]);
          assert([mock.button.toolTip hasPrefix:@"Luma Direct · "]);
          assert([mock.button.toolTip rangeOfCharacterFromSet:NSCharacterSet.decimalDigitCharacterSet]
                     .location == NSNotFound);
          assert([mock.button.toolTip hasSuffix:[menu itemAtIndex:0].title]);
          if (live)
              assert([mock.button.toolTip containsString:@"正在共享本机"]);
          else if (paused)
              assert([mock.button.toolTip containsString:@"共享暂停"]);
          else if (ready)
              assert([mock.button.toolTip containsString:@"等待连接"]);
          if (connected)
              assert([mock.button.toolTip containsString:@"已连接远程桌面"]);
          else if (connecting)
              assert([mock.button.toolTip containsString:@"正在连接远程桌面"]);
          update();
          assert(mock.button.image == icon && mock.menu == menu);
          check(menu, owner, @"显示主页", @selector(showHome:), YES);
          check(menu, owner, @"返回远程桌面", @selector(showViewer:), connected);
          const BOOL sharing = hosting || live || ready || paused;
          check(menu, owner, sharing ? @"停止共享" : @"开始共享",
                sharing ? @selector(stopSharing:) : @selector(share:), YES);
          check(menu, owner, connecting && !connected ? @"取消连接" : @"断开远程桌面", @selector(disconnect:),
                connected || connecting);
          check(menu, owner, @"断开来访连接", @selector(disconnectGuest:), live);
          check(menu, owner, @"退出 Luma Direct", @selector(terminate:), YES);
      }
    }];
    [tray updateHosting:YES live:YES connected:YES connecting:NO paused:NO ready:YES];
    LDStats s{};
    s.fps = 59;
    s.rtt_ms = 8;
    s.transport = 2;
    s.route = 4;
    [tray updateIncoming:YES stats:s display:57 recovering:NO];
    s.fps = 49;
    s.rtt_ms = 7;
    s.transport = 1;
    s.route = 5;
    [tray updateIncoming:NO stats:s display:48 recovering:NO];
    auto checkRates = [&](NSString* expected) {
        auto entry = [menu itemWithTitle:expected];
        assert(entry && !entry.enabled && !entry.hidden && !entry.action);
        assert([mock.button.toolTip containsString:expected]);
    };
    checkRates(@"来访 · 发 59 / 显示 57 FPS · 8 ms RTT · TCP 兜底");
    checkRates(@"远程 · 收 49 / 显示 48 FPS · 7 ms RTT · UDP · 组网中继");
    s.route = 1;
    [tray updateIncoming:NO stats:s display:48 recovering:NO];
    checkRates(@"远程 · 收 49 / 显示 48 FPS · 7 ms RTT · UDP");
    assert(![mock.button.toolTip containsString:@"组网中继"]);
    [tray capture:60 rgb:55 pending:3 limit:7 work:14862 blocked:15];
    assert([mock.button.toolTip containsString:@"采集 60 FPS · 无损原色 55 FPS · 对端处理 14.9 ms"]);
    assert([mock.button.toolTip containsString:@"在途 3 / 7 帧 · 近一秒受限 15 ms"]);
    assert([mock.button.toolTip isEqualToString:mock.button.accessibilityLabel]);
    [tray clipboardIncoming:YES enabled:YES blocked:NO sent:2 received:1];
    checkRates(@"来访剪贴板 · 已发 2 · 已收 1");
    [tray clipboardIncoming:NO enabled:NO blocked:NO sent:0 received:0];
    checkRates(@"远程剪贴板 · 未启用");
    [tray clipboardIncoming:YES enabled:YES blocked:YES sent:2 received:1];
    checkRates(@"来访剪贴板 · macOS 已禁止读取");
    [tray updateIncoming:YES stats:s display:0 recovering:YES];
    checkRates(@"来访 · 正在重连");
    assert(![mock.button.toolTip containsString:@"59"]);
    assert(![mock.button.toolTip containsString:@"原色"]);
    [tray updateHosting:YES live:NO connected:NO connecting:NO paused:NO ready:YES];
    [tray capture:60 rgb:55 pending:3 limit:7 work:14862 blocked:15];
    assert(![mock.button.toolTip containsString:@"FPS"] && ![mock.button.toolTip containsString:@"重连"]);
    assert(![mock.button.toolTip containsString:@"剪贴板"]);
    mock.visible = NO;
    assert(!tray.available);
    mock.visible = YES;
    assert(tray.available);
    [tray invalidate];
    [tray invalidate];
    assert(removed == 1 && !mock.menu && !tray.available);
    for (NSMenuItem* item in menu.itemArray)
        assert(!item.target && !item.action);
}

static void lifetime() {
    auto owner = [FixtureOwner new];
    assert(![[LumaStatusItem alloc] initWithOwner:owner]);
    auto broken = [FixtureSurface new];
    broken.button = nil;
    __block int removed = 0;
    assert(![[LumaStatusItem alloc] initWithOwner:owner
                                          surface:broken
                                           remove:^{
                                             ++removed;
                                           }]);
    assert(removed == 1);
    auto mock = [FixtureSurface new];
    __weak FixtureOwner* observer;
    LumaStatusItem* tray;
    @autoreleasepool {
        auto temporary = [FixtureOwner new];
        observer = temporary;
        tray = [[LumaStatusItem alloc] initWithOwner:temporary
                                             surface:mock
                                              remove:^{
                                                ++removed;
                                              }];
        assert(tray.available);
    }
    assert(!observer && !tray.available);
    tray = nil;
    assert(removed == 2 && !mock.menu);
}

int main() {
    @autoreleasepool {
        menuStates(NSAppearanceNameAqua);
        menuStates(NSAppearanceNameDarkAqua);
        lifetime();
        puts("PASS macOS offscreen menu, 64 states × light/dark, actions, fallback and removal");
    }
}
