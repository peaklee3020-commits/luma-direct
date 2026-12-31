#include "desktop.hpp"
#include "primary-mode.hpp"
#include "input-origin.hpp"
#include "input-source.hpp"
#include "audio.hpp"
#include "capture-pacing.hpp"
#include "codec.hpp"
#include "display-wait.hpp"
#include "../shared/keyboard.hpp"
#import <ScreenCaptureKit/ScreenCaptureKit.h>
#import <ApplicationServices/ApplicationServices.h>
#import <IOKit/pwr_mgt/IOPMLib.h>
#import <Carbon/Carbon.h>
#import <os/log.h>
#include <thread>

namespace luma {
namespace {
// Scoped to an authenticated incoming session, never the listening socket.
// Keeping an awake display active and asking to light an already sleeping
// one are distinct operations. Neither changes the user's auto-lock policy.
class DisplayPower {
    IOPMAssertionID idle = 0, activity = 0;

  public:
    DisplayPower() = default;
    DisplayPower(const DisplayPower&) = delete;
    DisplayPower& operator=(const DisplayPower&) = delete;
    void hold() {
        if (!idle)
            IOPMAssertionCreateWithName(kIOPMAssertPreventUserIdleDisplaySleep, kIOPMAssertionLevelOn,
                                        CFSTR("Luma Direct screen sharing"), &idle);
    }
    void wake() {
        IOPMAssertionDeclareUserActivity(CFSTR("Luma Direct remote session"), kIOPMUserActiveRemote,
                                         &activity);
    }
    void close() {
        if (activity)
            IOPMAssertionRelease(std::exchange(activity, 0));
        if (idle)
            IOPMAssertionRelease(std::exchange(idle, 0));
    }
    ~DisplayPower() { close(); }
};

static bool displayAsleep() {
    const auto main = CGMainDisplayID();
    if (main && CGDisplayIsOnline(main))
        return CGDisplayIsAsleep(main);
    CGDirectDisplayID online[64]{};
    uint32_t count = 0;
    return CGGetOnlineDisplayList(64, online, &count) == kCGErrorSuccess && count &&
           std::all_of(online, online + count, [](auto id) { return CGDisplayIsAsleep(id); });
}
static bool captureDenied(NSError* error) {
    return [error.domain isEqualToString:SCStreamErrorDomain] &&
           (error.code == SCStreamErrorUserStopped || error.code == SCStreamErrorUserDeclined ||
            error.code == SCStreamErrorMissingEntitlements);
}

// Main queue only. Read enabled, selectable keyboard sources and their
// modes without enabling, installing or changing any system preference.
struct InputSources {
    NSArray* choices;
    std::vector<ime::Source> list;
    ime::Source current;

    static ime::Source identity(TISInputSourceRef source) {
        auto field = [&](CFStringRef key) {
            return source ? (__bridge NSString*)TISGetInputSourceProperty(source, key) : nil;
        };
        return {field(kTISPropertyInputSourceID), field(kTISPropertyBundleID),
                field(kTISPropertyInputModeID)};
    }
    TISInputSourceRef at(size_t i) const { return (__bridge TISInputSourceRef)choices[i]; }
    bool select(size_t i) const { return TISSelectInputSource(at(i)) == noErr; }
    InputSources() {
        auto filter = @{
            (__bridge NSString*)
            kTISPropertyInputSourceCategory : (__bridge NSString*)kTISCategoryKeyboardInputSource,
            (__bridge NSString*)kTISPropertyInputSourceIsEnabled : @YES,
            (__bridge NSString*)kTISPropertyInputSourceIsSelectCapable : @YES
        };
        choices = CFBridgingRelease(TISCreateInputSourceList((__bridge CFDictionaryRef)filter, false));
        auto active = TISCopyCurrentKeyboardInputSource();
        current = identity(active);
        if (active)
            CFRelease(active);
        for (size_t i = 0; i < choices.count; ++i) {
            list.push_back(identity(at(i)));
            // Some IMEs report the parent as current but mark the actual mode selected.
            if (TISGetInputSourceProperty(at(i), kTISPropertyInputSourceIsSelected) == kCFBooleanTrue)
                current = list.back();
        }
    }
};
ime::Bindings inputSourceBindings() {
    CFArrayRef keys = nullptr;
    if (CopySymbolicHotKeys(&keys) != noErr || !keys)
        return {};
    NSArray* registered = CFBridgingRelease(keys);
    id overrides = CFBridgingRelease(
        CFPreferencesCopyAppValue(CFSTR("AppleSymbolicHotKeys"), CFSTR("com.apple.symbolichotkeys")));
    if (overrides && ![overrides isKindOfClass:NSDictionary.class])
        return {};
    return ime::bindings(registered, overrides);
}
CGEventFlags keyFlags(const Held& state) {
    CGEventFlags f = 0;
    if (state.keys[224] || state.keys[228])
        f |= kCGEventFlagMaskControl;
    if (state.keys[225] || state.keys[229])
        f |= kCGEventFlagMaskShift;
    if (state.keys[226] || state.keys[230])
        f |= kCGEventFlagMaskAlternate;
    if (state.keys[227] || state.keys[231])
        f |= kCGEventFlagMaskCommand;
    return f;
}
class Inject {
    Held held;
    CGEventSourceRef source = CGEventSourceCreate(kCGEventSourceStatePrivate);
    CGDirectDisplayID display = 0;
    CGPoint lastClick{}, cursor{};
    bool positioned = false, copyForCut = false, moveForPaste = false;
    CGPoint pointer() {
        // Coordinates are in the selected display's global Quartz space.
        // A click may already be queued before the system consumes its move.
        if (positioned)
            return cursor;
        auto p = current();
        const auto b = CGDisplayBounds(display);
        if (CGRectIsEmpty(b) || CGRectContainsPoint(b, p))
            return p;
        return CGPointMake(CGRectGetMidX(b), CGRectGetMidY(b));
    }
    Clock::time_point clickTime{};
    int button = 0, clickCount = 0;
    double doubleClick = 0.5;
    CGPoint current() {
        auto e = CGEventCreate(nullptr);
        if (!e)
            return {};
        auto p = CGEventGetLocation(e);
        CFRelease(e);
        return p;
    }
    void emit(LDInput i) {
        bool repeat = i.kind == LD_KEY && i.y && held.keys[i.x];
        held.track(i);
        auto flags = keyFlags(held);
        CGEventRef e = nullptr;
        switch (i.kind) {
        case LD_MOVE:
        case LD_DELTA: {
            auto r = CGDisplayBounds(display);
            if (!display || CGRectIsEmpty(r) || r.size.width < 1 || r.size.height < 1)
                return;
            auto p = pointer();
            auto target = i.kind == LD_MOVE ? screens::point(r, i.x, i.y)
                                            : screens::clip(r, CGPointMake(p.x + i.x, p.y + i.y));
            // A browser may resend the absolute position on button-up.
            // Quartz treats even a zero-distance drag as a real gesture.
            if (i.kind == LD_MOVE && positioned && CGPointEqualToPoint(target, cursor) &&
                (held.buttons[1] || held.buttons[2] || held.buttons[3]))
                return;
            positioned = true;
            cursor = target;
            auto type = kCGEventMouseMoved;
            auto which = kCGMouseButtonLeft;
            if (held.buttons[1])
                type = kCGEventLeftMouseDragged;
            else if (held.buttons[2]) {
                type = kCGEventRightMouseDragged;
                which = kCGMouseButtonRight;
            } else if (held.buttons[3]) {
                type = kCGEventOtherMouseDragged;
                which = kCGMouseButtonCenter;
            }
            e = CGEventCreateMouseEvent(source, type, target, which);
            if (e) {
                CGEventSetIntegerValueField(e, kCGMouseEventDeltaX,
                                            i.kind == LD_DELTA ? i.x : lround(target.x - p.x));
                CGEventSetIntegerValueField(e, kCGMouseEventDeltaY,
                                            i.kind == LD_DELTA ? i.y : lround(target.y - p.y));
            }
            break;
        }
        case LD_BUTTON: {
            auto which = static_cast<CGMouseButton>(i.x - 1);
            CGEventType type = i.x == 1   ? (i.y ? kCGEventLeftMouseDown : kCGEventLeftMouseUp)
                               : i.x == 2 ? (i.y ? kCGEventRightMouseDown : kCGEventRightMouseUp)
                                          : (i.y ? kCGEventOtherMouseDown : kCGEventOtherMouseUp);
            auto p = pointer();
            if (i.y) {
                auto now = Clock::now();
                bool multi = button == i.x &&
                             std::chrono::duration<double>(now - clickTime).count() < doubleClick &&
                             hypot(p.x - lastClick.x, p.y - lastClick.y) < 5;
                clickCount = multi ? clickCount + 1 : 1;
                clickTime = now;
                lastClick = p;
                button = i.x;
            }
            e = CGEventCreateMouseEvent(source, type, p, which);
            if (e)
                CGEventSetIntegerValueField(e, kCGMouseEventClickState, clickCount);
            break;
        }
        case LD_WHEEL:
            e = CGEventCreateScrollWheelEvent(source, kCGScrollEventUnitPixel, 2, i.y / 3, -i.x / 3);
            if (e)
                CGEventSetLocation(e, pointer());
            break;
        case LD_KEY: {
            int code = toMac(i.x == 27 && copyForCut ? 6 : i.x);
            if (i.x == 25 && moveForPaste)
                flags |= kCGEventFlagMaskAlternate;
            if (!i.y && i.x == 27)
                copyForCut = false;
            if (!i.y && i.x == 25)
                moveForPaste = false;
            if (code < 0)
                return;
            e = CGEventCreateKeyboardEvent(source, (CGKeyCode)code, i.y != 0);
            if (e && repeat)
                CGEventSetIntegerValueField(e, kCGKeyboardEventAutorepeat, 1);
            break;
        }
        }
        if (e) {
            CGEventSetIntegerValueField(e, kCGEventSourceUserData, remoteInputTag);
            CGEventSetFlags(e, flags);
            CGEventPost(kCGHIDEventTap, e);
            CFRelease(e);
        }
    }

  public:
    CGPoint clickPoint() { return pointer(); }
    explicit Inject(double interval) : doubleClick(interval) {}
    bool fileCommand(LDInput i) const {
        return i.kind == LD_KEY && i.y && (i.x == 27 || i.x == 25 || i.x == 6) && !held.keys[i.x] &&
               keyFlags(held) == kCGEventFlagMaskCommand;
    }
    void finder(int key, bool apply) {
        if (key == 27)
            copyForCut = apply;
        if (key == 25)
            moveForPaste = apply;
    }
    void reset() {
        held.release([this](auto i) { emit(i); });
        positioned = false;
        clickCount = button = 0;
        copyForCut = moveForPaste = false;
    }
    void target(CGDirectDisplayID id) {
        reset();
        display = id;
    }
    void input(LDInput i) {
        if (i.kind == LD_RESET)
            reset();
        else
            emit(i);
    }
    ~Inject() {
        reset();
        if (source)
            CFRelease(source);
    }
};
std::atomic<uint64_t> inputSourceGeneration{0};
static void nextInputSource(const Connection& link, Inject& input) {
    // Supersede older requests. Never wait on the input or UI thread for
    // the foreground app to finish switching.
    auto active = ime::activeRequest(link, inputSourceGeneration);
    InputSources sources;
    auto shortcuts = sources.list.size() > 1 ? inputSourceBindings() : ime::Bindings{};
    const auto foreground = NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier;
    if (!active())
        return;
    auto result = ime::change(
        sources.list, sources.current, shortcuts, [&](size_t i) { return sources.select(i); },
        [&](LDInput key) { input.input(key); });
    auto schedule = [](auto task) {
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 180 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
          task();
        });
    };
    auto focused = [foreground] {
        return foreground > 0 &&
               foreground == NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier;
    };
    auto report = [](const char* status) {
        os_log_info(OS_LOG_DEFAULT, "Luma IME result=%{public}s", status);
        ime::notify(status);
    };
    ime::verify(result, active, schedule, focused, [] { return InputSources{}; }, report);
}
// Serializes retiring the old pointer target with actual mouse delivery.
// An IME request rechecks the target on the main queue without holding the lock.
struct InputTarget {
    std::mutex lock;
    std::atomic<unsigned> sleepEpoch{0};
    CGDirectDisplayID screen = 0;
    uint64_t serial = 0;
    void set(CGDirectDisplayID id) {
        std::lock_guard guard(lock);
        screen = id;
        ++serial;
    }
};
using SharedTarget = std::shared_ptr<InputTarget>;
static void receiveInput(Connection link, double interval, SharedTarget target) {
    @autoreleasepool {
        Inject input(interval);
        HomeButtonPair home;
        auto cancelHome = [&] {
            if (!home.reset())
                return;
            // Ordered with future synchronous button pairs from this worker.
            // Retain the session until the main queue validates its identity.
            auto activeLink = link;
            dispatch_async(dispatch_get_main_queue(), ^{
              cancelHomeButton(activeLink->s);
            });
        };
        uint64_t version = 0;
        while (!link->stop) {
            Media m;
            auto epoch = target->sleepEpoch.load();
            int r = ld_receive(link->s, &m, 50);
            if (r < 0)
                break;
            std::unique_lock guard(target->lock);
            if (version != target->serial) {
                version = target->serial;
                ++inputSourceGeneration;
                cancelHome();
                input.target(target->screen);
            }
            if (r <= 0 || link->stop)
                continue;
            if (m.input.kind == LD_RESET) {
                ++inputSourceGeneration;
                cancelHome();
                input.reset();
                continue;
            }
            // A dequeue can span an entire switch, even back to the same ID.
            // Keep the first valid action tagged with the new revision.
            if (!target->screen || epoch != target->sleepEpoch ||
                m.input_revision != ld_display_revision(link->s) || CGDisplayIsActive(target->screen) <= 0)
                continue;
            if (m.input.kind == LD_BUTTON && m.input.x == 1) {
                const bool down = m.input.y != 0;
                const bool consumed = home.consume(down, [&] {
                    const auto point = input.clickPoint();
                    const auto revision = m.input_revision;
                    __block bool accepted = false;
                    guard.unlock();
                    dispatch_sync(dispatch_get_main_queue(), ^{
                      if (!link->stop && target->serial == version &&
                          revision == ld_display_revision(link->s))
                          accepted = routeHomeButton(link->s, down, point);
                      else if (!down)
                          cancelHomeButton(link->s);
                    });
                    guard.lock();
                    return accepted;
                });
                if (consumed || link->stop || target->serial != version ||
                    m.input_revision != ld_display_revision(link->s))
                    continue;
            }
            if (m.input.kind == LD_IME) {
                auto* sink = &input;
                guard.unlock();
                dispatch_sync(dispatch_get_main_queue(), ^{
                  if (!link->stop && target->serial == version)
                      nextInputSource(link, *sink);
                });
            } else {
                if (input.fileCommand(m.input) && ld_file_enabled(link->s)) {
                    // Pasteboard, focused role and Finder selection state all
                    // belong to the main queue. Never hold the display lock
                    // while waiting for it or let a key span a screen switch.
                    auto key = m.input.x;
                    __block bool apply = false;
                    guard.unlock();
                    dispatch_sync(dispatch_get_main_queue(), ^{
                      if (!link->stop && target->serial == version && link->finderCommand)
                          apply = link->finderCommand(key);
                    });
                    guard.lock();
                    if (link->stop || target->serial != version ||
                        m.input_revision != ld_display_revision(link->s))
                        continue;
                    input.finder(key, apply);
                }
                input.input(m.input);
            }
        }
        cancelHome();
    }
}
} // namespace
} // namespace luma

// A stream owns exactly one encoder, one capture queue and one display.
// Switching drains this object before publishing the next screen revision.
@interface LDDisplayStream : NSObject <SCStreamOutput, SCStreamDelegate>
@property (nonatomic, copy) void (^interruption)(BOOL);
- (instancetype)initWithLink:(luma::Connection)link settings:(LDConfig)cfg error:(luma::Error)error;
- (void)begin:(SCDisplay*)display ready:(dispatch_block_t)ready;
- (void)showWait;
- (void)retire:(dispatch_block_t)next;
@end

@implementation LDDisplayStream {
    luma::Connection _link;
    LDConfig _cfg;
    luma::Error _error;
    std::unique_ptr<luma::Encoder> _encoder;
    SCStream* _stream;
    std::unique_ptr<luma::SoundSender> _sound;
    dispatch_queue_t _audioQueue;
    dispatch_queue_t _captureQueue, _queue;
    dispatch_source_t _idle, _retry;
    luma::screen::Latest _frames;
    luma::screen::Cadence _pace;
    luma::screen::DisplayWait _wait;
    bool _web;
    std::atomic<bool> _closing;
    std::atomic<bool> _interrupted;
}
- (instancetype)initWithLink:(luma::Connection)link settings:(LDConfig)cfg error:(luma::Error)error {
    if ((self = [super init])) {
        _link = link;
        _cfg = cfg;
        _error = std::move(error);
        _web = ld_stats(link->s).transport == 3;
        _pace = luma::screen::Cadence(cfg.fps, cfg.flags & LD_SHARP, _web);
        _captureQueue = dispatch_queue_create(
            "direct.luma.capture",
            dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0));
        _queue = dispatch_queue_create(
            "direct.luma.encode",
            dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0));
        _closing = false;
        _interrupted = false;
    }
    return self;
}
- (void)begin:(SCDisplay*)display ready:(dispatch_block_t)ready {
    dispatch_async(_queue, ^{
      if (!self->_closing && !self->_link->stop)
          [self capture:display ready:ready];
    });
}
- (void)showWait {
    dispatch_async(_queue, ^{
      self->_wait.send(self->_link, self->_cfg, self->_web, self->_closing);
    });
}
- (void)capture:(SCDisplay*)display ready:(dispatch_block_t)ready {
    double refresh = 0;
    auto actual = luma::screens::pixels(display.displayID, &refresh);
    if (!actual.w || !actual.h) {
        _error("选中的屏幕已离线");
        return;
    }
    auto interval = luma::screen::sampleInterval(_cfg.fps, refresh);
    auto size = luma::fitSize(actual.w, actual.h, _cfg.max_edge);
    auto link = _link;
    _encoder =
        std::make_unique<luma::Encoder>([link, size](const luma::Bytes& bytes, unsigned codec, bool key) {
            if (link->stop)
                return false;
            link->dimensions(size.w, size.h, codec);
            link->exact = false;
            return ld_video(link->s, bytes.data(), bytes.size(), size.w, size.h, codec, key) != 0;
        });
    const bool web = _web;
    if (!_encoder->prepare(size, _cfg, web)) {
        _error("无法初始化 VideoToolbox 编码器");
        return;
    }
    if (_closing || link->stop)
        return;
    link->path = _encoder->hardware() ? luma::VideoPath::Hardware : luma::VideoPath::Software;
    SCStreamConfiguration* options = [SCStreamConfiguration new];
    options.width = size.w;
    options.height = size.h;
    if (_cfg.flags & LD_SHARP) {
        options.pixelFormat = kCVPixelFormatType_32BGRA;
        options.colorSpaceName = kCGColorSpaceSRGB;
    } else {
        options.pixelFormat = kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
        options.colorMatrix = kCGDisplayStreamYCbCrMatrix_ITU_R_709_2;
    }
    if (_cfg.flags & LD_AUDIO) {
        _sound = std::make_unique<luma::SoundSender>(link);
        if (_sound->ready()) {
            options.capturesAudio = YES;
            options.sampleRate = 48000;
            options.channelCount = 2;
            options.excludesCurrentProcessAudio = YES;
        }
    }
    options.minimumFrameInterval =
        interval.count() ? CMTimeMake(interval.count(), NSEC_PER_SEC) : kCMTimeZero;
    // Two encoder surfaces, one pending picture, and the incoming sample.
    // Only the 4K60 browser path can keep three surfaces in VideoToolbox.
    options.queueDepth = web && _cfg.fps == 60 && std::max(size.w, size.h) > 2560 ? 5 : 4;
    options.showsCursor = (_cfg.flags & LD_VIEW_ONLY) != 0;
    options.scalesToFit = YES;
    SCContentFilter* filter = [[SCContentFilter alloc] initWithDisplay:display excludingWindows:@[]];
    _stream = [[SCStream alloc] initWithFilter:filter configuration:options delegate:self];
    NSError* why = nil;
    if (![_stream addStreamOutput:self
                             type:SCStreamOutputTypeScreen
               sampleHandlerQueue:_captureQueue
                            error:&why]) {
        _error("无法添加采集输出");
        return;
    }
    if (options.capturesAudio) {
        _audioQueue = dispatch_queue_create(
            "direct.luma.audio",
            dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0));
        if (![_stream addStreamOutput:self
                                 type:SCStreamOutputTypeAudio
                   sampleHandlerQueue:_audioQueue
                                error:&why]) {
            _link->soundState = 2;
        }
    }
    if (_closing || link->stop)
        return;
    [_stream startCaptureWithCompletionHandler:^(NSError* error) {
      if (self->_closing || link->stop)
          return;
      if (error) {
          if (luma::captureDenied(error))
              [self interrupt:YES];
          else if (luma::displayAsleep())
              [self interrupt:NO];
          else
              self->_error("无法开始采集，请检查录屏授权并重启 Luma");
          return;
      }
      dispatch_async(dispatch_get_main_queue(), ready);
    }];
    // A static desktop may generate no further complete samples. Retain only
    // the latest surface to service resync and low-priority detail updates.
    _idle = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, _queue);
    const auto tick = _web && (_cfg.flags & LD_SHARP) ? 50 * NSEC_PER_MSEC : 100 * NSEC_PER_MSEC;
    dispatch_source_set_timer(_idle, dispatch_time(DISPATCH_TIME_NOW, tick), tick, 10 * NSEC_PER_MSEC);
    __weak LDDisplayStream* weak = self;
    dispatch_source_set_event_handler(_idle, ^{
      [weak encodeIfNeeded];
    });
    dispatch_resume(_idle);
    _retry = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, _queue);
    dispatch_source_set_event_handler(_retry, ^{
      LDDisplayStream* strong = weak;
      if (strong && strong->_frames.pending())
          [strong encodeIfNeeded];
    });
    dispatch_resume(_retry);
}
// Capture and encoder callbacks use the same coalesced wake on the
// serial queue. It always rechecks cadence, transport credit and shutdown.
- (void)enqueueWake {
    dispatch_async(_queue, ^{
      if (self->_frames.beginWake())
          [self encodeIfNeeded];
    });
}
// One rearmable timer handles early arrivals and network backpressure.
// It also flushes a final update with no successor.
- (void)retryAt:(luma::screen::Time)deadline {
    auto delay = std::chrono::duration_cast<luma::screen::Nanos>(deadline - luma::Clock::now()).count();
    dispatch_source_set_timer(_retry, dispatch_time(DISPATCH_TIME_NOW, std::max<int64_t>(0, delay)),
                              DISPATCH_TIME_FOREVER, 200 * NSEC_PER_USEC);
}
- (void)encodeIfNeeded {
    using luma::screen::Action;
    if (_closing || _interrupted || !_encoder || _link->stop)
        return;
    const bool pending = _frames.pending();
    if (!pending && !_pace.hasPicture())
        return;
    auto now = luma::Clock::now();
    auto due = _pace.due(now);
    if (pending && due > now) {
        [self retryAt:due];
        return;
    }
    if (!_encoder->ready()) {
        if (_pace.stalled(now)) {
            _error("视频编码器持续无响应，请降低画质后重试");
            return;
        }
        if (!pending)
            return;
        // Leave the network backoff untouched while waiting for VT. The
        // idle timer continues checking for an unresponsive encoder.
        __weak LDDisplayStream* weak = self;
        if (!_encoder->readyOrNotify([weak] {
                LDDisplayStream* owner = weak;
                if (owner && owner->_frames.requestWake())
                    [owner enqueueWake];
            }))
            return;
    }
    unsigned demand = ld_wants_frame(_link->s);
    if (!demand) {
        if (pending)
            [self retryAt:_pace.blocked(now)];
        return;
    }
    auto action = _pace.action(now, pending, demand == 2, _encoder->needsKey());
    if (action == Action::Failed) {
        _error("视频编码器持续丢弃画面，请降低画质后重试");
        return;
    }
    if (action == Action::Idle || (action == Action::Still && !_encoder->idle()))
        return;
    // Take only after the encoder and network are ready. This ref protects
    // the in-flight surface even if capture replaces the slot immediately.
    auto frame = _frames.take();
    if (!frame.pixel || _closing || _link->stop)
        return;
    if (frame.fresh && action != Action::Key)
        action = Action::Fresh;
    auto pixel = frame.pixel.get();
    const bool bgra =
        (_cfg.flags & LD_SHARP) && CVPixelBufferGetPixelFormatType(pixel) == kCVPixelFormatType_32BGRA;
    if (action == Action::Still) {
        if (bgra && CVPixelBufferLockBaseAddress(pixel, kCVPixelBufferLock_ReadOnly) == kCVReturnSuccess) {
            if (!_frames.pending() && !_closing && !_link->stop) {
                ld_still(_link->s, (const uint8_t*)CVPixelBufferGetBaseAddress(pixel),
                         CVPixelBufferGetBytesPerRow(pixel), (unsigned)CVPixelBufferGetWidth(pixel),
                         (unsigned)CVPixelBufferGetHeight(pixel));
                _pace.stillSent();
            }
            CVPixelBufferUnlockBaseAddress(pixel, kCVPixelBufferLock_ReadOnly);
        }
        return;
    }
    // Skip the hardware encode only when the ordered RGB update was queued.
    // Compute changes alongside VideoToolbox. The publication gate keeps
    // deltas behind their preceding hardware frame without starving RGB.
    const bool key = action == Action::Key || action == Action::RetryKey;
    if (!_web && (!key || demand == 2) && bgra && _cfg.fps <= 60 &&
        CVPixelBufferLockBaseAddress(pixel, kCVPixelBufferLock_ReadOnly) == kCVReturnSuccess) {
        const auto* src = (const uint8_t*)CVPixelBufferGetBaseAddress(pixel);
        const auto stride = CVPixelBufferGetBytesPerRow(pixel);
        const auto w = (unsigned)CVPixelBufferGetWidth(pixel), h = (unsigned)CVPixelBufferGetHeight(pixel);
        const bool exact = key ? _encoder->firstRGB(_link->s, src, stride, w, h)
                               : _encoder->rgb(_link->s, src, stride, w, h);
        CVPixelBufferUnlockBaseAddress(pixel, kCVPixelBufferLock_ReadOnly);
        if (exact) {
            _pace.sent(now, action, true);
            // An entire session can now be lossless, without a single
            // VideoToolbox callback to signal the first picture to the UI.
            _link->dimensions(w, h, LD_RGB);
            _link->exact = true;
            return;
        }
    }
    if (_closing || _link->stop)
        return;
    auto pts = CMClockGetTime(CMClockGetHostTimeClock());
    if (!_encoder->submit(pixel, pts, key, ld_stats(_link->s).target_kbps)) {
        _error("视频编码失败，请降低分辨率后重试");
        return;
    }
    _pace.sent(now, action);
}
- (void)interrupt:(BOOL)denied {
    if (_closing || _link->stop)
        return;
    if (!_interrupted.exchange(true) || denied) {
        _frames.close();
        if (_interruption)
            _interruption(denied);
    }
}
- (void)stream:(SCStream*)stream
    didOutputSampleBuffer:(CMSampleBufferRef)sample
                   ofType:(SCStreamOutputType)type {
    if (_closing || _interrupted || _link->stop || !CMSampleBufferIsValid(sample))
        return;
    if (type == SCStreamOutputTypeAudio) {
        if (_sound && !luma::captureAudio(*_sound, sample))
            _link->soundState = 2;
        return;
    }
    if (type != SCStreamOutputTypeScreen)
        return;
    auto frames = (__bridge NSArray*)CMSampleBufferGetSampleAttachmentsArray(sample, false);
    NSNumber* state = frames.firstObject[SCStreamFrameInfoStatus];
    if (state && (state.integerValue == SCFrameStatusBlank || state.integerValue == SCFrameStatusStopped ||
                  state.integerValue == SCFrameStatusSuspended)) {
        [self interrupt:NO];
        return;
    }
    if (state && state.integerValue != SCFrameStatusComplete && state.integerValue != SCFrameStatusStarted)
        return;
    auto pixel = CMSampleBufferGetImageBuffer(sample);
    if (!pixel)
        return;
    auto post = _frames.publish(pixel);
    if (!post.accepted)
        return;
    ++_link->captured;
    if (post.replaced)
        ++_link->replaced;
    if (post.notify)
        [self enqueueWake];
}
- (void)stream:(SCStream*)stream didStopWithError:(NSError*)error {
    [self interrupt:luma::captureDenied(error)];
}
- (void)retire:(dispatch_block_t)next {
    if (_closing.exchange(true))
        return;
    _frames.close();
    dispatch_async(_queue, ^{
      if (self->_retry) {
          dispatch_source_cancel(self->_retry);
          self->_retry = nil;
      }
      if (self->_idle) {
          dispatch_source_cancel(self->_idle);
          self->_idle = nil;
      }
      // Invalidation synchronizes with all outstanding VT callbacks.
      // Old stream output is discarded by _closing even if stop is asynchronous.
      self->_encoder.reset();
      auto stream = self->_stream;
      self->_stream = nil;
      if (stream)
          [stream stopCaptureWithCompletionHandler:^(NSError*){
          }];
      if (next)
          dispatch_async(dispatch_get_main_queue(), next);
    });
}
@end

// Session-scoped display selection. All fields below belong to the main
// queue. Standalone displays are used only when there is no monitor. No
// display or power assertion is created for listening or denied requests.
@implementation LDDesktop {
    luma::Connection _link;
    LDConfig _cfg;
    luma::Error _error;
    luma::SharedTarget _target;
    luma::DisplayPower _power;
    luma::screens::PrimaryMode _mode;
    luma::screens::Directory _directory;
    LDDisplayList _published;
    LDDisplayStream* _source;
    LDDisplayStream* _waiting;
    dispatch_source_t _watch;
    luma::Clock::time_point _nextScan;
    luma::Clock::time_point _lastInterruption, _retryCapture;
    unsigned _interruptions;
    uint64_t _generation;
    unsigned _failure, _restoreChecks;
    CGDirectDisplayID _retiringScreen;
    bool _multi, _busy, _closing, _inputStarted, _restorePrimary, _paused, _revoked;
}
+ (BOOL)canCapture {
    return CGPreflightScreenCaptureAccess();
}
+ (BOOL)canControl {
    return AXIsProcessTrusted();
}
- (instancetype)initWithLink:(luma::Connection)link settings:(LDConfig)cfg error:(luma::Error)error {
    if ((self = [super init])) {
        _link = std::move(link);
        _cfg = cfg;
        _error = std::move(error);
        _target = std::make_shared<luma::InputTarget>();
    }
    return self;
}
- (void)start {
    if (_closing || _link->stop)
        return;
    if (![LDDesktop canCapture]) {
        _error("无法录制屏幕，请检查系统录屏权限");
        return;
    }
    _power.hold();
    if (luma::displayAsleep())
        _power.wake();
    [self waitForDisplay:0];
}
- (void)startInput {
    if (!(_cfg.flags & LD_VIEW_ONLY) && !_inputStarted) {
        _inputStarted = true;
        std::thread(luma::receiveInput, _link, [NSEvent doubleClickInterval], _target).detach();
    }
}
- (void)waitForDisplay:(unsigned)attempt {
    if (_closing || _link->stop)
        return;
    __weak LDDesktop* owner = self;
    if (!luma::displayAsleep() && luma::Clock::now() >= _retryCapture) {
        if (_waiting) {
            auto waiting = _waiting;
            _waiting = nil;
            [waiting retire:^{
              [owner waitForDisplay:0];
            }];
            return;
        }
        if (_paused) {
            _busy = _paused = false;
            [self refresh:0];
        } else {
            [self startAfterRestore:34];
        }
        return;
    }
    // One outstanding check, slowing to once per second if the display
    // stays asleep. Drop blind input while there is no visible desktop.
    if (attempt >= 8) {
        if (![LDDesktop canCapture]) {
            _error("无法录制屏幕，请检查系统录屏权限");
            return;
        }
        if (!_waiting) {
            [self startInput];
            _waiting = [[LDDisplayStream alloc] initWithLink:_link settings:_cfg error:_error];
        }
        [_waiting showWait];
    }
    const auto delay = (attempt >= 8 ? 1000 : 100) * NSEC_PER_MSEC;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, delay), dispatch_get_main_queue(), ^{
      [owner waitForDisplay:std::min(8u, attempt + 1)];
    });
}
- (void)pauseForDisplay {
    if (_closing || _link->stop || _paused || _revoked)
        return;
    _paused = _busy = true;
    ++_target->sleepEpoch;
    _target->set(0);
    // A protected or unavailable screen may return blank immediately on
    // every open. Keep a single retry chain and back off until it recovers.
    const auto now = luma::Clock::now();
    if (now - _lastInterruption > std::chrono::seconds(12))
        _interruptions = 0;
    _lastInterruption = now;
    _interruptions = std::min(_interruptions + 1, 5u);
    if (_interruptions > 2)
        _retryCapture = now + std::chrono::seconds(2u << (_interruptions - 3));
    // A stopped sample can precede either display sleep or the explicit
    // stop delegate callback. Keep that callback alive while they settle.
    const auto generation = _generation;
    __weak LDDesktop* owner = self;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 200 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
      LDDesktop* d = owner;
      if (!d || d->_closing || d->_link->stop || d->_revoked || d->_generation != generation)
          return;
      if (![LDDesktop canCapture]) {
          d->_error("无法录制屏幕，请检查系统录屏权限");
          return;
      }
      if (luma::displayAsleep())
          d->_power.wake();
      ++d->_generation;
      auto retiring = d->_source;
      d->_source = nil;
      if (retiring) {
          [retiring retire:^{
            [owner waitForDisplay:0];
          }];
      } else {
          [d waitForDisplay:0];
      }
    });
}
- (void)startAfterRestore:(unsigned)attempts {
    if (_closing || _link->stop)
        return;
    // WindowServer removes a released virtual display asynchronously. Never
    // negotiate the preceding session's framebuffer as a new native desktop.
    if (luma::screens::PrimaryMode::retiringID()) {
        if (!attempts) {
            _error("上一个共享屏幕尚未恢复，请稍后重连");
            return;
        }
        __weak LDDesktop* owner = self;
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 80 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
          [owner startAfterRestore:attempts - 1];
        });
        return;
    }
    _multi = ld_supports_displays(_link->s);
    auto desired = luma::virtualCanvas(_cfg.max_edge);
    if (_multi && desired.w) {
        using Result = luma::screens::PrimaryMode::Result;
        auto result = _mode.begin(desired, _cfg.fps);
        if (result == Result::Waiting) {
            [self waitForScreen:34];
            return;
        }
        if (result == Result::Unavailable)
            _failure = LD_DISPLAY_UNAVAILABLE;
    }
    [self startDirectory];
}
- (void)restoreScreen {
    _target->set(0);
    _failure = _mode.standalone() ? 0 : LD_DISPLAY_UNAVAILABLE;
    _retiringScreen = _mode.helperID();
    _mode.close();
}
- (void)waitForHeadless:(unsigned)remaining {
    if (_closing || _link->stop)
        return;
    using Result = luma::screens::PrimaryMode::Result;
    const auto result = _mode.pollHeadless();
    if (result == Result::Ready || result == Result::Unavailable || !remaining) {
        if (result != Result::Ready) {
            [self restoreScreen];
            if (luma::screens::PrimaryMode::noOtherOutput(_retiringScreen)) {
                _error("无法启用临时主屏，请检查 macOS 显示服务");
                return;
            }
        }
        _busy = false;
        _restorePrimary = true;
        [self refresh:0];
        return;
    }
    __weak LDDesktop* owner = self;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 80 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
      [owner waitForHeadless:remaining - 1];
    });
}
- (void)waitForScreen:(unsigned)attempts {
    if (_closing || _link->stop)
        return;
    using Result = luma::screens::PrimaryMode::Result;
    auto result = _mode.poll();
    if (result != Result::Waiting || !attempts) {
        if (result != Result::Ready)
            [self restoreScreen];
        [self startDirectory];
        return;
    }
    __weak LDDesktop* owner = self;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 80 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
      [owner waitForScreen:attempts - 1];
    });
}
- (void)startDirectory {
    if (_closing || _link->stop)
        return;
    if (_multi) {
        __weak LDDesktop* owner = self;
        _watch = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_main_queue());
        dispatch_source_set_timer(_watch, dispatch_time(DISPATCH_TIME_NOW, 50 * NSEC_PER_MSEC),
                                  50 * NSEC_PER_MSEC, 10 * NSEC_PER_MSEC);
        dispatch_source_set_event_handler(_watch, ^{
          LDDesktop* desktop = owner;
          if (!desktop || desktop->_closing || desktop->_link->stop || desktop->_busy)
              return;
          const auto selection = ld_take_display(desktop->_link->s);
          if (selection || luma::Clock::now() >= desktop->_nextScan)
              [desktop refresh:selection];
        });
        dispatch_resume(_watch);
    }
    [self refresh:0];
}
- (void)refresh:(uint32_t)selection {
    if (_closing || _link->stop || _busy)
        return;
    _nextScan = luma::Clock::now() + std::chrono::seconds(1);
    if (luma::displayAsleep()) {
        [self pauseForDisplay];
        return;
    }
    // If the user changed modes or broke the mirror, retire the helper
    // before it could become an independent desktop in the directory.
    if (_mode.changed() && !_mode.valid()) {
        [self restoreScreen];
        _restorePrimary = true;
    }
    auto sources = luma::screens::online();
    if (_retiringScreen) {
        auto retired = _retiringScreen;
        if (retired == CGMainDisplayID()) {
            // A failed mode/stream may still be presented as the main display.
            // The watch timer will retry without opening or publishing it.
            if (++_restoreChecks > 34) {
                _error("共享屏幕未能恢复，请稍后重连");
                return;
            }
            _nextScan = luma::Clock::now();
            _restorePrimary = true;
            return;
        }
        if (!std::erase_if(sources, [=](auto& s) { return s.id == retired; }))
            _retiringScreen = 0;
    }
    if (!_multi)
        std::erase_if(sources, [](const auto& s) { return !s.primary; });
    if (sources.empty()) {
        if (_mode.beginHeadless(_cfg.max_edge, _cfg.fps)) {
            _busy = true;
            _target->set(0);
            _failure = 0;
            [self waitForHeadless:34];
            return;
        }
        _error("未找到可共享的屏幕，请确认本机显示器已唤醒");
        return;
    }
    auto choice = _published.active;
    if (selection && _directory.display(selection) &&
        std::any_of(sources.begin(), sources.end(),
                    [&](const auto& s) { return s.id == _directory.display(selection); }))
        choice = selection;
    // A failed secondary may still be listed as active by the OS.
    // Pick the actual primary even when its ID has just changed.
    bool restore = std::exchange(_restorePrimary, false);
    auto list = _directory.refresh(std::move(sources), restore ? 0 : choice, _failure);
    if (!list.count) {
        _error("未找到可用的共享屏幕");
        return;
    }
    const auto id = _directory.display(list.active);
    if (_source && list.active == _published.active && !selection && !restore) {
        auto active = [](const LDDisplayList& snapshot) {
            for (unsigned i = 0; i < snapshot.count; ++i)
                if (snapshot.displays[i].id == snapshot.active)
                    return snapshot.displays[i];
            return LDDisplay{};
        };
        auto old = active(_published), next = active(list);
        if (old.width == next.width && old.height == next.height) {
            if (_multi && memcmp(&_published, &list, sizeof(list))) {
                _published = list;
                ld_publish_displays(_link->s, &list);
            }
            return;
        }
    }
    _busy = true;
    const auto generation = ++_generation;
    _target->set(0);
    LDDisplayStream* retiring = _source;
    _source = nil;
    __weak LDDesktop* weak = self;
    auto begin = ^{
      LDDesktop* d = weak;
      if (!d || d->_closing || d->_link->stop || d->_generation != generation)
          return;
      [d openScreen:id list:list retries:10];
    };
    if (retiring)
        [retiring retire:begin];
    else
        begin();
}
- (void)fallback:(std::string)message screen:(CGDirectDisplayID)screen {
    if (_closing || _link->stop || _revoked || _paused)
        return;
    if (luma::displayAsleep()) {
        [self pauseForDisplay];
        return;
    }
    if (_mode.standalone() && screen == _mode.source()) {
        _error(std::move(message));
        return;
    } else if (_mode.changed() && screen == _mode.source()) {
        [self restoreScreen];
    } else if (screen == CGMainDisplayID() || !_multi) {
        _error(std::move(message));
        return;
    }
    _restorePrimary = true;
    // The old stream will be drained by refresh. Do not publish another
    // screen under the old ID even when it has identical dimensions.
    _busy = false;
    [self refresh:_directory.token(CGMainDisplayID())];
}
- (void)openScreen:(CGDirectDisplayID)screen list:(LDDisplayList)list retries:(unsigned)remaining {
    const auto generation = _generation;
    __weak LDDesktop* weak = self;
    [SCShareableContent
        getShareableContentExcludingDesktopWindows:NO
                               onScreenWindowsOnly:YES
                                 completionHandler:^(SCShareableContent* content, NSError* why) {
                                   dispatch_async(dispatch_get_main_queue(), ^{
                                     LDDesktop* d = weak;
                                     if (!d || d->_closing || d->_link->stop || d->_generation != generation)
                                         return;
                                     SCDisplay* selected = nil;
                                     for (SCDisplay* candidate in content.displays)
                                         if (candidate.displayID == screen) {
                                             selected = candidate;
                                             break;
                                         }
                                     if (!selected || why) {
                                         if (why && ![LDDesktop canCapture]) {
                                             d->_error("无法录制屏幕，请检查系统录屏权限");
                                             return;
                                         }
                                         if (!why && remaining) {
                                             dispatch_after(
                                                 dispatch_time(DISPATCH_TIME_NOW, 90 * NSEC_PER_MSEC),
                                                 dispatch_get_main_queue(), ^{
                                                   LDDesktop* retry = weak;
                                                   if (retry && !retry->_closing && !retry->_link->stop &&
                                                       retry->_generation == generation)
                                                       [retry openScreen:screen
                                                                    list:list
                                                                 retries:remaining - 1];
                                                 });
                                         } else {
                                             [d fallback:"无法获取所选屏幕，请检查屏幕录制权限和显示器连接"
                                                  screen:screen];
                                         }
                                         return;
                                     }
                                     d->_published = list;
                                     if (d->_multi && !ld_publish_displays(d->_link->s, &list)) {
                                         if (!d->_link->stop)
                                             d->_error("无法同步共享屏幕列表");
                                         return;
                                     }
                                     luma::Error failure = [weak, screen, generation](std::string reason) {
                                         // Snapshot before dispatch: the stream can release its callback
                                         // before the main queue handles this failure.
                                         __weak LDDesktop* destination = weak;
                                         const auto version = generation;
                                         const auto failedDisplay = screen;
                                         dispatch_async(dispatch_get_main_queue(), ^{
                                           LDDesktop* owner = destination;
                                           if (owner && !owner->_closing && owner->_generation == version)
                                               [owner fallback:reason screen:failedDisplay];
                                         });
                                     };
                                     d->_source = [[LDDisplayStream alloc] initWithLink:d->_link
                                                                               settings:d->_cfg
                                                                                  error:failure];
                                     d->_source.interruption = ^(BOOL denied) {
                                       dispatch_async(dispatch_get_main_queue(), ^{
                                         LDDesktop* owner = weak;
                                         if (!owner || owner->_closing || owner->_link->stop ||
                                             owner->_generation != generation)
                                             return;
                                         if (denied) {
                                             owner->_revoked = owner->_busy = true;
                                             owner->_target->set(0);
                                             owner->_error("系统已停止本次屏幕共享");
                                         } else
                                             [owner pauseForDisplay];
                                       });
                                     };
                                     [d->_source
                                         begin:selected
                                         ready:^{
                                           LDDesktop* owner = weak;
                                           if (!owner || owner->_closing || owner->_link->stop ||
                                               owner->_generation != generation || owner->_paused ||
                                               owner->_revoked)
                                               return;
                                           owner->_target->set(screen);
                                           [owner startInput];
                                           owner->_busy = false;
                                         }];
                                   });
                                 }];
}
- (void)stop {
    if (_closing)
        return;
    _closing = true;
    ++_generation;
    _target->set(0);
    if (_watch) {
        dispatch_source_cancel(_watch);
        _watch = nil;
    }
    // retire: rejects all subsequent frame callbacks synchronously. End
    // the display lease on this same main-queue turn so a reconnect cannot
    // treat the old mirror as its original screen while the encoder drains.
    [_source retire:nil];
    _source = nil;
    [_waiting retire:nil];
    _waiting = nil;
    _mode.close();
    _power.close();
}
@end
