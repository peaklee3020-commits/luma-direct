// Apple declarations first so that only production code included below the
// doubles sees their names. No test calls real monitor, input or permission APIs.
#pragma once
#ifdef NDEBUG
#error "This test must run with assertions enabled."
#endif
#include "../native/mac/desktop.hpp"
#include "../native/mac/input-origin.hpp"
#include "../native/mac/input-source.hpp"
#include "../native/mac/audio.hpp"
#include "../native/mac/codec.hpp"
#import <ScreenCaptureKit/ScreenCaptureKit.h>
#import <ApplicationServices/ApplicationServices.h>
#import <IOKit/pwr_mgt/IOPMLib.h>
#include <cstdio>
#include <tuple>
#include <semaphore>

using namespace std::chrono_literals;

static thread_local uint32_t inputRevision;
struct CapturedEvent {
    CGEventType type;
    CGPoint position;
    uint32_t revision;
    CGKeyCode key;
    CGEventFlags flags;
};
struct Screen {
    CGDirectDisplayID id;
    int x;
    // Source and capture sizes use backing pixels. Pointer events and the
    // desktop rectangle always use logical screen coordinates.
    std::atomic<unsigned> width;
    std::atomic<unsigned> scale = 1;
    unsigned aspect = 9;
    unsigned height() const { return width.load() * aspect / 16; }
};

// macOS may initially insert the new display between two existing ones.
enum class Insertion { None, Shift, WrongOrigin, Resize };

// In the offline build this records the C ABI as well. Enumeration,
// selection and callbacks run on the main queue just like LDDesktop's timer.
struct SyntheticDesktop {
    __weak id output = nil, stream = nil;
    bool mirrored = false, refuseMirror = false, refuseCommit = false, wrongSize = false,
         alreadyMirrored = false, wrongPoints = false;
    unsigned nativeWidth = 0, commits = 0, canceled = 0;
    Insertion insertion = Insertion::None;
    int previousX = 0;
    bool permit = true, slowMode = false, delayedRemoval = false;
    bool asleep = false, holdWake = false, denyPower = false;
    unsigned idleLease = 0, wakeLease = 0, wakeRequests = 0;
    Screen main{101, 0, 1920}, side{202, -1920, 1920}, extra{303, 1920, 0};
    bool multi = true, available = true, accept = true, web = false, deny = false;
    bool holdStart = false, rejectVirtual = false, hiddenVirtual = false, rejectSide = false,
         switching = false;
    unsigned desired = 0, hz = 0, created = 0, removed = 0, modes = 0, enumerated = 0;
    unsigned selected = 0, announced = 0, started = 0, retired = 0, current = 0, width = 0, height = 0;
    LDDisplayList list{};
    std::string error;
    void (^resume)(NSError*) = nil;
    std::atomic<bool> freed = false;
    std::atomic<unsigned> encoders = 0, polls = 0;
    std::atomic<unsigned> waitingFrames = 0;
    std::atomic<uint32_t> revision = 0;
    LDInput next{};
    bool delivering = false, holdInput = false;
    std::binary_semaphore inputTaken{0}, releaseInput{0};
    std::binary_semaphore input{0}, delivered{0};
    std::mutex lock;
    std::vector<CapturedEvent> events;
    Screen& get(unsigned id) {
        assert(id == main.id || id == side.id || id == extra.id);
        return id == main.id ? main : id == side.id ? side : extra;
    }
    unsigned send(LDInput i) {
        next = i;
        input.release();
        // The worker checks the dashboard owner synchronously on the main
        // queue. Simulate the application run loop during that rendezvous.
        const auto until = std::chrono::steady_clock::now() + 2s;
        while (!delivered.try_acquire_for(500us)) {
            assert(std::chrono::steady_clock::now() < until);
            CFRunLoopRunInMode(kCFRunLoopDefaultMode, .001, true);
        }
        std::lock_guard guard(lock);
        return events.size();
    }
    CapturedEvent last() {
        std::lock_guard guard(lock);
        assert(!events.empty());
        return events.back();
    }
};
static SyntheticDesktop* host;
#ifndef LUMA_DESKTOP_WIRE
struct LDSession : SyntheticDesktop {};
int ld_file_enabled(LDSession*) {
    return 0;
}

int ld_supports_displays(LDSession* s) {
    return s->multi;
}
uint32_t ld_display_revision(LDSession* s) {
    return s->revision.load();
}
uint32_t ld_take_display(LDSession* s) {
    if (s->selected)
        s->switching = true;
    return std::exchange(s->selected, 0);
}
int ld_publish_displays(LDSession* s, const LDDisplayList* snapshot) {
    assert(s->multi && snapshot->count && snapshot->active && !snapshot->pending);
    if (s->deny)
        return 0;
    if (s->list.active != snapshot->active)
        assert(!s->current);
    auto source = [](const LDDisplayList& list) {
        for (unsigned i = 0; i < list.count; ++i) {
            const auto& d = list.displays[i];
            if (d.id == list.active)
                return std::tuple{d.id, d.width, d.height};
        }
        return std::tuple{0u, 0u, 0u};
    };
    if (std::exchange(s->switching, false) || source(s->list) != source(*snapshot))
        ++s->revision;
    s->list = *snapshot;
    ++s->announced;
    return 1;
}
LDStats ld_stats(LDSession* s) {
    LDStats stats{};
    stats.transport = s->web ? 3 : 1;
    return stats;
}
void ld_free(LDSession* s) {
    s->freed = true;
}
void ld_stop(LDSession*) {
}
int ld_receive(LDSession* s, LDMedia* out, uint32_t) {
    ++s->polls;
    if (std::exchange(s->delivering, false))
        s->delivered.release();
    if (!s->input.try_acquire_for(4ms))
        return 0;
    out->input = s->next;
    out->input_revision = ld_display_revision(s);
    if (std::exchange(s->holdInput, false)) {
        s->inputTaken.release();
        assert(s->releaseInput.try_acquire_for(3s));
    }
    s->delivering = true;
    return 1;
}
void ld_release(LDMedia*) {
}
uint32_t ld_wants_frame(LDSession* s) {
    return s->waitingFrames ? 1 : 2;
}
int ld_video(LDSession* s, const uint8_t* data, size_t count, uint32_t w, uint32_t h, uint32_t codec,
             uint32_t key) {
    assert(!s->current && w && h && w <= 1280 && w * 9 == h * 16 && key && codec == LD_AVC && data && count);
    ++s->waitingFrames;
    return 1;
}
int ld_rgb_first(LDSession*, const uint8_t*, size_t, uint32_t, uint32_t) {
    return 0;
}
int ld_rgb_ordered(LDSession*, const uint8_t*, size_t, uint32_t, uint32_t, int (*)(void*), void*) {
    abort();
}
void ld_still(LDSession*, const uint8_t*, size_t, uint32_t, uint32_t) {
    abort();
}

namespace luma {
bool Encoder::prepare(Size size, LDConfig, bool web) {
    assert(++host->encoders == 1 && web == host->web);
    assert(size.w && size.h);
    return true;
}
void Encoder::close() {
    assert(host->encoders-- == 1);
}
bool Encoder::hardware() const {
    return false;
}
void Encoder::flush() {
}
bool Encoder::submit(CVPixelBufferRef pixel, CMTime, bool key, unsigned) {
    assert(pixel && key && !host->current &&
           CVPixelBufferGetPixelFormatType(pixel) == kCVPixelFormatType_32BGRA);
    return output({0, 0, 0, 1, 0x65}, LD_AVC, true);
}
} // namespace luma
#else
static int receiveOnWire(LDSession* s, LDMedia* media, uint32_t wait) {
    int result = ld_receive(s, media, wait);
    if (result == 1)
        inputRevision = media->input_revision;
    return result;
}
#define ld_receive receiveOnWire
#endif
namespace luma {
struct NoAudio {
    explicit NoAudio(Connection) { abort(); }
    bool ready() const { return false; }
};
bool captureAudio(NoAudio&, CMSampleBufferRef) {
    abort();
}
} // namespace luma
#define SoundSender NoAudio

// CGDisplayModeRef stand-ins are immutable Foundation objects. A newly
// attached display starts in 1080p. Applying a mode changes only that display.
@interface FakeMode : NSObject
@property uint32_t width, height, scale;
@property double hz;
- (instancetype)initWithWidth:(uint32_t)width height:(uint32_t)height refreshRate:(double)hz;
@end
@implementation FakeMode
- (instancetype)initWithWidth:(uint32_t)width height:(uint32_t)height refreshRate:(double)hz {
    if ((self = [super init])) {
        _width = width;
        _height = height;
        _scale = 1;
        _hz = hz;
    }
    return self;
}
@end
static FakeMode* modeAt(unsigned w, unsigned scale, unsigned aspect) {
    auto mode = [[FakeMode alloc] initWithWidth:w / scale height:w * aspect / 16 / scale refreshRate:60];
    mode.scale = scale;
    return mode;
}
static FakeMode* currentMode(const Screen& s) {
    return modeAt(s.width, s.scale, s.aspect);
}
static CGError activeScreens(uint32_t cap, CGDirectDisplayID* ids, uint32_t* count) {
    assert(cap >= 3);
    *count = 0;
    for (auto* screen : {&host->side, &host->extra, &host->main})
        if (screen->width && !(host->mirrored && screen == &host->main))
            ids[(*count)++] = screen->id;
    return kCGErrorSuccess;
}
static CGRect bounds(uint32_t id) {
    auto& s = host->get(id);
    return CGRectMake(s.x, 0, s.width / s.scale, s.height() / s.scale);
}
static CFArrayRef allModes(unsigned id, CFDictionaryRef options) {
    assert(options);
    // Offer a 1x mode with the right backing but twice the desktop width
    // before the actual HiDPI candidate. It must never be applied.
    bool primary = id == host->main.id;
    assert(primary || id == host->extra.id);
    auto width = primary ? host->main.width.load() * 2 : host->desired;
    auto aspect = host->main.aspect;
    auto modes = [NSMutableArray arrayWithObjects:currentMode(host->get(id)), modeAt(width, 1, aspect), nil];
    if (primary ? host->nativeWidth != 0 : !host->slowMode)
        [modes addObject:modeAt(primary ? host->nativeWidth : width, 2, aspect)];
    return (__bridge_retained CFArrayRef)modes;
}
static inline void applyMode(unsigned, FakeMode*) {
    // A mode change before the mirror moves windows off a secondary screen.
    assert(false && "standalone resize before mirroring");
}
// Only the in-memory fixture can see this transaction. The test script also
// checks the compiled object for references to the real configuration APIs.
struct FakeLayout {
    int mirror = -1;
    unsigned primary = 0, renderer = 0, scale = 1;
    int origin = -1;
};
static inline CGError beginLayout(CGDisplayConfigRef* ref) {
    *ref = reinterpret_cast<CGDisplayConfigRef>(new FakeLayout);
    return kCGErrorSuccess;
}
static FakeLayout& layout(CGDisplayConfigRef ref) {
    return *reinterpret_cast<FakeLayout*>(ref);
}
static inline CGError mirrorLayout(CGDisplayConfigRef ref, unsigned output, unsigned renderer) {
    assert(output == host->main.id && (!renderer || renderer == host->extra.id));
    layout(ref).mirror = renderer ? 1 : 0;
    return host->refuseMirror && renderer ? kCGErrorFailure : kCGErrorSuccess;
}
static inline CGError modeLayout(CGDisplayConfigRef ref, unsigned display, FakeMode* mode) {
    assert(display == host->main.id || display == host->extra.id);
    (display == host->main.id ? layout(ref).primary : layout(ref).renderer) = mode.width * mode.scale;
    layout(ref).scale = mode.scale;
    return kCGErrorSuccess;
}
static inline CGError originLayout(CGDisplayConfigRef ref, unsigned id, int x, int y) {
    assert(id != host->side.id || host->insertion == Insertion::None);
    assert(y == 0 && (id == host->extra.id || (id == host->main.id && x == 0) ||
                      (id == host->side.id && x == host->side.x)));
    if (id == host->extra.id)
        layout(ref).origin = x;
    return kCGErrorSuccess;
}
static inline CGError abortLayout(CGDisplayConfigRef ref) {
    ++host->canceled;
    delete &layout(ref);
    return kCGErrorSuccess;
}
static inline CGError completeLayout(CGDisplayConfigRef ref, CGConfigureOption option) {
    assert(option == kCGConfigureForAppOnly);
    std::unique_ptr<FakeLayout> config(&layout(ref));
    ++host->commits;
    if (host->refuseCommit && config->mirror == 1)
        return kCGErrorFailure;
    if (config->mirror >= 0)
        host->mirrored = config->mirror;
    if (config->origin >= 0)
        host->extra.x = config->origin;
    if (config->mirror == 1 && host->insertion == Insertion::Shift)
        host->side.x = host->previousX;
    if (config->primary) {
        host->main.width = config->primary;
        host->main.scale = config->scale;
    }
    if (config->renderer) {
        assert(config->mirror == 1 && config->renderer == host->desired && config->origin == 0);
        ++host->modes;
        assert(config->scale == 2);
        host->extra.width = host->wrongSize ? config->renderer / 2 : config->renderer;
        host->extra.scale = host->wrongSize || host->wrongPoints ? 1 : config->scale;
    }
    return kCGErrorSuccess;
}
static Class fakeClass(NSString*);
#define NSClassFromString fakeClass
static uint32_t mainScreen() {
    if (host->mirrored)
        return host->extra.id;
    for (auto* screen : {&host->main, &host->side, &host->extra})
        if (screen->width)
            return screen->id;
    return 0;
}
#define CGMainDisplayID() mainScreen()
#define CGGetActiveDisplayList activeScreens
#define CGGetOnlineDisplayList activeScreens
#define CGDisplayBounds bounds
#define CGDisplayMirrorsDisplay(d) (host->mirrored && (d) == host->main.id ? host->extra.id : 0u)
#define CGDisplayIsAsleep(d) ((void)(d), host->asleep)
static inline IOReturn fixtureKeepAwake(CFStringRef type, IOPMAssertionLevel level, CFStringRef name,
                                        IOPMAssertionID* result) {
    assert(CFEqual(type, kIOPMAssertPreventUserIdleDisplaySleep) && level == kIOPMAssertionLevelOn);
    assert(name && result && !host->idleLease);
    if (host->denyPower)
        return kIOReturnNotPermitted;
    *result = host->idleLease = 17;
    return kIOReturnSuccess;
}
static inline IOReturn fixtureWake(CFStringRef name, IOPMUserActiveType kind, IOPMAssertionID* result) {
    assert(name && kind == kIOPMUserActiveRemote && result && *result == host->wakeLease);
    ++host->wakeRequests;
    if (host->denyPower)
        return kIOReturnNotPermitted;
    *result = host->wakeLease = 18;
    if (!host->holdWake)
        host->asleep = false;
    return kIOReturnSuccess;
}
static inline IOReturn fixtureRelease(IOPMAssertionID value) {
    assert(value && (value == host->idleLease || value == host->wakeLease));
    (value == host->idleLease ? host->idleLease : host->wakeLease) = 0;
    return kIOReturnSuccess;
}
#define IOPMAssertionCreateWithName fixtureKeepAwake
#define IOPMAssertionDeclareUserActivity fixtureWake
#define IOPMAssertionRelease fixtureRelease
#define CGDisplayIsInMirrorSet(d)                                                                            \
    (((d) == host->main.id && host->alreadyMirrored) || (host->mirrored && (d) != host->side.id))
#define CGDisplayIsOnline(d) (host->get(d).width.load() != 0)
#define CGDisplayIsActive(d) (CGDisplayIsOnline(d) && !CGDisplayMirrorsDisplay(d))
#define CGDisplayRotation(d) (0.)
#define CGDisplayPixelsWide(d) host->get(d).width.load()
#define CGDisplayPixelsHigh(d) host->get(d).height()
#define CGDisplayCopyDisplayMode(d) ((__bridge_retained CGDisplayModeRef)currentMode(host->get(d)))
#define CGDisplayModeRelease CFRelease
#define CGDisplayModeGetWidth(m) ((__bridge FakeMode*)(m)).width
#define CGDisplayModeGetHeight(m) ((__bridge FakeMode*)(m)).height
#define CGDisplayModeGetPixelWidth(m) (CGDisplayModeGetWidth(m) * ((__bridge FakeMode*)(m)).scale)
#define CGDisplayModeGetPixelHeight(m) (CGDisplayModeGetHeight(m) * ((__bridge FakeMode*)(m)).scale)
#define CGDisplayModeGetRefreshRate(m) ((__bridge FakeMode*)(m)).hz
#define CGDisplayModeGetIODisplayModeID(m) (CGDisplayModeGetWidth(m))
#define CGDisplayModeIsUsableForDesktopGUI(m) true
#define CGDisplayCopyAllDisplayModes allModes
#define CGDisplaySetDisplayMode(d, m, p) applyMode(d, (__bridge FakeMode*)m)
#define CGBeginDisplayConfiguration beginLayout
#define CGConfigureDisplayWithDisplayMode(c, d, m, o) modeLayout(c, d, (__bridge FakeMode*)(m))
#define CGConfigureDisplayOrigin originLayout
#define CGConfigureDisplayMirrorOfDisplay mirrorLayout
#define CGCompleteDisplayConfiguration completeLayout
#define CGCancelDisplayConfiguration abortLayout
#include "../native/mac/displays.hpp"

@interface FakeDriver : NSObject <LDMonitorDescriptor, LDMonitorConfiguration, LDVirtualMonitor>
@end
@implementation FakeDriver
@synthesize name, queue, serialNum, serialNumber, vendorID, productID, maxPixelsWide, maxPixelsHigh;
@synthesize sizeInMillimeters, whitePoint, redPrimary, greenPrimary, bluePrimary;
@synthesize hiDPI, modes, displayID;
- (instancetype)initWithDescriptor:(FakeDriver*)d {
    if ((self = [super init])) {
        assert(!host->extra.width && d.productID == d.maxPixelsWide);
        host->desired = d.maxPixelsWide;
        auto points = bounds(host->main.id).size;
        if (host->main.width)
            assert(d.maxPixelsWide == 2 * points.width && d.maxPixelsHigh == 2 * points.height);
        else
            assert(!host->side.width && d.maxPixelsHigh * 16 == d.maxPixelsWide * 9);
    }
    return self;
}
- (BOOL)applySettings:(FakeDriver*)settings {
    FakeMode* m = settings.modes.firstObject;
    auto points = bounds(host->main.id).size;
    assert(settings.modes.count == 1);
    if (host->main.width)
        assert(m.width == points.width && m.height == points.height && settings.hiDPI == 1);
    else
        assert(m.width * (1 + settings.hiDPI) == host->desired && m.height * 16 == m.width * 9);
    host->hz = m.hz;
    if (!host->accept)
        return NO;
    displayID = host->extra.id;
    host->extra.aspect = host->main.aspect;
    host->extra.scale = !host->main.width && settings.hiDPI && !host->slowMode ? 2 : 1;
    host->extra.width = m.width * host->extra.scale;
    if (!host->main.width)
        host->extra.x = 0;
    if (host->insertion != Insertion::None) {
        host->previousX = host->side.x;
        host->side.x += m.width;
        if (host->insertion == Insertion::Resize)
            host->side.width = 1600;
    }
    ++host->created;
    return YES;
}
- (void)dealloc {
    if (displayID) {
        host->mirrored = false;
        if (host->insertion != Insertion::None)
            host->side.x = host->previousX;
        if (!host->delayedRemoval)
            host->extra.width = 0;
        ++host->removed;
    }
}
@end
static Class fakeClass(NSString* name) {
    if (!host->available)
        return Nil;
    if ([name isEqualToString:@"CGVirtualDisplayMode"])
        return FakeMode.class;
    if ([name isEqualToString:@"CGVirtualDisplayDescriptor"] ||
        [name isEqualToString:@"CGVirtualDisplaySettings"] || [name isEqualToString:@"CGVirtualDisplay"])
        return FakeDriver.class;
    abort();
}

// No real CGEventRef is ever constructed. The production dispatch and held
// button logic post small typed records to a private vector instead.
static CGEventRef eventRecord(CGEventType type, CGPoint point, CGKeyCode key = 0) {
    CapturedEvent e{type, point, inputRevision, key, 0};
    auto data = CFDataCreateMutable(nullptr, sizeof(e));
    CFDataAppendBytes(data, (const UInt8*)&e, sizeof(e));
    return (CGEventRef)data;
}
static void setFlags(CGEventRef event, CGEventFlags flags) {
    auto data = (CFMutableDataRef)event;
    memcpy(CFDataGetMutableBytePtr(data) + offsetof(CapturedEvent, flags), &flags, sizeof(flags));
}
static void post(CGEventRef event) {
    CapturedEvent value;
    memcpy(&value, CFDataGetBytePtr((CFDataRef)event), sizeof(value));
    std::lock_guard guard(host->lock);
    host->events.push_back(value);
}
@interface FakeEvent : NSObject
@end
@implementation FakeEvent
+ (NSWorkspace*)sharedWorkspace {
    abort();
}
+ (NSTimeInterval)doubleClickInterval {
    return 0.5;
}
@end
#define NSWorkspace FakeEvent
#define NSEvent FakeEvent
#define CGEventSourceCreate(...) nullptr
#define CGEventCreate(...) ((CGEventRef) nullptr)
#define CGEventGetLocation(...) CGPointZero
#define CGEventCreateMouseEvent(s, t, p, w) ((void)(w), eventRecord(t, p))
#define CGEventCreateKeyboardEvent(s, k, d) eventRecord((d) ? kCGEventKeyDown : kCGEventKeyUp, CGPointZero, k)
#define CGEventCreateScrollWheelEvent(...) eventRecord(kCGEventScrollWheel, CGPointZero)
#define CGEventSetIntegerValueField(...) ((void)0)
#define CGEventSetLocation(...) ((void)0)
#define CGEventSetFlags setFlags
#define CGEventPost(t, e) post(e)
#define kTISCategoryKeyboardInputSource CFSTR("fixture-keyboard")
#define kTISPropertyInputSourceCategory CFSTR("fixture-category")
#define kTISPropertyInputSourceIsEnabled CFSTR("fixture-enabled")
#define kTISPropertyInputSourceIsSelectCapable CFSTR("fixture-select")
#define TISSelectInputSource(i) ((void)(i), abort(), OSStatus(paramErr))
#define TISCreateInputSourceList(dict, all) ((void)(dict), abort(), (CFArrayRef) nullptr)
#define CGPreflightScreenCaptureAccess() host->permit
#define AXIsProcessTrusted() (abort(), false)

// Fake ScreenCaptureKit is asynchronous at the two boundaries where the
// production manager must tolerate an intervening cancel or screen change.
@interface FakeDisplay : NSObject
@property uint32_t displayID;
@end
@implementation FakeDisplay
- (instancetype)initWithDisplay:(FakeDisplay*)source excludingWindows:(NSArray*)windows {
    assert(!windows.count);
    if ((self = [super init]))
        _displayID = source.displayID;
    return self;
}
@end
@interface FakeContent : NSObject
@property (strong) NSArray<FakeDisplay*>* displays;
@end
@implementation FakeContent
+ (void)getShareableContentExcludingDesktopWindows:(BOOL)excluded
                               onScreenWindowsOnly:(BOOL)onscreen
                                 completionHandler:(void (^)(FakeContent*, NSError*))reply {
    assert(!excluded && onscreen);
    ++host->enumerated;
    if (!host->permit) {
        reply(nil, [NSError errorWithDomain:@"fixture" code:2 userInfo:nil]);
        return;
    }
    auto content = [FakeContent new];
    auto screens = [NSMutableArray array];
    for (auto* s : {&host->side, &host->main, &host->extra}) {
        if (!s->width || (host->mirrored && s == &host->main) || (host->hiddenVirtual && s == &host->extra))
            continue;
        auto d = [FakeDisplay new];
        d.displayID = s->id;
        [screens addObject:d];
    }
    content.displays = screens;
    reply(content, nil);
}
@end
@interface FakeOptions : NSObject
@property NSInteger width, height, queueDepth, sampleRate, channelCount;
@property OSType pixelFormat;
@property CFStringRef colorSpaceName, colorMatrix;
@property BOOL capturesAudio, excludesCurrentProcessAudio, showsCursor, scalesToFit;
@property CMTime minimumFrameInterval;
@end
@implementation FakeOptions
@end
@interface FakeStream : NSObject
@end
@implementation FakeStream {
    CGDirectDisplayID _id;
    FakeOptions* _options;
}
- (instancetype)initWithFilter:(FakeDisplay*)filter
                 configuration:(FakeOptions*)options
                      delegate:(id)delegate {
    assert(delegate && options.scalesToFit);
    if ((self = [super init])) {
        _id = filter.displayID;
        _options = options;
    }
    return self;
}
- (BOOL)addStreamOutput:(id)output
                   type:(SCStreamOutputType)type
     sampleHandlerQueue:(dispatch_queue_t)queue
                  error:(NSError**)error {
    assert(output && type == SCStreamOutputTypeScreen && queue && error);
    host->output = output;
    host->stream = self;
    return YES;
}
- (void)startCaptureWithCompletionHandler:(void (^)(NSError*))done {
    dispatch_async(dispatch_get_main_queue(), ^{
      assert(!host->current);
      host->current = self->_id;
      ++host->started;
      host->width = self->_options.width;
      host->height = self->_options.height;
      if (host->holdStart) {
          host->resume = done;
      } else if ((host->rejectVirtual && self->_id == host->extra.id) ||
                 (host->rejectSide && self->_id == host->side.id)) {
          done([NSError errorWithDomain:@"fixture" code:1 userInfo:nil]);
      } else {
          done(nil);
      }
    });
}
- (void)stopCaptureWithCompletionHandler:(void (^)(NSError*))done {
    dispatch_async(dispatch_get_main_queue(), ^{
      assert(host->current == self->_id && host->encoders == 0);
      host->current = 0;
      ++host->retired;
      done(nil);
    });
}
@end
#define SCDisplay FakeDisplay
#define SCShareableContent FakeContent
#define SCContentFilter FakeDisplay
#define SCStream FakeStream
#define SCStreamConfiguration FakeOptions
#define SCStreamErrorDomain @"fixture-screen-capture"
#define SCStreamFrameInfoStatus @"fixture-status"
// These desktops have no Luma windows. Keep every press in the mock
// input sink. The dashboard owner is covered by mac-home-input.hpp.
static bool fixtureRouteButton(LDSession*, bool, CGPoint) {
    return false;
}
static void fixtureCancelButton(LDSession*) {
}
#define routeHomeButton fixtureRouteButton
#define cancelHomeButton fixtureCancelButton
#include "../native/mac/desktop.mm"
#undef cancelHomeButton
#undef routeHomeButton
