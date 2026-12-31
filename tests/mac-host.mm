#import <AppKit/AppKit.h>
#import <Carbon/Carbon.h>
#import <ApplicationServices/ApplicationServices.h>
#import <objc/runtime.h>
#include "host-fixture.hpp"
#include "../native/mac/desktop.hpp"
#include "../native/mac/displays.hpp"
// The real pre-delivery router must never query windows or displays on this
// machine. Replace just its two lookups with a synthetic 4K HiDPI desktop.
static NSInteger fixtureTopWindow;
static NSPoint fixtureExpectedPoint;
static NSUInteger fixtureHitQueries;
static constexpr CGRect fixturePrimary = {{0, 0}, {1920, 1080}};
@interface NSWindow (FixtureHit)
+ (NSInteger)ldWindowAtFixturePoint:(NSPoint)point belowWindowWithWindowNumber:(NSInteger)below;
@end
@implementation NSWindow (FixtureHit)
+ (NSInteger)ldWindowAtFixturePoint:(NSPoint)point belowWindowWithWindowNumber:(NSInteger)below {
    assert(NSThread.isMainThread && !below);
    assert(std::abs(point.x - fixtureExpectedPoint.x) < 1.1);
    assert(std::abs(point.y - fixtureExpectedPoint.y) < 1.1);
    ++fixtureHitQueries;
    return fixtureTopWindow;
}
@end
#define CGDisplayBounds(id) fixturePrimary
#define windowNumberAtPoint ldWindowAtFixturePoint
#include "../native/mac/input-origin.hpp"
#undef windowNumberAtPoint
#undef CGDisplayBounds

static bool testingDuplex = false;
static LDSession* localLink(uint32_t host, const char* peer, uint32_t selected, const char* pin, LDConfig cfg,
                            const LDVault* vault, uint32_t method) {
    using namespace host_fixture;
    assert(selected == (host ? unsigned(LD_PORT) : 0u));
    if (testingDuplex) {
        assert(!(cfg.flags & (LD_AUDIO | LD_FILES)));
        const auto remote = "127.0.0.1:" + std::to_string(port + 2);
        assert((host ? target : remote) == peer);
        return loopbackLink(host, peer, host ? port : selected, pin, cfg, vault, method);
    }
    if (host)
        return localHost(host, peer, port, pin, cfg, vault, method);
    assert(("127.0.0.1:" + std::to_string(port)) == peer);
    assert(!(cfg.flags & (LD_AUDIO | LD_CLIP)));
    return loopbackLink(0, peer, port + 1, pin, cfg, vault, method);
}
#define LUMA_VAULT_TEST
// Inspect the selected address without ever opening that adapter.
static std::atomic<unsigned> fixtureCalls = 0, fixtureNetBird = 0;
static unsigned fixtureHostFlags = 0, fixtureRefreshes = 0;
static LDSession* fixtureHost = nullptr;
static unsigned simulatedStatus = 0;
// Exercise the real native access policy but never start its HTTPS gateway.
// Filter both the initial vault and every replacement while the listener is up.
static const LDVault* nativeOnly(const LDVault* vault, luma::Vault& isolated) {
    LDWebInfo entry{};
    if (vault && ld_web_info(vault, 0, &entry)) {
        isolated.reset(ld_vault_clone(vault));
        if (!isolated)
            abort();
        while (ld_web_info(isolated.get(), 0, &entry))
            if (!ld_web_change(isolated.get(), 0, 4))
                abort();
        return isolated.get();
    }
    return vault;
}
static LDSession* boundFixture(uint32_t host, const char* peer, uint32_t port, const char* pin, LDConfig cfg,
                               const LDVault* vault, uint32_t method, const char* local) {
    ++fixtureCalls;
    luma::Vault isolated;
    if (host) {
        assert(!(cfg.flags & (LD_TCP_ONLY | LD_UDP_ONLY)));
        fixtureHostFlags = cfg.flags;
        vault = nativeOnly(vault, isolated);
    }
    if (local && *local) {
        assert(host && std::string(local) == "100.64.0.10");
        ++fixtureNetBird;
    }
    auto link = localLink(host, peer, port, pin, cfg, vault, method);
    if (host)
        fixtureHost = link;
    return link;
}
static uint32_t refreshFixture(LDSession* session, const LDVault* vault) {
    luma::Vault isolated;
    auto result = ld_refresh_access(session, nativeOnly(vault, isolated));
    if (result)
        ++fixtureRefreshes;
    return result;
}
// Reproduce a save racing the AppKit polling timer. This only delays
// notifications to the UI, never the transport or the other peer.
static bool deferAppEvents = false;
static int pollFixture(LDSession* session, LDEvent* event) {
    if (simulatedStatus && session == fixtureHost) {
        *event = {};
        event->kind = simulatedStatus;
        simulatedStatus = 0;
        return 1;
    }
    const int result = deferAppEvents ? 0 : ld_poll(session, event);
    // Keep all sockets on loopback. A public session label lets the UI
    // exercise its normal peer-identity path without using local IPs.
    if (result && testingDuplex && session == fixtureHost && event->kind == LD_LIVE)
        snprintf(event->text, sizeof(event->text), "192.168.1.36 · 局域网 · UDP / QUIC");
    return result;
}
#define main desktop_main
#define ld_connect localLink
#define ld_connect_preferred boundFixture
#define ld_refresh_access refreshFixture
#define ld_poll pollFixture
// AppKit can lay out and exercise both windows without putting either on
// the user's screen. Test hosts never register global hotkeys.
static char orderingKey, miniaturizedKey;
static unsigned fixtureFullscreenTransitions = 0;
@interface NSWindow (FixtureOrdering)
- (void)ldMarkShown:(id)sender;
- (void)ldMarkHidden:(id)sender;
- (BOOL)ldShown;
- (void)ldMinimize:(id)sender;
- (void)ldRestore:(id)sender;
- (void)ldToggleFullscreen:(id)sender;
@property (readonly) BOOL ldMinimized;
@end
@implementation NSWindow (FixtureOrdering)
- (void)ldMarkShown:(id)sender {
    objc_setAssociatedObject(self, &orderingKey, @YES, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
}
- (void)ldMarkHidden:(id)sender {
    objc_setAssociatedObject(self, &orderingKey, nil, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
}
- (BOOL)ldShown {
    return [objc_getAssociatedObject(self, &orderingKey) boolValue];
}
- (void)ldMinimize:(id)sender {
    objc_setAssociatedObject(self, &miniaturizedKey, @YES, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    [self ldMarkHidden:sender];
    if ([self.delegate respondsToSelector:@selector(windowDidMiniaturize:)])
        [self.delegate
            windowDidMiniaturize:[NSNotification notificationWithName:NSWindowDidMiniaturizeNotification
                                                               object:self]];
}
- (void)ldRestore:(id)sender {
    objc_setAssociatedObject(self, &miniaturizedKey, nil, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    [self ldMarkShown:sender];
    if ([self.delegate respondsToSelector:@selector(windowDidDeminiaturize:)])
        [self.delegate
            windowDidDeminiaturize:[NSNotification notificationWithName:NSWindowDidDeminiaturizeNotification
                                                                 object:self]];
}
- (BOOL)ldMinimized {
    return [objc_getAssociatedObject(self, &miniaturizedKey) boolValue];
}
- (void)ldToggleFullscreen:(id)sender {
    ++fixtureFullscreenTransitions;
}
@end
// Only the synthetic home window reports a visible frame. It never
// receives an AppKit order or a real miniaturization request.
@interface LDVisibleFixtureHome : NSWindow
@property (nonatomic) NSUInteger zoomCount;
- (BOOL)ldNativeVisible;
@end
@implementation LDVisibleFixtureHome
- (void)zoom:(id)sender {
    self.zoomCount += 1;
}
- (BOOL)isVisible {
    return self.ldShown && !self.ldMinimized;
}
- (BOOL)ldNativeVisible {
    return [super isVisible];
}
@end
@interface NSStatusBar (FixtureTray)
+ (NSStatusBar*)ldUnexpectedStatusBar;
@end
@implementation NSStatusBar (FixtureTray)
+ (NSStatusBar*)ldUnexpectedStatusBar {
    abort();
}
@end
@interface LDHostBoard : NSObject
@property (nonatomic) NSInteger changeCount;
@property (nonatomic) BOOL denyRead;
@property (nonatomic, strong) NSString* value;
@end
@implementation LDHostBoard
#if __MAC_OS_X_VERSION_MAX_ALLOWED >= 150400
- (NSPasteboardAccessBehavior)accessBehavior API_AVAILABLE(macos(15.4)) {
    return self.denyRead ? NSPasteboardAccessBehaviorAlwaysDeny : NSPasteboardAccessBehaviorDefault;
}
#endif
- (NSArray*)types {
    assert(!self.denyRead);
    return @[ NSPasteboardTypeString ];
}
- (NSString*)stringForType:(NSPasteboardType)type {
    assert([type isEqualToString:NSPasteboardTypeString]);
    return _value;
}
@end
static LDHostBoard* fixtureBoard;
@interface NSPasteboard (FixtureBoard)
+ (NSPasteboard*)ldMemoryBoard;
@end
@implementation NSPasteboard (FixtureBoard)
+ (NSPasteboard*)ldMemoryBoard {
    assert(testingDuplex && fixtureBoard);
    return (NSPasteboard*)fixtureBoard;
}
@end
// Exercise the actual accessory views and completion handlers without
// activating the app or displaying authentication dialogs on the desktop.
using SheetResult = void (^)(NSModalResponse);
static char sheetKey, ownerKey, completionKey;
static bool deferSheetRemoval = false;
@interface NSWindow (FixtureSheet)
- (NSWindow*)ldAttachedSheet;
- (NSWindow*)ldSheetParent;
- (void)ldEndSheet:(NSWindow*)window;
- (void)ldEndSheet:(NSWindow*)window returnCode:(NSModalResponse)code;
@end
@implementation NSWindow (FixtureSheet)
- (NSWindow*)ldAttachedSheet {
    NSAlert* sheet = objc_getAssociatedObject(self, &sheetKey);
    return sheet.window;
}
- (NSWindow*)ldSheetParent {
    return objc_getAssociatedObject(self, &ownerKey);
}
- (void)ldEndSheet:(NSWindow*)window {
    [self ldEndSheet:window returnCode:NSModalResponseCancel];
}
- (void)ldEndSheet:(NSWindow*)window returnCode:(NSModalResponse)code {
    assert(self.ldAttachedSheet == window);
    SheetResult done = objc_getAssociatedObject(self, &completionKey);
    auto detach = ^{
      objc_setAssociatedObject(window, &ownerKey, nil, OBJC_ASSOCIATION_ASSIGN);
      objc_setAssociatedObject(self, &sheetKey, nil, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
      objc_setAssociatedObject(self, &completionKey, nil, OBJC_ASSOCIATION_COPY_NONATOMIC);
    };
    if (deferSheetRemoval) {
        // A real AppKit completion can run while its sheet is still attached.
        // Model the dismissal on the following turn of the main run loop.
        deferSheetRemoval = false;
        auto before = fixtureCalls.load();
        if (done)
            done(code);
        assert(self.ldAttachedSheet == window && fixtureCalls == before);
        dispatch_async(dispatch_get_main_queue(), detach);
        return;
    }
    detach();
    if (done)
        done(code);
}
@end
@interface NSAlert (FixtureSheet)
- (void)ldBeginSheetForWindow:(NSWindow*)owner completionHandler:(SheetResult)completion;
@end
@implementation NSAlert (FixtureSheet)
- (void)ldBeginSheetForWindow:(NSWindow*)owner completionHandler:(SheetResult)completion {
    assert(owner && !owner.ldAttachedSheet);
    [self layout];
    assert(!self.window.visible);
    objc_setAssociatedObject(owner, &sheetKey, self, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    objc_setAssociatedObject(self.window, &ownerKey, owner, OBJC_ASSOCIATION_ASSIGN);
    objc_setAssociatedObject(owner, &completionKey, completion, OBJC_ASSOCIATION_COPY_NONATOMIC);
}
@end
// Exercise the real privacy routing. Stub only the OS boundary so a second
// authorization prompt cannot hide behind an overridden application method.
static unsigned screenPermissionChecks = 0, screenPermissionRequests = 0, settingsOpens = 0;
static unsigned trustPermissionRequests = 0;
static BOOL screenAllowed = YES, controlAllowed = YES, canOpenPrivacySettings = YES;
static NSString* settingsPath;
@interface LDPrivacyDestination : NSObject
@property (readonly) NSRunningApplication* frontmostApplication;
- (BOOL)openURL:(NSURL*)url;
@end
@implementation LDPrivacyDestination
// Test launches must never query a real application or the focused control.
- (NSRunningApplication*)frontmostApplication {
    return nil;
}
- (BOOL)openURL:(NSURL*)url {
    assert([url.scheme isEqual:@"x-apple.systempreferences"]);
    // NSURL can treat this custom scheme as opaque, so verify the entire destination.
    NSString* prefix = @"x-apple.systempreferences:com.apple.preference.security?";
    assert([url.absoluteString hasPrefix:prefix]);
    settingsPath = [url.absoluteString substringFromIndex:prefix.length];
    assert([settingsPath isEqual:@"Privacy_ScreenCapture"] ||
           [settingsPath isEqual:@"Privacy_Accessibility"]);
    ++settingsOpens;
    return canOpenPrivacySettings;
}
@end
@interface NSWorkspace (FixtureSettings)
+ (LDPrivacyDestination*)ldSettingsDestination;
@end
@implementation NSWorkspace (FixtureSettings)
+ (LDPrivacyDestination*)ldSettingsDestination {
    return [LDPrivacyDestination new];
}
@end
[[maybe_unused]] static Boolean unexpectedTrustPrompt(CFDictionaryRef) {
    ++trustPermissionRequests;
    return controlAllowed;
}
[[maybe_unused]] static bool unexpectedScreenPrompt() {
    ++screenPermissionRequests;
    return screenAllowed;
}
#define CGRequestScreenCaptureAccess unexpectedScreenPrompt
#define AXIsProcessTrustedWithOptions unexpectedTrustPrompt
#define sharedWorkspace ldSettingsDestination
#define attachedSheet ldAttachedSheet
#define sheetParent ldSheetParent
#define beginSheetModalForWindow ldBeginSheetForWindow
#define endSheet ldEndSheet
#define generalPasteboard ldMemoryBoard
#define makeKeyAndOrderFront ldMarkShown
#define orderOut ldMarkHidden
#define miniaturize ldMinimize
#define deminiaturize ldRestore
#define miniaturized ldMinimized
#define isMiniaturized ldMinimized
#define toggleFullScreen ldToggleFullscreen
#define systemStatusBar ldUnexpectedStatusBar
#define RegisterEventHotKey(a, b, key, ...) ((void)(key), eventNotHandledErr)
#include "../native/mac/main.mm"
#undef sharedWorkspace
#undef AXIsProcessTrustedWithOptions
#undef CGRequestScreenCaptureAccess
#undef makeKeyAndOrderFront
#undef orderOut
#undef miniaturize
#undef deminiaturize
#undef miniaturized
#undef isMiniaturized
#undef toggleFullScreen
#undef systemStatusBar
#undef generalPasteboard
#undef RegisterEventHotKey
#undef ld_connect_preferred
#undef ld_refresh_access
#undef ld_poll
#undef ld_connect
#undef main

// No system keychain, screen, input, general pasteboard or audio devices.
#include "mac-vault.hpp"
static luma::Error fixtureFailure;
@implementation LDDesktop
+ (BOOL)canCapture {
    ++screenPermissionChecks;
    return screenAllowed;
}
+ (BOOL)canControl {
    return controlAllowed;
}
- (instancetype)initWithLink:(luma::Connection)link settings:(LDConfig)cfg error:(luma::Error)error {
    assert(!(cfg.flags & LD_AUDIO) && (testingDuplex || !(cfg.flags & LD_CLIP)));
    if (testingDuplex)
        fixtureFailure = std::move(error);
    link->dimensions(640, 360, LD_AVC);
    return [super init];
}
- (void)start {
    ++host_fixture::starts;
}
- (void)stop {
}
@end

namespace {
using namespace host_fixture;
App* app;
NSWindow* root;
void menuAvailable(NSPopUpButton* button);
unsigned checkPopups(NSView* view) {
    if ([view isKindOfClass:NSPopUpButton.class]) {
        auto button = (NSPopUpButton*)view;
        if (button.enabled)
            menuAvailable(button);
        return unsigned(button.enabled);
    }
    unsigned found = 0;
    for (NSView* child in view.subviews)
        found += checkPopups(child);
    return found;
}
NSPopUpButton* connectionMode(NSView* view) {
    if ([view.identifier isEqual:@"connectionMode"] && [view isKindOfClass:NSPopUpButton.class])
        return (NSPopUpButton*)view;
    for (NSView* child in view.subviews)
        if (auto menu = connectionMode(child))
            return menu;
    return nil;
}
NSButton* buttonFor(NSString* key) {
    return [app valueForKey:key];
}
// Read only in-process state. Never print a code, a password or a web URL.
struct WaitingState {
    LDHome* home = [app valueForKey:@"dashboard"];
    NSString* pin = [home.pin.stringValue copy];
    BOOL ready = home.pinCopy.enabled;
    unsigned calls = fixtureCalls.load();
    void unchanged() const {
        assert(fixtureCalls == calls && home.pinCopy.enabled == ready && [home.pin.stringValue isEqual:pin]);
    }
};
void ready() {
    until(
        [] {
            return bool(buttonFor(@"copyPin").enabled && buttonFor(@"access").enabled && !root.attachedSheet);
        },
        "waiting host");
}
void openAccess() {
    WaitingState previous;
    [app access:nil];
    until([] { return root.attachedSheet != nil; }, "access management");
    previous.unchanged();
}
void answer(NSModalResponse code) {
    assert(root.attachedSheet);
    [root endSheet:root.attachedSheet returnCode:code];
    until([] { return !root.attachedSheet; }, "closing sheet");
}
void launch() {
    app = [App new];
    [app applicationDidFinishLaunching:[NSNotification
                                           notificationWithName:NSApplicationDidFinishLaunchingNotification
                                                         object:NSApp]];
    until([] {return [app valueForKey:@"home"] != nil;}, "keychain completion on main queue");
    root = [app valueForKey:@"home"];
}
void quit() {
    [app disconnect:nil];
    [app stopSharing:nil];
    assert(!buttonFor(@"copyPin").enabled);
    root.delegate = nil;
    [root close];
    root = nil;
    app = nil;
}
void runFor(NSTimeInterval seconds) {
    [NSRunLoop.currentRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:seconds]];
}
void pendingVaultQuit() {
    using namespace test_keychain;
    auto calls = fixtureCalls.load();
    holdRead = dispatch_semaphore_create(0);
    readStarted = dispatch_semaphore_create(0);
    readFinished = dispatch_semaphore_create(0);
    app = [App new];
    [app applicationDidFinishLaunching:[NSNotification notificationWithName:NSApplicationDidFinishLaunchingNotification object:NSApp]];
    until([] {return dispatch_semaphore_wait(readStarted, DISPATCH_TIME_NOW)==0;}, "background vault read");
    assert(![app valueForKey:@"home"] && calls==fixtureCalls);
    [app terminate:nil];
    dispatch_semaphore_signal(holdRead);
    until([] {return dispatch_semaphore_wait(readFinished,DISPATCH_TIME_NOW)==0;}, "cancelled vault read");
    runFor(.05);
    assert(![app valueForKey:@"home"] && calls==fixtureCalls);
    holdRead=readStarted=readFinished=nil;
    app=nil;
    puts("PASS macOS pending authorization keeps Quit usable and cannot launch sharing after exit");
}
void fillUnattended() {
    assert(buttonFor(@"unattended").state);
    for (NSString* key in @[ @"firstPassword", @"secondPassword" ]) {
        auto field = (NSSecureTextField*)[app valueForKey:key];
        assert(field.enabled && [field isKindOfClass:NSSecureTextField.class]);
        field.stringValue = str(phrase);
    }
}
void saveWhileDismissing() {
    NSWindow* sheet = root.attachedSheet;
    assert(sheet && !sheet.attachedSheet);
    deferSheetRemoval = true;
    [root endSheet:sheet returnCode:NSAlertFirstButtonReturn];
    assert(root.attachedSheet == sheet);
    until([&] { return root.attachedSheet != sheet; }, "deferred AppKit dismissal");
}
void resetPermissions(BOOL screen = YES, BOOL control = YES) {
    assert(!app && !root);
    test_keychain::contents = nil;
    test_keychain::denied = false;
    settingsPath = nil;
    settingsOpens = screenPermissionChecks = screenPermissionRequests = trustPermissionRequests = 0;
    fixtureCalls = fixtureHostFlags = fixtureRefreshes = 0;
    screenAllowed = screen;
    controlAllowed = control;
    canOpenPrivacySettings = YES;
}
void checkPrompt(NSWindow* parent, NSString* permission) {
    until([&] { return parent.attachedSheet != nil; }, "permission guidance");
    NSAlert* prompt = objc_getAssociatedObject(parent, &sheetKey);
    assert([prompt.messageText containsString:permission] && prompt.buttons.count == 2);
    assert([prompt.informativeText containsString:@"「＋」"]);
    assert([prompt.buttons.firstObject.title isEqual:@"打开系统设置"] &&
           [prompt.buttons.lastObject.title isEqual:@"取消"]);
    assert(!buttonFor(@"copyPin").enabled && !fixtureCalls);
    assert(!screenPermissionRequests && !trustPermissionRequests);
}
void respondToPrompt(NSWindow* parent, BOOL accept) {
    NSWindow* sheet = parent.attachedSheet;
    assert(sheet);
    [parent endSheet:sheet returnCode:accept ? NSAlertFirstButtonReturn : NSAlertSecondButtonReturn];
    until([&] { return sheet != parent.attachedSheet; }, "dismiss permission guidance");
    assert(!screenPermissionRequests && !trustPermissionRequests);
}
void selectUnattended(NSString* missing, bool startup = false) {
    openAccess();
    NSWindow* form = root.attachedSheet;
    [buttonFor(startup ? @"loginItem" : @"unattended") performClick:nil];
    if (missing)
        checkPrompt(form, missing);
    else
        assert(!form.attachedSheet);
    assert(buttonFor(@"unattended").state && root.attachedSheet == form);
    assert(!fixtureCalls && !test_keychain::contents && !screenPermissionRequests && !settingsOpens);
}
void saveNeeding(NSString* missing) {
    selectUnattended(missing);
    respondToPrompt(root.attachedSheet, NO);
    fillUnattended();
    saveWhileDismissing();
    assert(luma::enabled(luma::readVault()) && !settingsOpens);
    checkPrompt(root, missing);
}
void verifyIdle(unsigned previous = 0) {
    if ([app respondsToSelector:@selector(applicationDidBecomeActive:)])
        [app applicationDidBecomeActive:[NSNotification
                                            notificationWithName:NSApplicationDidBecomeActiveNotification
                                                          object:NSApp]];
    runFor(1.15); // Longer than either the permission poll or the ordinary rearm timer.
    assert(fixtureCalls == previous && !buttonFor(@"copyPin").enabled && !root.attachedSheet);
}
void permissionFlow() {
    // One user action must not trigger both the native prompt and the URL.
    for (bool screen : {true, false}) {
        resetPermissions(!screen, screen);
        launch();
        [app share:nil];
        checkPrompt(root, screen ? @"录屏" : @"辅助功能");
        assert(!settingsOpens && !screenPermissionRequests && !trustPermissionRequests);
        respondToPrompt(root, YES);
        until([] { return settingsOpens == 1; }, "one direct privacy destination");
        assert([settingsPath isEqual:(screen ? @"Privacy_ScreenCapture" : @"Privacy_Accessibility")]);
        assert(!screenPermissionRequests && !trustPermissionRequests && !fixtureCalls);
        quit();
    }
    puts("PASS manual sharing opens one privacy pane without a second macOS request");

    resetPermissions(NO, YES);
    launch();
    [app share:nil];
    checkPrompt(root, @"录屏");
    NSWindow* initial = root.attachedSheet;
    [app share:nil];
    assert(root.attachedSheet == initial);
    screenAllowed = YES; // Granted in Settings while the sheet was still up.
    respondToPrompt(root, YES);
    assert(!settingsOpens && !fixtureCalls);
    quit();

    resetPermissions(YES, NO);
    launch();
    selectUnattended(@"辅助功能", true);
    canOpenPrivacySettings = NO;
    respondToPrompt(root.attachedSheet, YES);
    auto fallback = (NSTextField*)[app valueForKey:@"loginHint"];
    until([&] { return bool([fallback.stringValue containsString:@"请手动打开"]); }, "inline fallback hint");
    runFor(.86);
    assert([fallback.stringValue containsString:@"辅助功能"] && settingsOpens == 1);
    assert(!root.attachedSheet.attachedSheet && !test_keychain::contents && !fixtureCalls);
    answer(NSAlertSecondButtonReturn);
    quit();
    puts("PASS duplicate sharing, externally granted access and failed deep links never reopen Settings");

    resetPermissions();
    launch();
    selectUnattended(nil);
    fillUnattended();
    saveWhileDismissing();
    assert(luma::enabled(luma::readVault()));
    ready();
    runFor(.82);
    assert(fixtureCalls == 1);
    assert(buttonFor(@"copyPin").enabled && !root.attachedSheet && !settingsOpens);
    quit();
    puts("PASS unattended Save starts one listener after deferred sheet dismissal");

    resetPermissions();
    launch();
    selectUnattended(nil);
    fillUnattended();
    deferSheetRemoval = true;
    [root endSheet:root.attachedSheet returnCode:NSAlertFirstButtonReturn];
    assert(root.attachedSheet && luma::enabled(luma::readVault()));
    [app stopSharing:nil];
    verifyIdle();
    quit();
    puts("PASS explicit stop during Save cancels the deferred start");

    // Unsaved changes may offer guidance; they never grant access or listen.
    resetPermissions(NO, NO);
    launch();
    selectUnattended(@"录屏");
    respondToPrompt(root.attachedSheet, NO);
    answer(NSAlertSecondButtonReturn);
    verifyIdle();
    assert(!settingsOpens && !test_keychain::contents);
    quit();

    resetPermissions(YES, NO);
    launch();
    selectUnattended(@"辅助功能", true);
    respondToPrompt(root.attachedSheet, YES);
    until([] { return settingsOpens == 1; }, "manual settings action");
    assert([settingsPath isEqual:@"Privacy_Accessibility"]);
    answer(NSAlertSecondButtonReturn);
    controlAllowed = YES;
    verifyIdle();
    assert(!test_keychain::contents && luma::loginState() == luma::LoginState::Off);
    quit();
    resetPermissions(NO, NO);
    launch();
    selectUnattended(@"录屏");
    respondToPrompt(root.attachedSheet, YES);
    until([] { return settingsOpens == 1; }, "unsaved screen settings");
    assert([settingsPath isEqual:@"Privacy_ScreenCapture"]);
    [buttonFor(@"unattended") performClick:nil];
    screenAllowed = YES;
    runFor(.9);
    assert(!buttonFor(@"unattended").state && !root.attachedSheet.attachedSheet);
    assert(!fixtureCalls && !test_keychain::contents && settingsOpens == 1);
    answer(NSAlertSecondButtonReturn);
    quit();
    puts(
        "PASS immediate guidance for unattended and login-item toggles, unchecking or cancelling stays idle");

    // Completing both operating system steps while editing must not save
    // the draft implicitly, or start sharing before the user presses Save.
    resetPermissions(NO, NO);
    launch();
    selectUnattended(@"录屏");
    NSWindow* draft = root.attachedSheet;
    respondToPrompt(draft, YES);
    until([] { return settingsOpens == 1; }, "editing screen settings");
    assert([settingsPath isEqual:@"Privacy_ScreenCapture"]);
    screenAllowed = YES;
    checkPrompt(draft, @"辅助功能");
    respondToPrompt(draft, YES);
    until([] { return settingsOpens == 2; }, "editing accessibility settings");
    assert([settingsPath isEqual:@"Privacy_Accessibility"]);
    controlAllowed = YES;
    auto hint = (NSTextField*)[app valueForKey:@"loginHint"];
    until([&] { return bool([hint.stringValue containsString:@"权限已就绪"]); }, "authorized draft");
    assert(root.attachedSheet == draft && !draft.attachedSheet && !test_keychain::contents && !fixtureCalls);
    fillUnattended();
    saveWhileDismissing();
    ready();
    assert(fixtureCalls == 1 && settingsOpens == 2 && luma::enabled(luma::readVault()));
    quit();
    puts("PASS completing both permission steps before Save leaves the draft private until Save");

    for (bool denied : {false, true}) {
        resetPermissions(YES, NO);
        launch();
        selectUnattended(@"辅助功能");
        respondToPrompt(root.attachedSheet, NO);
        fillUnattended();
        if (denied)
            test_keychain::denied = true;
        else
            ((NSSecureTextField*)[app valueForKey:@"secondPassword"]).stringValue = @"does not match";
        [root endSheet:root.attachedSheet returnCode:NSAlertFirstButtonReturn];
        runFor(.25);
        test_keychain::denied = false;
        assert(!test_keychain::contents && !fixtureCalls && !settingsOpens);
        assert(root.attachedSheet && !root.attachedSheet.attachedSheet);
        answer(NSAlertSecondButtonReturn);
        verifyIdle();
        quit();
    }
    puts("PASS invalid or failed access saves neither open settings nor start sharing");

    resetPermissions(NO, NO);
    auto stored = luma::readVault();
    assert(ld_vault_configure(stored.get(), LD_ACCESS_PERSONAL, phrase.c_str()));
    assert(luma::storeVault(stored.get()));
    launch();
    verifyIdle();
    assert(!screenPermissionRequests && !settingsOpens);
    quit();
    puts("PASS already-enabled startup waits for missing permission without opening settings or prompting");

    resetPermissions(NO, YES);
    launch();
    saveNeeding(@"录屏");
    respondToPrompt(root, NO);
    screenAllowed = YES;
    verifyIdle();
    assert(!settingsOpens && luma::enabled(luma::readVault()));
    quit();

    resetPermissions(YES, NO);
    launch();
    saveNeeding(@"辅助功能");
    respondToPrompt(root, YES);
    until([] { return settingsOpens == 1; }, "accessibility settings");
    assert([settingsPath isEqual:@"Privacy_Accessibility"]);
    [app stopSharing:nil];
    controlAllowed = YES;
    verifyIdle();
    quit();
    puts("PASS declined permission or explicit stop cancels automatic starts, including after activation");

    resetPermissions(NO, NO);
    launch();
    saveNeeding(@"录屏");
    respondToPrompt(root, YES);
    until([] { return settingsOpens == 1; }, "screen settings");
    assert([settingsPath isEqual:@"Privacy_ScreenCapture"]);
    screenAllowed = YES;
    checkPrompt(root, @"辅助功能");
    respondToPrompt(root, YES);
    until([] { return settingsOpens == 2; }, "second settings action");
    assert([settingsPath isEqual:@"Privacy_Accessibility"] && !fixtureCalls);
    controlAllowed = YES;
    ready();
    runFor(.82);
    assert(fixtureCalls == 1 && !(fixtureHostFlags & LD_VIEW_ONLY));
    quit();

    resetPermissions(YES, NO);
    launch();
    buttonFor(@"viewOnly").state = NSControlStateValueOn;
    selectUnattended(nil);
    fillUnattended();
    saveWhileDismissing();
    ready();
    assert(fixtureCalls == 1 && (fixtureHostFlags & LD_VIEW_ONLY) && !settingsOpens);
    quit();
    resetPermissions();
    puts("PASS authorized settings resume once without another click and view-only skips accessibility");
}
void storageFaults() {
    using namespace luma;
    auto active = readVault();
    assert(active && !enabled(active) && storeVault(active.get()));
    auto next = copyVault(active);
    assert(ld_vault_configure(next.get(), 1, phrase.c_str()));
    test_keychain::denied = true;
    assert(!commit(active, std::move(next)) && !enabled(active) && !readVault());
    launch();
    assert(!buttonFor(@"request").enabled && !buttonFor(@"copyPin").enabled);
    [app access:nil];
    assert(!root.attachedSheet);
    quit();
    test_keychain::denied = false;
    next = copyVault(active);
    assert(ld_vault_configure(next.get(), 1, phrase.c_str()));
    assert(commit(active, std::move(next)) && enabled(readVault()));
    next = copyVault(active);
    assert(ld_vault_configure(next.get(), 0, ""));
    test_keychain::denied = true;
    assert(!commit(active, std::move(next)) && enabled(active));
    test_keychain::denied = false;
    assert(enabled(readVault()));
    test_keychain::contents = [@"bad data" dataUsingEncoding:NSUTF8StringEncoding];
    assert(!readVault());
    launch();
    assert(!buttonFor(@"request").enabled && !buttonFor(@"copyPin").enabled);
    quit();
    test_keychain::contents = nil;
    puts("PASS macOS private vault double rejected locked and corrupt stores, kept prior policy after failed "
         "save");
}
void accessPolicy() {
    using namespace luma;
    using namespace luma::ui;
    auto current = readVault();
    AccessForm form(current, bindingKey());
    assert(!form.waiting && !form.startup && !form.personal);
    form.toggle(AccessChange::Startup, true);
    assert(form.waiting && form.personal && form.startup);
    form.toggle(AccessChange::Startup, false);
    assert(!form.waiting && !form.startup);
    form.toggle(AccessChange::Startup, true);
    assert(form.apply(current, current, "12345", form.index("netbird"), saveBinding) ==
           AccessResult::InvalidPassword);
    assert(bindingKey().empty() && !enabled(current) && loginState() == LoginState::Off);
    assert(form.apply(current, current, "123456", form.index("netbird"), [](auto&) { return false; }) ==
           AccessResult::NetworkFailed);
    assert(bindingKey().empty() && !enabled(current) && loginState() == LoginState::Off);
    test_keychain::denied = true;
    assert(form.apply(current, current, "abc123", form.index("netbird"), saveBinding) ==
           AccessResult::VaultFailed);
    test_keychain::denied = false;
    assert(bindingKey().empty() && !enabled(current) && loginState() == LoginState::Off);
    auto ask = copyVault(current);
    assert(ld_vault_configure(ask.get(), LD_ACCESS_ASK, "abcdef"));
    AccessForm prior(ask, bindingKey());
    prior.toggle(AccessChange::Startup, true);
    assert(prior.flags() == LD_ACCESS_ASK);
    prior.toggle(AccessChange::Personal, true);
    prior.toggle(AccessChange::Personal, false);
    assert(prior.flags() == LD_ACCESS_ASK);
    puts("PASS 6-character passwords, explicit stricter mode retained, failed access writes rolled back "
         "before startup");
}
void dashboard() {
    using namespace luma;
    auto d = (LDHome*)[app valueForKey:@"dashboard"];
    auto layout = [&] { [root.contentView layoutSubtreeIfNeeded]; };
    layout();
    {
        LDRoute test;
        test.endpoint = test.origin = "100.90.12.35 · 组网地址 · UDP / QUIC";
        LDStats s{};
        s.transport = s.route = 1;
        s.routes = s.netbird = 2;
        s.origin_rtt_us = 24300;
        s.route_rtt_us = 580;
        [app updateRoute:test hosting:YES stats:s];
        assert([d.mode.stringValue containsString:@"局域网直连"] &&
               ![d.mode.stringValue containsString:@"100.90."]);
        assert([transportDetails(s) containsString:@"原路 RTT 24.3 ms"] &&
               [transportDetails(s) containsString:@"当前 RTT 0.6 ms"] &&
               ![transportDetails(s) containsString:@"NetBird"]);
        s.route = 3;
        [app updateRoute:test hosting:YES stats:s];
        assert([d.mode.stringValue containsString:@"Luma 自动打洞"]);
        s.route = 4;
        s.transport = 2;
        s.path_rtt_ms = 8;
        [app updateRoute:test hosting:YES stats:s];
        assert([d.mode.stringValue containsString:@"TCP 兜底"] &&
               ![d.mode.stringValue containsString:@"UDP"] && ![d.mode.stringValue containsString:@"100.90."]);
        assert([transportDetails(s) containsString:@"QUIC 数据包往返 8 ms"]);
        s.route = 5;
        s.transport = 1;
        [app updateRoute:test hosting:YES stats:s];
        assert([d.mode.stringValue containsString:@"组网中继"] && ![d.mode.stringValue containsString:@"直连"]);
        s.route = 0;
        [app updateRoute:test hosting:YES stats:s];
        assert([d.mode.stringValue containsString:@"100.90.12.35"] &&
               ui::sessionEndpoint(test.endpoint) == "100.90.12.35");
        [app mode];
        layout();
    }
    auto original = str(bindingKey());
    for (NSString* key in @[ @"netbird", @"tailscale", @"auto", original ]) {
        auto index = [d.addresses indexOfItemWithRepresentedObject:key];
        assert(index >= 0);
        menuAvailable(d.addresses);
        [d.addresses.menu performActionForItemAtIndex:index];
        assert(bindingKey() == key.UTF8String);
        if ([key isEqual:@"netbird"] || [key isEqual:@"auto"]) {
            auto ips = webAddresses();
            assert(ips.size() == 1 && ips.front() == "100.64.0.10");
        }
        if ([key isEqual:@"tailscale"])
            assert(webAddresses().empty());
    }
    puts("PASS macOS sidebar selection changes the shared address, including HTTPS, and survives refresh");
    assert(d.automatic.state);
    [d.automatic performClick:nil];
    assert(!d.automatic.state);
    [d.automatic performClick:nil];
    assert([prefs() boolForKey:@"autoDiscover"]);
    [d.tabs[2] performClick:nil];
    layout();
    assert(!d.tiles[0].hidden && d.tiles[1].hidden);
    d.search.stringValue = @"other";
    [d controlTextDidChange:[NSNotification notificationWithName:NSControlTextDidChangeNotification
                                                          object:d.search]];
    layout();
    assert(d.tiles[0].hidden);
    d.search.stringValue = @"NETBIRD";
    [d controlTextDidChange:[NSNotification notificationWithName:NSControlTextDidChangeNotification
                                                          object:d.search]];
    layout();
    assert(!d.tiles[0].hidden);
    [d.method selectItemAtIndex:LD_PASSWORD];
    [app changeMethod:d.method];
    assert(d.request.enabled && d.request.state);
    d.code.stringValue = @"temporary";
    [d.tiles[0].use performClick:nil];
    assert([d.peer.stringValue isEqualToString:@"100.90.12.35"]);
    assert(!d.code.stringValue.length && d.method.indexOfSelectedItem == LD_PASSWORD && d.connect.enabled);
    [d.automatic performClick:nil];
    assert(![prefs() boolForKey:@"autoDiscover"]);
    [prefs() removeObjectForKey:@"autoDiscover"];
    [d resetSearch:nil];
    [d.method selectItemAtIndex:LD_PIN];
    [app changeMethod:d.method];
    assert(!d.request.state);
    [app files:nil];
    auto files = (LDTransfers*)[app valueForKey:@"fileView"];
    assert(files && !files.accept.enabled && !files.cancel.enabled);
    [app closeFiles];
    [app settings:nil];
    until([] { return root.attachedSheet != nil; }, "settings");
    assert(checkPopups(root.attachedSheet.contentView) >= 3);
    auto chooseMode = [](unsigned from, unsigned to) {
        auto menu = connectionMode(root.attachedSheet.contentView);
        assert(menu && menu.numberOfItems == 3 && menu.indexOfSelectedItem == from);
        [menu selectItemAtIndex:to];
        [menu sendAction:menu.action to:menu.target];
        auto hint = (NSTextField*)[app valueForKey:@"networkHint"];
        assert([hint.stringValue isEqual:str(networkModes[to].hint)]);
        assert([menu.titleOfSelectedItem isEqual:str(networkModes[to].title)]);
    };
    chooseMode(0, 1);
    auto clip = (NSSwitch*)[app valueForKey:@"clipboardOption"];
    auto file = (NSSwitch*)[app valueForKey:@"filesOption"];
    assert(!clip.state && !file.enabled);
    clip.state = NSControlStateValueOn;
    [app clipChanged:clip];
    assert(file.enabled);
    file.state = NSControlStateValueOn;
    clip.state = NSControlStateValueOff;
    [app clipChanged:clip];
    assert(!file.enabled && !file.state);
    answer(NSAlertSecondButtonReturn);
    assert(networkFlags() == 0);
    unsigned prior = 0;
    for (auto i : {1u, 2u, 0u}) {
        [app settings:nil];
        until([] { return root.attachedSheet != nil; }, "network settings");
        chooseMode(prior, i);
        answer(NSAlertFirstButtonReturn);
        assert(networkFlags() == networkModes[i].flags && !([app sessionFlags] & (LD_TCP_ONLY | LD_UDP_ONLY)));
        assert([d.mode.stringValue containsString:str(networkModes[i].title)]);
        assert(buttonFor(@"restoreAuto").hidden == !i);
        prior = i;
    }
    puts("PASS macOS automatic, UDP-only and TCP-only preferences never restrict sharing");
    puts("PASS macOS NetBird dashboard, secure reselection, file panel and consent dependencies");
    // Exercise the standalone test app's preference store without the
    // read-only launch overrides used during automatic host tests.
    auto previous = [prefs() volatileDomainForName:NSArgumentDomain];
    NSMutableDictionary* editable = [previous mutableCopy];
    [editable removeObjectsForKeys:@[ @"clipboard", @"fileTransfer" ]];
    [prefs() removeVolatileDomainForName:NSArgumentDomain];
    [prefs() setVolatileDomain:editable forName:NSArgumentDomain];
    unsigned flags = LD_CLIP | LD_FILES;
    auto calls = fixtureCalls.load();
    for (bool allow : {true, false}) {
        [app settings:nil];
        until([] { return root.attachedSheet != nil; }, "file permissions");
        clip = (NSSwitch*)[app valueForKey:@"clipboardOption"];
        file = (NSSwitch*)[app valueForKey:@"filesOption"];
        if (!allow)
            assert(clip.state && file.state && file.enabled);
        clip.state = allow ? NSControlStateValueOn : NSControlStateValueOff;
        [app clipChanged:clip];
        assert(bool(file.enabled) == allow);
        if (allow)
            file.state = NSControlStateValueOn;
        else
            assert(!file.state);
        answer(NSAlertFirstButtonReturn);
        until([&] { return ([app sessionFlags] & flags) == (allow ? flags : 0u); }, "saved file flags");
        assert(fixtureCalls == calls && bool([prefs() boolForKey:@"fileTransfer"]) == allow);
    }
    [prefs() removeVolatileDomainForName:NSArgumentDomain];
    [prefs() setVolatileDomain:previous forName:NSArgumentDomain];
    puts("PASS macOS saves both clipboard flags, reopens with files enabled, clears both when disabled");
}
void chooseNetwork(NSString* key) {
    auto box = (NSPopUpButton*)[app valueForKey:@"bindingPicker"];
    auto index = [box indexOfItemWithRepresentedObject:key];
    assert(index >= 0);
    menuAvailable(box);
    [box.menu performActionForItemAtIndex:index];
    assert(box.indexOfSelectedItem == index);
}
void networkAccess() {
    using namespace luma;
    auto network = [] { return (NSPopUpButton*)[app valueForKey:@"bindingPicker"]; };
    openAccess();
    assert(network().numberOfItems >= 3 && [network().selectedItem.representedObject isEqual:@""]);
    if ([network() indexOfItemWithRepresentedObject:@"auto"] >= 0) {
        chooseNetwork(@"auto");
        assert([[(NSTextField*)[app valueForKey:@"bindingHint"] stringValue] containsString:@"Tailscale"]);
    }
    chooseNetwork(@"netbird");
    assert([[(NSTextField*)[app valueForKey:@"bindingHint"] stringValue] containsString:@"网页"]);
    [buttonFor(@"loginItem") performClick:nil];
    assert(buttonFor(@"unattended").state && buttonFor(@"personal").state);
    answer(NSAlertSecondButtonReturn);
    assert(loginState() == LoginState::Off && bindingKey().empty());
    openAccess();
    chooseNetwork(@"netbird");
    answer(NSAlertFirstButtonReturn);
    until([] { return bindingKey() == "netbird"; }, "standalone network selection");
    assert(loginState() == LoginState::Off && !enabled(readVault()));
    openAccess();
    assert([network().selectedItem.representedObject isEqual:@"netbird"] && !buttonFor(@"loginItem").state);
    chooseNetwork(@"");
    answer(NSAlertFirstButtonReturn);
    until([] { return bindingKey().empty(); }, "all network interfaces");
    puts("PASS macOS startup and network changes staged until Save, NetBird without unattended access");
}
LDWebPanel* browserPanel(NSView* rootView) {
    if ([rootView isKindOfClass:LDWebPanel.class])
        return (LDWebPanel*)rootView;
    for (NSView* child in rootView.subviews)
        if (auto match = browserPanel(child))
            return match;
    return nil;
}
LDWebPanel* openBrowser() {
    auto home = (LDHome*)[app valueForKey:@"dashboard"];
    WaitingState previous;
    assert(home.web.enabled);
    [home.web performClick:nil];
    until([] { return bool(browserPanel(root.attachedSheet.contentView)); }, "browser management");
    previous.unchanged();
    return browserPanel(root.attachedSheet.contentView);
}
void browserAccess() {
    using namespace luma;
    auto panel = openBrowser();
    assert(!panel.links.enabled && !panel.allowControl.state && !panel.linkCopy.enabled);
    assert(panel.sites.numberOfItems == 2);
    [panel.create performClick:nil];
    assert(webRows(readVault()).empty());
    panel.nameField.stringValue = @"家中平板";
    test_keychain::denied = true;
    [panel.create performClick:nil];
    test_keychain::denied = false;
    assert(webRows(readVault()).empty() && !panel.linkCopy.enabled);
    [panel.create performClick:nil];
    auto v = readVault();
    auto rows = webRows(v);
    assert(rows.size() == 1 && rows[0].viewOnly && rows[0].enabled && panel.linkCopy.enabled);
    assert(panel.renew.enabled && webFingerprint(v).size() == 95);
    assert([panel.linkCopy.title isEqualToString:@"复制并开始共享"]);
    auto only = panel.linkOnly;
    assert(only.enabled && !only.hidden && [only.title isEqualToString:@"仅复制"]);
    [only performClick:nil]; // LUMA_VAULT_TEST routes to a private sink.
    auto feedback = (NSTextField*)[panel valueForKey:@"feedback"];
    assert([feedback.stringValue containsString:@"已复制"] && ![feedback.stringValue containsString:@"#"]);
    assert([feedback.stringValue containsString:@"开始共享"] && root.attachedSheet && !fixtureCalls);
    simulateWebPasteboardBusy = true;
    [panel.linkCopy performClick:nil];
    simulateWebPasteboardBusy = false;
    assert(root.attachedSheet && !fixtureCalls && !panel.startRequested && panel.linkCopy.enabled);
    assert([feedback.stringValue containsString:@"复制失败"]);
    [panel.toggle performClick:nil];
    assert(!panel.linkCopy.enabled && !only.enabled && !webRows(readVault())[0].enabled);
    [panel.toggle performClick:nil];
    panel.nameField.stringValue = @"家中电脑";
    panel.allowControl.state = NSControlStateValueOn;
    [panel.create performClick:nil];
    assert(!panel.allowControl.state && panel.links.indexOfSelectedItem == 1);
    menuAvailable(panel.links);
    menuAvailable(panel.sites);
    for (int index : {0, 1}) {
        [panel.links.menu performActionForItemAtIndex:index];
        assert(panel.links.indexOfSelectedItem == index);
    }
    rows = webRows(readVault());
    assert(rows.size() == 2 && rows.front().viewOnly && !rows.back().viewOnly);
    auto confirm = [&](NSButton* button, bool accept) {
        auto sheet = root.attachedSheet;
        [button performClick:nil];
        until([&] { return sheet.attachedSheet != nil; }, "browser action confirmation");
        [sheet endSheet:sheet.attachedSheet
             returnCode:accept ? NSAlertSecondButtonReturn : NSAlertFirstButtonReturn];
        until([&] { return sheet.attachedSheet == nil; }, "browser confirmation dismissed");
    };
    confirm(panel.removeLink, false);
    assert(webRows(readVault()).size() == 2);
    confirm(panel.rotate, true);
    until([&] { return bool([feedback.stringValue containsString:@"已重新生成"]); }, "link rotation");
    confirm(panel.renew, true);
    until([&] { return webFingerprint(v) != webFingerprint(readVault()); }, "certificate renewal");
    assert(saveBinding("tailscale"));
    [panel.linkCopy performClick:nil];
    assert([feedback.stringValue containsString:@"复制失败"]);
    [panel refresh:nil];
    assert(root.attachedSheet && !fixtureCalls && !panel.linkCopy.enabled && !only.enabled &&
           !panel.sites.enabled);
    assert(saveBinding(""));
    [panel refresh:nil];
    assert(panel.linkCopy.enabled && panel.sites.enabled);
    confirm(panel.removeLink, true);
    until([&] { return webRows(readVault()).size() == 1; }, "remove first link");
    answer(NSAlertFirstButtonReturn);
    assert(!fixtureCalls);
    [prefs() setBool:YES forKey:@"tcp"];
    panel = openBrowser();
    assert([panel.linkCopy.title containsString:@"共享"] && !panel.linkOnly.hidden);
    [panel.linkOnly performClick:nil];
    assert(root.attachedSheet && !fixtureCalls);
    answer(NSAlertFirstButtonReturn);
    panel = openBrowser();
    auto checks = screenPermissionChecks;
    [panel.linkCopy performClick:nil];
    until([] { return !root.attachedSheet && buttonFor(@"copyPin").enabled; }, "manual browser sharing");
    assert(screenPermissionChecks > checks && fixtureCalls == 1 && !enabled(readVault()));
    assert(bindingKey().empty() && networkFlags() == LD_TCP_ONLY);
    WaitingState waiting;
    [app settings:nil];
    until([] { return root.attachedSheet != nil; }, "change viewer policy while sharing");
    auto mode = connectionMode(root.attachedSheet.contentView);
    assert(mode && mode.indexOfSelectedItem == 2);
    [mode selectItemAtIndex:1];
    answer(NSAlertFirstButtonReturn);
    until([] { return networkFlags() == LD_UDP_ONLY; }, "viewer UDP-only preference");
    waiting.unchanged();
    [buttonFor(@"restoreAuto") performClick:nil];
    assert(!networkFlags());
    waiting.unchanged();
    [app stopSharing:nil];
    assert(!buttonFor(@"copyPin").enabled);
    panel = openBrowser();
    confirm(panel.removeLink, true);
    until([&] { return webRows(readVault()).empty(); }, "remove final link");
    assert(!panel.linkCopy.enabled && !panel.renew.enabled);
    answer(NSAlertFirstButtonReturn);
    assert(!test_keychain::contents);
    puts("PASS macOS web sharing with TCP viewer preference, viewer policy never rebinds the host");
    puts("PASS macOS private browser links, creation, control opt-in, copy, network loss, rotation and "
         "removal");
}
void browserLimits() {
    using namespace luma;
    auto active = readVault();
    ui::WebForm data(active, true);
    assert(data.rows.empty() && !data.add("", false));
    for (unsigned i = 0; i < ui::WebForm::limit; ++i)
        assert(data.add("平板", true));
    assert(data.rows.size() == 8 && data.full() && !data.add("第九条", false));
    assert(data.title(0) != data.title(1) && data.details().find("仅查看") != std::string::npos);
    assert(data.copy([](const std::string& url) {
        return url.starts_with("https://192.168.1.20:49329/#") && url.size() == url.find('#') + 65;
    }));
    assert(data.edit(ui::WebForm::Disable));
    assert(!data.copy([](const std::string&) {
        abort();
        return false;
    }));
    while (data.available())
        assert(data.edit(ui::WebForm::Remove));
    assert(!data.full() && !data.canCopy() && !test_keychain::contents);
    puts("PASS eight links, distinct labels, view-only override and disabled-link copy suppression");
}
void exercise() {
    luma::LanPicker listed;
    assert(listed.refresh() && listed.rows.size() == 3 && listed.rows[2].ip == "100.90.12.35");
    assert(listed.rows[2].name.find("NetBird") != std::string::npos);
    assert(listed.rows[0].name.find("支持 UDP") != std::string::npos);
    puts("PASS native picker combines LAN and VPN results");
    [prefs() removeObjectForKey:@"autoDiscover"];
    [prefs() setBool:YES forKey:@"tcp"];
    launch();
    assert(networkFlags() == LD_TCP_ONLY && !buttonFor(@"restoreAuto").hidden);
    assert([buttonFor(@"restoreAuto").toolTip containsString:@"延迟最低"]);
    [buttonFor(@"restoreAuto") performClick:nil];
    assert(buttonFor(@"restoreAuto").hidden && !networkFlags());
    [prefs() removeObjectForKey:@"tcp"];
    puts("PASS macOS retained legacy TCP and switched to automatic UDP-first routing");
    dashboard();
    networkAccess();
    browserAccess();
    auto priorCalls = fixtureCalls.load();
    [app nearby:nil];
    [root.contentView layoutSubtreeIfNeeded];
    auto home = (LDHome*)[app valueForKey:@"dashboard"];
    assert(!root.attachedSheet && !home.tiles[0].hidden);
    [home.tiles[0].use performClick:nil];
    auto targetField = (NSComboBox*)[app valueForKey:@"peer"];
    until([&] { return bool([targetField.stringValue isEqualToString:@"192.168.1.36"]); }, "LAN auto-fill");
    assert(buttonFor(@"connect").enabled);
    targetField.stringValue = @"";
    puts("PASS macOS LAN picker filled selected IP without connecting");
    assert(!buttonFor(@"copyPin").enabled);
    openAccess();
    [buttonFor(@"loginItem") performClick:nil];
    assert(buttonFor(@"unattended").state && buttonFor(@"personal").state);
    [buttonFor(@"personal") performClick:nil];
    assert(!buttonFor(@"personal").state);
    assert([app valueForKey:@"firstPassword"]);
    for (NSString* name in @[ @"firstPassword", @"secondPassword" ]) {
        auto field = (NSSecureTextField*)[app valueForKey:name];
        assert(field.enabled && [field isKindOfClass:NSSecureTextField.class]);
        field.stringValue = str(phrase);
    }
    chooseNetwork(@"tailscale"); // Simulated Tailscale is disconnected.
    answer(NSAlertFirstButtonReturn);
    until([] { return bool([buttonFor(@"host").title isEqualToString:@"暂停等待"]); },
          "waiting for simulated VPN");
    assert(fixtureCalls == priorCalls && !buttonFor(@"copyPin").enabled);
    [buttonFor(@"host") performClick:nil];
    assert(buttonFor(@"access").enabled);
    openAccess();
    chooseNetwork(@"netbird");
    answer(NSAlertFirstButtonReturn);
    ready();
    assert(fixtureCalls == priorCalls + 1 && fixtureNetBird == 1);
    WaitingState netbird;
    auto panel = openBrowser();
    assert(panel.sites.numberOfItems == 1 && panel.linkOnly.hidden &&
           [panel.linkCopy.title isEqualToString:@"复制 HTTPS 链接"]);
    auto updates = fixtureRefreshes;
    panel.nameField.stringValue = @"复制测试";
    [panel.create performClick:nil];
    assert(panel.linkCopy.enabled);
    until([&] { return fixtureRefreshes > updates; }, "update active browser access");
    netbird.unchanged();
    assert(luma::saveBinding("tailscale")); // The selected address has gone offline.
    [panel.linkCopy performClick:nil];
    assert(root.attachedSheet && !panel.linkCopy.enabled && fixtureCalls == priorCalls + 1);
    assert(luma::saveBinding("netbird"));
    [panel refresh:nil];
    [panel.linkCopy performClick:nil];
    auto feedback = (NSTextField*)[panel valueForKey:@"feedback"];
    assert(root.attachedSheet && [feedback.stringValue containsString:@"已复制"] &&
           [feedback.stringValue containsString:@"继续运行"]);
    assert(![feedback.stringValue containsString:@"#"] && !panel.startRequested);
    netbird.unchanged();
    answer(NSAlertFirstButtonReturn);
    ready();
    netbird.unchanged();
    assert(fixtureNetBird == 1);
    panel = openBrowser();
    updates = fixtureRefreshes;
    [panel apply:luma::ui::WebForm::Remove];
    assert(luma::webRows(luma::readVault()).empty());
    until([&] { return fixtureRefreshes > updates; }, "remove active browser access");
    answer(NSAlertFirstButtonReturn);
    ready();
    netbird.unchanged();
    puts("PASS macOS copying a link during active sharing keeps management open and preserves the same "
         "listener");
    puts("PASS macOS no listen while offline, pause, then NetBird address selected before loopback "
         "substitution");
    assert(enabled(luma::readVault()));
    assert(luma::loginState() == luma::LoginState::On);
    openAccess();
    assert(!buttonFor(@"personal").state && buttonFor(@"loginItem").state);
    answer(NSAlertSecondButtonReturn);
    ready();
    netbird.unchanged();
    updates = fixtureRefreshes;
    phrase += std::to_string(ld_pin());
    openAccess();
    fillUnattended();
    saveWhileDismissing();
    until([&] { return fixtureRefreshes > updates; }, "hot password update");
    netbird.unchanged();
    auto client = login(LD_PASSWORD);
    joined(client, 1);
    assert(!root.attachedSheet);
    WaitingState connected;
    panel = openBrowser();
    assert([panel.linkCopy.title isEqualToString:@"复制 HTTPS 链接"]);
    answer(NSAlertFirstButtonReturn);
    connected.unchanged();
    // The binding resolver is synthetic. Check the selected interface
    // before boundFixture redirects the new socket to this test's loopback.
    auto priorBindings = fixtureNetBird.load();
    openAccess();
    chooseNetwork(@"");
    answer(NSAlertFirstButtonReturn);
    runFor(.18);
    assert(bindingKey().empty() && fixtureNetBird == priorBindings);
    connected.unchanged();
    client.reset();
    ready();
    assert(fixtureCalls == connected.calls + 1 && fixtureNetBird == priorBindings);
    WaitingState onAll;
    openAccess();
    chooseNetwork(@"netbird");
    answer(NSAlertFirstButtonReturn);
    until([&] { return fixtureCalls != onAll.calls; }, "apply changed interface while waiting");
    ready();
    assert(bindingKey() == "netbird" && fixtureCalls == onAll.calls + 1 &&
           fixtureNetBird == priorBindings + 1);
    assert(![onAll.pin isEqual:onAll.home.pin.stringValue]);
    puts("PASS macOS interface edits defer during a live session and replace one idle listener with a fresh "
         "PIN");
    puts("PASS macOS password changes are live on the same listener, including after browser management");
    // Stage a policy edit, then grant a new device from the sheet on top
    // of it. Saving the original draft must preserve the concurrent grant.
    openAccess();
    auto editor = root.attachedSheet;
    assert(buttonFor(@"confirm").enabled && !buttonFor(@"confirm").state);
    [buttonFor(@"confirm") performClick:nil];
    assert(buttonFor(@"confirm").state && ld_vault_flags(readVault().get()) == LD_ACCESS_PASSWORD);
    client = login(LD_PASSWORD | LD_REQUEST);
    until([&] { return editor.attachedSheet != nil; }, "pending request above access editor");
    assert(root.attachedSheet == editor &&
           editor.attachedSheet == ((NSAlert*)[app valueForKey:@"consent"]).window);
    auto cancelled = Clock::now();
    client.reset();
    until([&] { return !editor.attachedSheet || Clock::now() - cancelled > 3s; },
          "request cancelled by viewer");
    assert(!editor.attachedSheet && ![app valueForKey:@"consent"] && root.attachedSheet == editor);
    assert(starts == 1 && deviceLabel(readVault(), 0).empty() && buttonFor(@"confirm").state);
    until([] { return bool(buttonFor(@"copyPin").enabled); }, "rearm with editor open");
    assert(root.attachedSheet == editor && !editor.attachedSheet && buttonFor(@"confirm").state);
    puts("PASS macOS viewer cancellation clears its approval promptly and preserves the underlying draft");
    client = login(LD_PASSWORD | LD_REQUEST);
    until([&] { return editor.attachedSheet != nil; }, "approval above access editor");
    auto alert = (NSAlert*)[app valueForKey:@"consent"];
    assert(root.attachedSheet == editor && editor.attachedSheet == alert.window);
    assert(alert.buttons.count == 3 && [alert.buttons.lastObject.title isEqualToString:@"允许并信任"]);
    [editor endSheet:alert.window returnCode:NSAlertThirdButtonReturn];
    accepted(client);
    joined(client, 2);
    assert(root.attachedSheet == editor && !editor.attachedSheet && buttonFor(@"confirm").state);
    assert(!deviceLabel(luma::readVault(), 0).empty());
    updates = fixtureRefreshes;
    WaitingState granted;
    answer(NSAlertFirstButtonReturn);
    until([&] { return fixtureRefreshes > updates; }, "apply policy while preserving enrollment");
    assert(ld_vault_flags(readVault().get()) == LD_ACCESS_ASK && !deviceLabel(readVault(), 0).empty());
    granted.unchanged();
    puts("PASS macOS nested approval preserves the open access draft and saving preserves the new grant");
    client.reset();
    ready();
    quit();
    launch();
    ready();
    WaitingState beforeTrust;
    openAccess();
    chooseNetwork(@"");
    deferAppEvents = true;
    client = login(LD_TRUSTED);
    event(client, LD_LIVE);
    assert(starts == 2 && buttonFor(@"copyPin").enabled);
    answer(NSAlertFirstButtonReturn);
    beforeTrust.unchanged();
    deferAppEvents = false;
    until([] { return starts == 3; }, "preserve connected peer before next UI poll");
    assert(!root.attachedSheet);
    client.reset();
    ready();
    assert(fixtureCalls == beforeTrust.calls + 1 && bindingKey().empty());
    puts("PASS macOS saving an interface change before the next UI poll preserves a newly authenticated "
         "session");
    puts("PASS macOS host UI granted trust, reopened, accepted device with no prompt");
    WaitingState trusted;
    auto revisions = fixtureRefreshes;
    openAccess();
    [app removeDevice:nil];
    answer(NSAlertFirstButtonReturn);
    until([&] { return fixtureRefreshes > revisions; }, "refresh revoked device without rebinding");
    ready();
    trusted.unchanged();
    assert(deviceLabel(luma::readVault(), 0).empty());
    client = login(LD_TRUSTED);
    event(client, LD_END);
    client.reset();
    assert(starts == 3);
    openAccess();
    NSButton* personal = nil;
    @try {
        personal = buttonFor(@"personal");
    } @catch (NSException*) {
    }
    assert(personal && personal.enabled && !personal.state);
    [personal performClick:nil];
    assert(!buttonFor(@"confirm").enabled);
    answer(NSAlertFirstButtonReturn);
    ready();
    assert(ld_vault_flags(luma::readVault().get()) == 5);
    quit();
    launch();
    ready();
    client = login(LD_PASSWORD | LD_REQUEST);
    accepted(client);
    joined(client, 4);
    assert(!root.attachedSheet && !deviceLabel(luma::readVault(), 0).empty());
    client.reset();
    ready();
    puts("PASS macOS personal mode saved in private vault, admitted a verified password and granted trust "
         "without a sheet");
    WaitingState beforeDisable;
    revisions = fixtureRefreshes;
    openAccess();
    assert(buttonFor(@"personal").state);
    [buttonFor(@"unattended") performClick:nil];
    answer(NSAlertFirstButtonReturn);
    until([] { return !enabled(luma::readVault()); }, "unattended disabled");
    until([&] { return fixtureRefreshes > revisions; }, "refresh manual-only access policy");
    assert(luma::loginState() == luma::LoginState::Off);
    beforeDisable.unchanged();
    assert(buttonFor(@"copyPin").enabled);
    // A fresh client now needs the normal approval, on the very same PIN.
    auto code = [beforeDisable.pin stringByReplacingOccurrencesOfString:@" " withString:@""];
    auto address = "127.0.0.1:" + std::to_string(port);
    Vault guest(ld_vault_open(nullptr, 0));
    auto guestConfig = config(LD_WINDOWS, 0, 5, LD_AVC, LD_MAP);
    client = std::make_shared<Link>(
        loopbackLink(0, address.c_str(), port + 1, code.UTF8String, guestConfig, guest.get(), LD_PIN));
    assert(client->s);
    until([] { return root.attachedSheet != nil; }, "manual approval after access update");
    assert(starts == 4 && root.attachedSheet == ((NSAlert*)[app valueForKey:@"consent"]).window);
    answer(NSAlertSecondButtonReturn);
    joined(client, 5);
    client.reset();
    ready();
    assert(!luma::enabled(luma::readVault()));
    auto rearmed = fixtureCalls.load();
    [app stopSharing:nil];
    verifyIdle(rearmed);
    quit();
    puts("PASS macOS revocation and disabling unattended access take effect without stopping the listener");
    puts("PASS macOS manual approval and rearm work until the host explicitly stops sharing");
}
void exerciseViewer() {
    using namespace luma;
    // The simulated Windows peer has a separate vault. Restart the AppKit
    // controller after enrollment, then invalidate its grant on the peer.
    auto address = str("127.0.0.1:" + std::to_string(port));
    Vault peerVault(ld_vault_open(nullptr, 0));
    assert(ld_vault_configure(peerVault.get(), 1, phrase.c_str()));
    const auto cfg = config(LD_WINDOWS, 0, 5, LD_AVC, LD_MAP);
    for (int i = 0; i < 3; ++i) {
        if (i == 2)
            assert(ld_vault_remove(peerVault.get(), 0));
        auto pin = std::to_string(ld_pin());
        assert(pin.size() == 8);
        auto host = std::make_shared<Link>(
            loopbackLink(1, target.c_str(), port, pin.c_str(), cfg, peerVault.get(), LD_PIN));
        assert(host->s);
        event(host, LD_READY);
        launch();
        auto method = (NSPopUpButton*)[app valueForKey:@"method"];
        auto code = (NSSecureTextField*)[app valueForKey:@"code"];
        auto peer = (NSComboBox*)[app valueForKey:@"peer"];
        assert([code isKindOfClass:NSSecureTextField.class] && !code.stringValue.length);
        [method selectItemAtIndex:i ? LD_TRUSTED : LD_PASSWORD];
        [app changeMethod:method];
        if (!i) {
            peer.stringValue = address;
            code.stringValue = str(phrase);
            assert(buttonFor(@"request").enabled && buttonFor(@"request").state);
        } else {
            assert([peer.stringValue isEqualToString:address] && peer.numberOfItems == 1);
            assert(!code.enabled && !buttonFor(@"request").enabled);
        }
        if (i == 1) {
            auto d = (LDHome*)[app valueForKey:@"dashboard"];
            [d.tabs[3] performClick:nil];
            [root.contentView layoutSubtreeIfNeeded];
            assert(!d.tiles[0].hidden && [d.tiles[0].use.title isEqualToString:@"直连"]);
            [d.tiles[0].use performClick:nil];
        } else
            [app connect:nil];
        assert(!code.stringValue.length && !method.enabled);
        if (!i) {
            event(host, LD_APPROVE);
            assert(!ld_wants_frame(host->s));
            ld_grant(host->s);
            event(host, LD_ENROLLED);
            assert(ld_vault_enroll(host->s, peerVault.get()));
        }
        if (i < 2) {
            event(host, LD_LIVE);
            until([] { return [app valueForKey:@"player"] != nil; }, "controller window");
            assert(!root.attachedSheet && buttonFor(@"soundButton").hidden);
            auto canvas = (LDCanvas*)[app valueForKey:@"canvas"];
            [app nativePixels:nil];
            assert(canvas.nativePixels);
            [app nativePixels:nil];
            [app setImmersive:YES];
            assert(!canvas.nativePixels && buttonFor(@"more").hidden);
            [app setImmersive:NO];
            assert(!buttonFor(@"more").hidden && buttonFor(@"soundButton").hidden);
            assert(NSMinY(canvas.frame) == 44);
            assert(!deviceLabel(readVault(), 0).empty() && !enabled(readVault()));
            [app disconnect:nil];
            assert(method.indexOfSelectedItem == LD_TRUSTED && !code.enabled);
            puts(i ? "PASS macOS viewer reopened, selected saved address and connected without a password"
                   : "PASS macOS viewer requested trust and cleared the password after enrollment");
        } else {
            until([&] { return bool(method.enabled); }, "revocation response");
            assert([app valueForKey:@"player"] == nil && !root.attachedSheet);
            openAccess();
            [app removeDevice:nil];
            answer(NSAlertFirstButtonReturn);
            until([] { return deviceLabel(readVault(), 0).empty(); }, "removed outbound grant");
            puts("PASS macOS viewer denied after revocation and removed its saved credential");
        }
        quit();
    }
    [prefs() removeObjectForKey:@"recent"];
}
void menuAvailable(NSPopUpButton* button) {
    assert(button.enabled && button.numberOfItems);
    [button.menu update];
    for (NSMenuItem* item in button.menu.itemArray) {
        if (!item.enabled)
            fprintf(stderr, "Disabled menu item for %s at index %ld\n", sel_getName(button.action),
                    (long)[button.menu indexOfItem:item]);
        assert(item.enabled);
    }
}
void canClick(NSView* control) {
    assert(!control.hidden && !control.isHiddenOrHasHiddenAncestor);
    auto origin = NSMakePoint(NSMidX(control.bounds), NSMidY(control.bounds));
    NSView* content = root.contentView;
    auto point = [control convertPoint:origin toView:content.superview];
    auto hit = [content hitTest:point];
    assert(hit == control || [hit isDescendantOf:control]);
}
void serviceStatus(LDHome* d) {
    const auto layout = [&] { [root.contentView layoutSubtreeIfNeeded]; };
    const auto dot = [&](int i) { return (NSView*)[d.tiles[i] valueForKey:@"dot"]; };
    const auto status = [&](int i) { return ((NSTextField*)[d.tiles[i] valueForKey:@"detail"]).stringValue; };
    assert(d.tabs.count == 6);
    auto online = d.tabs[5];
    for (auto width : {860, 1120}) {
        [root setContentSize:NSMakeSize(width, width == 860 ? 540 : 724)];
        layout();
        assert([online.title isEqualToString:@"在线 (2)"]);
        assert(NSMaxX(online.frame) <= NSWidth(online.superview.bounds));
        assert(NSMaxX(online.superview.frame) + 10 <= NSMinX(d.search.frame));
        assert(NSWidth(d.search.frame) >= 130);
        canClick(online);
        [online performClick:nil];
        layout();
        assert(!d.tiles[0].hidden && !d.tiles[1].hidden && d.tiles[2].hidden);
        assert(!dot(0).hidden && !dot(1).hidden);
        assert([status(0) containsString:@"在线"] && [status(1) containsString:@"仅查看"]);
        [d.tabs[0] performClick:nil];
        layout();
    }
    assert(!d.tiles[2].hidden && dot(2).hidden && [status(2) isEqualToString:@"未响应"]);
    assert(d.tiles[2].use.enabled);
    [d.tiles[2].use performClick:nil];
    assert([d.peer.stringValue isEqualToString:@"100.90.12.35"]);
    assert([d.status.stringValue containsString:@"未响应"] && d.connect.enabled);
    puts("PASS macOS only responding Luma peers light green, Online filter, offline VPN still selectable");
    // The device under the pointer remains the same even if filtering,
    // heartbeat state or position changes just before the action runs.
    luma::LanPicker list;
    assert(list.refresh() && list.rows.size() == 3);
    auto changed = list.rows;
    changed[2].checking = true;
    changed[2].checked = false;
    const std::vector<std::string> none;
    [d reload:changed recent:none trust:none];
    layout();
    assert([status(2) containsString:@"检测中"] && dot(2).hidden);
    luma::applyHeartbeat(changed[2], {"100.90.12.35", LD_RESPONDING, LD_MAC, 0});
    changed[2].name = "fresh service result";
    std::swap(changed[0], changed[2]);
    [d reload:changed recent:none trust:none];
    d.peer.stringValue = @"";
    [app selectDevice:d.tiles[2].use];
    assert([d.peer.stringValue isEqualToString:@"100.90.12.35"] &&
           [d.status.stringValue containsString:@"在线"]);
    layout();
    assert([online.title isEqualToString:@"在线 (3)"] && !dot(0).hidden);
    [d filter:online];
    layout();
    [d reload:list.rows recent:none trust:none];
    d.peer.stringValue = @"";
    [app selectDevice:d.tiles[0].use];
    assert([d.peer.stringValue isEqualToString:@"100.90.12.35"] &&
           [d.status.stringValue containsString:@"未响应"]);
    layout();
    assert(!d.tiles[0].hidden && !d.tiles[1].hidden && d.tiles[2].hidden);
    [d resetSearch:nil];
    layout();

    changed = list.rows;
    changed[0].label = "a different device";
    [d reload:changed recent:none trust:none];
    d.peer.stringValue = @"unchanged";
    [app selectDevice:d.tiles[0].use];
    assert([d.peer.stringValue isEqualToString:@"unchanged"] &&
           [d.status.stringValue containsString:@"身份"]);
    [d reload:list.rows recent:none trust:std::vector<std::string>{list.rows.front().ip}];
    layout();
    assert(dot(0).hidden && [online.title isEqualToString:@"在线 (1)"]);
    [app updateRecent:@[ @"10.4.10.20" ]];
    [app reloadDevices];
    [d filter:d.tabs[4]];
    layout();
    assert(!d.tiles[0].hidden && [status(0) isEqualToString:@"未检测"] && dot(0).hidden);
    [d.tiles[0].use performClick:nil];
    assert([d.peer.stringValue isEqualToString:@"10.4.10.20"] && d.connect.enabled);
    [app updateRecent:@[]];
    [app reloadDevices];
    layout();
    assert(d.tiles[0].hidden);
    [d resetSearch:nil];
    layout();
    puts("PASS macOS status refresh keeps clicked identity, detects replacements, clears watched recent "
         "peers");
}
void vpnAuthentication(LDHome* d, bool canSave) {
    [root setContentSize:NSMakeSize(860, 540)];
    [root.contentView layoutSubtreeIfNeeded];
    assert(!d.method.hidden && d.validation.hidden);
    [d.tabs[2] performClick:nil];
    [root.contentView layoutSubtreeIfNeeded];
    assert(!d.tiles[0].hidden && d.tiles[0].use.enabled);
    d.code.stringValue = @"discard on reselect";
    [d.tiles[0].use performClick:nil];
    assert([d.peer.stringValue isEqualToString:@"100.90.12.35"] && !d.code.stringValue.length);
    menuAvailable(d.method);
    [root.contentView layoutSubtreeIfNeeded];
    canClick(d.method);
    canClick(d.code);
    if (canSave)
        canClick(d.request);
    assert(d.code.enabled && bool(d.request.enabled) == canSave);
    [d.method.menu performActionForItemAtIndex:LD_PASSWORD];
    assert(d.method.indexOfSelectedItem == LD_PASSWORD && d.code.enabled && bool(d.request.state) == canSave);
    if (canSave) {
        [d.request performClick:nil];
        assert(!d.request.state);
        [d.request performClick:nil];
        assert(d.request.state);
    }
    d.code.stringValue = @"discard on change";
    [d.method.menu performActionForItemAtIndex:LD_TRUSTED];
    assert(d.method.indexOfSelectedItem == LD_TRUSTED && !d.code.enabled && !d.code.stringValue.length);
    [d.method.menu performActionForItemAtIndex:LD_PIN];
    assert(d.method.indexOfSelectedItem == LD_PIN && d.code.enabled && !d.request.state);
    if (canSave) {
        [d.request performClick:nil];
        assert(d.request.state);
        [d.request performClick:nil];
    }
    assert([d.peer.stringValue isEqualToString:@"100.90.12.35"]);
    [root setContentSize:NSMakeSize(1120, 724)];
    [root.contentView layoutSubtreeIfNeeded];
    assert(d.method.hidden && !d.validation.hidden && d.validation.enabled);
    canClick(d.validation);
    for (int index : {LD_PASSWORD, LD_TRUSTED, LD_PIN}) {
        d.code.stringValue = @"discard on segment change";
        d.validation.selectedSegment = index;
        assert([d.validation sendAction:d.validation.action to:d.validation.target]);
        [root.contentView layoutSubtreeIfNeeded];
        assert(d.method.indexOfSelectedItem == index && !d.code.stringValue.length);
        assert(bool(d.code.enabled) == (index != LD_TRUSTED));
        assert(bool(d.request.enabled) == (index != LD_TRUSTED && canSave));
        if (d.request.enabled)
            canClick(d.request);
        if (!canSave)
            assert(!d.methodNote.hidden && [d.methodNote.stringValue containsString:@"钥匙串不可用"]);
    }
}
void settingsFromHiddenHome(LDHome* d) {
    WaitingState before;
    [d.method.menu performActionForItemAtIndex:LD_PASSWORD];
    assert(d.request.enabled && d.request.state);
    [d.request performClick:nil];
    assert(!d.request.state);
    openAccess();
    answer(NSAlertFirstButtonReturn);
    ready();
    assert(d.method.indexOfSelectedItem == LD_PASSWORD && d.request.enabled && !d.request.state);
    puts("PASS macOS explicitly unchecking Remember survives access management refresh");

    auto menu = NSApp.mainMenu.itemArray.firstObject.submenu;
    for (bool minimize : {false, true})
        for (SEL action : { @selector(web:), @selector(settings:) }) {
            if (minimize)
                [root ldMinimize:nil];
            else
                assert(![app windowShouldClose:root]);
            assert(!root.ldShown && !root.attachedSheet);
            [menu update];
            auto index = [menu indexOfItemWithTarget:app andAction:action];
            assert(index >= 0 && [menu itemAtIndex:index].enabled);
            [menu performActionForItemAtIndex:index];
            until([] { return root.attachedSheet != nil; }, "management menu from hidden home");
            assert(root.ldShown && !root.isVisible && !root.ldMinimized);
            if (action == @selector(web:))
                assert(browserPanel(root.attachedSheet.contentView));
            else
                assert(checkPopups(root.attachedSheet.contentView) >= 2);
            answer(action == @selector(web:) ? NSAlertFirstButtonReturn : NSAlertSecondButtonReturn);
            before.unchanged();
            assert(root.ldShown && d.request.enabled && !d.request.state);
        }
    puts("PASS macOS browser and performance menu commands reopen their hidden parent without restarting "
         "sharing");
}
void minimizeShortcut(NSWindow* window, const luma::Connection& remote) {
    LDCanvas* canvas = [app valueForKey:@"canvas"];
    BOOL homeShown = root.ldShown, viewerShown = window.ldShown;
    [app showViewer:nil];
    assert(window.firstResponder == canvas && !window.isVisible && !canvas.presentationPaused);
    NSButton* minimize = [app valueForKey:@"minimizeButton"];
    assert([window isKindOfClass:LDViewerWindow.class]);
    LDViewerBar* bar = [(LDViewerWindow*)window viewerBar];
    NSTextField* reconnect = [app valueForKey:@"reconnect"];
    assert(bar.hidden && minimize.enabled && !minimize.hidden && [minimize.title isEqual:@"最小化"]);
    auto original = window.contentView.bounds.size;
    for (auto width : {350, 440, 800, 960, 1010, 1080, 1190}) {
        [window setContentSize:NSMakeSize(width, 340)];
        [app layoutViewer];
        assert(!minimize.hidden && !buttonFor(@"fullButton").hidden && !buttonFor(@"closeButton").hidden);
        assert(buttonFor(@"viewerHome").hidden == (width < 440));
        for (NSView* item in window.contentView.subviews) {
            if (item.hidden || item == reconnect)
                continue;
            assert(NSContainsRect(window.contentView.bounds, item.frame));
            for (NSView* other in window.contentView.subviews)
                if (item != other && !other.hidden && other != reconnect)
                    assert(!NSIntersectsRect(item.frame, other.frame));
        }
    }
    LDDisplayList screens{
        .count = 2, .active = 34, .displays = {{17, 2560, 1440, LD_DISPLAY_MAIN}, {34, 1920, 1080, 0}}};
    LDDisplayTabs* tabs = [app valueForKey:@"viewerTabs"];
    assert(tabs && tabs.hidden);
    [app updateViewerDisplays:screens];
    assert(!tabs.hidden && tabs.subviews.count == 2);
    Action* first = (Action*)tabs.subviews.firstObject;
    Action* second = (Action*)tabs.subviews.lastObject;
    assert(first.tag == 17 && second.tag == 34 && first.enabled && [first.title isEqualToString:@"主屏"] &&
           [second.title isEqualToString:@"副屏"]);
    assert([first.toolTip containsString:@"2560 × 1440"] && [second.toolTip containsString:@"1920"]);
    [app updateViewerDisplays:screens];
    assert(tabs.subviews.firstObject == first); // unchanged ticks must not rebuild a pressed tab
    screens.pending = 17;
    [app updateViewerDisplays:screens];
    for (Action* tab in tabs.subviews)
        assert(!tab.enabled);
    screens.pending = 0;
    screens.count = LD_MAX_DISPLAYS;
    for (unsigned n = 2; n < screens.count; ++n)
        screens.displays[n] = LDDisplay{50 + n, 1920, 1080, 0};
    screens.active = screens.displays[screens.count - 1].id;
    [app updateViewerDisplays:screens];
    for (auto width : {350, 391, 440, 460, 720, 800, 960, 1010, 1080, 1190, 1650}) {
        [window setContentSize:NSMakeSize(width, 340)];
        [app layoutViewer];
        assert(!tabs.hidden && !bar.displays.hidden && NSContainsRect(bar.bounds, bar.displays.frame));
        assert(NSWidth(bar.frame) <= width && NSContainsRect(window.contentView.bounds, tabs.frame));
        assert(NSHeight(canvas.frame) == 296);
        for (NSView* other in window.contentView.subviews)
            if (other != tabs && !other.hidden && other != reconnect)
                assert(!NSIntersectsRect(tabs.frame, other.frame));
        for (LDDisplayTabs* group in @[ tabs, bar.displays ]) {
            bool current = false;
            for (Action* tab in group.subviews) {
                assert(NSContainsRect(group.bounds, tab.frame));
                assert([group actionAt:NSMakePoint(NSMidX(tab.frame), NSMidY(tab.frame))] == tab);
                current |= tab.tag == screens.active;
            }
            assert(current || group.subviews.count == 1);
            assert([(Action*)group.subviews.lastObject action] == @selector(screenMenu:));
        }
    }
    [app updateViewerDisplays:LDDisplayList{}];
    assert(tabs.hidden && bar.displays.hidden);
    [window setContentSize:original];
    [app layoutViewer];
    auto windowed = canvas.frame;
    for (NSView* item in window.contentView.subviews)
        if (!item.hidden && item != minimize)
            assert(!NSIntersectsRect(item.frame, minimize.frame));
    auto key = [&](NSEventType type) {
        return [NSEvent keyEventWithType:type
                                location:NSZeroPoint
                           modifierFlags:NSEventModifierFlagCommand
                               timestamp:0
                            windowNumber:window.windowNumber
                                 context:nil
                              characters:@"m"
             charactersIgnoringModifiers:@"m"
                               isARepeat:NO
                                 keyCode:kVK_ANSI_M];
    };
    // Deliver only to this synthetic viewer. Never post a system event.
    auto shortcut = [&] {
        assert([canvas performKeyEquivalent:key(NSEventTypeKeyDown)]);
        [canvas keyUp:key(NSEventTypeKeyUp)];
    };
    shortcut();
    assert(!window.ldMinimized && !window.ldShown && canvas.presentationPaused);
    luma::Media packet;
    assert(ld_receive(remote->s, &packet, 1000) == 1 && packet.input.kind == LD_RESET);
    [app showViewer:nil];
    assert(window.ldShown && !window.ldMinimized && !canvas.presentationPaused);
    auto notice = [&](NSNotificationName name) {
        return [NSNotification notificationWithName:name object:window];
    };
    auto enter = [&] { [app windowWillEnterFullScreen:notice(NSWindowWillEnterFullScreenNotification)]; };
    auto entered = [&] { [app windowDidEnterFullScreen:notice(NSWindowDidEnterFullScreenNotification)]; };
    auto exit = [&] {
        [app windowWillExitFullScreen:notice(NSWindowWillExitFullScreenNotification)];
        [app windowDidExitFullScreen:notice(NSWindowDidExitFullScreenNotification)];
    };
    // Native fullscreen entry may acknowledge the request on a later turn.
    [window ldToggleFullscreen:nil];
    auto exits = fixtureFullscreenTransitions;
    shortcut();
    assert(window.ldShown && fixtureFullscreenTransitions == exits);
    enter();
    shortcut();
    assert(fixtureFullscreenTransitions == exits && window.ldShown);
    entered();
    until([&] { return fixtureFullscreenTransitions == exits + 1; }, "exit after fullscreen entry");
    shortcut();
    assert(fixtureFullscreenTransitions == exits + 1 && window.ldShown);
    exit();
    until([&] { return !window.ldShown; }, "hide after fullscreen exit");
    assert(canvas.presentationPaused && !window.ldMinimized);
    [app showViewer:nil];
    enter();
    entered();
    assert(!bar.hidden && minimize.hidden && NSEqualRects(canvas.frame, window.contentView.bounds));
    assert(NSContainsRect(canvas.frame, bar.frame) && !NSIntersectsRect(bar.frame, reconnect.frame));
    assert(NSMaxY(bar.frame) < NSHeight(canvas.frame) - 35);
    auto tools = bar.subviews;
    assert(tools.count == 2 && [[(NSButton*)tools.firstObject title] isEqual:@"最小化"] &&
           [[(NSButton*)tools.lastObject title] isEqual:@"退出全屏"]);
    auto center = [&](NSView* item) {
        return [item convertPoint:NSMakePoint(NSMidX(item.bounds), NSMidY(item.bounds)) toView:nil];
    };
    auto event = [&](NSEventType type, NSPoint point) {
        return [NSEvent mouseEventWithType:type
                                  location:point
                             modifierFlags:0
                                 timestamp:0
                              windowNumber:window.windowNumber
                                   context:nil
                               eventNumber:1
                                clickCount:1
                                  pressure:1];
    };
    auto park = center(tools.firstObject), leave = center(tools.lastObject), body = center(canvas);
    auto top = NSMakePoint(body.x, NSMaxY(canvas.frame) - 3);
    auto move = event(NSEventTypeMouseMoved, top);
    NSTimer* timeout = [bar valueForKey:@"timeout"];
    assert(timeout.valid && timeout.fireDate.timeIntervalSinceNow <= 3);
    [timeout fire];
    assert(bar.hidden);
    [bar consume:event(NSEventTypeMouseMoved, NSMakePoint(3, top.y)) relative:NO];
    assert(bar.hidden);
    [bar consume:move relative:YES];
    assert(bar.hidden);
    [bar consume:move relative:NO];
    assert(!bar.hidden && NSEqualRects(canvas.frame, window.contentView.bounds));
    // The destination of the press owns its entire drag, regardless of
    // which view the pointer crosses or whether the toolbar disappears.
    auto before = fixtureFullscreenTransitions;
    assert(![bar consume:event(NSEventTypeLeftMouseDown, body) relative:NO]);
    assert(![bar consume:event(NSEventTypeLeftMouseDragged, park) relative:NO]);
    assert(![bar consume:event(NSEventTypeLeftMouseUp, park) relative:NO]);
    assert([bar consume:event(NSEventTypeLeftMouseDown, park) relative:NO]);
    assert([bar consume:event(NSEventTypeLeftMouseDragged, body) relative:NO]);
    assert([bar consume:event(NSEventTypeLeftMouseUp, body) relative:NO]);
    assert([bar consume:event(NSEventTypeLeftMouseDown, park) relative:NO]);
    assert([bar consume:event(NSEventTypeLeftMouseUp, leave) relative:NO]);
    assert([bar consume:event(NSEventTypeLeftMouseDown, park) relative:NO]);
    assert([bar consume:event(NSEventTypeLeftMouseUp, park) relative:YES]);
    assert(bar.hidden && fixtureFullscreenTransitions == before);
    [bar consume:move relative:NO];
    assert([bar consume:event(NSEventTypeMouseMoved, leave) relative:NO]);
    assert(![[bar valueForKey:@"timeout"] isValid]);
    // Route local clicks through this offscreen viewer window only.
    [window sendEvent:event(NSEventTypeLeftMouseDown, leave)];
    [window sendEvent:event(NSEventTypeLeftMouseUp, leave)];
    assert(fixtureFullscreenTransitions == before + 1);
    exit();
    [NSRunLoop.currentRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:.03]];
    assert(bar.hidden && window.ldShown && !canvas.presentationPaused);
    enter();
    entered();
    [window sendEvent:event(NSEventTypeLeftMouseDown, park)];
    [window sendEvent:event(NSEventTypeLeftMouseUp, park)];
    assert(fixtureFullscreenTransitions == before + 2);
    exit();
    // A restore between the exit callback and its deferred action wins.
    [app showViewer:nil];
    [NSRunLoop.currentRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:.05]];
    assert(window.ldShown && !canvas.presentationPaused && bar.hidden && !minimize.hidden &&
           NSEqualRects(canvas.frame, windowed));
    enter();
    shortcut();
    [app windowDidFailToEnterFullScreen:window];
    until([&] { return !window.ldShown; }, "pending minimize after failed fullscreen entry");
    [app showViewer:nil];
    enter();
    entered();
    before = fixtureFullscreenTransitions;
    assert(![app windowShouldClose:window]);
    assert(fixtureFullscreenTransitions == before + 1 && window.ldShown);
    [app windowDidFailToExitFullScreen:window];
    until([&] { return fixtureFullscreenTransitions == before + 2; }, "one failed exit retry");
    [app windowDidFailToExitFullScreen:window];
    [NSRunLoop.currentRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:.03]];
    assert(fixtureFullscreenTransitions == before + 2 && window.ldShown && !bar.hidden);
    assert(![app windowShouldClose:window]);
    exit();
    until([&] { return !window.ldShown; }, "close after fullscreen retry");
    assert(!window.ldMinimized && canvas.presentationPaused);
    [app showViewer:nil];
    [(LDViewerWindow*)window parkInDock];
    assert(window.ldMinimized && !window.ldShown && canvas.presentationPaused);
    [app showViewer:nil];
    [window ldMinimize:nil];
    assert(!window.ldShown && !window.ldMinimized && canvas.presentationPaused);
    [app showViewer:nil];
    enter();
    entered();
    before = fixtureFullscreenTransitions;
    [app minimizeViewer:nil];
    // AppKit ignores the first toggle entirely, including willExit.
    until([&] { return fixtureFullscreenTransitions == before + 2; }, "unacknowledged exit retry");
    exit();
    until([&] { return !window.ldShown; }, "park after exit retry");
    [app showViewer:nil];
    while (ld_receive(remote->s, &packet, 35) == 1)
        assert(packet.input.kind == LD_RESET);
    assert(window.ldShown && !window.ldMinimized && !window.isVisible && !canvas.presentationPaused);
    assert(root.ldShown == homeShown && window.ldShown == viewerShown);
    puts("PASS macOS Cmd+M and yellow button use the menu bar and honor fullscreen transitions");
    puts("PASS macOS fullscreen controls auto-hide, handle drags and keep clicks out of the remote session");
}
#include "mac-home-input.hpp"
void sharedMinimize(bool allowed, NSWindow* viewer = nil) {
    assert(!root.visible && !root.ldMinimized);
    WaitingState initial;
    auto home = [[LDVisibleFixtureHome alloc] initWithContentRect:NSMakeRect(0, 0, 860, 540)
                                                        styleMask:root.styleMask
                                                          backing:NSBackingStoreBuffered
                                                            defer:NO];
    home.releasedWhenClosed = NO;
    [home ldMarkShown:nil];
    objc_setAssociatedObject(home, &sheetKey, objc_getAssociatedObject(root, &sheetKey),
                             OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    [app setValue:home forKey:@"home"];
    auto dispatch = [&](NSWindow* target, NSWindowButton kind, NSEventType type) {
        auto button = [target standardWindowButton:kind];
        assert(button);
        auto middle = NSMakePoint(NSMidX(button.bounds), NSMidY(button.bounds));
        auto point = [button convertPoint:middle toView:nil];
        auto event = [NSEvent mouseEventWithType:type
                                        location:point
                                   modifierFlags:0
                                       timestamp:0
                                    windowNumber:target.windowNumber
                                         context:nil
                                     eventNumber:1
                                      clickCount:1
                                        pressure:1];
        assert(event.window == target);
        // Exercise just the app's receiver. No window is ordered, and no
        // event is posted to AppKit, the system or the other connection.
        [app handleSharedEvent:event];
    };
    auto click = [&](NSWindow* target, NSWindowButton kind) {
        dispatch(target, kind, NSEventTypeLeftMouseDown);
        assert(!home.ldMinimized && !target.ldMinimized);
        dispatch(target, kind, NSEventTypeLeftMouseUp);
    };
    if (allowed) {
        // Close and zoom are exercised separately on the instrumented home.
        if (viewer)
            click(viewer, NSWindowMiniaturizeButton);
        auto yellow = [home standardWindowButton:NSWindowMiniaturizeButton];
        yellow.enabled = NO;
        click(home, NSWindowMiniaturizeButton);
        assert(!home.ldMinimized);
        yellow.enabled = YES;
        dispatch(home, NSWindowMiniaturizeButton, NSEventTypeLeftMouseDown);
        dispatch(home, NSWindowZoomButton, NSEventTypeLeftMouseUp);
        dispatch(home, NSWindowMiniaturizeButton, NSEventTypeLeftMouseUp);
        assert(!home.ldMinimized && !viewer.ldMinimized);
    }
    click(home, NSWindowMiniaturizeButton);
    assert(home.ldMinimized == allowed && !viewer.ldMinimized && !home.ldNativeVisible);
    [app setValue:root forKey:@"home"];
    objc_setAssociatedObject(home, &sheetKey, nil, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    [home ldMarkHidden:nil];
    [home close];
    assert(!root.visible && !root.ldMinimized);
    initial.unchanged();
}
void duplex() {
    using namespace luma;
    // Build event objects in memory. No system injection, event tap or actual
    // keyboard state is used by the fixture.
    CGEventSourceRef events = CGEventSourceCreate(kCGEventSourceStatePrivate);
    for (CGEventRef event :
         {CGEventCreateKeyboardEvent(events, kVK_ANSI_A, true),
          CGEventCreateMouseEvent(events, kCGEventLeftMouseDown, CGPointZero, kCGMouseButtonLeft)}) {
        assert(event && !luma::fromRemote([NSEvent eventWithCGEvent:event]));
        CGEventSetIntegerValueField(event, kCGEventSourceUserData, luma::remoteInputTag);
        assert(luma::fromRemote([NSEvent eventWithCGEvent:event]));
        CFRelease(event);
    }
    CFRelease(events);
    testingDuplex = true;
    fixtureBoard = [LDHostBoard new];
    auto options = [prefs() volatileDomainForName:NSArgumentDomain];
    [prefs() removeVolatileDomainForName:NSArgumentDomain];
    NSMutableDictionary* synthetic = [options mutableCopy];
    synthetic[@"clipboard"] = @YES;
    synthetic[@"fileTransfer"] = @NO;
    synthetic[@"autoDiscover"] = @NO;
    [prefs() setVolatileDomain:synthetic forName:NSArgumentDomain];
    const auto address = "127.0.0.1:" + std::to_string(port + 2);
    const auto localAddress = "127.0.0.1:" + std::to_string(port);
    const auto clientEndpoint = "127.0.0.1:" + std::to_string(port + 3);
    const auto remoteSecret = "peer-" + std::to_string(ld_pin());
    const auto localPin = std::to_string(ld_pin());
    const auto cfg = config(LD_WINDOWS, 0, 5, LD_AVC, LD_MAP | LD_CLIP);
    auto local = readVault();
    Vault other(ld_vault_open(nullptr, 0));
    assert(ld_vault_configure(local.get(), LD_ACCESS_PERSONAL, phrase.c_str()));
    assert(ld_vault_configure(other.get(), LD_ACCESS_PERSONAL, remoteSecret.c_str()));
    assert(storeVault(local.get()));
    launch();
    auto d = (LDHome*)[app valueForKey:@"dashboard"];
    auto player = [] { return (NSWindow*)[app valueForKey:@"player"]; };
    auto waiting = [&] {
        until([&] { return bool(d.pinCopy.enabled); }, "local host ready");
        assert(!d.addresses.enabled && !d.viewOnly.enabled && d.host.enabled);
    };
    auto host = [&] {
        auto pc = std::make_shared<Link>(
            loopbackLink(1, clientEndpoint.c_str(), port + 2, localPin.c_str(), cfg, other.get(), LD_PIN));
        assert(pc->s);
        event(pc, LD_READY);
        return pc;
    };
    auto dial = [&](bool saved) {
        [d.method selectItemAtIndex:saved ? LD_TRUSTED : LD_PASSWORD];
        [app changeMethod:d.method];
        d.peer.stringValue = str(address);
        if (!saved)
            d.code.stringValue = str(remoteSecret);
        // A trusted card previously left focus on the Connect button as
        // it changed to Cancel and then Disconnect, arming the space bar.
        assert([root makeFirstResponder:d.connect] && root.firstResponder == d.connect);
        [app connect:d.connect];
        assert(root.firstResponder != d.connect);
        assert(!d.method.enabled && !d.code.stringValue.length && d.host.enabled);
    };
    auto incoming = [&](bool saved) {
        auto pc = std::make_shared<Link>(loopbackLink(0, localAddress.c_str(), port + 1,
                                                      saved ? "" : phrase.c_str(), cfg, viewer.get(),
                                                      saved ? LD_TRUSTED : LD_PASSWORD | LD_REQUEST));
        assert(pc->s);
        return pc;
    };
    auto playing = [&](Connection& pc, bool reopen = false) {
        event(pc, LD_LIVE);
        until([&] { return player() && d.showViewer.enabled; }, "outgoing viewer");
        if (reopen) {
            assert(!root.ldShown && player().ldShown);
            [app showHome:nil]; // Restoring the dashboard resumes its VPN filter and discovery.
        }
        [root.contentView layoutSubtreeIfNeeded];
        assert(!root.isVisible && !player().isVisible);
        assert(d.host.enabled && d.connect.enabled && !d.outbound.hidden && !d.showViewer.hidden);
        assert(root.firstResponder != d.connect && [d.connect.title isEqual:@"断开连接"]);
        assert(!d.tiles[0].hidden && !d.tiles[0].use.enabled && d.search.enabled);
    };
    auto clip = [&](const Connection& owner, const Connection& otherSide, bool incoming) {
#if __MAC_OS_X_VERSION_MAX_ALLOWED >= 150400
        if (@available(macOS 15.4, *)) {
            fixtureBoard.denyRead = true;
            fixtureBoard.value = @"blocked fixture";
            ++fixtureBoard.changeCount;
            [NSRunLoop.currentRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:.22]];
            assert([[app clipboardStatusForHost:incoming] containsString:@"已禁止读取"]);
            ClipItem blocked;
            assert(!ld_copy_read(owner->s, &blocked) && !ld_copy_read(otherSide->s, &blocked));
            fixtureBoard.denyRead = false;
        }
#endif
        fixtureBoard.value = @"isolated clipboard";
        ++fixtureBoard.changeCount;
        ClipItem packet, unexpected;
        until([&] { return ld_copy_read(owner->s, &packet) != 0; }, "exclusive clipboard owner");
        assert(packet.kind == LD_TEXT);
        assert(std::string((const char*)packet.data, packet.len) == "isolated clipboard");
        ld_copy_result(owner->s, packet.serial, 1);
        [NSRunLoop.currentRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:.18]];
        assert(!ld_copy_read(otherSide->s, &unexpected));
        assert([[app clipboardStatusForHost:incoming] containsString:@"已发 1 · 已收 0"]);
    };
    waiting();
    WaitingState initial;
    assert(root.ldShown && !root.isVisible);
    sharedMinimize(false);
    assert(![app windowShouldClose:root]);
    assert(![app applicationShouldTerminateAfterLastWindowClosed:NSApp]);
    assert(!root.ldShown && d.pinCopy.enabled && !d.viewOnly.enabled);
    assert([app applicationShouldHandleReopen:NSApp hasVisibleWindows:NO]);
    assert(root.ldShown && !root.isVisible);
    initial.unchanged();
    puts("PASS macOS closing and reopening the waiting window preserves the same listener and PIN");
    settingsFromHiddenHome(d);
    assert(d.connect.enabled && d.peer.enabled && d.method.enabled && d.code.enabled);
    assert(d.find.enabled && d.automatic.enabled && d.search.enabled);
    d.code.stringValue = @"discard on peer change";
    [app comboBoxSelectionDidChange:[NSNotification
                                        notificationWithName:NSComboBoxSelectionDidChangeNotification
                                                      object:d.peer]];
    assert(!d.code.stringValue.length);
    NSString* pinBefore = [d.pin.stringValue copy];
    [d.find performClick:nil];
    [root.contentView layoutSubtreeIfNeeded];
    assert(!root.attachedSheet && !d.tiles[0].hidden && d.tiles[0].use.enabled);
    serviceStatus(d);
    [d.tiles[0].use performClick:nil];
    assert([d.peer.stringValue isEqualToString:@"192.168.1.36"]);
    vpnAuthentication(d, true);
    [d.find performClick:nil];
    [root.contentView layoutSubtreeIfNeeded];
    assert(!root.attachedSheet && d.tiles[0].use.enabled && d.search.stringValue.length == 0);
    const auto calls = fixtureCalls.load();
    d.peer.stringValue = @"127.0.0.1:49327";
    d.code.stringValue = @"12345678";
    [app connect:nil];
    assert(fixtureCalls == calls && d.pinCopy.enabled && [d.status.stringValue containsString:@"另一台"]);
    // Fail only the app's local save after it has loaded its valid vault.
    // Neither that failure nor the subsequent successful viewer enrollment
    // may change the incoming listener's authorization or pairing code.
    const auto priorUpdates = fixtureRefreshes;
    const auto previousVersion = savedVaultVersion;
    NSData* previousVault = [test_keychain::contents copy];
    auto oneTime = host();
    test_keychain::denied = true;
    dial(false);
    event(oneTime, LD_ENROLLED);
    playing(oneTime);
    assert(!root.ldShown && player().ldShown);
    [app showHome:nil];
    [app syncHome];
    assert(root.ldShown && player().ldShown && root.firstResponder != d.connect);
    assert([d.status.stringValue containsString:@"未能保存信任"] ||
           [d.outbound.stringValue containsString:@"未能保存信任"]);
    assert(d.pinCopy.enabled && [pinBefore isEqual:d.pin.stringValue] && !root.attachedSheet);
    test_keychain::denied = false;
    [app disconnect:nil];
    event(oneTime, LD_END);
    oneTime.reset();
    assert(d.method.enabled && d.method.indexOfSelectedItem == LD_PASSWORD && !player());
    assert([previousVault isEqualToData:test_keychain::contents] && savedVaultVersion == previousVersion);
    assert(trustedPeers(readVault()).empty() && d.pinCopy.enabled && [pinBefore isEqual:d.pin.stringValue]);
    assert(fixtureCalls == calls + 1 && fixtureRefreshes == priorUpdates);
    puts("PASS macOS failed trust save preserves the verified viewer, original credentials and active "
         "listener");
    auto pc = host();
    dial(false);
    assert(d.pinCopy.enabled && [pinBefore isEqualToString:d.pin.stringValue]);
    auto client = incoming(false);
    event(pc, LD_ENROLLED);
    assert(ld_vault_enroll(pc->s, other.get()));
    accepted(client);
    playing(pc);
    joined(client, 1);
    assert(fixtureRefreshes == priorUpdates);
    assert(!root.attachedSheet && !d.pinCopy.enabled && !d.feedback.hidden);
    assert([d.pin.stringValue isEqualToString:@"控制中"]);
    auto committed = readVault();
    assert(!deviceLabel(committed, 1).empty() &&
           trustedPeers(committed) == std::vector<std::string>{address});
    auto activeViewer = player();
    WaitingState active;
    assert(activeViewer.ldShown && !root.ldShown);
    [app showHome:nil];
    [root.contentView layoutSubtreeIfNeeded];
    auto calling = [d displayedDevice:0];
    assert(calling.incoming && calling.status() == "已连接" && d.tiles[0].use.hidden &&
           !d.tiles[0].addressCopy.hidden);
    assert(root.ldShown && !root.ldMinimized && activeViewer.ldShown);
    puts("PASS macOS auto-parks just the dashboard, restored incoming card has no dial action");
    simulatedStatus = LD_RECONNECTING;
    until([] { return !simulatedStatus; }, "simulated incoming reconnect");
    sharedMinimize(false);
    simulatedStatus = LD_RESUMED;
    until([] { return !simulatedStatus; }, "simulated incoming recovery");
    dashboardInput(d, activeViewer, pc->s);
    sharedMinimize(true, activeViewer);
    minimizeShortcut(activeViewer, pc);
    assert(activeViewer.ldShown && !activeViewer.ldMinimized && player() == activeViewer);
    LDCanvas* activeCanvas = [app valueForKey:@"canvas"];
    [app applicationDidHide:[NSNotification notificationWithName:NSApplicationDidHideNotification
                                                          object:NSApp]];
    assert(activeCanvas.presentationPaused);
    [app applicationDidUnhide:[NSNotification notificationWithName:NSApplicationDidUnhideNotification
                                                            object:NSApp]];
    assert(!activeCanvas.presentationPaused);
    assert(![app windowShouldClose:activeViewer]);
    assert(player() == activeViewer && !activeViewer.ldShown && root.ldShown &&
           activeCanvas.presentationPaused);
    assert(![app windowShouldClose:root]);
    assert(!root.ldShown && !activeViewer.ldShown && !d.method.enabled && !d.feedback.hidden);
    sharedMinimize(false);
    [app showHome:nil];
    assert(root.ldShown && !activeViewer.ldShown && d.showViewer.enabled && activeCanvas.presentationPaused);
    [app showViewer:nil];
    assert(activeViewer.ldShown && player() == activeViewer && !root.isVisible && !activeViewer.isVisible);
    assert([app valueForKey:@"canvas"] == activeCanvas && !activeCanvas.presentationPaused);
    puts("PASS macOS hiding a viewer pauses presentation until that viewer is restored");
    active.unchanged();
    assert(!d.method.enabled && !d.feedback.hidden);
    [app disconnect:nil];
    assert(!player() && d.method.enabled && [d.pin.stringValue isEqualToString:@"控制中"]);
    assert(!d.feedback.hidden && d.connect.enabled && d.method.indexOfSelectedItem == LD_TRUSTED);
    pc.reset();
    [app disconnect:nil]; // A stale viewer action must never stop the live host.
    assert(!d.feedback.hidden);
    [app showHome:nil];
    [app details:nil];
    [root.contentView layoutSubtreeIfNeeded];
    // An informational host sheet used to block every subsequent remote
    // click and remained attached even after the originating session ended.
    assert(!root.attachedSheet && sessionItem(d, @"session.details"));
    assert(sessionItem(d, @"details.route") && sessionItem(d, @"details.frames"));
    [app details:nil];
    assert(!root.attachedSheet && sessionItem(d, @"session.details"));
    auto staleFailure = fixtureFailure;
    [app stopSharing:nil];
    client.reset();
    assert(!root.attachedSheet && !d.sessionPane);
    puts("PASS host connection statistics never create a modal sheet and close with their session");
    assert(!d.pinCopy.enabled && d.viewOnly.enabled && d.feedback.hidden);
    puts("PASS macOS sharing first, nearby inline, concurrent grants persisted, closing viewer preserves "
         "sharing");

    // Open the remote desktop first, then start sharing from the same App.
    pc = host();
    dial(true);
    playing(pc);
    auto keep = player();
    auto outboundPanel = openBrowser();
    assert(player() == keep && [outboundPanel.linkCopy.title isEqualToString:@"复制并开始共享"]);
    answer(NSAlertFirstButtonReturn);
    assert(player() == keep && !d.method.enabled);
    [app share:d.host];
    waiting();
    assert(d.settings.enabled && d.access.enabled && d.web.enabled);
    WaitingState current;
    [app settings:nil];
    assert(root.attachedSheet && d.pinCopy.enabled && player() == keep);
    current.unchanged();
    answer(NSAlertSecondButtonReturn);
    waiting();
    current.unchanged();
    assert(player() == keep);
    auto livePanel = openBrowser();
    assert([livePanel.linkCopy.title isEqualToString:@"复制 HTTPS 链接"]);
    client = incoming(true);
    joined(client, 2);
    assert(livePanel.window == root.attachedSheet && player() == keep && !d.feedback.hidden);
    answer(NSAlertFirstButtonReturn);
    auto attached = openBrowser();
    assert([attached.linkCopy.title isEqualToString:@"复制 HTTPS 链接"] && !d.feedback.hidden);
    sharedMinimize(false);
    answer(NSAlertFirstButtonReturn);
    assert(player() == keep && !d.method.enabled && !d.feedback.hidden && fixtureCalls == current.calls);
    puts("PASS macOS settings and browser management preserve the active PIN, incoming trust and viewer");
    staleFailure("stale synthetic capture error");
    [NSRunLoop.currentRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:.15]];
    assert(!root.attachedSheet && player() == keep && !d.feedback.hidden);
    clip(pc, client, false);
    [app stopSharing:nil]; // Emergency stop follows the same handler.
    client.reset();
    assert(player() == keep && d.feedback.hidden && !d.method.enabled);
    [app share:nil];
    waiting();
    client = incoming(true);
    joined(client, 3);
    client.reset();
    waiting(); // Unattended share automatically resumes; the viewer stays up.
    assert(player() == keep && d.connect.enabled && !d.method.enabled);
    client = incoming(true);
    joined(client, 4);
    client.reset();
    until([&] { return [d.host.title isEqualToString:@"暂停等待"]; }, "host rearm timer");
    [app stopSharing:nil];
    [NSRunLoop.currentRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:1.25]];
    assert(player() == keep && d.viewOnly.enabled && !d.pinCopy.enabled);
    [app disconnect:nil];
    pc.reset();
    assert(!player() && d.method.enabled);
    puts("PASS macOS viewer first, independent emergency stop, host restarts after peer exit, isolated "
         "clipboard");

    [app share:nil];
    waiting();
    client = incoming(true);
    joined(client, 5);
    assert(!root.ldShown);
    [app showHome:nil];
    [root.contentView layoutSubtreeIfNeeded];
    assert(d.connect.enabled && d.method.enabled && d.tiles[0].use.hidden);
    assert(!d.tiles[1].hidden && d.tiles[1].use.enabled && !d.tiles[1].use.hidden);
    auto callsPrior = fixtureCalls.load();
    d.peer.stringValue = @"192.168.1.36:49327";
    [app connect:d.connect];
    assert(fixtureCalls == callsPrior && [d.status.stringValue containsString:@"已连接"]);
    pc = host();
    dial(true);
    playing(pc);
    clip(client, pc, true);
    [app disconnect:nil];
    pc.reset();
    d.code.stringValue = @"local draft";
    [app stopSharing:nil];
    assert([d.code.stringValue isEqualToString:@"local draft"]);
    client.reset();
    [d.find performClick:nil];
    vpnAuthentication(d, true); // Idle host, explicitly validate menu actions.
    d.viewOnly.state = NSControlStateValueOn;
    [app share:nil];
    waiting();
    client = incoming(true);
    joined(client, 6);
    assert([d.pin.stringValue isEqual:@"仅查看"]);
    sharedMinimize(false);
    [app disconnectGuest:nil];
    client.reset();
    waiting();
    assert(d.feedback.hidden && d.pinCopy.enabled);
    [app stopSharing:nil];
    d.viewOnly.state = NSControlStateValueOff;
    puts("PASS macOS only a live controller can minimize the host home via its yellow button");
    quit();

    launch();
    d = (LDHome*)[app valueForKey:@"dashboard"];
    waiting();
    client = incoming(true);
    joined(client, 7);
    pc = host();
    dial(true);
    playing(pc);
    assert(![app windowShouldClose:player()] && ![app windowShouldClose:root]);
    [app terminate:nil];
    assert(!root.ldShown && !player() && d.method.enabled && d.viewOnly.enabled && d.feedback.hidden);
    event(client, LD_END);
    event(pc, LD_END);
    pc.reset();
    client.reset();
    quit();
    puts("PASS macOS quitting in the background ends both live connections");
    test_keychain::denied = true;
    launch();
    d = (LDHome*)[app valueForKey:@"dashboard"];
    [d.find performClick:nil];
    vpnAuthentication(d, false);
    for (int method : {LD_PASSWORD, LD_PIN}) {
        pc = host();
        [d.method.menu performActionForItemAtIndex:method];
        d.peer.stringValue = str(address);
        d.code.stringValue = str(method == LD_PASSWORD ? remoteSecret : localPin);
        [app connect:nil];
        assert(!d.method.enabled && !d.request.state);
        playing(pc, true);
        [app disconnect:nil];
        pc.reset();
    }
    assert(!d.request.enabled);
    [app share:nil];
    waiting();
    NSString* activePin = [d.pin.stringValue copy];
    [d.access performClick:nil];
    [d.web performClick:nil];
    assert(!root.attachedSheet && d.pinCopy.enabled && [d.pin.stringValue isEqualToString:activePin]);
    quit();
    test_keychain::denied = false;
    test_keychain::contents = nil;
    launch();
    d = (LDHome*)[app valueForKey:@"dashboard"];
    assert(!d.pinCopy.enabled);
    [app share:nil];
    waiting();
    WaitingState manual;
    for (NSButton* button in @[ d.web, d.access, d.settings, d.access ]) {
        assert(button.enabled);
        d.code.stringValue = @"draft";
        [button performClick:nil];
        assert(root.attachedSheet && d.pinCopy.enabled);
        manual.unchanged();
        answer(button == d.settings ? NSAlertSecondButtonReturn : NSAlertFirstButtonReturn);
        waiting();
        assert([d.code.stringValue isEqual:@"draft"] && !enabled(readVault()));
        manual.unchanged();
    }
    quit();
    puts("PASS macOS browsing or closing settings preserves manual sharing and its current PIN");
    puts("PASS macOS VPN menu actions, segmented mode and real PIN/password sessions with locked key store");
    [prefs() removeVolatileDomainForName:NSArgumentDomain];
    [prefs() setVolatileDomain:options forName:NSArgumentDomain];
    viewer.reset(ld_vault_open(nullptr, 0));
    test_keychain::contents = nil;
    fixtureBoard = nil;
    fixtureFailure = {};
    starts = fixtureCalls = fixtureNetBird = 0;
    testingDuplex = false;
    puts(
        "PASS macOS host and viewer have independent clipboard owner, PIN and outgoing credential lifetimes");
}
} // namespace
int main(int argc, char** argv) {
    assert(argc == 2 || (argc == 3 && (!strcmp(argv[2], "duplex") || !strcmp(argv[2], "permissions"))));
    @autoreleasepool {
        setbuf(stdout, nullptr);
        host_fixture::setup(argv[1]);
        NSApplication* application = LDApplication.sharedApplication;
        assert([application isKindOfClass:LDApplication.class]);
        [application setActivationPolicy:NSApplicationActivationPolicyProhibited];
        [prefs() setVolatileDomain:@{
            @"sound" : @NO,
            @"clipboard" : @NO,
            @"peerFilter" : str(host_fixture::target),
            @"recent" : @[]
        }
                           forName:NSArgumentDomain];
        [application finishLaunching];
        pendingVaultQuit();
        if (argc == 2 || !strcmp(argv[2], "permissions"))
            permissionFlow();
        if (argc == 3 && !strcmp(argv[2], "permissions"))
            return 0;
        duplex();
        if (argc == 3)
            return 0;
        storageFaults();
        accessPolicy();
        browserLimits();
        exercise();
        exerciseViewer();
        assert(!test_keychain::contents);
    }
    return 0;
}
