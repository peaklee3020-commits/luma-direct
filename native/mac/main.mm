#include "desktop.hpp"
#include "input-origin.hpp"
#include "input-source.hpp"
#include "audio.hpp"
#include "selfcheck.hpp"
#include "metrics.hpp"
#include "clipboard.hpp"
#include "finder-target.hpp"
#include "login.hpp"
#include "status-item.hpp"
#include "../shared/update-ui.hpp"
#include "update-fetch.hpp"
#include "update-install.hpp"
#include "../shared/binding.hpp"
#include "../shared/access-ui.hpp"
#include "../shared/web-ui.hpp"
#include "../shared/dashboard.hpp"
#import <ApplicationServices/ApplicationServices.h>
#import <Carbon/Carbon.h>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

static NSColor* hex(unsigned n) {
    return [NSColor colorWithSRGBRed:(n >> 16) / 255.
                               green:((n >> 8) & 255) / 255.
                                blue:(n & 255) / 255.
                               alpha:1];
}
static NSString* str(const std::string& text) {
    return [NSString stringWithUTF8String:text.c_str()] ?: @"";
}
static NSUserDefaults* prefs() {
    return NSUserDefaults.standardUserDefaults;
}
static unsigned networkFlags() {
    return luma::networkPreference([prefs() boolForKey:@"tcp"], [prefs() boolForKey:@"udpOnly"]);
}
static void saveNetworkFlags(unsigned flags) {
    [prefs() setBool:flags == LD_TCP_ONLY forKey:@"tcp"];
    [prefs() setBool:flags == LD_UDP_ONLY forKey:@"udpOnly"];
}
#if !defined(LUMA_UI_TEST) && !defined(LUMA_VAULT_TEST)
namespace luma {
std::string bindingKey() {
    id value = [prefs() objectForKey:@"shareNetwork"];
    if (!value)
        return "auto";
    return [value isKindOfClass:NSString.class] ? std::string([value UTF8String] ?: "invalid") : "invalid";
}
bool saveBinding(const std::string& key) {
    if (key.size() > 1000)
        return false;
    [prefs() setObject:str(key) forKey:@"shareNetwork"];
    return bindingKey() == key;
}
} // namespace luma
#endif
static NSString* trim(NSString* value) {
    return [value stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
}
static void copyText(NSString* text) {
    if (!text.length)
        return;
    auto p = NSPasteboard.generalPasteboard;
    [p clearContents];
    [p setString:text forType:NSPasteboardTypeString];
}
@interface Panel : NSView
@property (nonatomic, strong) NSColor* fill;
@end
@implementation Panel
- (void)drawRect:(NSRect)r {
    if (_fill) {
        [_fill setFill];
        NSRectFill(r);
    }
}
- (BOOL)isFlipped {
    return YES;
}
@end

@interface Action : NSButton
@property (nonatomic) unsigned bg;
@property (nonatomic) unsigned fg;
@property (nonatomic) unsigned stroke;
@property (nonatomic, copy) NSString* symbol;
@property (nonatomic) BOOL leftAligned;
@property (nonatomic) BOOL hovered;
@property (nonatomic) CGFloat radius;
@property (nonatomic, strong) NSTrackingArea* hoverArea;
@end
@implementation Action
- (void)updateTrackingAreas {
    [super updateTrackingAreas];
    if (_hoverArea)
        [self removeTrackingArea:_hoverArea];
    _hoverArea = [[NSTrackingArea alloc]
        initWithRect:NSZeroRect
             options:NSTrackingMouseEnteredAndExited | NSTrackingActiveInKeyWindow | NSTrackingInVisibleRect
               owner:self
            userInfo:nil];
    [self addTrackingArea:_hoverArea];
}
- (void)mouseEntered:(NSEvent*)e {
    _hovered = YES;
    self.needsDisplay = YES;
}
- (void)mouseExited:(NSEvent*)e {
    _hovered = NO;
    self.needsDisplay = YES;
}
// AppKit's default cell mask is an inset rectangle over our custom label.
// Align keyboard focus with the outside of the actual rounded button.
- (NSRect)focusRingMaskBounds {
    return self.bounds;
}
- (void)drawFocusRingMask {
    auto r = self.radius ?: 8;
    [[NSBezierPath bezierPathWithRoundedRect:NSInsetRect(self.bounds, .5, .5) xRadius:r yRadius:r] fill];
}
- (void)drawRect:(NSRect)dirty {
    auto color = self.bg ? hex(self.bg) : NSColor.clearColor;
    CGFloat radius = self.radius ?: 8;
    if (self.enabled && (_hovered || self.highlighted)) {
        BOOL dark = self.fg == 0xffffff || self.fg == 0xf4f4f5;
        if (self.bg)
            color = [color blendedColorWithFraction:self.highlighted ? .17 : .065
                                            ofColor:dark ? NSColor.whiteColor : NSColor.blackColor];
        else
            color = hex(0xe4e4e7);
    }
    auto path = [NSBezierPath bezierPathWithRoundedRect:NSInsetRect(self.bounds, .5, .5)
                                                xRadius:radius
                                                yRadius:radius];
    [(self.enabled ? color : [color colorWithAlphaComponent:self.bg ? .5 : 0]) setFill];
    [path fill];
    if (self.stroke) {
        [hex(self.stroke) setStroke];
        [path stroke];
    }
    auto fg = [hex(self.fg) colorWithAlphaComponent:self.enabled ? 1 : .48];
    NSMutableParagraphStyle* paragraph = [NSMutableParagraphStyle new];
    paragraph.lineBreakMode = NSLineBreakByTruncatingTail;
    NSDictionary* style = @{
        NSFontAttributeName : self.font,
        NSForegroundColorAttributeName : fg,
        NSParagraphStyleAttributeName : paragraph
    };
    auto size = [self.title sizeWithAttributes:style];
    NSImage* icon = self.symbol.length
                        ? [NSImage imageWithSystemSymbolName:self.symbol accessibilityDescription:nil]
                        : nil;
    CGFloat dim = MIN(18, self.font.pointSize + 2);
    CGFloat pad = icon ? dim + (self.title.length ? 9 : 0) : 0;
    CGFloat x = self.leftAligned ? 13 : MAX(4, round((NSWidth(self.bounds) - size.width - pad) / 2));
    if (icon) {
        NSImageSymbolConfiguration* config =
            [NSImageSymbolConfiguration configurationWithPointSize:dim - 1 weight:NSFontWeightMedium];
        icon = [icon imageWithSymbolConfiguration:[config configurationByApplyingConfiguration:
                                                              [NSImageSymbolConfiguration
                                                                  configurationWithPaletteColors:@[ fg ]]]];
        auto sz = icon.size;
        auto scale = MIN(dim / MAX(1., sz.width), dim / MAX(1., sz.height));
        auto w = round(scale * sz.width), h = round(scale * sz.height);
        [icon drawInRect:NSMakeRect(x + round((dim - w) / 2), round((NSHeight(self.bounds) - h) / 2), w, h)];
    }
    [self.title drawInRect:NSMakeRect(x + pad, round((NSHeight(self.bounds) - size.height) / 2),
                                      MAX(0., NSWidth(self.bounds) - x - pad - 2), size.height + 1)
            withAttributes:style];
}
- (void)setStroke:(unsigned)v {
    _stroke = v;
    self.needsDisplay = YES;
}
- (void)setBg:(unsigned)v {
    _bg = v;
    self.needsDisplay = YES;
}
- (void)setFg:(unsigned)v {
    _fg = v;
    self.needsDisplay = YES;
}
@end
static Panel* box(NSView* parent, NSRect frame, unsigned color, CGFloat radius = 0) {
    auto p = [[Panel alloc] initWithFrame:frame];
    p.wantsLayer = YES;
    p.layer.backgroundColor = hex(color).CGColor;
    p.layer.cornerRadius = radius;
    [parent addSubview:p];
    return p;
}
static NSTextField* label(NSView* parent, NSRect r, NSString* text, CGFloat size, unsigned color = 0x18181b,
                          NSFontWeight weight = NSFontWeightRegular) {
    auto l = [NSTextField labelWithString:text];
    l.frame = r;
    l.font = [NSFont systemFontOfSize:size weight:weight];
    l.textColor = hex(color);
    l.lineBreakMode = NSLineBreakByTruncatingTail;
    [parent addSubview:l];
    return l;
}
static Action* button(NSView* parent, NSRect r, NSString* title, id target, SEL action,
                      unsigned bg = 0xf4f4f5, unsigned fg = 0x18181b) {
    Action* b = [[Action alloc] initWithFrame:r];
    b.title = title;
    b.bordered = NO;
    b.bg = bg;
    b.fg = fg;
    b.font = [NSFont systemFontOfSize:(r.size.height > 35 ? 15 : 13) weight:NSFontWeightSemibold];
    b.target = target;
    b.action = action;
    [parent addSubview:b];
    return b;
}
static NSPopUpButton* popup(NSView* p, NSRect rect, NSArray<NSString*>* items, NSInteger index = 0) {
    auto menu = [[NSPopUpButton alloc] initWithFrame:rect pullsDown:NO];
    // Popup entries are values, not session commands. AppKit otherwise
    // consults validateMenuItem: on the target and disables choices while
    // the viewer is closed. Keep the ordinary application menus validated.
    menu.autoenablesItems = NO;
    menu.menu.autoenablesItems = NO;
    [menu addItemsWithTitles:items];
    if (items.count)
        [menu selectItemAtIndex:std::clamp<NSInteger>(index, 0, (NSInteger)items.count - 1)];
    [p addSubview:menu];
    return menu;
}
static NSButton* check(NSView* p, NSRect rect, NSString* title, BOOL state) {
    auto b = [NSButton checkboxWithTitle:title target:nil action:nil];
    b.frame = rect;
    b.state = state ? NSControlStateValueOn : NSControlStateValueOff;
    [p addSubview:b];
    return b;
}
static NSTextField* field(NSView* p, NSRect rect, NSString* placeholder, BOOL combo = NO, BOOL secure = NO) {
    auto back = box(p, rect, 0xffffff, 9);
    back.layer.borderColor = hex(0xe4e4e7).CGColor;
    back.layer.borderWidth = combo ? 0 : 1;
    NSTextField* f;
    if (combo)
        f = [NSComboBox new];
    else if (secure)
        f = [NSSecureTextField new];
    else
        f = [NSTextField new];
    f.frame = combo ? NSMakeRect(0, 4, NSWidth(rect), 32)
                    : NSMakeRect(12, round((NSHeight(rect) - 23) / 2), NSWidth(rect) - 24, 23);
    if (combo)
        f.controlSize = NSControlSizeLarge;
    f.font = [NSFont systemFontOfSize:14 weight:NSFontWeightRegular];
    f.bordered = NO;
    f.drawsBackground = NO;
    f.usesSingleLineMode = YES;
    f.placeholderString = placeholder;
    f.focusRingType = NSFocusRingTypeExterior;
    f.autoresizingMask = NSViewWidthSizable;
    [back addSubview:f];
    return f;
}
#include "dashboard.hpp"
#include "transfer-ui.hpp"
#include "web-ui.hpp"
#include "session-pane.hpp"
static std::string pairCode(NSString* v) {
    NSString* clean = [[trim(v) stringByReplacingOccurrencesOfString:@" " withString:@""]
        stringByReplacingOccurrencesOfString:@"-"
                                  withString:@""];
    return clean.UTF8String;
}
static NSString* transportDetails(LDStats stats) {
    if (stats.transport != 1 && stats.transport != 2)
        return @"";
    NSMutableString* line = [NSMutableString stringWithString:@"\n"];
    if (auto routes = luma::routeDetails(stats); !routes.empty())
        [line appendFormat:@"%@\n", str(routes)];
    if (auto label = luma::pathRttLabel(stats); *label)
        [line appendFormat:@"%@ %u ms · ", str(label), stats.path_rtt_ms];
    if (stats.rtt_ms)
        [line appendFormat:@"应用往返 %u ms · ", stats.rtt_ms];
    [line appendFormat:@"无损原色 %u FPS", stats.rgb_fps];
    return line;
}
static NSString* summary(LDStats s, const luma::Connection& c, BOOL host) {
    if (!c->width)
        return @"正在等待首帧…";
    auto path = c->path.load();
    NSString* mode = path == luma::VideoPath::Hardware   ? @" 硬件"
                     : path == luma::VideoPath::Software ? @" 软件"
                                                         : @"";
    NSString* rate;
    if (host)
        rate = [NSString stringWithFormat:@"采集 %u / 发 %u FPS", c->hz.captured, s.fps];
    else
        rate = [NSString
            stringWithFormat:@"收 %u / 显示 %u FPS · %@", s.fps, c->hz.presented,
                             c->gameMode ? @"游戏"
                                         : (!c->smoothing
                                                ? @"F9 关"
                                                : (c->hz.generated
                                                       ? [NSString stringWithFormat:@"补 %u", c->hz.generated]
                                                       : @"F9 自动"))];
    auto transport = luma::transportLabel(s.transport, s.route);
    NSString* protocol = *transport ? [str(transport) stringByAppendingString:@" · "] : @"";
    NSString* rtt = s.rtt_ms ? [NSString stringWithFormat:@"%u ms RTT", s.rtt_ms] : @"测量 RTT 中";
    return [NSString stringWithFormat:@"%@%u × %u · %@%@ · %@ · %.1f Mbps · %@", protocol, c->width.load(),
                                      c->height.load(),
                                      c->exact              ? @"RGB 原色"
                                      : c->codec == LD_HEVC ? @"HEVC"
                                                            : @"H.264",
                                      c->exact ? @"" : mode, rate, s.kbps / 1000., rtt];
}

#if defined(LUMA_UI_TEST)
static void snapshot(NSView* view, NSString* name) {
    [view displayIfNeeded];
    auto bitmap = [view bitmapImageRepForCachingDisplayInRect:view.bounds];
    [view cacheDisplayInRect:view.bounds toBitmapImageRep:bitmap];
    [[bitmap representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:name
                                                                               atomically:YES];
}
#endif
// Timers, streaming state and callbacks belong to just one direction.
struct LDRoute {
    luma::Connection link;
    std::string endpoint, origin, caption;
    std::shared_ptr<luma::MacClipboard> clipboard;
    NSTimer* timer = nil;
    id<NSObject> activity = nil;
    luma::Clock::time_point started{}, lastStats{}, rejoined{};
    unsigned features = 0, remotePlatform = 0;
    bool live = false, enrolled = false, trustFailed = false, clipboardBusy = false, recovering = false;
};

@interface LDApplication : NSApplication
@end
@implementation LDApplication
- (void)sendEvent:(NSEvent*)event {
    // Only inspect events dispatched to our own windows. Incoming remote
    // input must not approve grants or drive a second desktop.
    if (luma::fromRemote(event)) {
        id owner = self.delegate;
        if ([owner respondsToSelector:@selector(handleSharedEvent:)])
            [(id<LDSharedEvents>)owner handleSharedEvent:event];
        return;
    }
    [super sendEvent:event];
}
@end

#include "viewer-bar.hpp"
@interface App : NSObject <NSApplicationDelegate, NSWindowDelegate, NSComboBoxDelegate, LumaStatusActions,
                           LDSharedEvents, LDViewerWindowActions>
- (void)minimizeViewer:(id)sender;
- (void)disconnect:(id)sender;
- (void)stopSharing:(id)sender;
@end
[[maybe_unused]] static OSStatus stopKey(EventHandlerCallRef, EventRef event, void* arg) {
    EventHotKeyID key{};
    if (GetEventParameter(event, kEventParamDirectObject, typeEventHotKeyID, nullptr, sizeof key, nullptr,
                          &key) != noErr ||
        key.signature != 0x4c554d41 || key.id != 901)
        return eventNotHandledErr;
    App* app = (__bridge App*)arg;
    [app stopSharing:nil];
    return noErr;
}
@implementation App {
    NSWindow* _home;
    LDViewerWindow* _player;
    LDDisplayTabs* _viewerTabs;
    LDDisplayList _screens;
    unsigned _viewerEdge;
    LDHome* _dashboard;
    std::shared_ptr<luma::LanPicker> _finder;
    std::vector<std::string> _recent;
    NSTimer* _browseTimer;
    BOOL _browsing;
    NSSwitch *_clipboardOption, *_filesOption;
    NSTextField* _networkHint;
    LDTransfers* _fileView;
    NSPanel* _transferWindow;
    NSPanel* _imeNotice;
    NSUInteger _imeTicket;
    NSComboBox* _peer;
    NSTextField *_code, *_status, *_pin, *_stats, *_mode, *_reconnect;
    NSPopUpButton *_addresses, *_method, *_devices;
    NSButton *_request, *_unattended, *_confirm, *_personal;
    NSButton* _loginItem;
    NSPopUpButton* _bindingPicker;
    NSTextField *_loginHint, *_accessPolicy, *_personalHint, *_trustHint, *_bindingHint;
    std::unique_ptr<luma::ui::AccessForm> _accessForm;
    NSTextField *_firstPassword, *_secondPassword;
    Action *_access, *_removeDevice, *_soundButton;
    Action *_more, *_nativeButton, *_fileButton, *_imeButton, *_fullButton, *_closeButton;
    BOOL _immersive, _homeHidden, _viewerHidden, _applicationHidden, _editingSearch;
    struct {
        __weak NSControl* control = nil;
        std::weak_ptr<luma::Link> session;
        std::string ip;
        double time = 0;
        bool drag = false, direct = false;
        NSPoint anchor{};
    } _homePress;
    double _lastWheel;
    LumaStatusItem* _tray;
    std::unique_ptr<luma::updates::Client> _updater;
    NSPanel* _updatePanel;
    NSTextField *_updateHeading, *_updateDetail;
    Action* _upgrade;
    NSButton* _updateAutomatic;
    NSMenuItem* _updateMenu;
    NSTimer* _updateTimer;
    BOOL _installRequested;
    std::weak_ptr<luma::Link> _parkRequest;
    BOOL _restoreOnDisconnect, _hideAfterHomeExit;
    Action *_minimizeButton, *_viewerHome;
    NSTimer *_retry, *_permissionCheck;
    NSUInteger _startGeneration;
    uint64_t _draftVersion;
    BOOL _terminating;
    BOOL _ready, _locked, _filesForHost;
    LDRoute _sharing, _viewing;
    luma::Vault _vault, _draft;
    std::unique_ptr<luma::AudioOutput> _speaker;
    NSButton* _viewOnly;
    NSButton* _visible;
    Action* _find;
    Action* _restoreAuto;
    luma::LanSignal _beacon;
    std::string _bindKey, _listenIP;
    unsigned _listenFlags;
    NSString* _listenSource;
    BOOL _pendingRebind;
    std::vector<luma::ShareChoice> _shareChoices;
    luma::Clock::time_point _checkBind;
    Action *_connect, *_host, *_settings, *_copyPin, *_mouse;
    NSString *_target, *_secret;
    LDCanvas* _canvas;
    LDDesktop* _desktop;
    NSAlert* _consent;
    luma::Clock::time_point _speakerCheck, _messageUntil;
    BOOL _readOnlyViewer;
    EventHotKeyRef _stopKey;
    EventHandlerRef _stopHandler;
}
#include "update-ui.hpp"
- (void)menus {
    auto menu = [NSMenu new];
    NSApp.mainMenu = menu;
    auto appItem = [menu addItemWithTitle:@"Luma Direct" action:nil keyEquivalent:@""];
    appItem.submenu = [NSMenu new];
    [appItem.submenu addItemWithTitle:@"关于 Luma Direct"
                               action:@selector(orderFrontStandardAboutPanel:)
                        keyEquivalent:@""];
    _updateMenu = [appItem.submenu addItemWithTitle:@"检查更新…" action:@selector(updates:) keyEquivalent:@""];
    _updateMenu.target = self;
    [appItem.submenu addItemWithTitle:@"浏览器访问…" action:@selector(web:) keyEquivalent:@""].target = self;
    [appItem.submenu addItemWithTitle:@"性能与键鼠…" action:@selector(settings:) keyEquivalent:@","].target =
        self;
    [appItem.submenu addItem:NSMenuItem.separatorItem];
    [appItem.submenu addItemWithTitle:@"隐藏 Luma Direct" action:@selector(hide:) keyEquivalent:@"h"];
    [appItem.submenu addItemWithTitle:@"退出 Luma Direct" action:@selector(terminate:) keyEquivalent:@"q"];
    auto session = [menu addItemWithTitle:@"远程桌面" action:nil keyEquivalent:@""];
    session.submenu = [[NSMenu alloc] initWithTitle:@"远程桌面"];
    auto add = ^(NSString* name, SEL action) {
      auto item = [session.submenu addItemWithTitle:name action:action keyEquivalent:@""];
      item.target = self;
      return item;
    };
    add(@"文件与剪贴板…", @selector(files:));
    auto accept = add(@"收发旧版文件邀请", @selector(acceptFile:));
    auto cancel = add(@"取消文件传输", @selector(cancelFile:));
    accept.keyEquivalent = cancel.keyEquivalent = [NSString stringWithFormat:@"%C", (unichar)NSF5FunctionKey];
    accept.keyEquivalentModifierMask = 0;
    cancel.keyEquivalentModifierMask = NSEventModifierFlagShift;
    [session.submenu addItem:NSMenuItem.separatorItem];
    add(@"原始像素，沿边缘平移 (F6)", @selector(nativePixels:));
    add(@"切换远端输入法 (F7)", @selector(switchInput:));
    add(@"切换远端应用", @selector(switchApplication:));
    add(@"游戏鼠标与原始按键 (F8)", @selector(mouse:));
    add(@"运动补帧 (F9)", @selector(smooth:));
    add(@"静音 (F10)", @selector(mute:));
    add(@"全屏 (F11)", @selector(full:));
    [session.submenu addItem:NSMenuItem.separatorItem];
    add(@"连接性能…", @selector(details:));
    add(@"断开远程桌面", @selector(disconnect:));
    add(@"停止共享本机", @selector(stopSharing:));
    auto edit = [menu addItemWithTitle:@"编辑" action:nil keyEquivalent:@""];
    edit.submenu = [[NSMenu alloc] initWithTitle:@"编辑"];
    [edit.submenu addItemWithTitle:@"剪切" action:@selector(cut:) keyEquivalent:@"x"];
    [edit.submenu addItemWithTitle:@"复制" action:@selector(copy:) keyEquivalent:@"c"];
    [edit.submenu addItemWithTitle:@"粘贴" action:@selector(paste:) keyEquivalent:@"v"];
    [edit.submenu addItemWithTitle:@"全选" action:@selector(selectAll:) keyEquivalent:@"a"];
    auto win = [menu addItemWithTitle:@"窗口" action:nil keyEquivalent:@""];
    win.submenu = [[NSMenu alloc] initWithTitle:@"窗口"];
    [win.submenu addItemWithTitle:@"设备主页" action:@selector(showHome:) keyEquivalent:@""].target = self;
    [win.submenu addItemWithTitle:@"远程画面" action:@selector(showViewer:) keyEquivalent:@""].target = self;
    [win.submenu addItemWithTitle:@"最小化" action:@selector(performMiniaturize:) keyEquivalent:@"m"];
    [win.submenu addItemWithTitle:@"关闭" action:@selector(performClose:) keyEquivalent:@"w"];
}
- (BOOL)validateMenuItem:(NSMenuItem*)item {
    auto action = item.action;
    if (!_home)
        return action == @selector(terminate:);
    if (action == @selector(showHome:))
        return YES;
    if (action == @selector(updates:))
        return _updater && !_home.attachedSheet;
    if (action == @selector(showViewer:))
        return _player != nil;
    if (action == @selector(stopSharing:))
        return bool(_sharing.link) || _retry;
    if (action == @selector(web:))
        return !_home.attachedSheet && _dashboard.web.enabled;
    if (action == @selector(files:))
        return !_home.attachedSheet && !_consent && (NSApp.keyWindow != _player || !_readOnlyViewer);
    if (action == @selector(acceptFile:) || action == @selector(cancelFile:)) {
        // LDCanvas handles F5 while the remote desktop has keyboard focus.
        if (!(_transferWindow && NSApp.keyWindow == _transferWindow) &&
            !(_sharing.live && NSApp.keyWindow == _home))
            return NO;
        auto data = [self transferDataForHost:NSApp.keyWindow == _home || _filesForHost];
        return action == @selector(acceptFile:) ? data.canAct() : data.canCancel();
    }
    if (action == @selector(disconnect:))
        return bool(_viewing.link);
    if (action == @selector(details:))
        return (_sharing.live || _viewing.live) && !_home.attachedSheet && !_player.attachedSheet;
    if (action == @selector(settings:))
        return !_home.attachedSheet && _settings.enabled;
    if (!_player || !_viewing.live || !_viewing.link)
        return NO;
    if (action == @selector(selectRemoteDisplay:))
        return !_screens.pending;
    if (action == @selector(mouse:))
        item.state = _canvas.relative;
    if (action == @selector(mouse:) || action == @selector(switchInput:) ||
        action == @selector(switchApplication:))
        return !_readOnlyViewer;
    if (action == @selector(nativePixels:))
        item.state = _canvas.nativePixels;
    if (action == @selector(smooth:))
        item.state = _viewing.link->smoothing.load();
    if (action == @selector(mute:)) {
        item.state = _viewing.link->muted.load();
        return _viewing.features & LD_AUDIO ? YES : NO;
    }
    if (action == @selector(full:))
        item.state = _immersive;
    return YES;
}
- (void)applicationDidFinishLaunching:(NSNotification*)note {
    [NSNotificationCenter.defaultCenter addObserver:self
                                           selector:@selector(inputSourceResult:)
                                               name:luma::ime::resultNotification()
                                             object:nil];
    [prefs() registerDefaults:@{
        @"profile" : @0,
        @"adaptive" : @YES,
        @"mapping" : @YES,
        @"sound" : @YES,
        @"lan" : @YES,
        @"autoDiscover" : @YES,
        @"smoothing" : @YES,
        @"desktopColor" : @YES,
        @"automaticUpdates" : @YES,
        @"recent" : @[]
    }];
    NSApp.appearance = [NSAppearance appearanceNamed:NSAppearanceNameAqua];
    [self menus];
    _tray = [[LumaStatusItem alloc] initWithOwner:self];
#if defined(LUMA_UI_TEST)
    _vault.reset(ld_vault_open(nullptr, 0));
    [self finishLaunch];
#else
    // Keychain can wait for a local decision after signing changes. Keep
    // AppKit responsive, and never start a listener with a provisional vault.
    [_tray waitingForVault];
    _target = [prefs() stringForKey:@"peerFilter"];
    __weak App* weakOwner = self;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
      @autoreleasepool {
          auto result = std::make_shared<luma::Vault>(luma::readVault());
          dispatch_async(dispatch_get_main_queue(), ^{
            App* app = weakOwner;
            if (!app || app->_terminating)
                return;
            app->_vault = std::move(*result);
            [app finishLaunch];
          });
      }
    });
#endif
}
- (void)finishLaunch {
    auto visible = NSScreen.mainScreen.visibleFrame;
    NSRect size = NSMakeRect(0, 0, std::clamp(NSWidth(visible) * .89, 860., 1120.),
                             std::clamp(NSHeight(visible) - 71, 540., 724.));
    _home = [[NSWindow alloc] initWithContentRect:size
                                        styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                                                  NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable
                                          backing:NSBackingStoreBuffered
                                            defer:NO];
    _home.releasedWhenClosed = NO;
    _home.contentMinSize = NSMakeSize(860, 540);
    _home.delegate = self;
    _home.title = @"Luma Direct";
    _home.titlebarAppearsTransparent = YES;
    _home.titleVisibility = NSWindowTitleHidden;
    _home.backgroundColor = hex(0xfafafa);
    auto root = [[LDHome alloc] initWithFrame:_home.contentView.bounds owner:self];
    _dashboard = root;
    _home.contentView = root;
    _peer = root.peer;
    _peer.delegate = self;
    _code = root.code;
    _status = root.status;
    _pin = root.pin;
    _mode = root.mode;
    _addresses = root.addresses;
    _addresses.target = self;
    _addresses.action = @selector(selectNetwork:);
    _method = root.method;
    _request = root.request;
    _request.enabled = bool(_vault);
    _visible = root.visible;
    _viewOnly = root.viewOnly;
    _connect = root.connect;
    _host = root.host;
    _access = root.access;
    _settings = root.settings;
    _copyPin = root.pinCopy;
    _restoreAuto = root.restoreAuto;
    _find = root.find;
    _browsing = [prefs() boolForKey:@"autoDiscover"];
    [self updateRecent:[prefs() arrayForKey:@"recent"]];
    [self refresh:nil];
#if !defined(LUMA_UI_TEST) && !defined(LUMA_VAULT_TEST)
    luma::resumeClipboardCache();
    if (!getenv("LUMA_TEST_OFFLINE")) {
        _updater = std::make_unique<luma::updates::Client>(LD_MAC, luma::updates::fetchMac, luma::updates::stageMac);
        [self scheduleUpdate:15];
    }
    __weak App* owner = self;
    [NSTimer scheduledTimerWithTimeInterval:3
                                    repeats:YES
                                      block:^(NSTimer* timer) {
                                        App* app = owner;
                                        if (!app) {
                                            [timer invalidate];
                                            return;
                                        }
                                        if (ld_file_cache_watching()) {
                                            NSInteger stamp = NSPasteboard.generalPasteboard.changeCount;
                                            if (stamp > 0)
                                                ld_file_cache_idle(static_cast<uint64_t>(stamp));
                                        }
                                        if (!app->_sharing.link && !app->_home.attachedSheet &&
                                            app->_home.visible && !app->_home.miniaturized)
                                            [app refresh:nil];
                                      }];
#endif
    [self mode];
    [_home center];
#if !defined(LUMA_UI_TEST)
    [_home makeKeyAndOrderFront:nil];
    [_home makeFirstResponder:_peer];
#endif
#if defined(LUMA_UI_TEST)
    [_home setContentSize:NSMakeSize(1120, 724)];
    if (_browsing)
        [self browse:nil];
    snapshot(root, @"target/mac-empty.png");
    if (!_browsing)
        [self browse:nil];
    snapshot(root, @"target/mac-ui.png");
    {
        [self buildUpdatePanel];
        luma::updates::Snapshot demo{};
        demo.phase = luma::updates::Phase::Available;
        demo.info.size = 16400000;
        strcpy(demo.info.version, "0.4.18");
        const auto text = luma::updates::describe(demo, false);
        _updateHeading.stringValue = str(text.title);
        _updateDetail.stringValue = str(text.detail);
        _upgrade.title = str(text.action);
        snapshot(_updatePanel.contentView, @"target/mac-update.png");
        _updatePanel = nil;
    }
    if (_finder && !_finder->rows.empty()) {
        [root filter:root.tabs[NSInteger(luma::ui::Filter::Online)]];
        snapshot(root, @"target/mac-online.png");
        [root resetSearch:nil];
        auto preview = _finder->rows;
        preview[0].authenticated = true;
        [root reload:preview
              recent:_recent
               trust:std::vector<std::string>{preview.front().ip, "100.90.12.35", "10.4.10.11:49327"}];
        snapshot(root, @"target/mac-trusted.png");
        luma::LanItem checking;
        checking.ip = "10.4.10.11";
        checking.label = "旅行电脑";
        checking.provider = "Tailscale";
        checking.overlay = checking.checking = true;
        preview.push_back(checking);
        [root reload:preview recent:_recent trust:std::vector<std::string>{preview.front().ip}];
        snapshot(root, @"target/mac-service-status.png");
        [self reloadDevices];
    }
    [_home setContentSize:NSMakeSize(860, 540)];
    snapshot(root, @"target/mac-narrow.png");
    [_home setContentSize:NSMakeSize(1280, 1024)];
    snapshot(root, @"target/mac-wide.png");
    [_home setContentSize:NSMakeSize(1120, 724)];

    [self files:nil];
    [self web:nil];
    [self access:nil];
    [self settings:nil];
    [self nearby:nil];
    if (_finder && !_finder->rows.empty()) {
        // Preview synthetic device states without starting a service or
        // presenting real credentials, screen content or remote input.
        [self chooseDevice:_finder->rows.back()];
        [root.method.menu update];
        [root.method.menu performActionForItemAtIndex:LD_PASSWORD];
        snapshot(root, @"target/mac-vpn.png");
        [_home setContentSize:NSMakeSize(860, 540)];
        snapshot(root, @"target/mac-vpn-narrow.png");
        [_home setContentSize:NSMakeSize(1120, 724)];
        _vault.reset();
        [self changeMethod:nil];
        [self message:@"钥匙串不可用。仍可用固定密码或配对码连接。" error:NO];
        snapshot(root, @"target/mac-vault-unavailable.png");
        _vault.reset(ld_vault_open(nullptr, 0));
        [self changeMethod:nil];
        _host.title = @"停止共享";
        _host.bg = 0xad463b;
        _addresses.enabled = _visible.enabled = _viewOnly.enabled = NO;
        _pin.stringValue = @"控制中";
        _mode.stringValue = @"正在共享本机   /   UDP   /   ⌃ ⇧ F9 停止共享";
        _access.enabled = _settings.enabled = root.web.enabled = YES;
        [root setIncoming:std::string("192.168.1.36 · 局域网 · UDP / QUIC") outgoing:std::string{}];
        [root reload:_finder->rows recent:_recent trust:std::vector<std::string>{}];
        [root syncConnecting:NO hosting:YES live:YES discovering:YES];
        root.feedback.stringValue = @"对端解码 60 FPS · 显示 60 FPS";
        [self message:@"正在共享 · UDP · 1920 × 1080 · H.264 硬件 · 采集 60 / 发 60 FPS" error:NO];
        snapshot(root, @"target/mac-sharing.png");
        _peer.enabled = NO;
        _connect.title = @"断开连接";
        _connect.bg = 0xad463b;
        [root setIncoming:std::string("192.168.1.36 · 局域网 · UDP / QUIC")
                 outgoing:std::string("100.90.12.35")];
        [root reload:_finder->rows recent:_recent trust:std::vector<std::string>{}];
        [root syncConnecting:YES hosting:YES live:YES discovering:YES];
        root.outbound.stringValue = @"远程桌面已连接 · 显示 60 FPS · 7 ms RTT";
        root.showViewer.enabled = YES;
        snapshot(root, @"target/mac-duplex.png");
        [_home setContentSize:NSMakeSize(860, 540)];
        snapshot(root, @"target/mac-duplex-narrow.png");
        // The in-session sidebar can be rendered without a transport or live vault.
        LDSessionPane* performance = [[LDSessionPane alloc] initWithPage:HostPage::Performance
                                                                 session:_sharing.link
                                                                   owner:self];
        performance.summaryLine.stringValue =
            @"UDP  ·  1920 × 1080  ·  H.264 硬件  ·  采集 60 / 发 60 FPS  ·  32.1 Mbps  ·  7 ms RTT";
        [root showSessionPane:performance selection:root.settings];
        snapshot(root, @"target/mac-session-settings-narrow.png");
        [_home setContentSize:NSMakeSize(1120, 724)];
        snapshot(root, @"target/mac-session-settings.png");
        LDSessionPane* web = [[LDSessionPane alloc] initWithPage:HostPage::Web
                                                         session:_sharing.link
                                                           owner:self];
        [web showLinks:std::vector<luma::WebRow> {
            {"家庭平板", true, true}, {"办公电脑", true, false}, {
                "旅行笔记本", false, true
            }
        }
                origin:@"https://192.168.1.36:49329"
                status:@"共享中  ·  同一时间仅接入一个控制端"];
        [root showSessionPane:web selection:root.web];
        snapshot(root, @"target/mac-session-web.png");
        [self openSessionPage:HostPage::Access selection:root.access];
        snapshot(root, @"target/mac-session-access.png");
        [self openSessionPage:HostPage::Files selection:root.files];
        snapshot(root, @"target/mac-session-files.png");
        [self closeSessionPage];
        snapshot(root, @"target/mac-session-return.png");
        LDDisplayList list{
            .count = 2, .active = 11, .displays = {{11, 2560, 1440, LD_DISPLAY_MAIN}, {12, 1920, 1080, 0}}};
        auto bar = [[LDViewerBar alloc] initWithOwner:self];
        [root addSubview:bar];
        [bar.displays arrange:list width:520];
        [bar placeIn:root.bounds];
        bar.hidden = NO;
        snapshot(bar, @"target/mac-display-tabs.png");
        [bar removeFromSuperview];
    }
    [NSApp terminate:nil];
#else
#if !defined(LUMA_VAULT_TEST)
    [NSApp activateIgnoringOtherApps:YES];
#endif
    if (!_vault)
        [self message:@"无法读取钥匙串。无人值守已暂停，仍可使用临时配对码。" error:YES];
    else if (luma::enabled(_vault))
        [self resumeIfPermitted];
#endif
}
- (void)updateRecent:(NSArray<NSString*>*)addresses {
    std::vector<std::string> next;
    for (NSString* address in addresses)
        if ([address isKindOfClass:NSString.class] && address.length)
            next.emplace_back(address.UTF8String ?: "");
    if (next == _recent)
        return;
    _recent = std::move(next);
    if (_finder) {
        _finder->watchRecent(_recent);
        _finder->refresh();
    }
}
- (void)reloadDevices {
    static const std::vector<luma::LanItem> empty;
    [_dashboard setIncoming:_sharing.endpoint outgoing:_viewing.endpoint];
    [_dashboard reload:_finder ? _finder->rows : empty recent:_recent trust:luma::trustedPeers(_vault)];
}
- (void)syncHome {
    const BOOL sharing = bool(_sharing.link) || _retry != nil;
    const BOOL connecting = bool(_viewing.link);
#if !defined(LUMA_VAULT_TEST) && !defined(LUMA_UI_TEST)
    if (!_terminating && !_tray.available) {
        [_tray invalidate];
        _tray = [[LumaStatusItem alloc] initWithOwner:self];
    }
#endif
    [_tray updateHosting:bool(_sharing.link)
                    live:_sharing.live
               connected:_viewing.live
              connecting:connecting && !_viewing.live
                  paused:_retry != nil
                   ready:_ready];
#if !defined(LUMA_VAULT_TEST) && !defined(LUMA_UI_TEST)
    if (!_terminating)
        NSApp.dockTile.badgeLabel = _tray.badge;
#endif
    [self refresh:nil];
    _addresses.enabled = _visible.enabled = _viewOnly.enabled = !sharing;
    _peer.enabled = !connecting;
    [self refreshAuthentication];
    _dashboard.showViewer.enabled = _viewing.live;
    _settings.enabled = _access.enabled = _dashboard.web.enabled = [self canManage];
    _dashboard.web.toolTip = @"创建、复制或管理 HTTPS 链接，保持本机共享运行。";
    _access.toolTip = @"管理密码、信任设备和自动启动";
    _settings.toolTip = @"连接设置、画质、帧率与快捷键";
    _restoreAuto.hidden = connecting || !networkFlags();
    if (_browsing && !_applicationHidden && !_homeHidden && !_home.miniaturized) {
        if (!_finder) {
            _finder = std::make_shared<luma::LanPicker>();
            _finder->watchRecent(_recent);
            _finder->watchKnown(_vault.get());
            _finder->refresh();
            __weak App* weak = self;
            _browseTimer =
                [NSTimer scheduledTimerWithTimeInterval:.7
                                                repeats:YES
                                                  block:^(NSTimer* timer) {
                                                    App* owner = weak;
                                                    if (!owner) {
                                                        [timer invalidate];
                                                        return;
                                                    }
                                                    if (owner->_finder && !owner->_home.attachedSheet &&
                                                        owner->_finder->refresh())
                                                        [owner reloadDevices];
                                                  }];
        }
    } else {
        [_browseTimer invalidate];
        _browseTimer = nil;
        _finder.reset();
    }
    if (_finder)
        _finder->watchKnown(_vault.get());
    [_dashboard syncConnecting:connecting hosting:sharing live:_sharing.live discovering:bool(_finder)];
    [self refreshFiles];
    [self reloadDevices];
}
- (void)browse:(id)sender {
    if (_home.attachedSheet)
        return;
    _browsing = !_browsing;
    if (_browsing)
        [_dashboard resetSearch:nil];
    [self syncHome];
    [self message:!_browsing ? @"已停止查找。仍可从最近连接或已信任记录选择设备。"
                  : _finder && _finder->valid()
                      ? @"绿点表示 Luma Direct 共享服务已响应。未响应的设备也可选择地址直连。"
                      : @"无法启动设备查找。可直接输入对方 IP。"
            error:_browsing && _finder && !_finder->valid()];
}
- (void)autoDiscover:(id)sender {
    if (_home.attachedSheet)
        return;
    _browsing = _dashboard.automatic.state != 0;
    [prefs() setBool:_browsing forKey:@"autoDiscover"];
    if (_browsing)
        [_dashboard resetSearch:nil];
    [self syncHome];
    [self message:_browsing ? @"下次打开设备主页时将自动查找局域网与 VPN 设备。"
                            : @"已关闭自动查找，仍可手动查找设备。"
            error:NO];
}
- (void)copyDevice:(Action*)sender {
    auto item = [_dashboard displayedDevice:sender.tag].source;
    if (item.ip.empty())
        return;
    copyText(str(item.ip));
    [self message:@"设备地址已复制" error:NO];
}
- (void)controlTextDidChange:(NSNotification*)notification {
    if (notification.object == _peer && !_viewing.link) {
        _dashboard.previewDevice = nil;
        _code.stringValue = @"";
    }
}
- (void)comboBoxSelectionDidChange:(NSNotification*)notification {
    [self controlTextDidChange:notification];
}
- (void)chooseDevice:(const luma::LanItem&)server {
    if (_viewing.link || server.ip.empty())
        return;
    auto peers = luma::trustedPeers(_vault);
    auto saved = std::find_if(peers.begin(), peers.end(),
                              [&](const auto& address) { return luma::endpointKey(address) == server.ip; });
    const bool trusted = saved != peers.end();
    _dashboard.previewDevice = nil;
    _peer.stringValue = str(trusted ? *saved : server.ip);
    NSInteger m = _method.indexOfSelectedItem;
    [_method selectItemAtIndex:trusted ? LD_TRUSTED : (m == LD_TRUSTED ? LD_PIN : m)];
    [self changeMethod:_method];
    _dashboard.needsLayout = YES;
    const luma::ui::Device device{server, trusted};
    NSString* hint = !device.live()                ? @"仍可尝试连接，请确认对方已开启共享。"
                     : server.viewOnly             ? @"对方仅允许查看屏幕。"
                     : networkFlags() == LD_TCP_ONLY ? @"本次将使用 TCP。"
                     : trusted                     ? @"将使用已保存的凭据验证设备。"
                                                   : @"请输入配对码或选择固定密码。";
    [self message:[NSString stringWithFormat:@"%@ · %@", str(device.status()), hint] error:NO];
}
- (void)selectDevice:(Action*)sender {
    if (_viewing.link || _home.attachedSheet)
        return;
    const auto shown = [_dashboard displayedDevice:sender.tag];
    if (shown.source.ip.empty() || shown.connected())
        return;
    if (_finder && _finder->refresh())
        [self reloadDevices];
    const auto choice = [_dashboard resolveChoice:shown];
    if (choice.source.ip.empty() || choice.connected()) {
        [self message:@"设备地址或身份已变化，请重新选择。" error:YES];
        return;
    }
    [self chooseDevice:choice.source];
    if (choice.trusted && _method.indexOfSelectedItem == LD_TRUSTED &&
        luma::endpointKey(trim(_peer.stringValue).UTF8String ?: "") == choice.source.ip)
        [self connect:nil];
}
#include "home-input.hpp"
- (void)clearInputSourceResult {
    ++_imeTicket;
    [_imeNotice orderOut:nil];
    _imeNotice = nil;
}
- (void)inputSourceResult:(NSNotification*)event {
    if (![self canUseSharedHome] || ![event.object isKindOfClass:NSString.class])
        return;
    NSString* text = @{
        @"changed" : @"已切换输入法",
        @"unchanged" : @"输入法未切换，请先点入远端文本框",
        @"no-alternative" : @"请在 Mac 上添加第二个输入源",
        @"unavailable" : @"暂时无法读取 Mac 的输入源",
        @"rejected" : @"Mac 未允许切换输入法"
    }[event.object];
    if (!text.length)
        return;
    BOOL success = [event.object isEqual:@"changed"];
    [self message:text error:!success];
#if !defined(LUMA_VAULT_TEST) && !defined(LUMA_UI_TEST)
    // Visible in the stream even when the dashboard is parked. Do not
    // activate Luma, move focus or intercept clicks while the user types.
    [self clearInputSourceResult];
    auto screen = NSScreen.screens.firstObject;
    if (!screen || _applicationHidden)
        return;
    NSRect area = screen.visibleFrame;
    CGFloat w = success ? 168 : 322;
    NSRect bounds = NSMakeRect(round(NSMidX(area) - w / 2), NSMinY(area) + 57, w, 44);
    _imeNotice =
        [[NSPanel alloc] initWithContentRect:bounds
                                   styleMask:NSWindowStyleMaskBorderless | NSWindowStyleMaskNonactivatingPanel
                                     backing:NSBackingStoreBuffered
                                       defer:NO];
    _imeNotice.opaque = NO;
    _imeNotice.backgroundColor = NSColor.clearColor;
    _imeNotice.ignoresMouseEvents = YES;
    _imeNotice.hidesOnDeactivate = NO;
    _imeNotice.level = NSFloatingWindowLevel;
    _imeNotice.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces |
                                    NSWindowCollectionBehaviorFullScreenAuxiliary |
                                    NSWindowCollectionBehaviorIgnoresCycle;
    auto body = box(_imeNotice.contentView, _imeNotice.contentView.bounds, 0x18181b, 12);
    mark(body, NSMakeRect(13, 10, 26, 24), @"keyboard", 17, success ? 0x86efac : 0xfcd34d);
    label(body, NSMakeRect(49, 12, w - 55, 22), text, 14, 0xffffff, NSFontWeightMedium);
    [_imeNotice orderFrontRegardless];
    auto ticket = _imeTicket;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (success ? 1100 : 2700) * NSEC_PER_MSEC),
                   dispatch_get_main_queue(), ^{
                     if (self->_imeTicket == ticket)
                         [self clearInputSourceResult];
                   });
#endif
}
- (void)pausePresentation:(BOOL)paused {
    if (!_canvas || !_viewing.live || _canvas.presentationPaused == paused)
        return;
    _canvas.presentationPaused = paused;
    if (_viewing.activity)
        [NSProcessInfo.processInfo endActivity:_viewing.activity];
    NSActivityOptions options = NSActivityUserInitiatedAllowingIdleSystemSleep;
    if (!paused)
        options |= NSActivityLatencyCritical;
    _viewing.activity = [NSProcessInfo.processInfo beginActivityWithOptions:options
                                                                     reason:@"Luma Direct viewer"];
}
- (void)applicationDidHide:(NSNotification*)notification {
    _applicationHidden = YES;
    [self resetHomeInput];
    [_canvas releaseInput];
    [self pausePresentation:YES];
    [self syncHome];
}
- (void)applicationDidUnhide:(NSNotification*)notification {
    _applicationHidden = NO;
    if (!_viewerHidden && !_player.miniaturized)
        [self pausePresentation:NO];
    [self syncHome];
}
- (void)windowDidMiniaturize:(NSNotification*)n {
    if (n.object == _player) {
        [_canvas releaseInput];
        [self pausePresentation:YES];
    }
    if (n.object == _home) {
        [self resetHomeInput];
        [self syncHome];
    }
}
- (void)windowDidDeminiaturize:(NSNotification*)n {
    if (n.object == _player && !_viewerHidden && !_applicationHidden)
        [self pausePresentation:NO];
    if (n.object == _home)
        [self syncHome];
}
- (void)restoreAuto:(id)sender {
    if (_viewing.link || _home.attachedSheet)
        return;
    saveNetworkFlags(0);
    [self mode];
    [self message:@"已恢复自动选路。优先使用延迟最低的 UDP，必要时使用 TCP 或已有组网中继。" error:NO];
}
- (void)mode {
    if (!_sharing.live) {
        NSInteger p = std::clamp<NSInteger>([prefs() integerForKey:@"profile"], 0, 6);
        auto cfg = luma::profiles[p];
        auto policy = networkFlags();
        _mode.stringValue = [NSString
            stringWithFormat:@"控制端 · %@   /   %up  ·  %u FPS   /   %@",
                             str(luma::networkMode(policy).title),
                             (unsigned)(cfg.maxEdge * 9 / 16), cfg.fps,
                             @[ @"自动编码", @"H.264",
                                @"HEVC" ][std::clamp<NSInteger>([prefs() integerForKey:@"codec"], 0, 2)]];
        if ([prefs() boolForKey:@"sound"])
            _mode.stringValue = [_mode.stringValue stringByAppendingString:@"   /   声音"];
        if ([prefs() boolForKey:@"clipboard"] && !_viewOnly.state)
            _mode.stringValue = [_mode.stringValue
                stringByAppendingString:[prefs() boolForKey:@"fileTransfer"] ? @"   /   剪贴板与文件"
                                                                             : @"   /   剪贴板"];
        if (luma::desktopColorRequested(cfg, [prefs() boolForKey:@"desktopColor"], policy == LD_TCP_ONLY))
            _mode.stringValue = [_mode.stringValue stringByAppendingString:@"   /   原色增强"];
    }
    _access.title =
        luma::enabled(_vault)
            ? (ld_vault_flags(_vault.get()) == LD_ACCESS_PERSONAL ? @"个人电脑 · 开" : @"无人值守 · 开")
            : @"访问管理";
    _access.fg = luma::enabled(_vault) ? 0x15803d : 0x52525b;
    [self syncHome];
}
- (void)lanChanged:(id)sender {
    [prefs() setBool:_visible.state != 0 forKey:@"lan"];
    [self message:_visible.state ? @"共享等待时，同一局域网的设备可看到本机临时编号。连接仍需身份验证。"
                                 : @"已关闭局域网可见，对方仍可填写 IP 连接"
            error:NO];
}
- (void)nearby:(id)sender {
    if (_home.attachedSheet)
        return;
    _browsing = YES;
    [_dashboard resetSearch:nil];
    [self syncHome];
    [_home makeFirstResponder:_dashboard.search];
    const BOOL found = _finder && _finder->valid();
    [self message:found ? @"绿点表示共享服务已响应。可在「在线」中筛选，或从全部设备选择地址直连。"
                        : @"无法启动设备查找。可直接输入对方 IP。"
            error:!found];
#if defined(LUMA_UI_TEST)
    snapshot(_dashboard, @"target/mac-nearby.png");
#endif
}
- (void)viewOnlyChanged:(id)sender {
    [prefs() setBool:_viewOnly.state != 0 forKey:@"viewOnly"];
    [self mode];
}
- (void)refreshAuthentication {
    BOOL free = !_viewing.link;
    BOOL trusted = _method.indexOfSelectedItem == LD_TRUSTED;
    _dashboard.validation.selectedSegment = _method.indexOfSelectedItem;
    _method.enabled = _dashboard.validation.enabled = free;
    _code.enabled = free && !trusted;
    _request.enabled = _code.enabled && bool(_vault);
    _dashboard.methodNote.textColor = hex(0x92400e);
    if (!_vault) {
        _request.state = NSControlStateValueOff;
        _dashboard.methodNote.stringValue =
            trusted ? @"钥匙串不可用，请改用临时配对码或固定密码" : @"钥匙串不可用，无法保存信任";
        _dashboard.methodNote.toolTip = @"仍可用密码或配对码连接。解锁钥匙串后，请重新打开访问管理。";
    } else if (trusted) {
        const bool havePeers = !luma::trustedPeers(_vault).empty();
        _dashboard.methodNote.textColor = hex(havePeers ? 0x15803d : 0x92400e);
        _dashboard.methodNote.stringValue = havePeers ? @"使用已保存的设备凭据验证身份"
                                                      : @"暂无信任记录，请先用固定密码并勾选「记住这台设备」";
        _dashboard.methodNote.toolTip = _dashboard.methodNote.stringValue;
    }
    _dashboard.needsLayout = YES;
}
- (void)changeMethod:(id)sender {
    if (sender)
        _code.stringValue = @"";
    bool trusted = _method.indexOfSelectedItem == LD_TRUSTED;
    auto before = _peer.stringValue;
    [_peer removeAllItems];
    if (trusted) {
        for (const auto& peer : luma::trustedPeers(_vault))
            [_peer addItemWithObjectValue:str(peer)];
        if (!before.length && _peer.numberOfItems == 1)
            before = [_peer itemObjectValueAtIndex:0];
    } else
        for (const auto& address : _recent)
            [_peer addItemWithObjectValue:str(address)];
    _peer.stringValue = before ?: @"";
    _code.placeholderString = trusted                                      ? @"使用本机保存的设备凭据"
                              : _method.indexOfSelectedItem == LD_PASSWORD ? @"6 至 128 个字符"
                                                                           : @"8 位数字";
    if (trusted && !_peer.numberOfItems)
        _code.placeholderString = @"尚未授权，请先请求信任";
    [self refreshAuthentication];
    bool saveDevice = _method.indexOfSelectedItem == LD_PASSWORD && bool(_vault);
    _request.title = trusted ? @"已授权设备免密直连" : saveDevice ? @"记住这台设备" : @"请求对方信任本机";
    if (trusted || sender || !_vault)
        _request.state = saveDevice ? NSControlStateValueOn : NSControlStateValueOff;
    if (sender && !trusted)
        [_home makeFirstResponder:_code];
}
- (void)networkChoice:(id)sender {
    if (_accessForm) {
        _bindingHint.stringValue = str(_accessForm->hint(unsigned(_bindingPicker.indexOfSelectedItem)));
        _bindingPicker.toolTip = _bindingPicker.titleOfSelectedItem;
    }
}
// AppKit can deliver a sheet's completion before clearing attachedSheet.
// Continue only after the owning window actually accepts a new sheet or start.
- (void)afterPanel:(NSWindow*)panel run:(dispatch_block_t)work {
    if (!_home.attachedSheet) {
        work();
        return;
    }
    if (_home.attachedSheet != panel)
        return;
    auto generation = _startGeneration;
    [NSTimer scheduledTimerWithTimeInterval:.035
                                    repeats:YES
                                      block:^(NSTimer* timer) {
                                        if (generation != self->_startGeneration || self->_terminating) {
                                            [timer invalidate];
                                            return;
                                        }
                                        if (self->_home.attachedSheet == panel)
                                            return;
                                        [timer invalidate];
                                        if (!self->_home.attachedSheet)
                                            work();
                                      }];
}
- (NSString*)missingPermission {
#if defined(LUMA_UI_TEST)
    return nil;
#else
    if (![LDDesktop canCapture])
        return @"Privacy_ScreenCapture";
    if (!_viewOnly.state && ![LDDesktop canControl])
        return @"Privacy_Accessibility";
    return nil;
#endif
}
- (void)openPermissionSettings:(NSString*)path {
    // The sheet already asks the user to open Settings. A prompting API
    // here would queue a second macOS dialog even when it returns false.
    if (!path || ![[self missingPermission] isEqualToString:path])
        return;
    NSURL* url = [NSURL URLWithString:[@"x-apple.systempreferences:com.apple.preference.security?"
                                          stringByAppendingString:path]];
    if ([NSWorkspace.sharedWorkspace openURL:url])
        return;
    NSString* hint = [path isEqualToString:@"Privacy_ScreenCapture"]
                         ? @"请手动打开「系统设置 → 隐私与安全性 → 屏幕与系统录音」。"
                         : @"请手动打开「系统设置 → 隐私与安全性 → 辅助功能」。";
    if (_accessForm && _permissionCheck)
        _loginHint.stringValue = hint;
    else
        [self message:hint error:YES];
}
- (void)cancelDraftPermissionCheck {
    [_permissionCheck invalidate];
    _permissionCheck = nil;
}
- (void)observePermission:(NSString*)path editing:(BOOL)editing {
    [self cancelDraftPermissionCheck];
    __weak App* weak = self;
    auto check = [NSTimer
        scheduledTimerWithTimeInterval:.7
                               repeats:YES
                                 block:^(NSTimer* timer) {
                                   App* owner = weak;
                                   if (!owner || owner->_terminating ||
                                       timer != (editing ? owner->_permissionCheck : owner->_retry)) {
                                       [timer invalidate];
                                       return;
                                   }
                                   if (editing && (!owner->_accessForm || !owner->_accessForm->waiting)) {
                                       [owner cancelDraftPermissionCheck];
                                       return;
                                   }
                                   NSWindow* parent = editing ? owner->_unattended.window : owner->_home;
                                   if (parent.attachedSheet ||
                                       [[owner missingPermission] isEqualToString:path])
                                       return;
                                   [timer invalidate];
                                   if (editing) {
                                       owner->_permissionCheck = nil;
                                   } else {
                                       owner->_retry = nil;
                                       owner->_host.title = @"开始共享";
                                       owner->_host.bg = 0x18181b;
                                       [owner syncHome];
                                   }
                                   [owner guideUnattended:editing];
                                 }];
    check.tolerance = .1;
    if (editing) {
        _permissionCheck = check;
        _loginHint.stringValue = @"授权后返回此处，点击「保存」开始共享。";
    } else {
        _retry = check;
        _host.title = @"暂停等待";
        _host.bg = 0xad463b;
        [self message:@"正在等待系统授权。权限就绪后自动开始共享，点「暂停等待」可取消。" error:NO];
        [self syncHome];
    }
    [self openPermissionSettings:path];
}
- (void)guideUnattended:(BOOL)editing {
    if (_terminating || (editing ? (!_accessForm || !_accessForm->waiting)
                                 : (_sharing.link || _retry || !luma::enabled(_vault))))
        return;
    NSWindow* owner = editing ? _unattended.window : _home;
    if (!owner || owner.attachedSheet)
        return;
    NSString* path = [self missingPermission];
    if (!path) {
        if (editing) {
            _loginHint.stringValue = @"权限已就绪，保存后自动开始共享。";
        } else {
            [self share:nil];
        }
        return;
    }
    bool screen = [path isEqualToString:@"Privacy_ScreenCapture"];
    auto alert = [NSAlert new];
    alert.messageText = screen ? @"无人值守需要录屏权限" : @"无人值守需要辅助功能权限";
    NSString* purpose =
        screen ? @"在「隐私与安全性 → 屏幕与系统录音」中允许 Luma Direct 采集主屏幕。"
               : @"在「隐私与安全性 → 辅助功能」中允许 Luma Direct 接收远端键鼠操作。仅查看不需要此权限。";
    purpose = [purpose stringByAppendingString:@"列表中没有此应用时，请点「＋」添加当前安装的 Luma Direct。"];
    alert.informativeText = [purpose
        stringByAppendingString:
            editing ? @"授权后请回到访问管理，填写固定密码并保存。保存前不会启动共享。"
                    : @"设置已保存。权限就绪后会自动开始共享。如果系统要求重启应用，请按系统提示操作。"];
    [alert addButtonWithTitle:@"打开系统设置"];
    [alert addButtonWithTitle:@"取消"];
    auto generation = _startGeneration;
    [alert beginSheetModalForWindow:owner
                  completionHandler:^(NSModalResponse result) {
                    if (self->_terminating || generation != self->_startGeneration ||
                        (editing && (!self->_accessForm || !self->_accessForm->waiting)))
                        return;
                    if (result == NSAlertFirstButtonReturn) {
                        [self observePermission:path editing:editing];
                    } else if (editing) {
                        self->_loginHint.stringValue = @"系统权限未就绪。保存时会再次引导。";
                    } else {
                        [self message:@"无人值守设置已保存，授权已取消。点击「开始共享」可继续。" error:YES];
                    }
                  }];
}
- (void)updateAccess:(id)sender {
    using namespace luma::ui;
    if (!_accessForm)
        return;
    auto& s = *_accessForm;
    bool wasWaiting = s.waiting;
    if (sender == _unattended)
        s.toggle(AccessChange::Waiting, _unattended.state != 0);
    else if (sender == _loginItem)
        s.toggle(AccessChange::Startup, _loginItem.state != 0);
    else if (sender == _personal)
        s.toggle(AccessChange::Personal, _personal.state != 0);
    else if (sender == _confirm)
        s.toggle(AccessChange::Confirm, _confirm.state != 0);
    _unattended.state = s.waiting;
    _loginItem.state = s.startup;
    _loginItem.enabled = s.login != luma::LoginState::Unavailable;
    _personal.state = s.personal;
    _confirm.state = s.confirm && !s.personal;
    _personal.enabled = _firstPassword.enabled = _secondPassword.enabled = s.waiting;
    _personalHint.textColor = _trustHint.textColor = hex(s.waiting ? 0x52525b : 0xa1a1aa);
    _firstPassword.superview.alphaValue = _secondPassword.superview.alphaValue = s.waiting ? 1. : .65;
    _confirm.enabled = s.waiting && !s.personal;
    _accessPolicy.stringValue = !s.waiting   ? @"关闭时每次使用临时配对码都需本机确认。"
                                : s.personal ? @"免确认访问只适合自己的电脑。"
                                : s.confirm  ? @"仅已信任设备免确认，新信任请求需本机同意。"
                                             : @"临时码和新信任请求仍需本机确认。";
    _loginHint.stringValue =
        s.login == luma::LoginState::Unavailable             ? @"登录项不可用，请检查应用安装位置和系统设置。"
        : s.startup && s.login == luma::LoginState::Approval ? @"请在系统设置的「登录项与扩展」中允许启动。"
                                                             : @"初次使用，请按提示授权录屏和键鼠控制。";
    [_devices removeAllItems];
    if (_draft)
        for (unsigned i = 0; i < 32; ++i) {
            auto text = luma::deviceLabel(_draft, i);
            if (text.empty())
                break;
            auto item = [[NSMenuItem alloc] initWithTitle:str(text) action:nil keyEquivalent:@""];
            [_devices.menu addItem:item];
        }
    _devices.enabled = _removeDevice.enabled = _devices.numberOfItems > 0;
    if (!_devices.enabled)
        [_devices addItemWithTitle:@"暂无信任设备"];
    [_devices selectItemAtIndex:0];
    if (!s.waiting)
        [self cancelDraftPermissionCheck];
    else if (!wasWaiting && (sender == _unattended || sender == _loginItem))
        [self guideUnattended:YES];
}
- (void)removeDevice:(id)sender {
    if (_draft && _devices.enabled && _devices.indexOfSelectedItem >= 0) {
        ld_vault_remove(_draft.get(), (unsigned)_devices.indexOfSelectedItem);
        _accessForm->removedDevice = true;
        [self updateAccess:nil];
    }
}
- (void)revealPanelOwner:(NSWindow*)owner {
    if (owner == _home && (_homeHidden || _home.miniaturized || _applicationHidden))
        [self showHome:nil];
    else if (owner && owner == _player && (_viewerHidden || _player.miniaturized || _applicationHidden))
        [self showViewer:nil];
}
- (BOOL)canManage {
    return !_terminating && !_consent;
}
// Rearming a share the user already started is independent of login startup
// and of the outgoing viewer. Do not present a new prompt from a timer.
- (void)resumeWaiting {
    if (_sharing.link || _retry || _terminating)
        return;
    if ([self missingPermission]) {
        [self message:@"共享需要系统授权。点击「开始共享」并按提示操作。" error:YES];
        return;
    }
    [self startWaiting];
}
// Reserve the idle listener before stopping it. A queued LD_LIVE or an
// in-flight login must not lose a race to the UI thread.
- (BOOL)applyPendingRebind {
    if (!_pendingRebind || !_sharing.link || !_ready || _sharing.live || _locked || _consent ||
        !ld_prepare_rebind(_sharing.link->s))
        return NO;
    [self finish:@"正在更新共享设置，临时码将刷新。" error:NO hosting:YES];
    [self resumeWaiting];
    return YES;
}
- (void)reconfigureSharing {
    if (_terminating)
        return;
    if (_retry) {
        // Network and permission retries always read the saved settings.
        // Preserve any remaining cool-down after failed authentications.
        _bindKey = luma::bindingKey();
        return;
    }
    if (!_sharing.link)
        return;
    _pendingRebind = _listenFlags != [self sessionFlags] || _bindKey != luma::bindingKey() ||
                     ![_listenSource isEqualToString:_target ?: @""] ||
                     (!_bindKey.empty() && luma::resolveBinding(_bindKey) != _listenIP);
    if (_pendingRebind && ![self applyPendingRebind])
        [self message:@"共享设置已保存，当前连接结束后自动应用。" error:NO];
}
- (BOOL)refreshAccess {
    if (!_sharing.link || ld_refresh_access(_sharing.link->s, _vault.get()))
        return YES;
    // With a valid host and vault this means the worker has already
    // ended. Let its queued LOCKOUT / END decide the retry interval.
    [self message:@"共享正在结束。下次等待连接时将使用已保存的访问设置。" error:YES];
    return NO;
}
- (BOOL)readAccess {
    if (_vault)
        return YES;
    _vault = luma::readVault();
    if (!_vault) {
        [self message:@"无法读取钥匙串，请先解锁登录钥匙串再重试。仍可用固定密码或配对码连接。" error:YES];
        return NO;
    }
    [self changeMethod:nil];
    [self mode];
    return YES;
}
- (void)web:(id)sender {
    if (_home.attachedSheet || ![self canManage])
        return;
    [self revealPanelOwner:_home];
    if (![self readAccess])
        return;
#if defined(LUMA_UI_TEST)
    luma::Vault sandbox(ld_vault_open(nullptr, 0));
    snapshot([[LDWebPanel alloc] initWithVault:sandbox restricted:NO], @"target/mac-web-empty.png");
    if (ld_web_add(sandbox.get(), "家庭平板", 1) && ld_web_add(sandbox.get(), "办公电脑", 0)) {
        auto panel = [[LDWebPanel alloc] initWithVault:sandbox restricted:NO];
        snapshot(panel, @"target/mac-web.png");
        [panel configureForSharing:YES];
        snapshot(panel, @"target/mac-web-sharing.png");
    }
#else
    auto alert = [NSAlert new];
    BOOL sharing = bool(_sharing.link) || _retry != nil;
    auto generation = _startGeneration;
    alert.messageText = @"浏览器访问";
    alert.informativeText = sharing ? @"管理链接时共享保持运行。仅向可信任的人发送链接。"
                                    : @"请等主页显示正在等待连接后，再打开链接。仅向可信任的人发送链接。";
    auto panel = [[LDWebPanel alloc] initWithVault:_vault restricted:_viewOnly.state != 0];
    [panel configureForSharing:sharing];
    __weak App* weak = self;
    panel.accessChanged = ^BOOL {
      return [weak refreshAccess];
    };
    alert.accessoryView = panel;
    [alert addButtonWithTitle:@"完成"];
    alert.window.initialFirstResponder = panel.nameField;
    [alert
        beginSheetModalForWindow:_home
               completionHandler:^(NSModalResponse) {
                 [self mode];
                 if (panel.startRequested && generation == self->_startGeneration)
                     [self afterPanel:alert.window
                                  run:^{
                                    if (!self->_sharing.link && !self->_retry)
                                        [self share:nil];
                                  }];
               }];
#endif
}
- (void)showAccessSheet:(NSAlert*)alert generation:(NSUInteger)generation {
    [alert
        beginSheetModalForWindow:_home
               completionHandler:^(NSModalResponse result) {
                 using namespace luma::ui;
                 [self cancelDraftPermissionCheck];
                 NSString* pass = self->_firstPassword.stringValue;
                 BOOL match = [pass isEqualToString:self->_secondPassword.stringValue];
                 self->_firstPassword.stringValue = self->_secondPassword.stringValue = @"";
                 if (result != NSAlertFirstButtonReturn) {
                     self->_draft.reset();
                     self->_accessForm.reset();
                     return;
                 }
                 auto& form = *self->_accessForm;
                 BOOL on = form.waiting;
                 // One of the two connections may have enrolled another
                 // device while this sheet was open. Never overwrite it.
                 if (self->_draftVersion != luma::savedVaultVersion) {
                     if (form.removedDevice) {
                         self->_draft.reset();
                         self->_accessForm.reset();
                         [self message:@"设备列表已变更。请重新打开访问管理，核对后再移除设备。" error:YES];
                         return;
                     }
                     self->_draft = luma::copyVault(self->_vault);
                     self->_draftVersion = luma::savedVaultVersion;
                 }
                 auto before = luma::savedVaultVersion;
                 auto previousBinding = form.saved;
                 auto outcome = on && !match ? AccessResult::InvalidPassword
                                             : form.apply(self->_vault, self->_draft, pass.UTF8String,
                                                          unsigned(self->_bindingPicker.indexOfSelectedItem),
                                                          luma::saveBinding);
                 NSString* reason = nil;
                 if (outcome == AccessResult::InvalidPassword)
                     reason = match ? @"请输入 6 至 128 个字符，不能全为空白或含控制字符。"
                                    : @"两次输入的密码不同，请重新输入。";
                 else if (outcome == AccessResult::NetworkFailed)
                     reason = @"共享网卡无法保存，访问设置未变更。请重新选择网卡。";
                 else if (outcome == AccessResult::VaultFailed)
                     reason = @"无法保存到钥匙串，原访问设置仍然有效。请解锁钥匙串后重试。";
                 if (reason) {
                     alert.informativeText = reason;
                     [self message:reason error:YES];
                     [self afterPanel:alert.window
                                  run:^{
                                    if (self->_accessForm && !self->_terminating)
                                        [self showAccessSheet:alert generation:generation];
                                  }];
                     return;
                 }
                 self->_draft.reset();
                 self->_accessForm.reset();
                 if (outcome == AccessResult::RestoreFailed) {
                     [self message:@"访问设置保存失败，原网卡无法恢复。请核对共享网卡后再启动共享。"
                             error:YES];
                     return;
                 }
                 [self refresh:nil];
                 [self mode];
                 [self changeMethod:nil];
                 [self message:on ? @"已开启无人值守" : @"已保存，使用临时配对码连接时需要本机确认" error:NO];
                 if (before != luma::savedVaultVersion)
                     [self refreshAccess];
                 if (previousBinding != luma::bindingKey())
                     [self reconfigureSharing];
                 [self afterPanel:alert.window
                              run:^{
                                if (on && generation == self->_startGeneration && !self->_sharing.link &&
                                    !self->_retry)
                                    [self guideUnattended:NO];
                                if (outcome == AccessResult::LoginPending ||
                                    outcome == AccessResult::LoginFailed) {
                                    auto note = [NSAlert new];
                                    note.messageText = outcome == AccessResult::LoginPending
                                                           ? @"请允许自动启动"
                                                           : @"自动启动设置未生效";
                                    note.informativeText =
                                        outcome == AccessResult::LoginPending
                                            ? @"共享设置已保存。请在「系统设置 → 通用 → "
                                              @"登录项与扩展」允许 Luma Direct 自动启动。"
                                            : @"共享设置已保存，但登录项更改失败。请检查应用安装位置与「"
                                              @"系统设置 → 通用 → 登录项与扩展」。";
                                    [note addButtonWithTitle:@"知道了"];
                                    if (!self->_home.attachedSheet)
                                        [note beginSheetModalForWindow:self->_home completionHandler:nil];
                                    else
                                        [self message:note.informativeText error:YES];
                                }
                              }];
               }];
}
- (void)access:(id)sender {
    if (_home.attachedSheet || ![self canManage])
        return;
    [self revealPanelOwner:_home];
    if (![self readAccess])
        return;
    ++_startGeneration;
    _draftVersion = luma::savedVaultVersion;
    _draft = luma::copyVault(_vault);
    _accessForm = std::make_unique<luma::ui::AccessForm>(_vault, luma::bindingKey());
    auto& form = *_accessForm;
    auto alert = [NSAlert new];
    alert.messageText = @"访问管理";
    alert.informativeText =
        _sharing.link ? @"共享保持运行。密码和信任设置用于后续验证，切换网卡会在当前会话结束后生效。"
                      : @"保存后生效。仅在自己的电脑上开启免确认访问。";
    auto panel = [[Panel alloc] initWithFrame:NSMakeRect(0, 0, 716, 380)];
    panel.fill = hex(0xfafafa);
    auto access = card(panel, NSMakeRect(0, 0, 352, 380));
    auto startup = card(panel, NSMakeRect(364, 0, 352, 210));
    auto trust = card(panel, NSMakeRect(364, 222, 352, 158));
    auto heading = ^(Panel* p, NSString* name, NSString* symbol) {
      mark(p, NSMakeRect(15, 12, 20, 24), symbol, 14);
      label(p, NSMakeRect(43, 14, 292, 23), name, 15, 0x18181b, NSFontWeightSemibold);
    };
    auto toggle = ^(Panel* pane, CGFloat y, NSString* text) {
      auto b = check(pane, NSMakeRect(16, y, 320, 24), text, NO);
      b.target = self;
      b.action = @selector(updateAccess:);
      return b;
    };
    auto hint = ^(Panel* p, CGFloat x, CGFloat y, NSString* text) {
      return label(p, NSMakeRect(x, y, NSWidth(p.bounds) - x - 10, 19), text, 11.5, 0x52525b);
    };
    heading(access, @"连接验证", @"lock.shield");
    _unattended = toggle(access, 45, @"开启无人值守");
    hint(access, 36, 71, @"保存后立即等待连接，每次启动应用自动恢复。");
    _personal = toggle(access, 95, @"个人电脑模式");
    _personalHint = hint(access, 36, 120, @"临时码、固定密码验证通过或设备已受信任时免确认。");
    _trustHint = hint(access, 36, 138, @"对方主动请求信任时，可保存长期访问权限。");
    _confirm = toggle(access, 160, @"固定密码仍需本机确认");
    _accessPolicy = hint(access, 36, 185, @"");
    box(access, NSMakeRect(16, 215, 320, 1), 0xe4e4e7);
    label(access, NSMakeRect(16, 239, 76, 21), @"固定密码", 13);
    _firstPassword = field(access, NSMakeRect(87, 229, 249, 35),
                           form.waiting ? @"留空保留原密码" : @"6 至 128 个字符", NO, YES);
    label(access, NSMakeRect(16, 282, 76, 21), @"确认密码", 13);
    _secondPassword = field(access, NSMakeRect(87, 272, 249, 35), @"再次输入新密码", NO, YES);
    hint(access, 16, 319, @"支持 6 至 128 个字符，可用数字、字母或组合。");
    auto warning = hint(access, 16, 343, @"改密或关闭会撤销设备信任，链接需单独停用。");
    warning.textColor = hex(0x92400e);
    heading(startup, @"启动与网络", @"network");
    _loginItem = toggle(startup, 45, @"登录后自动启动并等待连接");
    _loginHint = hint(startup, 36, 70, @"");
    box(startup, NSMakeRect(16, 97, 320, 1), 0xe4e4e7);
    label(startup, NSMakeRect(16, 110, 320, 20), @"共享入口 · 用于登录和浏览器访问", 13, 0x18181b,
          NSFontWeightMedium);
    _bindingPicker = popup(startup, NSMakeRect(14, 132, 325, 30), @[]);
    _bindingPicker.accessibilityLabel = @"共享入口网卡";
    for (auto& opt : form.options) {
        auto item = [[NSMenuItem alloc] initWithTitle:str(opt.title) action:nil keyEquivalent:@""];
        item.representedObject = str(opt.key);
        [_bindingPicker.menu addItem:item];
    }
    _bindingPicker.target = self;
    _bindingPicker.action = @selector(networkChoice:);
    [_bindingPicker selectItemAtIndex:form.current];
    _bindingHint = hint(startup, 16, 174, @"");
    [self networkChoice:nil];
    heading(trust, @"信任设备", @"checkmark.shield");
    _devices = popup(trust, NSMakeRect(14, 48, 245, 30), @[]);
    _devices.accessibilityLabel = @"信任设备";
    _removeDevice = button(trust, NSMakeRect(268, 48, 69, 28), @"移除", self, @selector(removeDevice:),
                           0xfef2f2, 0xb91c1c);
    hint(trust, 16, 94, @"已信任设备可免密直连。移除后请点击保存。");
    hint(trust, 16, 116, @"设备凭据保存在本机钥匙串。");
    [self updateAccess:nil];
    alert.accessoryView = panel;
#if defined(LUMA_UI_TEST)
    snapshot(panel, @"target/mac-access.png");
    _loginItem.state = NSControlStateValueOn;
    [self updateAccess:_loginItem];
    [_bindingPicker selectItemAtIndex:form.index("netbird")];
    [self networkChoice:nil];
    snapshot(panel, @"target/mac-access-on.png");
    if (form.index("auto") < form.options.size()) {
        [_bindingPicker selectItemAtIndex:form.index("auto")];
        [self networkChoice:nil];
        snapshot(panel, @"target/mac-access-auto.png");
    }
    _draft.reset();
    _accessForm.reset();
    return;
#endif
    [alert addButtonWithTitle:@"保存"];
    [alert addButtonWithTitle:@"取消"];
    [self showAccessSheet:alert generation:_startGeneration];
}
- (void)resumeIfPermitted {
    if (_sharing.link || _retry || !luma::enabled(_vault))
        return;
    if ([self missingPermission]) {
        [self message:@"无人值守未启动。点击“开始共享”，按提示授权屏幕录制和辅助功能。" error:YES];
        return;
    }
    [self share:nil];
}
- (void)refresh:(id)sender {
    auto saved = luma::bindingKey();
    auto rows = luma::shareMenu();
    bool changed = rows != _shareChoices;
    if (changed) {
        _shareChoices = std::move(rows);
        [_addresses removeAllItems];
    }
    for (const auto& choice : _shareChoices) {
        if (changed) {
            [_addresses.menu addItemWithTitle:str(choice.label) action:nil keyEquivalent:@""];
            _addresses.lastItem.representedObject = str(choice.key);
        }
        if (choice.key == saved && ![_addresses.selectedItem.representedObject isEqual:str(saved)])
            [_addresses selectItemAtIndex:&choice - _shareChoices.data()];
    }
    _addresses.toolTip = @"共享登录和浏览器使用此入口。原生 UDP 连接验证后自动打洞，按延迟选路。";
}
- (void)selectNetwork:(id)sender {
    NSString* key = _addresses.selectedItem.representedObject;
    if (!_sharing.link && !_retry && key) {
        if (luma::saveBinding(key.UTF8String)) {
            [self message:@"已保存共享和网页入口。连接方式由控制端选择。" error:NO];
        } else {
            [self message:@"未能保存网卡选择，仍使用之前的设置。" error:YES];
        }
    }
    [self refresh:nil];
}
- (void)message:(NSString*)text error:(BOOL)bad {
    _messageUntil = luma::Clock::now() + std::chrono::seconds(bad ? 7 : 4);
    _status.textColor = hex(bad ? 0xba1a1a : 0x52525b);
    _status.stringValue = text ?: @"";
    _status.toolTip = text;
}
- (void)copyIP:(id)sender {
    [self refresh:nil];
    auto index = _addresses.indexOfSelectedItem;
    auto ip = index >= 0 && size_t(index) < _shareChoices.size() ? _shareChoices[index].ip : std::string{};
    if (_sharing.link && !_listenIP.empty())
        ip = _listenIP;
    if (ip.empty()) {
        [self message:@"所选网卡未就绪，请检查连接。" error:YES];
        return;
    }
    copyText(str(ip));
    [self message:@"本机 IP 已复制" error:NO];
}
- (void)copyPIN:(id)sender {
    if (_secret) {
        BOOL ok = putPrivateText(_secret.UTF8String);
        [self message:ok ? @"配对码已复制，请通过可信渠道传给对方" : @"剪贴板忙，请重试" error:!ok];
    }
}
// A file panel is bound to the window that opened it. Never follow focus
// changes or a disconnect into the other session.
- (luma::ui::FilePanel)transferDataForHost:(BOOL)host {
    const auto& route = host ? _sharing : _viewing;
    unsigned flags = route.live && route.link ? route.features : 0;
    auto info = (flags & LD_FILES) ? ld_file_info(route.link->s) : LDFileInfo{};
    return {info, flags, bool(host)};
}
- (BOOL)prepareRemoteMove {
    return _viewing.live && _viewing.remotePlatform == LD_WINDOWS && (_viewing.features & LD_MAP) &&
           _viewing.clipboard && _viewing.clipboard->prepareMove();
}
- (void)prepareRemotePaste {
    if (_viewing.live && _viewing.clipboard)
        _viewing.clipboard->tick();
}
- (NSString*)clipboardStatusForHost:(BOOL)host {
    const auto& route = host ? _sharing : _viewing;
    if (route.live && route.clipboard && (route.features & LD_CLIP)) {
        if (route.clipboard->readDenied())
            return @"macOS 已禁止读取剪贴板，请在系统设置中允许粘贴";
        auto count = ld_copy_counts(route.link->s);
        return [NSString stringWithFormat:@"%@ · 已发 %u · 已收 %u",
                                          str(luma::copyStatus(route.link, host, false)), count.sent,
                                          count.received];
    }
    return route.clipboardBusy ? @"另一路会话正在使用剪贴板，重新连接后可用"
           : route.live        ? ((route.features & LD_VIEW_ONLY)     ? @"仅查看模式不传输剪贴板"
                                  : [prefs() boolForKey:@"clipboard"] ? @"本次未启用，请检查对端设置并重连"
                                                                      : @"本机双向剪贴板已关闭")
                               : ([prefs() boolForKey:@"clipboard"] ? @"已允许双向同步" : @"双向同步已关闭");
}
- (void)refreshFiles {
    if (!_fileView)
        return;
    const auto& route = _filesForHost ? _sharing : _viewing;
    auto data = [self transferDataForHost:_filesForHost];
    [_fileView refresh:data live:route.live clip:[self clipboardStatusForHost:_filesForHost]];
    _fileView.configure.enabled = [self canManage];
}
- (void)closeFiles {
    if (_transferWindow) {
        [_transferWindow.parentWindow removeChildWindow:_transferWindow];
        [_transferWindow orderOut:nil];
        _transferWindow = nil;
        if (_player)
            [_player makeFirstResponder:_canvas];
    }
    _fileView = nil;
}
- (void)files:(id)sender {
    BOOL host = _sharing.live && (!_viewing.live || sender == _dashboard.files ||
                                  (sender != _fileButton && NSApp.keyWindow != _player));
    if (_home.attachedSheet || _consent || (!host && _player && _readOnlyViewer))
        return;
    [self revealPanelOwner:host ? _home : (_player ?: _home)];
    if (_transferWindow) {
        if (host == _filesForHost) {
            [_transferWindow makeKeyAndOrderFront:nil];
            return;
        }
        [self closeFiles];
    }
    _filesForHost = host;
    _fileView = [[LDTransfers alloc] initWithOwner:self];
    [self refreshFiles];
#if defined(LUMA_UI_TEST)
    snapshot(_fileView, @"target/mac-files-empty.png");
    LDFileInfo test{LD_FILES_RECEIVING, 3, 40000000, 22500000, "设计方案.zip"};
    [_fileView refresh:luma::ui::FilePanel(test, LD_CLIP | LD_FILES, false)
                  live:YES
                  clip:@"已写入对方剪贴板 · 已发 2 · 已收 3"];
    snapshot(_fileView, @"target/mac-files.png");
    for (unsigned state : {LD_FILES_RECEIVED, LD_FILES_CUT_READY, LD_FILES_MOVED, LD_FILES_SAVED}) {
        test.state = state;
        test.done_bytes = test.total_bytes;
        [_fileView refresh:luma::ui::FilePanel(test, LD_CLIP | LD_FILES, false)
                      live:YES
                      clip:@"已发 2 · 已收 3"];
        assert(_fileView.accept.hidden && _fileView.cancel.hidden);
        if (state == LD_FILES_RECEIVED)
            snapshot(_fileView, @"target/mac-files-ready.png");
    }
    _fileView = nil;
    return;
#endif
    auto owner = _filesForHost ? _home : (_player ?: _home);
    NSRect r = _fileView.bounds;
    r.origin.x = round(NSMidX(owner.frame) - NSWidth(r) / 2);
    r.origin.y = round(NSMidY(owner.frame) - NSHeight(r) / 2);
    _transferWindow = [[NSPanel alloc] initWithContentRect:r
                                                 styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable
                                                   backing:NSBackingStoreBuffered
                                                     defer:NO];
    _transferWindow.title = _filesForHost ? @"共享本机 · 文件与剪贴板"
                            : _player     ? @"远程桌面 · 文件与剪贴板"
                                          : @"文件与剪贴板";
    _transferWindow.releasedWhenClosed = NO;
    _transferWindow.hidesOnDeactivate = NO;
    _transferWindow.delegate = self;
    _transferWindow.collectionBehavior = NSWindowCollectionBehaviorFullScreenAuxiliary;
    _transferWindow.contentView = _fileView;
    _transferWindow.appearance = [NSAppearance appearanceNamed:NSAppearanceNameAqua];
    [owner addChildWindow:_transferWindow ordered:NSWindowAbove];
    [_transferWindow makeKeyAndOrderFront:nil];
}
- (void)runFileAction:(id)sender cancel:(BOOL)cancel {
    BOOL local = _filesForHost;
    if ([sender isKindOfClass:NSMenuItem.class]) {
        if (NSApp.keyWindow == _home)
            local = YES;
        else if (!_transferWindow || NSApp.keyWindow != _transferWindow)
            return;
    } else if (!_fileView || sender != (cancel ? _fileView.cancel : _fileView.accept)) {
        return;
    }
    auto& route = local ? _sharing : _viewing;
    if (route.link && (route.features & LD_FILES))
        [self transferDataForHost:local].run(route.link->s, cancel);
    [self refreshFiles];
}
- (void)acceptFile:(id)sender {
    [self runFileAction:sender cancel:NO];
}
- (void)cancelFile:(id)sender {
    [self runFileAction:sender cancel:YES];
}
- (void)fileSettings:(id)sender {
    [self closeFiles];
    [self settings:nil];
}
- (void)clipChanged:(id)sender {
    _filesOption.enabled = _clipboardOption.state != 0;
    if (!_filesOption.enabled)
        _filesOption.state = NSControlStateValueOff;
}
- (void)networkChanged:(NSPopUpButton*)sender {
    auto index = NSUInteger(sender.indexOfSelectedItem);
    if (index >= std::size(luma::networkModes))
        return;
    const auto& mode = luma::networkModes[index];
    _networkHint.stringValue = str(mode.hint);
}
- (void)settings:(id)sender {
    if (_home.attachedSheet || ![self canManage])
        return;
    [self revealPanelOwner:_home];
    NSAlert* alert = [NSAlert new];
    alert.messageText = @"性能与键鼠";
    alert.informativeText = _sharing.link
                                ? @"管理时共享保持运行。修改共享参数后，已连接的会话将在结束后应用新设置。"
                                : @"下次连接生效。2K / 4K 按需调整主屏渲染，断开后恢复。F6 查看原始像素。";
    auto p = [[Panel alloc] initWithFrame:NSMakeRect(0, 0, 704, 383)];
    auto video = card(p, NSMakeRect(0, 0, 343, 383));
    label(video, NSMakeRect(15, 15, 310, 22), @"视频编码与帧率", 15, 0x18181b, NSFontWeightSemibold);
    label(video, NSMakeRect(15, 57, 78, 22), @"串流画质", 13);
    auto profile =
        popup(video, NSMakeRect(88, 51, 243, 31), profileTitles(), [prefs() integerForKey:@"profile"]);
    label(video, NSMakeRect(15, 95, 78, 22), @"视频编码", 13);
    auto codec = popup(video, NSMakeRect(88, 89, 243, 31), codecTitles(), [prefs() integerForKey:@"codec"]);
    label(video, NSMakeRect(15, 133, 78, 22), @"码率上限", 13);
    auto rate = field(video, NSMakeRect(91, 126, 88, 31), @"默认");
    if ([prefs() integerForKey:@"rate"])
        rate.stringValue = [prefs() stringForKey:@"rate"];
    label(video, NSMakeRect(188, 134, 142, 20), @"Mbps  ·  2 至 150", 12, 0x52525b);
    box(video, NSMakeRect(15, 173, 313, 1), 0xe4e4e7);
    auto sharp = toggleChoice(video, 187, @"桌面原色增强", @"最高 60 FPS，2K / 4K 也支持 TCP", @"desktopColor");
    auto adaptive =
        toggleChoice(video, 237, @"自动调节码率", @"网络拥塞时降低码率，恢复后逐步提高", @"adaptive");
    auto smoothing = toggleChoice(video, 286, @"运动补帧", @"控制端 F9 切换，游戏鼠标模式暂停", @"smoothing");
    smoothing.toolTip = @"低帧率插值可能增加约 12 至 24 毫秒的显示等待。高帧率时自动跳过。";
    auto audio = toggleChoice(video, 335, @"传输系统声音", @"不包含麦克风，控制端 F10 静音", @"sound");
    auto controls = card(p, NSMakeRect(358, 0, 346, 198));
    label(controls, NSMakeRect(15, 15, 310, 22), @"键鼠与共享剪贴板", 15, 0x18181b, NSFontWeightSemibold);
    auto map = toggleChoice(controls, 48, @"双向快捷键映射 · F7 切换输入法",
                            @"⌘ ⇄ Ctrl     ⌥ ⇄ Win     ⌃ ⇄ Alt", @"mapping");
    auto clip = toggleChoice(controls, 97, @"双向剪贴板", @"仅控制时同步文字、富文本和图片", @"clipboard");
    auto files =
        toggleChoice(controls, 146, @"文件和文件夹", @"双方开启，复制或剪切时自动传输", @"fileTransfer");
    _clipboardOption = clip;
    _filesOption = files;
    clip.target = self;
    clip.action = @selector(clipChanged:);
    [self clipChanged:nil];
    auto network = card(p, NSMakeRect(358, 213, 346, 170));
    label(network, NSMakeRect(15, 12, 316, 22), @"我控制其他设备时", 15, 0x18181b, NSFontWeightSemibold);
    label(network, NSMakeRect(15, 48, 78, 22), @"连接方式", 13);
    auto names = [NSMutableArray array];
    for (const auto& choice : luma::networkModes)
        [names addObject:str(choice.title)];
    auto policy = popup(network, NSMakeRect(90, 41, 243, 31), names, luma::networkIndex(networkFlags()));
    policy.identifier = @"connectionMode";
    policy.accessibilityLabel = @"连接方式";
    policy.toolTip = @"自动模式优先使用延迟最低的 UDP，必要时使用 TCP 或已有组网中继。";
    policy.target = self;
    policy.action = @selector(networkChanged:);
    label(network, NSMakeRect(15, 86, 78, 22), @"手动打洞", 13);
    auto target = field(network, NSMakeRect(93, 78, 237, 31), @"留空自动，可填对方 IP:端口");
    target.stringValue = _target ?: @"";
    target.toolTip = @"自动打洞请留空。手动指定时，共享入口只接受该来源 IP。控制端填共享 IP:49327，"
                     @"主机填控制端 IP:49326。";
    _networkHint = label(network, NSMakeRect(15, 112, 320, 21), @"", 12, 0x52525b);
    [self networkChanged:policy];
    auto forget = check(network, NSMakeRect(15, 136, 312, 22), @"清除最近连接的 IP 地址", NO);
    alert.accessoryView = p;
#if defined(LUMA_UI_TEST)
    p.fill = hex(0xf5f6f7);
    snapshot(p, @"target/mac-settings.png");
    return;
#endif
    [alert addButtonWithTitle:@"保存"];
    [alert addButtonWithTitle:@"取消"];
    [alert beginSheetModalForWindow:_home
                  completionHandler:^(NSModalResponse result) {
                    if (result != NSAlertFirstButtonReturn)
                        return;
                    NSInteger value = rate.integerValue;
                    if (trim(rate.stringValue).length && (value < 2 || value > 150)) {
                        [self message:@"码率应为 2 到 150 的整数，本次设置未保存" error:YES];
                        return;
                    }
                    unsigned oldFlags = [self sessionFlags];
                    auto index = NSUInteger(policy.indexOfSelectedItem);
                    if (index >= std::size(luma::networkModes))
                        return;
                    const auto& selected = luma::networkModes[index];
                    NSString* oldSource = self->_target ?: @"";
                    [prefs() setInteger:profile.indexOfSelectedItem forKey:@"profile"];
                    [prefs() setInteger:codec.indexOfSelectedItem forKey:@"codec"];
                    [prefs() setInteger:value forKey:@"rate"];
                    [prefs() setBool:adaptive.state == NSControlStateValueOn forKey:@"adaptive"];
                    saveNetworkFlags(selected.flags);
                    [prefs() setBool:sharp.state == NSControlStateValueOn forKey:@"desktopColor"];
                    [prefs() setBool:map.state == NSControlStateValueOn forKey:@"mapping"];
                    [prefs() setBool:audio.state != 0 forKey:@"sound"];
                    [prefs() setBool:clip.state != 0 forKey:@"clipboard"];
                    [prefs() setBool:clip.state && files.state forKey:@"fileTransfer"];
                    [prefs() setBool:smoothing.state != 0 forKey:@"smoothing"];
                    self->_target = trim(target.stringValue);
                    [prefs() setObject:self->_target forKey:@"peerFilter"];
                    if (forget.state) {
                        [prefs() removeObjectForKey:@"recent"];
                        [self updateRecent:@[]];
                        [self->_peer removeAllItems];
                        if (!self->_viewing.link)
                            self->_peer.stringValue = @"";
                        [self changeMethod:nil];
                    }
                    [self mode];
                    [self message:[NSString stringWithFormat:@"下次控制其他设备 · %@%@", str(selected.title),
                                                             self->_target.length ? @"。手动打洞地址会限制共享来源 IP。"
                                                                                  : @""]
                            error:NO];
                    if (oldFlags != [self sessionFlags] || ![oldSource isEqualToString:self->_target])
                        [self reconfigureSharing];
                  }];
}
- (void)share:(id)sender {
    if (_sharing.link || _retry) {
        [self stopSharing:nil];
        return;
    }
    if (_home.attachedSheet)
        return;
    NSString* path = [self missingPermission];
    if (path) {
        BOOL screen = [path isEqualToString:@"Privacy_ScreenCapture"];
        [self permissions:screen ? @"录屏权限" : @"辅助功能权限"
                     path:path
                     note:screen ? @"在「隐私与安全性 → 屏幕与系统录音」中允许 Luma Direct 录制主屏幕。"
                                 : @"在「隐私与安全性 → 辅助功能」中允许 Luma Direct "
                                   @"接收远端键鼠操作。仅查看无需此权限。"];
        return;
    }
    [self startWaiting];
}
- (void)startWaiting {
    if (_sharing.link || _retry || _terminating)
        return;
    auto pin = ld_pin();
    if (!pin) {
        [self message:@"无法生成配对码" error:YES];
        return;
    }
    _secret = [NSString stringWithFormat:@"%08u", pin];
    [self begin:YES peer:_target ?: @"" pin:_secret.UTF8String];
}
- (void)permissions:(NSString*)name path:(NSString*)path note:(NSString*)text {
    [self revealPanelOwner:_home];
    NSAlert* alert = [NSAlert new];
    alert.messageText = [@"需要" stringByAppendingString:name];
    alert.informativeText =
        [text stringByAppendingString:@"列表中没有此应用时，请点「＋」添加 Luma Direct。"
                                      @"授权后再点「开始共享」。若系统要求重启，请按提示操作。"];
    [alert addButtonWithTitle:@"打开系统设置"];
    [alert addButtonWithTitle:@"取消"];
    [alert beginSheetModalForWindow:_home
                  completionHandler:^(NSModalResponse r) {
                    if (r == NSAlertFirstButtonReturn)
                        [self openPermissionSettings:path];
                  }];
}
- (void)connect:(id)sender {
    if (_viewing.link) {
        [self disconnect:nil];
        return;
    }
    if (_home.attachedSheet)
        return;
    auto peer = trim(_peer.stringValue);
    NSInteger method = _method.indexOfSelectedItem;
    if (!peer.length) {
        [self message:@"请填写对方 IP" error:YES];
        return;
    }
    if (_sharing.live &&
        luma::endpointKey(peer.UTF8String ?: "") == luma::ui::sessionEndpoint(_sharing.endpoint)) {
        [self message:@"该设备已连接本机，仍可连接其他设备。" error:NO];
        return;
    }
    if (luma::isLocalTarget(peer.UTF8String ?: "")) {
        [self message:@"请填写另一台设备的地址" error:YES];
        return;
    }
    if (method == LD_PIN) {
        auto pin = pairCode(_code.stringValue);
        if (pin.size() != 8 || pin.find_first_not_of("0123456789") != std::string::npos) {
            [self message:@"请输入对方的 8 位数字配对码" error:YES];
            return;
        }
        [self begin:NO peer:peer pin:pin.c_str()];
    } else if (method == LD_PASSWORD) {
        [self begin:NO peer:peer pin:_code.stringValue.UTF8String];
    } else {
        if (!_vault) {
            [self message:@"无法读取钥匙串中的信任设备" error:YES];
            return;
        }
        [self begin:NO peer:peer pin:""];
    }
}
- (unsigned)sessionFlags {
    unsigned flags = ([prefs() boolForKey:@"mapping"] ? LD_MAP : 0) |
                     ([prefs() boolForKey:@"adaptive"] ? LD_ADAPTIVE : 0) |
                     ([prefs() boolForKey:@"desktopColor"] ? LD_SHARP : 0);
    if ([prefs() boolForKey:@"sound"])
        flags |= LD_AUDIO;
    if ([prefs() boolForKey:@"clipboard"]) {
        flags |= LD_CLIP;
        if ([prefs() boolForKey:@"fileTransfer"])
            flags |= LD_FILES;
    }
    return flags;
}
- (void)begin:(BOOL)host peer:(NSString*)peer pin:(const char*)pin {
    unsigned flags = [self sessionFlags] | (host ? 0u : networkFlags());
    auto& route = host ? _sharing : _viewing;
    const auto& other = host ? _viewing : _sharing;
    const bool clipboardBusy = (flags & LD_CLIP) && other.clipboard && !(host && _viewOnly.state);
    if (clipboardBusy)
        flags &= ~(LD_CLIP | LD_FILES);
    auto config = luma::config(LD_MAC, (unsigned)[prefs() integerForKey:@"profile"],
                               (unsigned)[prefs() integerForKey:@"rate"],
                               (unsigned)[prefs() integerForKey:@"codec"], flags);
    if (host)
        config = {LD_MAC, 3840, 120, 150, LD_AUTO, flags | (_viewOnly.state ? unsigned(LD_VIEW_ONLY) : 0u)};
    unsigned method = host ? LD_PIN : unsigned(_method.indexOfSelectedItem);
    if (!host && method != LD_TRUSTED && _vault && _request.enabled && _request.state)
        method |= LD_REQUEST;
    if (host) {
        _bindKey = luma::bindingKey();
        auto resolved = luma::resolveBinding(_bindKey);
        if (!resolved) {
            _secret = nil;
            [self waitForNetwork];
            return;
        }
        _listenIP = *resolved;
        _listenFlags = [self sessionFlags];
        _listenSource = [_target copy] ?: @"";
        _pendingRebind = NO;
        _checkBind = luma::Clock::now() + std::chrono::seconds(3);
    }
    auto port = luma::connectionPort(host, peer.UTF8String ?: "", _target.UTF8String ?: "");
    auto s = ld_connect_preferred(host, peer.UTF8String, port, pin, config, _vault.get(), method,
                                  host && !_listenIP.empty() ? _listenIP.c_str() : nullptr);
    if (!s) {
        if (host)
            _secret = nil;
        [self message:(method & 3) == LD_PASSWORD ? @"固定密码需 6 至 128 个字符，请核对输入"
                                                  : @"无法创建连接，请检查地址和参数"
                error:YES];
        return;
    }
    if (host) {
        [_retry invalidate];
        _retry = nil;
        _beacon.reset();
        _ready = _locked = NO;
    } else {
        _code.stringValue = @"";
        _dashboard.outbound.stringValue = @"正在建立加密连接…";
        _dashboard.outbound.toolTip = nil;
    }
    if (_fileView && (_filesForHost == host || !other.live))
        [self closeFiles];
    route.clipboardBusy = clipboardBusy;
    route.link = std::make_shared<luma::Link>(s);
    route.link->smoothing = !host && [prefs() boolForKey:@"smoothing"];
    Action* b = host ? _host : _connect;
    // The same control now cancels the request. Never carry space-bar
    // activation or an editor's return action from the previous role.
    if (!host || _home.firstResponder == b)
        [_home makeFirstResponder:nil];
    b.title = host ? @"停止共享" : @"取消连接";
    b.bg = 0xad463b;
    [self message:host ? @"正在准备共享…" : @"正在连接…" error:NO];
    [self syncHome];
    route.timer = [NSTimer timerWithTimeInterval:0.07
                                          target:self
                                        selector:@selector(poll:)
                                        userInfo:nil
                                         repeats:YES];
    [NSRunLoop.mainRunLoop addTimer:route.timer forMode:NSRunLoopCommonModes];
}
- (void)ask:(const LDEvent&)e {
    if (_filesForHost)
        [self closeFiles];
    _consent = [NSAlert new];
    _consent.messageText = [NSString
        stringWithFormat:@"%@ 请求%@本机", str(e.text), (e.config.flags & LD_VIEW_ONLY) ? @"查看" : @"控制"];
    _consent.informativeText = (e.config.flags & LD_VIEW_ONLY)
                                   ? @"对方将看到主屏幕内容，无法操作键盘和鼠标。"
                                   : @"对方将看到主屏幕并可操作键盘和鼠标。请仅允许可信任的设备。";
    if (e.config.flags & LD_AUDIO)
        _consent.informativeText = [_consent.informativeText stringByAppendingString:@" 将传输系统声音。"];
    if (e.config.flags & LD_CLIP)
        _consent.informativeText = [_consent.informativeText stringByAppendingString:@" 将同步双向剪贴板。"];
    if (e.config.flags & LD_FILES)
        _consent.informativeText =
            [_consent.informativeText stringByAppendingString:@" 将自动同步新复制或剪切的文件及文件夹。"];
    if (e.config.flags & LD_CAN_TRUST)
        _consent.informativeText = [_consent.informativeText
            stringByAppendingString:@"\n\n若选择“允许并信任”，该设备以后可免密访问，无需你再次确认。"];
    [_consent addButtonWithTitle:@"拒绝"];
    [_consent addButtonWithTitle:@"仅允许此次"];
    if (e.config.flags & LD_CAN_TRUST)
        [_consent addButtonWithTitle:@"允许并信任"];
    [self showHome:nil];
#if !defined(LUMA_VAULT_TEST)
    [NSApp requestUserAttention:NSCriticalRequest];
#endif
    std::weak_ptr<luma::Link> pending = _sharing.link;
    NSWindow* parent = _home;
    while (parent.attachedSheet)
        parent = parent.attachedSheet;
    [_consent beginSheetModalForWindow:parent
                     completionHandler:^(NSModalResponse r) {
                       if (!self->_consent || !self->_sharing.link || pending.lock() != self->_sharing.link)
                           return;
                       self->_consent = nil;
                       if (r == NSAlertSecondButtonReturn)
                           ld_approve(self->_sharing.link->s);
                       else if (r == NSAlertThirdButtonReturn)
                           ld_grant(self->_sharing.link->s);
                       else
                           [self ended:@"已拒绝连接" error:NO hosting:YES];
                     }];
}
- (void)poll:(NSTimer*)timer {
    const BOOL host = timer == _sharing.timer;
    auto& route = host ? _sharing : _viewing;
    if (timer != route.timer || !route.link)
        return;
    if (route.live && !_parkRequest.expired())
        [self parkHomeIfNeeded];
    LDEvent e{};
    while (route.timer == timer && route.link && ld_poll(route.link->s, &e)) {
        switch (e.kind) {
        case LD_INFO:
            if (!host)
                _dashboard.outbound.stringValue = str(e.text);
            [self message:str(e.text) error:NO];
            break;
        case LD_LOCKOUT:
            if (host)
                _locked = YES;
            break;
        case LD_ENROLLED:
            if (!luma::enroll(_vault, route.link)) {
                route.trustFailed = true;
                break;
            }
            route.enrolled = YES;
            // An outgoing enrollment changes only the viewer's saved devices.
            [self syncHome];
            break;
        case LD_NEW_PIN:
            if (!host)
                break;
            _secret = str(e.text);
            if (_secret.length == 8)
                _pin.stringValue = [NSString
                    stringWithFormat:@"%@ %@", [_secret substringToIndex:4], [_secret substringFromIndex:4]];
            break;
        case LD_READY:
            if (!host)
                break;
            _ready = YES;
            [self syncHome];
            _pin.stringValue = [NSString
                stringWithFormat:@"%@ %@", [_secret substringToIndex:4], [_secret substringFromIndex:4]];
            _copyPin.enabled = YES;
            if (_target.length && _visible.state) {
                [self message:
                          @"共享入口已限制来源 IP。如需被发现，请清空「性能与键鼠」里的手动打洞地址。"
                        error:NO];
                break;
            }
            [self
                message:[str(e.text) stringByAppendingString:luma::enabled(_vault)
                                                                 ? @"  ·  无人值守等待中，临时码每 5 分钟更新"
                                                                 : @"  ·  临时码每 5 分钟更新"]
                  error:NO];
            break;
        case LD_APPROVE:
            if (!host)
                break;
            _access.enabled = _settings.enabled = _dashboard.web.enabled = NO;
            [self ask:e];
            break;
        case LD_LIVE:
            [self live:e hosting:host];
            break;
        case LD_RECONNECTING:
            route.recovering = true;
            if (host) {
                [self clearInputSourceResult];
                [self closeSessionPage];
            }
            if (!host)
                _dashboard.outbound.stringValue = @"远程桌面正在重连…";
            route.lastStats = {};
            break;
        case LD_RESUMED:
            route.recovering = false;
            route.origin = e.text;
            if (host && *e.text) {
                route.endpoint = e.text;
                [self reloadDevices];
            }
            if (!host)
                _dashboard.outbound.stringValue = @"远程桌面已恢复连接";
            route.rejoined = route.started = luma::Clock::now();
            route.lastStats = {};
            break;
        case LD_END:
            [self ended:str(e.text) error:!route.live || (strcmp(e.text, "已断开") != 0) hosting:host];
            return;
        }
    }
    if (route.link && host && _ready && !route.live && !_consent && !_bindKey.empty() &&
        luma::Clock::now() >= _checkBind) {
        _checkBind = luma::Clock::now() + std::chrono::seconds(3);
        if (luma::resolveBinding(_bindKey) != _listenIP)
            _pendingRebind = YES;
    }
    if (host && [self applyPendingRebind])
        return;
    if (route.link && host && _ready && !route.live && !_consent && !_pendingRebind &&
        (_visible.state || luma::enabled(_vault))) {
        bool publish = _visible.state && !_target.length;
        bool first = !_beacon.tag;
        bool was = _beacon.sent;
        _beacon.advertise(LD_MAC, _viewOnly.state ? LD_VIEW_ONLY : 0,
                          _vault.get(), publish, _listenIP, _target.UTF8String ?: "");
        NSString* policy = @"UDP + TCP · 由控制端选择";
        if (first && !_listenIP.empty())
            [self message:[NSString stringWithFormat:@"共享入口   ·   %@   ·   %@", str(_listenIP), policy]
                    error:NO];
        else if (publish && (first || was != _beacon.sent)) {
            if (_beacon.sent)
                [self message:[NSString
                                  stringWithFormat:@"局域网可见   ·   %@   /   %@   /   %@",
                                                   str(luma::lanAlias(LD_MAC, _beacon.tag)),
                                                   policy,
                                                   luma::enabled(_vault) ? @"无人值守，临时码每 5 分钟更新"
                                                                         : @"临时码每 5 分钟更新"]
                        error:NO];
            else
                [self message:@"正在等待。未检测到可用的局域网，请用 IP 连接或检查本地网络权限。" error:NO];
        }
    }
    if (host && (route.live || _consent || _pendingRebind || (!_visible.state && !luma::enabled(_vault))))
        _beacon.reset();
    if (route.link && host && luma::metrics.browserDue(luma::Clock::now()))
        luma::metrics.browser(luma::Clock::now(), ld_web_stats(route.link->s));
    if (!route.link || !route.live)
        return;
    if (!host && _player)
        [self updateViewerDisplays:ld_displays(route.link->s)];
    if (route.clipboard)
        route.clipboard->tick();
    auto now = luma::Clock::now();
    if (now - route.lastStats < std::chrono::milliseconds(500))
        return;
    route.lastStats = now;
    [self refreshFiles];
    if (!host && (route.features & LD_AUDIO) && now - _speakerCheck >= std::chrono::seconds(2))
        [self checkSpeaker];
    route.link->sampleRates();
    auto stats = ld_stats(route.link->s);
    [self updateRoute:route hosting:host stats:stats];
    if (host && _dashboard.sessionPane) {
        auto page = (LDSessionPane*)_dashboard.sessionPane;
        if (page.session.lock() != route.link || stats.recovering)
            [self closeSessionPage];
        else if (page.page == HostPage::Performance) {
            page.summaryLine.stringValue = summary(stats, route.link, YES);
            page.summaryLine.toolTip =
                [page.summaryLine.stringValue stringByAppendingString:transportDetails(stats)];
        } else if (page.page == HostPage::Files || page.page == HostPage::Details)
            [self refreshSessionPage:page];
    }
    [_tray updateIncoming:host
                    stats:stats
                  display:host ? stats.viewer_fps : unsigned(route.link->hz.presented)
               recovering:route.recovering || stats.recovering];
    if (host && stats.modern && stats.transport != 3 && !route.recovering && !stats.recovering)
        [_tray capture:route.link->hz.captured
                   rgb:stats.rgb_fps
               pending:stats.pending
                 limit:stats.window
                  work:stats.viewer_work_us
               blocked:stats.blocked_ms];
    if (stats.transport != 3) {
        const bool sync = route.clipboard && (route.features & LD_CLIP);
        auto count = sync ? ld_copy_counts(route.link->s) : LDCopyCounts{};
        [_tray clipboardIncoming:host
                         enabled:sync
                         blocked:sync && route.clipboard->readDenied()
                            sent:count.sent
                        received:count.received];
    }
    luma::metrics.sample(now, stats, host, route.link->width, route.link->height, route.link->codec,
                         route.link->path == luma::VideoPath::Hardware, route.link->exact,
                         route.link->hz.captured);
    auto notice = luma::recoveryNotice(stats, host, now - route.rejoined < std::chrono::seconds(3));
    if (!host && _reconnect) {
        _reconnect.hidden = notice.empty();
        if (!notice.empty())
            _reconnect.stringValue = str(notice);
    }
    if (!notice.empty() && host)
        [self message:str(notice) error:NO];
    if (stats.recovering || stats.silence_ms >= 1450) {
        if (!host && !notice.empty())
            _stats.stringValue = str(notice);
        if (stats.modern)
            return;
    }
    if (!host && _canvas.nativePixels)
        _canvas.needsLayout = YES;
    auto info = summary(stats, route.link, host);
    if (route.clipboardBusy)
        info = [info stringByAppendingString:@" · 另一路会话占用剪贴板，重新连接后可用"];
    if (route.features & LD_CLIP)
        info = [NSString stringWithFormat:@"%@  ·  %@", str(luma::copyStatus(route.link, host)), info];
    if (route.features & LD_AUDIO) {
        if (route.link->soundState == 2)
            info = [info stringByAppendingString:@"  ·  声音不可用"];
        else if (host)
            info = [info stringByAppendingString:@"  ·  系统声音"];
        else
            _soundButton.title = route.link->muted ? @"F10  恢复" : @"F10  静音";
    }
    if (route.enrolled)
        info = [info stringByAppendingString:@"  ·  已信任"];
    else if (route.trustFailed)
        info = [info stringByAppendingString:@"  ·  未能保存信任"];
    if (!route.link->width && now - route.started > std::chrono::seconds(16)) {
        [self ended:@"未收到画面，请检查主屏幕和编码能力，尝试 H.264" error:YES hosting:host];
        return;
    }
    if (host) {
        if (stats.modern && stats.viewer_fps)
            info = [info stringByAppendingFormat:@"  ·  对端显示 %u FPS", stats.viewer_fps];
        if (notice.empty() && now >= _messageUntil) {
            _status.textColor = hex(0x52525b);
            _status.stringValue = [@"正在共享 · " stringByAppendingString:info];
        }
        _status.toolTip = [NSString
            stringWithFormat:@"%@\n目标 %.1f Mbps · 在途 %u / %u 帧 · 近一秒受限约 %u "
                             @"ms\n最长发送间隔 %u ms · 替换旧帧 %u · 丢弃 %u",
                             info, stats.target_kbps / 1000., stats.pending, stats.window, stats.blocked_ms,
                             stats.gap_ms, route.link->replaced.load(), stats.dropped];
        if (stats.transport == 3) {
            _dashboard.feedback.stringValue =
                str(luma::ui::browserFeedback(stats, route.features & LD_VIEW_ONLY));
            _status.toolTip = [NSString
                stringWithFormat:@"%@\n%@\n%@", _mode.stringValue, info, _dashboard.feedback.stringValue];
            _dashboard.feedback.toolTip = _status.toolTip;
        } else if (stats.modern) {
            _dashboard.feedback.stringValue = [NSString
                stringWithFormat:@"对端解码 %u FPS · 显示 %u FPS · 其中补帧 %u FPS · 收帧到提交显示 %.1f ms",
                                 stats.viewer_decoded, stats.viewer_fps, stats.viewer_generated,
                                 stats.viewer_work_us / 1000.];
            _status.toolTip = [_status.toolTip
                stringByAppendingFormat:@"\n%@%@", _dashboard.feedback.stringValue, transportDetails(stats)];
            _dashboard.feedback.toolTip = _status.toolTip;
        }
        if (NSWidth(_dashboard.feedback.frame) < 440 && (stats.modern || stats.transport == 3)) {
            NSString* who = stats.transport == 3 ? @"浏览器" : @"对端";
            _dashboard.feedback.stringValue =
                stats.viewer_fps || stats.viewer_decoded
                    ? [NSString stringWithFormat:@"%@解码 %u · 显示 %u FPS", who, stats.viewer_decoded,
                                                 stats.viewer_fps]
                    : [who stringByAppendingString:@"尚未回传播放数据"];
        }
    } else {
        NSString* rtt =
            stats.rtt_ms ? [NSString stringWithFormat:@"%u ms RTT", stats.rtt_ms] : @"测量 RTT 中";
        NSString* path = str(luma::alternateRoute(stats));
        if (!path.length)
            path = _readOnlyViewer ? @"远程桌面仅查看" : @"远程桌面已连接";
        else if (_readOnlyViewer)
            path = [path stringByAppendingString:@" · 仅查看"];
        _dashboard.outbound.stringValue =
            _canvas.presentationPaused ? [path stringByAppendingString:@" · 画面已收起"]
            : route.clipboardBusy      ? @"已连接 · 另一路会话占用剪贴板，重新连接后可用"
            : !route.link->width       ? [path stringByAppendingString:@" · 正在等待首帧…"]
                                       : [NSString stringWithFormat:@"%@ · 显示 %u FPS · %@", path,
                                                                    route.link->hz.presented, rtt];
        _dashboard.outbound.toolTip = [info stringByAppendingString:transportDetails(stats)];
        auto warning = displayWarning(_screens);
        _stats.stringValue = _screens.pending ? @"正在切换屏幕…"
                             : warning.length ? [NSString stringWithFormat:@"%@  %@", warning, info]
                                              : info;
        _stats.toolTip = [NSString
            stringWithFormat:@"%@%@\n解码 %u FPS · 收帧最大间隔 %u ms · 已提交 %u 帧 · 其中补帧 %u · "
                             @"丢弃 %u\nF9 切换运动补帧。F8 游戏鼠标模式暂停补帧。",
                             [self viewerDimensions], info, route.link->hz.decoded, stats.gap_ms,
                             route.link->presented.load(), route.link->generated.load(), stats.dropped];
        _stats.toolTip = [_stats.toolTip stringByAppendingString:transportDetails(stats)];
        _mouse.title = _canvas.relative ? @"F8  释放鼠标" : @"F8  游戏鼠标";
        _nativeButton.title = _canvas.nativePixels ? @"F6  适应" : @"F6  1:1";
    }
}
- (void)checkSpeaker {
    _speakerCheck = luma::Clock::now();
    if (_speaker && _speaker->running())
        return;
    _speaker.reset();
    _speaker = std::make_unique<luma::AudioOutput>(_viewing.link);
    if (!_speaker->start()) {
        _speaker.reset();
        _viewing.link->soundState = 2;
    }
}
- (void)updateRoute:(LDRoute&)route hosting:(BOOL)host stats:(LDStats)stats {
    auto label = luma::routeCaption(stats, route.origin);
    if (route.caption == label)
        return;
    route.caption = std::move(label);
    if (host) {
        _mode.stringValue = [NSString stringWithFormat:@"已连接   /   %@%@", str(route.caption),
                                                       _stopKey ? @"   /   ⌃ ⇧ F9 停止共享" : @""];
        _mode.toolTip = _mode.stringValue;
    } else
        _player.title = [NSString stringWithFormat:@"Luma Direct   ·   %@%@", str(route.caption),
                                                   _readOnlyViewer ? @"   ·   仅查看" : @""];
}
- (void)live:(const LDEvent&)e hosting:(BOOL)host {
    auto& route = host ? _sharing : _viewing;
    const auto& other = host ? _viewing : _sharing;
    if (route.live)
        return;
    if (_fileView && !other.live && _filesForHost != host)
        [self closeFiles];
    route.live = true;
    route.origin = e.text;
    route.endpoint = host ? e.text : (trim(_peer.stringValue).UTF8String ?: "");
    route.activity = [NSProcessInfo.processInfo
        beginActivityWithOptions:NSActivityUserInitiatedAllowingIdleSystemSleep | NSActivityLatencyCritical
                          reason:@"Luma Direct interactive stream"];
    // When both handshakes overlap, the first LIVE event owns the
    // pasteboard until it ends. Never silently move an existing transfer.
    route.features = e.config.flags;
    route.remotePlatform = e.config.platform;
    if (route.features & LD_VIEW_ONLY)
        route.clipboardBusy = false;
    if ((route.features & LD_CLIP) && other.clipboard) {
        route.clipboardBusy = true;
        route.features &= ~(LD_FILES | LD_CLIP);
    }
    if (route.features & LD_CLIP)
        route.clipboard = std::make_shared<luma::MacClipboard>(route.link, NSPasteboard.generalPasteboard);
    if (host && (route.features & LD_FILES) && route.clipboard)
        route.clipboard->connectFinder(luma::filemove::finderFileTarget);
    if (!host && (route.features & LD_AUDIO))
        [self checkSpeaker];
    route.started = luma::Clock::now();
    auto config = e.config;
    config.flags = route.features;
    std::weak_ptr<luma::Link> weak = route.link;
    __weak App* owner = self;
    luma::Error error = [weak, owner, host](std::string reason) {
        NSString* message = str(reason);
        dispatch_async(dispatch_get_main_queue(), ^{
          App* app = owner;
          auto link = weak.lock();
          if (app && link && link == (host ? app->_sharing.link : app->_viewing.link))
              [app ended:message error:YES hosting:host];
        });
    };
    if (host) {
        _secret = nil;
        _copyPin.enabled = NO;
#if !defined(LUMA_VAULT_TEST) && !defined(LUMA_UI_TEST)
        EventTypeSpec spec{kEventClassKeyboard, kEventHotKeyPressed};
        if (!_stopHandler)
            InstallApplicationEventHandler(stopKey, 1, &spec, (__bridge void*)self, &_stopHandler);
        if (_stopHandler) {
            EventHotKeyID key{0x4c554d41, 901};
            RegisterEventHotKey(kVK_F9, controlKey | shiftKey, key, GetApplicationEventTarget(), 0,
                                &_stopKey);
        }
#endif
        _pin.stringValue = (e.config.flags & LD_VIEW_ONLY) ? @"仅查看" : @"控制中";
        [self updateRoute:route hosting:YES stats:ld_stats(route.link->s)];
        _desktop = [[LDDesktop alloc] initWithLink:route.link settings:config error:error];
        [_desktop start];
    } else {
        auto peer = trim(_peer.stringValue);
        NSMutableArray* history = [[prefs() arrayForKey:@"recent"] mutableCopy];
        [history removeObject:peer];
        [history insertObject:peer atIndex:0];
        while (history.count > 8)
            [history removeLastObject];
        [prefs() setObject:history forKey:@"recent"];
        [self updateRecent:history];
        [_peer removeAllItems];
        [_peer addItemsWithObjectValues:history];
        _peer.stringValue = peer;
        if (_home.firstResponder == _connect)
            [_home makeFirstResponder:nil];
        _connect.title = @"断开连接";
        [self openViewer:e];
        [self message:@"已连接。将指针停在帧率上，可查看传输路径和延迟。" error:NO];
        [_canvas attach:route.link config:config error:error];
        if (_applicationHidden)
            [self pausePresentation:YES];
    }
    if (route.trustFailed)
        [self message:@"本次连接已建立，未能保存信任。请检查访问设置和钥匙串，下次仍需验证。" error:YES];
    [self syncHome];
    _parkRequest = route.link;
    [self parkHomeIfNeeded];
}
- (void)openViewer:(const LDEvent&)event {
    NSRect screen = NSScreen.mainScreen.visibleFrame;
    auto width = std::min(1250., NSWidth(screen) * .9),
         height = std::min(width * 9 / 16 + 44, NSHeight(screen) * .9);
    _player = [[LDViewerWindow alloc]
        initWithContentRect:NSMakeRect(0, 0, width, height)
                  styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskResizable |
                            NSWindowStyleMaskMiniaturizable
                    backing:NSBackingStoreBuffered
                      defer:NO];
    _player.releasedWhenClosed = NO;
    _player.delegate = self;
    _player.contentMinSize = NSMakeSize(350, 220);
    _viewerHidden = _immersive = NO;
    [_player standardWindowButton:NSWindowCloseButton].toolTip = @"收起远程窗口，保持连接";
    [_player standardWindowButton:NSWindowMiniaturizeButton].toolTip = @"最小化本地远程窗口，保持连接";
    _player.backgroundColor = hex(0x18181b);
    _player.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
    _player.collectionBehavior = NSWindowCollectionBehaviorFullScreenPrimary;
    NSView* root = _player.contentView;
    _canvas = [[LDCanvas alloc] initWithFrame:NSMakeRect(0, 44, width, height - 44)];
    _canvas.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    [root addSubview:_canvas];
    _reconnect = label(root, NSMakeRect((width - 466) / 2, height - 53, 466, 31), @"", 14, 0xffffff);
    _reconnect.drawsBackground = YES;
    _reconnect.backgroundColor = hex(0x1e3a8a);
    _reconnect.alignment = NSTextAlignmentCenter;
    _reconnect.autoresizingMask = NSViewMinXMargin | NSViewMaxXMargin | NSViewMinYMargin;
    _reconnect.hidden = YES;
    _viewing.rejoined = {};
    _immersive = NO;
    _readOnlyViewer = (event.config.flags & LD_VIEW_ONLY) != 0;
    [self updateRoute:_viewing hosting:NO stats:ld_stats(_viewing.link->s)];
    _viewerTabs = [[LDDisplayTabs alloc] initWithOwner:self];
    [root addSubview:_viewerTabs];
    _viewerEdge = event.config.max_edge;
    _screens = ld_displays(_viewing.link->s);
    _stats = label(root, NSMakeRect(14, 9, 270, 22), @"等待首帧…", 12, 0xe4e4e7);
    auto item = ^(NSString* name, SEL action, NSString* hint) {
      auto b = button(root, NSMakeRect(0, 7, 68, 30), name, self, action, 0x2f2f34, 0xffffff);
      b.font = [NSFont systemFontOfSize:12 weight:NSFontWeightMedium];
      b.toolTip = hint;
      return b;
    };
    _fileButton = item(@"文件", @selector(files:), @"文件会自动同步。查看进度或按 Shift + F5 取消。");
    _nativeButton = item(@"F6  1:1", @selector(nativePixels:), @"按原始像素显示。移动鼠标到画面边缘可平移。");
    _imeButton = item(@"F7  输入法", @selector(switchInput:), @"切换远端输入法");
    _mouse = item(@"F8  游戏鼠标", @selector(mouse:), @"切换游戏鼠标与原始按键，暂停运动补帧。");
    _soundButton = item(@"F10  静音", @selector(mute:), @"打开或关闭远端声音");
    _more = item(@"更多", @selector(viewerTools:), @"全部控制项与连接性能");
    _viewerHome = item(@"主页", @selector(showHome:), @"显示本机设备主页，保持远程连接");
    _minimizeButton = item(@"最小化", @selector(minimizeViewer:), @"⌘M 收起本地远程窗口，保持连接");
    _fullButton = item(@"F11  全屏", @selector(full:), @"F11 进入或退出全屏");
    _closeButton = item(@"断开", @selector(disconnect:), @"断开连接并返回设备主页");
    _closeButton.bg = 0xb91c1c;
    _player.canvas = _canvas;
    _player.viewerBar = [[LDViewerBar alloc] initWithOwner:self];
    [root addSubview:_player.viewerBar];
    [self layoutViewer];
    [_player center];
    [_player makeKeyAndOrderFront:nil];
}
- (void)layoutViewer {
    if (!_player || !_canvas || !_closeButton)
        return;
    NSRect r = _player.contentView.bounds;
    CGFloat width = NSWidth(r);
    __block CGFloat x = width - 12;
    auto place = ^(Action* b, CGFloat w, CGFloat minWidth, BOOL show) {
      b.hidden = _immersive || width < minWidth || !show;
      if (!b.hidden) {
          x -= w;
          b.frame = NSMakeRect(x, 7, w, 30);
          x -= 6;
      }
    };
    place(_closeButton, 68, 0, YES);
    place(_fullButton, 87, _screens.count > 1 ? 410 : 0, YES);
    place(_minimizeButton, 72, 0, YES);
    place(_viewerHome, 59, _screens.count > 1 ? 480 : 440, YES);
    place(_more, 60, 0, YES);
    place(_soundButton, 83, 800, (_viewing.features & LD_AUDIO) != 0);
    place(_mouse, 112, 960, !_readOnlyViewer);
    place(_imeButton, 87, 1010, !_readOnlyViewer);
    place(_nativeButton, 69, 1080, YES);
    place(_fileButton, 61, 1190, !_readOnlyViewer);
    [_viewerTabs setFrameOrigin:NSMakePoint(12, 7)];
    CGFloat tabWidth = [_viewerTabs arrange:_screens width:_immersive ? 0 : x - 18];
    CGFloat statsLeft = tabWidth ? 22 + tabWidth : 14;
    [_player.viewerBar.displays arrange:_screens width:width - 242];
    _stats.hidden = _immersive || x < statsLeft + 181;
    CGFloat banner = std::min<CGFloat>(466, std::max<CGFloat>(1, width - 24));
    [_player.viewerBar placeIn:r];
    CGFloat noticeY = _immersive ? NSMinY(_player.viewerBar.frame) - 39 : NSHeight(r) - 53;
    _reconnect.frame = NSMakeRect((width - banner) / 2, noticeY, banner, 31);
    _stats.frame = NSMakeRect(statsLeft, 9, std::max<CGFloat>(1, x - statsLeft - 6), 22);
    if (!_immersive) {
        r.origin.y = 44;
        r.size.height -= 44;
    }
    _canvas.frame = r;
}
- (void)windowDidResize:(NSNotification*)note {
    if (note.object == _player)
        [self layoutViewer];
}
- (void)updateViewerDisplays:(const LDDisplayList&)list {
    if (!memcmp(&_screens, &list, sizeof list))
        return;
    _screens = list;
    [self layoutViewer];
}
- (void)selectRemoteDisplay:(id)sender {
    if (!_player || !_viewing.link || !_viewing.live || _screens.pending)
        return;
    uint32_t token = (uint32_t)[sender tag];
    if (token && token != _screens.active) {
        [_canvas releaseInput];
        // The core validates against the latest list even if a display was
        // unplugged while a menu was open. Read-only viewers may switch too.
        if (!ld_select_display(_viewing.link->s, token))
            _stats.stringValue = @"屏幕暂不可用，请重新选择";
        [self updateViewerDisplays:ld_displays(_viewing.link->s)];
    }
    [_player makeFirstResponder:_canvas];
}
- (void)addScreensToMenu:(NSMenu*)menu {
    for (unsigned i = 0; i < _screens.count; ++i) {
        auto token = _screens.displays[i].id;
        auto item = [menu addItemWithTitle:screenDetail(_screens, i)
                                    action:@selector(selectRemoteDisplay:)
                             keyEquivalent:@""];
        item.target = self;
        item.tag = token;
        item.state = token == _screens.active ? NSControlStateValueOn : NSControlStateValueOff;
    }
}
- (void)screenMenu:(Action*)sender {
    if (!_player || !_viewing.link || !_viewing.live || _screens.pending || _screens.count < 2)
        return;
    [_canvas releaseInput];
    NSMenu* menu = [NSMenu new];
    [self addScreensToMenu:menu];
    [menu popUpMenuPositioningItem:nil
                        atLocation:NSMakePoint(0, _immersive ? -4 : NSMaxY(sender.bounds) + 4)
                            inView:sender];
    if (_player && !_transferWindow)
        [_player makeFirstResponder:_canvas];
}
- (NSString*)viewerDimensions {
    if (!_viewing.link)
        return @"";
    auto w = _viewing.link->width.load(), h = _viewing.link->height.load();
    NSMutableString* result = [NSMutableString string];
    if (_viewerEdge)
        [result appendFormat:@"本次画质上限 %u × %u\n", _viewerEdge, _viewerEdge * 9 / 16];
    for (unsigned i = 0; i < _screens.count; ++i)
        if (_screens.displays[i].id == _screens.active)
            [result appendFormat:@"来源 %@\n", screenDetail(_screens, i)];
    if (w && h && !_screens.pending) {
        auto size = [_canvas convertRectToBacking:_canvas.bounds].size;
        auto rect = _canvas.nativePixels ? luma::Rect{0, 0, double(w), double(h)}
                                         : luma::letterbox(size.width, size.height, w, h);
        [result appendFormat:@"视频 %u × %u  ·  显示 %.0f × %.0f  ·  %.0f%%%@\n", w, h, rect.w, rect.h,
                             rect.w * 100 / w, _canvas.nativePixels ? @"（原始像素）" : @""];
    }
    NSString* warning = displayWarning(_screens);
    if (warning.length)
        [result appendFormat:@"%@\n", warning];
    return result;
}
- (void)viewerTools:(Action*)sender {
    if (!_player || !_viewing.link || !_viewing.live)
        return;
    [_canvas releaseInput];
    NSMenu* menu = [NSMenu new];
    auto add = ^(NSString* name, SEL action) {
      auto item = [menu addItemWithTitle:name action:action keyEquivalent:@""];
      item.target = self;
    };
    if (_screens.count > 1) {
        [self addScreensToMenu:menu];
        [menu addItem:NSMenuItem.separatorItem];
    }
    if (!_readOnlyViewer) {
        add(@"切换远端输入法   F7", @selector(switchInput:));
        add(@"切换远端应用", @selector(switchApplication:));
        add(@"游戏鼠标与原始按键   F8", @selector(mouse:));
        add(@"文件与剪贴板…", @selector(files:));
        [menu addItem:NSMenuItem.separatorItem];
    }
    add(@"原始像素，沿边缘平移   F6", @selector(nativePixels:));
    add(@"自动运动补帧   F9", @selector(smooth:));
    if (_viewing.features & LD_AUDIO)
        add(@"静音   F10", @selector(mute:));
    add(@"最小化远程桌面   ⌘M", @selector(minimizeViewer:));
    add(@"全屏   F11", @selector(full:));
    [menu addItem:NSMenuItem.separatorItem];
    add(@"连接性能…", @selector(details:));
    add(@"设备主页", @selector(showHome:));
    [menu popUpMenuPositioningItem:nil atLocation:NSMakePoint(-110, NSMaxY(sender.bounds) + 6) inView:sender];
    if (_player && !_transferWindow)
        [_player makeFirstResponder:_canvas];
}
- (void)details:(id)sender {
    const BOOL host = _sharing.live && (!_viewing.live || NSApp.keyWindow == _home);
    auto owner = host ? _home : _player;
    if (!owner || owner.attachedSheet || (!host && !_viewing.live))
        return;
    [self revealPanelOwner:owner];
    if (host) {
        // An NSAlert would block the shared dashboard, including its
        // minimize button, for the rest of a remote session.
        if (_sharing.link && !_sharing.recovering && !_consent && !_terminating)
            [self openSessionPage:HostPage::Details selection:_settings];
        return;
    }
    [_canvas releaseInput];
    auto alert = [NSAlert new];
    alert.messageText = @"远程桌面 · 连接性能";
    auto detail = _stats.toolTip;
    alert.informativeText = detail.length ? detail : @"正在等待统计数据…";
    [alert addButtonWithTitle:@"完成"];
    [alert beginSheetModalForWindow:owner completionHandler:nil];
}
- (void)nativePixels:(id)sender {
    [_canvas toggleNativePixels];
    _nativeButton.title = _canvas.nativePixels ? @"F6  适应" : @"F6  1:1";
}
- (void)switchApplication:(id)sender {
    if (_player && _viewing.link && !_readOnlyViewer && [_canvas displayReady]) {
        [_player makeFirstResponder:_canvas];
        _viewing.link->input(LD_SWITCH_APP);
    }
}
- (void)switchInput:(id)sender {
    if (_player && _viewing.link && !_readOnlyViewer && [_canvas displayReady]) {
        [_player makeFirstResponder:_canvas];
        _viewing.link->input(LD_IME);
    }
}
- (void)smooth:(id)sender {
    if (_viewing.link && _viewing.live)
        _viewing.link->smoothing = !_viewing.link->smoothing;
}
- (void)mute:(id)sender {
    if (_viewing.link && (_viewing.features & LD_AUDIO)) {
        _viewing.link->muted = !_viewing.link->muted;
        _soundButton.title = _viewing.link->muted ? @"F10  恢复" : @"F10  静音";
        [_player makeFirstResponder:_canvas];
    }
}
- (void)mouse:(id)sender {
    [_canvas toggleRelative];
}
- (void)full:(id)sender {
    [_player toggleFullScreen:nil];
    [_player makeFirstResponder:_canvas];
}
- (void)setImmersive:(BOOL)full {
    if (!_player || !_canvas)
        return;
    _immersive = full;
    [self layoutViewer];
    [_player makeFirstResponder:_canvas];
}
- (void)windowWillEnterFullScreen:(NSNotification*)note {
    if (note.object == _player) {
        [_player willEnter];
        [self setImmersive:YES];
    }
}
- (void)windowDidEnterFullScreen:(NSNotification*)note {
    if (note.object == _player) {
        [self layoutViewer];
        [_player didEnter];
    }
}
- (void)windowWillExitFullScreen:(NSNotification*)note {
    if (note.object == _player)
        [_player willExit];
}
- (void)windowDidExitFullScreen:(NSNotification*)note {
    if (note.object == _home && _hideAfterHomeExit) {
        dispatch_async(dispatch_get_main_queue(), ^{
          if (self->_hideAfterHomeExit && !(self->_home.styleMask & NSWindowStyleMaskFullScreen)) {
              self->_hideAfterHomeExit = NO;
              [self hideHome:nil];
          }
        });
        return;
    }
    if (note.object != _player)
        return;
    [self setImmersive:NO];
    [_player didExit];
}
- (void)windowDidFailToEnterFullScreen:(NSWindow*)w {
    if (w == _player)
        [self
            windowDidExitFullScreen:[NSNotification notificationWithName:NSWindowDidExitFullScreenNotification
                                                                  object:w]];
}
- (void)windowDidFailToExitFullScreen:(NSWindow*)w {
    if (w == _home)
        _hideAfterHomeExit = NO;
    if (w == _player)
        [_player exitFailed];
}
- (void)windowDidResignKey:(NSNotification*)note {
    if (note.object == _home)
        [self resetHomeInput];
    if (note.object == _player) {
        [_player.viewerBar dismiss];
        [_canvas releaseInput];
    }
}
- (void)windowDidBecomeKey:(NSNotification*)note {
    if (note.object == _player) {
        if (_viewing.clipboard)
            _viewing.clipboard->tick();
        [_player makeFirstResponder:_canvas];
    }
}
- (void)waitForNetwork {
    if (_retry || _sharing.link)
        return;
    _host.title = @"暂停等待";
    _host.bg = 0xad463b;
    [self message:[NSString stringWithFormat:@"正在等待 %@ 上线，暂未开放共享。点「暂停等待」可更改网卡。",
                                             str(luma::networkTitle(_bindKey))]
            error:NO];
    __weak App* weak = self;
    _retry = [NSTimer scheduledTimerWithTimeInterval:2
                                             repeats:YES
                                               block:^(NSTimer* timer) {
                                                 App* owner = weak;
                                                 if (!owner || timer != owner->_retry) {
                                                     [timer invalidate];
                                                     return;
                                                 }
                                                 if (!luma::resolveBinding(owner->_bindKey))
                                                     return;
                                                 [owner finish:@"网卡已就绪，正在启动共享"
                                                         error:NO
                                                       hosting:YES];
                                                 [owner resumeWaiting];
                                               }];
    [self syncHome];
}
- (void)ended:(NSString*)message error:(BOOL)bad hosting:(BOOL)host {
    const BOOL again = host && _ready && !_terminating;
    const BOOL locked = _locked;
    const auto wait = locked ? 60 : bad && _sharing.live ? 6 : 1;
    [self finish:message error:bad hosting:host];
    if (!again)
        return;
    _host.title = @"暂停等待";
    _host.bg = 0xad463b;
    [self message:locked ? @"连续验证失败，60 秒后自动恢复等待"
                         : (bad ? [message stringByAppendingString:@"，将继续等待连接"]
                                : @"会话结束，本机继续等待连接")
            error:locked || bad];
    __weak App* weak = self;
    _retry = [NSTimer scheduledTimerWithTimeInterval:wait
                                             repeats:NO
                                               block:^(NSTimer* timer) {
                                                 App* owner = weak;
                                                 if (owner && timer == owner->_retry) {
                                                     [owner finish:@"正在恢复共享" error:NO hosting:YES];
                                                     [owner resumeWaiting];
                                                 }
                                               }];
    [self syncHome];
}
- (void)stopSharing:(id)sender {
    ++_startGeneration;
    if (_sharing.link || _retry)
        [self finish:luma::enabled(_vault) ? @"无人值守已暂停。点击“开始共享”或重新打开应用可恢复。"
                                           : @"共享已关闭"
               error:NO
             hosting:YES];
}
- (void)disconnect:(id)sender {
    if (_viewing.link)
        [self finish:@"已断开远程桌面" error:NO hosting:NO];
}
- (void)finish:(NSString*)message error:(BOOL)bad hosting:(BOOL)host {
    auto& route = host ? _sharing : _viewing;
    [route.timer invalidate];
    if (route.activity)
        [NSProcessInfo.processInfo endActivity:route.activity];
    if (_fileView && _filesForHost == host)
        [self closeFiles];
    if (!host)
        [_canvas detach];
    if (route.link)
        route.link->cancel();
    const bool enrolled = route.enrolled;
    if (_parkRequest.lock() == route.link)
        _parkRequest.reset();
    route = {};
    if (host) {
        _beacon.reset();
        if (_stopKey) {
            UnregisterEventHotKey(_stopKey);
            _stopKey = nullptr;
        }
        [_retry invalidate];
        _retry = nil;
        [_desktop stop];
        _desktop = nil;
        if (_consent) {
            NSWindow* approval = _consent.window;
            _consent = nil;
            [approval.sheetParent endSheet:approval returnCode:NSModalResponseCancel];
        }
        _ready = _locked = _pendingRebind = NO;
        [self clearInputSourceResult];
        [self closeSessionPage];
        _listenSource = nil;
        _secret = nil;
        _pin.stringValue = @"•••• ••••";
        _copyPin.enabled = NO;
        _host.title = @"开始共享";
        _host.bg = 0x18181b;
    } else {
        _canvas = nil;
        _viewerTabs = nil;
        _screens = {};
        _viewerEdge = 0;
        _speaker.reset();
        _reconnect = nil;
        _closeButton = nil;
        _readOnlyViewer = NO;
        if (_player) {
            [_player cancelPending];
            _player.viewerBar.active = NO;
            _player.delegate = nil;
            [_player close];
            _player = nil;
            if (!_home.visible && (!_homeHidden || _restoreOnDisconnect) && !_viewerHidden &&
                !_applicationHidden && !_home.miniaturized && !_terminating)
                [self showHome:nil];
        }
        _code.stringValue = @"";
        _restoreOnDisconnect = NO;
        _connect.title = @"直连";
        _connect.bg = 0x18181b;
        if (enrolled)
            [_method selectItemAtIndex:LD_TRUSTED];
        if (_method.indexOfSelectedItem != LD_PASSWORD)
            _request.state = NSControlStateValueOff;
        [self changeMethod:nil];
    }
    [self message:message error:bad];
    [self mode];
}
// The incoming listener and outgoing player both outlive the dashboard.
// Never order a live player out when a new guest arrives.
- (NSMenu*)applicationDockMenu:(NSApplication*)sender {
    return [_tray.menu copy];
}
- (void)hideHome:(id)sender {
    [self resetHomeInput];
    _parkRequest.reset();
    if (_terminating || !_home || _home.attachedSheet || _consent || _homeHidden || _home.miniaturized)
        return;
    if (_home.styleMask & NSWindowStyleMaskFullScreen) {
        if (!_hideAfterHomeExit) {
            _hideAfterHomeExit = YES;
            [_home toggleFullScreen:nil];
        }
        return;
    }
    if ([self canHideToMenuBar]) {
        _homeHidden = YES;
        [_home orderOut:nil];
        [self syncHome];
    } else {
        [_home miniaturize:nil];
    }
}
- (void)parkHomeIfNeeded {
    auto owner = _parkRequest.lock();
    if (!owner)
        return;
    if (_homeHidden || _home.miniaturized || _terminating ||
        (owner != _sharing.link && owner != _viewing.link)) {
        _parkRequest.reset();
        return;
    }
    // Keep unfinished edits, approval prompts and attached transfers visible.
    // Polling resumes this one request after dismissal, never on reconnect.
    if (_home.attachedSheet || _consent || (_transferWindow && _transferWindow.parentWindow == _home))
        return;
    _restoreOnDisconnect = owner == _viewing.link;
    [self hideHome:nil];
}
- (void)disconnectGuest:(id)sender {
    if (_sharing.live && _sharing.link)
        [self ended:@"来访连接已断开" error:NO hosting:YES];
}
- (void)showHome:(id)sender {
    _parkRequest.reset();
    _hideAfterHomeExit = _restoreOnDisconnect = NO;
    if (_terminating || !_home)
        return;
    BOOL hidden = _homeHidden;
    _homeHidden = NO;
#if !defined(LUMA_VAULT_TEST) && !defined(LUMA_UI_TEST)
    [NSApp activateIgnoringOtherApps:YES];
#endif
    if (_home.miniaturized)
        [_home deminiaturize:nil];
    [_home makeKeyAndOrderFront:nil];
    if (hidden)
        [self syncHome];
}
- (void)showViewer:(id)sender {
    if (!_player || _terminating)
        return;
    [_player cancelPending];
    _viewerHidden = NO;
#if !defined(LUMA_VAULT_TEST) && !defined(LUMA_UI_TEST)
    [NSApp activateIgnoringOtherApps:YES];
#endif
    if (_player.miniaturized)
        [_player deminiaturize:nil];
    [_player makeKeyAndOrderFront:nil];
    [_player makeFirstResponder:_canvas];
    if (!_applicationHidden)
        [self pausePresentation:NO];
}
- (BOOL)canHideToMenuBar {
#if defined(LUMA_VAULT_TEST) || defined(LUMA_UI_TEST)
    return YES;
#else
    return _tray.available;
#endif
}
- (void)parkViewer:(LDViewerWindow*)window {
    if (window != _player || _terminating)
        return;
    if ([self canHideToMenuBar]) {
        _viewerHidden = YES;
        [_player orderOut:nil];
    } else {
        [_player parkInDock];
    }
    if (_viewerHidden || _player.miniaturized)
        [self pausePresentation:YES];
}
- (void)minimizeViewer:(id)sender {
    if (!_player || _terminating || _viewerHidden || _player.miniaturized)
        return;
    [_canvas releaseInput];
    [_player park];
}
- (BOOL)windowShouldClose:(NSWindow*)window {
    if (window == _transferWindow) {
        [self closeFiles];
        return NO;
    }
    if (window == _player) {
        [self minimizeViewer:nil];
        return NO;
    }
    if (window != _home)
        return YES;
    [self hideHome:nil];
    return NO;
}
- (void)terminate:(id)sender {
#if defined(LUMA_VAULT_TEST) || defined(LUMA_UI_TEST)
    [self applicationWillTerminate:[NSNotification notificationWithName:NSApplicationWillTerminateNotification
                                                                 object:NSApp]];
#else
    [NSApp terminate:nil];
#endif
}
- (void)applicationWillTerminate:(NSNotification*)note {
    _terminating = YES;
    [_updateTimer invalidate];
    _updater.reset();
    [NSNotificationCenter.defaultCenter removeObserver:self name:luma::ime::resultNotification() object:nil];
    _parkRequest.reset();
#if !defined(LUMA_VAULT_TEST) && !defined(LUMA_UI_TEST)
    NSApp.dockTile.badgeLabel = nil;
#endif
    [_tray invalidate];
    _tray = nil;
    if (!_home)
        return;
    [self cancelDraftPermissionCheck];
    _browsing = NO;
    [self stopSharing:nil];
    [self disconnect:nil];
    if (_stopHandler) {
        RemoveEventHandler(_stopHandler);
        _stopHandler = nullptr;
    }
}
- (BOOL)applicationShouldHandleReopen:(NSApplication*)app hasVisibleWindows:(BOOL)visible {
    [self showHome:nil];
    return YES;
}
- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication*)app {
    return NO;
}
@end

int main(int argc, const char* argv[]) {
    @autoreleasepool {
        // Only wait for the process that actually launched this instance. No
        // command-line flag changes sharing, install location or permissions.
        if (argc == 3 && !strcmp(argv[1], "--relaunch-after-update")) {
            pid_t original = getppid();
            if (original > 1 && std::to_string(original) == argv[2]) {
                for (int i = 0; i < 600 && getppid() == original; ++i)
                    usleep(50000);
            }
        }
        if (argc == 2 && !strcmp(argv[1], "--check-install"))
            return luma::checkInstall();
        if (argc == 2 && !strcmp(argv[1], "--check-permissions")) {
            printf("capture=%d input=%d\n", int([LDDesktop canCapture]), int([LDDesktop canControl]));
            return 0;
        }
        if (argc == 2 && !strcmp(argv[1], "--local-metrics"))
            luma::metrics.enable(stdout, luma::Clock::now());
        NSApplication* app = LDApplication.sharedApplication;
        // One access-policy owner per login. A stale second window must not
        // keep accepting a device after the user revokes it in the first one.
        int lock = -1;
        if ([NSBundle.mainBundle.bundleIdentifier isEqualToString:@"direct.luma.desktop"]) {
            auto path =
                [NSTemporaryDirectory() stringByAppendingPathComponent:@"direct.luma.desktop.session.v2"];
            lock = open(path.fileSystemRepresentation, O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
            if (lock < 0 || flock(lock, LOCK_EX | LOCK_NB) != 0) {
                if (lock >= 0 && errno == EWOULDBLOCK) {
                    for (NSRunningApplication* previous in [NSRunningApplication
                             runningApplicationsWithBundleIdentifier:@"direct.luma.desktop"]) {
                        if (previous.processIdentifier != getpid())
                            [previous activateWithOptions:0];
                    }
                    close(lock);
                    return 0;
                }
                if (lock >= 0)
                    close(lock);
                NSAlert* error = [NSAlert new];
                error.messageText = @"无法独占访问配置";
                error.informativeText = @"请退出其他 Luma Direct 窗口并检查当前账户的临时目录权限。";
                [error runModal];
                return 1;
            }
        }
#if defined(LUMA_UI_TEST)
        [app setActivationPolicy:NSApplicationActivationPolicyProhibited];
#else
        [app setActivationPolicy:NSApplicationActivationPolicyRegular];
#endif
        __attribute__((objc_precise_lifetime)) App* delegate = [App new];
        app.delegate = delegate;
        [app run];
        if (lock >= 0)
            close(lock);
        (void)delegate;
    }
    return 0;
}
