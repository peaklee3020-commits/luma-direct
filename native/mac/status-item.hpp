#pragma once
#import <AppKit/AppKit.h>
#include "../shared/common.hpp"

// The app owns all session decisions. This menu receives only state bits and numeric counters,
// never an address, remote label, pairing code or account credential.
@protocol LumaStatusActions <NSObject>
- (void)showHome:(id)sender;
- (void)showViewer:(id)sender;
- (void)share:(id)sender;
- (void)stopSharing:(id)sender;
- (void)disconnect:(id)sender;
- (void)disconnectGuest:(id)sender;
- (void)terminate:(id)sender;
@optional
- (void)updates:(id)sender;
@end

// An offscreen test supplies a button and menu without contacting NSStatusBar.
@protocol LDStatusSurface <NSObject>
@property (nonatomic, readonly) NSButton* button;
@property (nonatomic, strong) NSMenu* menu;
@property (nonatomic, readonly, getter=isVisible) BOOL visible;
@end

@interface LumaStatusItem : NSObject
@property (nonatomic, readonly) BOOL available;
@property (nonatomic, readonly) NSString* badge;
@property (nonatomic, readonly) NSButton* button;
@property (nonatomic, readonly) NSMenu* menu;
- (instancetype)initWithOwner:(id)owner;
- (void)waitingForVault;
- (instancetype)initWithOwner:(id)owner surface:(id<LDStatusSurface>)surface remove:(void (^)(void))remove;
- (void)updateHosting:(BOOL)hosting
                 live:(BOOL)live
            connected:(BOOL)connected
           connecting:(BOOL)connecting
               paused:(BOOL)paused
                ready:(BOOL)ready;
- (void)updateIncoming:(BOOL)incoming
                 stats:(const LDStats&)stats
               display:(unsigned)display
            recovering:(BOOL)recovering;
- (void)capture:(unsigned)fps
            rgb:(unsigned)rgb
        pending:(unsigned)pending
          limit:(unsigned)limit
           work:(unsigned)micros
        blocked:(unsigned)blocked;
- (void)clipboardIncoming:(BOOL)incoming
                  enabled:(BOOL)enabled
                  blocked:(BOOL)blocked
                     sent:(unsigned)sent
                 received:(unsigned)received;
- (void)invalidate;
@end

static NSImage* LDStatusImage(NSString* name, CGFloat size) {
    auto image = [NSImage imageWithSystemSymbolName:name accessibilityDescription:nil];
    auto config = [NSImageSymbolConfiguration configurationWithPointSize:size weight:NSFontWeightMedium];
    image = [image imageWithSymbolConfiguration:config];
    [image setTemplate:YES];
    return image;
}

@implementation LumaStatusItem {
    __weak id _owner;
    id<LDStatusSurface> _surface;
    void (^_remove)(void);
    NSMenuItem *_summary, *_home, *_viewer, *_share, *_disconnect, *_guest, *_inStats, *_outStats,
        *_inClipboard, *_outClipboard;
    NSString* _badge;
    NSString* _performance;
    unsigned _lastState;
}
- (instancetype)initWithOwner:(id)owner {
#if defined(LUMA_UI_TEST) || defined(LUMA_VAULT_TEST)
    return nil;
#else
    auto bar = NSStatusBar.systemStatusBar;
    auto item = [bar statusItemWithLength:NSVariableStatusItemLength];
    if (!item)
        return nil;
    return [self initWithOwner:owner
                       surface:(id<LDStatusSurface>)item
                        remove:^{
                          [bar removeStatusItem:item];
                        }];
#endif
}
- (instancetype)initWithOwner:(id)owner surface:(id<LDStatusSurface>)surface remove:(void (^)(void))remove {
    if (!(self = [super init]))
        return nil;
    _owner = owner;
    _surface = surface;
    _remove = [remove copy];
    if (!self.available) {
        [self invalidate];
        return nil;
    }
    auto button = surface.button;
    button.imagePosition = NSImageLeft;
    button.title = @"Luma";
    button.font = [NSFont systemFontOfSize:12 weight:NSFontWeightSemibold];
    button.imageScaling = NSImageScaleProportionallyDown;
    auto menu = [[NSMenu alloc] initWithTitle:@"Luma Direct"];
    // The normal application menu has its own validation. Keep these
    // actions usable when both windows are hidden or miniaturized.
    menu.autoenablesItems = NO;
    auto add = ^NSMenuItem*(NSString* title, NSString* symbol, SEL action) {
      auto entry = [menu addItemWithTitle:title action:action keyEquivalent:@""];
      entry.target = owner;
      entry.enabled = [owner respondsToSelector:action];
      entry.image = LDStatusImage(symbol, 13);
      return entry;
    };
    _summary = [menu addItemWithTitle:@"" action:nil keyEquivalent:@""];
    _summary.enabled = NO;
    _inStats = [menu addItemWithTitle:@"" action:nil keyEquivalent:@""];
    _outStats = [menu addItemWithTitle:@"" action:nil keyEquivalent:@""];
    _inClipboard = [menu addItemWithTitle:@"" action:nil keyEquivalent:@""];
    _outClipboard = [menu addItemWithTitle:@"" action:nil keyEquivalent:@""];
    _inStats.hidden = _outStats.hidden = _inClipboard.hidden = _outClipboard.hidden = YES;
    _inStats.enabled = _outStats.enabled = _inClipboard.enabled = _outClipboard.enabled = NO;
    [menu addItem:NSMenuItem.separatorItem];
    _home = add(@"显示主页", @"house", @selector(showHome:));
    _viewer = add(@"返回远程桌面", @"display", @selector(showViewer:));
    if ([owner respondsToSelector:@selector(updates:)])
        add(@"检查更新…", @"arrow.down.circle", @selector(updates:));
    [menu addItem:NSMenuItem.separatorItem];
    _guest = add(@"断开来访连接", @"xmark.circle", @selector(disconnectGuest:));
    _share = add(@"开始共享", @"play.circle", @selector(share:));
    _disconnect = add(@"断开远程桌面", @"xmark.circle", @selector(disconnect:));
    [menu addItem:NSMenuItem.separatorItem];
    add(@"退出 Luma Direct", @"power", @selector(terminate:));
    surface.menu = menu;
    _lastState = ~0u;
    [self updateHosting:NO live:NO connected:NO connecting:NO paused:NO ready:NO];
    return self;
}
- (NSString*)badge {
    return _badge;
}
- (NSButton*)button {
    return _surface.button;
}
- (NSMenu*)menu {
    return _surface.menu;
}
- (BOOL)available {
    return _owner && _surface.isVisible && _surface.button != nil;
}
- (void)waitingForVault {
    _lastState = ~0u;
    _summary.title = @"正在读取钥匙串 · 本机未共享";
    _home.enabled = _share.enabled = NO;
    [self updateHint];
}
- (void)updateHosting:(BOOL)hosting
                 live:(BOOL)live
            connected:(BOOL)connected
           connecting:(BOOL)connecting
               paused:(BOOL)paused
                ready:(BOOL)ready {
    unsigned state =
        hosting | (live << 1) | (connected << 2) | (connecting << 3) | (paused << 4) | (ready << 5);
    if (!_surface || state == _lastState)
        return;
    _lastState = state;
    _home.enabled = [_owner respondsToSelector:_home.action];
    const BOOL sharing = hosting || live || paused || ready;
    NSString* home = live      ? @"正在共享本机"
                     : paused  ? @"共享暂停，等待恢复"
                     : ready   ? @"共享已开启，等待连接"
                     : hosting ? @"正在准备共享"
                               : @"本机未共享";
    NSString* remote = connected ? @"已连接远程桌面" : connecting ? @"正在连接远程桌面" : nil;
    NSString* details = remote ? [NSString stringWithFormat:@"%@ · %@", home, remote] : home;
    _summary.title = details;
    auto button = _surface.button;
    if (!live) {
        _inStats.hidden = _inClipboard.hidden = YES;
        _performance = nil;
    }
    if (!connected)
        _outStats.hidden = _outClipboard.hidden = YES;
    [self updateHint];
    _badge = live && connected ? @"双向" : live ? @"共享" : connected ? @"已连" : nil;
    _guest.enabled = live && [_owner respondsToSelector:_guest.action];
    button.image =
        LDStatusImage(live || connected ? @"rectangle.on.rectangle.fill" : @"rectangle.on.rectangle", 15);
    button.imagePosition = button.image ? NSImageLeft : NSNoImage;
    _share.title = sharing ? @"停止共享" : @"开始共享";
    _share.action = sharing ? @selector(stopSharing:) : @selector(share:);
    _share.image = LDStatusImage(sharing ? @"stop.circle" : @"play.circle", 13);
    _share.enabled = [_owner respondsToSelector:_share.action];
    _viewer.enabled = connected && [_owner respondsToSelector:_viewer.action];
    _disconnect.title = connecting && !connected ? @"取消连接" : @"断开远程桌面";
    _disconnect.enabled = (connected || connecting) && [_owner respondsToSelector:_disconnect.action];
}
- (void)updateHint {
    if (!_surface)
        return;
    NSMutableString* hint = [NSMutableString stringWithFormat:@"Luma Direct · %@", _summary.title];
    if (!_inStats.hidden)
        [hint appendFormat:@"\n%@", _inStats.title];
    if (!_inStats.hidden && _performance)
        [hint appendFormat:@"\n%@", _performance];
    if (!_outStats.hidden)
        [hint appendFormat:@"\n%@", _outStats.title];
    for (NSMenuItem* item in @[ _inClipboard, _outClipboard ])
        if (!item.hidden)
            [hint appendFormat:@"\n%@", item.title];
    _surface.button.toolTip = hint;
    _surface.button.accessibilityLabel = hint;
}
- (void)updateIncoming:(BOOL)incoming
                 stats:(const LDStats&)stats
               display:(unsigned)display
            recovering:(BOOL)recovering {
    if (!_surface || !(_lastState & (incoming ? 2u : 4u)))
        return;
    auto row = incoming ? _inStats : _outStats;
    if (incoming && recovering)
        _performance = nil;
    NSString* role = incoming ? @"来访" : @"远程";
    NSString* title = recovering ? [role stringByAppendingString:@" · 正在重连"]
                                 : [NSString stringWithFormat:@"%@ · %@ %u / 显示 %u FPS", role,
                                                              incoming ? @"发" : @"收", stats.fps, display];
    if (!recovering) {
        if (stats.rtt_ms)
            title = [title stringByAppendingFormat:@" · %u ms RTT", stats.rtt_ms];
        if (auto label = luma::transportLabel(stats.transport, stats.route); *label)
            title = [title stringByAppendingFormat:@" · %@", [NSString stringWithUTF8String:label]];
    }
    if (row.hidden || ![row.title isEqualToString:title]) {
        row.title = title;
        row.hidden = NO;
        [self updateHint];
    }
}
- (void)capture:(unsigned)fps
            rgb:(unsigned)rgb
        pending:(unsigned)pending
          limit:(unsigned)limit
           work:(unsigned)micros
        blocked:(unsigned)blocked {
    if (!_surface || _inStats.hidden || !(_lastState & 2u))
        return;
    // Available even when the dashboard has automatically minimized.
    NSString* detail =
        [NSString stringWithFormat:
                      @"采集 %u FPS · 无损原色 %u FPS · 对端处理 %.1f ms\n在途 %u / %u 帧 · 近一秒受限 %u ms",
                      fps, rgb, micros / 1000., pending, limit, blocked];
    if (![_performance isEqualToString:detail]) {
        _performance = detail;
        [self updateHint];
    }
}
- (void)clipboardIncoming:(BOOL)incoming
                  enabled:(BOOL)enabled
                  blocked:(BOOL)blocked
                     sent:(unsigned)sent
                 received:(unsigned)received {
    if (!_surface || !(_lastState & (incoming ? 2u : 4u)))
        return;
    auto row = incoming ? _inClipboard : _outClipboard;
    NSString* text = !enabled  ? @"未启用"
                     : blocked ? @"macOS 已禁止读取"
                               : [NSString stringWithFormat:@"已发 %u · 已收 %u", sent, received];
    auto title = [NSString stringWithFormat:@"%@剪贴板 · %@", incoming ? @"来访" : @"远程", text];
    if (row.hidden || ![row.title isEqualToString:title]) {
        row.title = title;
        row.hidden = NO;
        [self updateHint];
    }
}
- (void)invalidate {
    if (!_surface)
        return;
    for (NSMenuItem* item in _surface.menu.itemArray) {
        if (item.action) {
            item.enabled = NO;
            item.target = nil;
            item.action = nil;
        }
    }
    _surface.menu = nil;
    _surface = nil;
    auto remove = _remove;
    _remove = nil;
    if (remove)
        remove();
}
- (void)dealloc {
    [self invalidate];
}
@end
