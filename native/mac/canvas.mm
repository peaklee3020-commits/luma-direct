#include "desktop.hpp"
#include "codec.hpp"
#include "../shared/motion.hpp"
#include "../shared/viewport.hpp"
#include "../shared/keyboard.hpp"
#include <thread>
#import <QuartzCore/QuartzCore.h>
#import <Carbon/Carbon.h>

@protocol LDViewerActions <NSObject>
- (void)minimizeViewer:(id)sender;
- (void)prepareRemotePaste;
- (BOOL)prepareRemoteMove;
@end

namespace luma {
namespace {
class Presenter : public std::enable_shared_from_this<Presenter> {
    std::mutex lock;
    CVPixelBufferRef latest = nullptr;
    bool interpolated = false;
    uint32_t revision = 0, source = 0;
    Clock::time_point received{};
    AVSampleBufferDisplayLayer* display;
    Connection link;
    void present() {
        CVPixelBufferRef pixel;
        bool generated;
        uint32_t submitted, screen;
        Clock::time_point stamp;
        {
            std::lock_guard guard(lock);
            if (link->presentationPaused)
                return;
            pixel = std::exchange(latest, nullptr);
            generated = interpolated;
            submitted = revision;
            screen = source;
            stamp = received;
        }
        if (!pixel)
            return;
        if (!link->stop && submitted == ld_display_revision(link->s) && !ld_displays(link->s).pending) {
            CMVideoFormatDescriptionRef format = nullptr;
            if (!CMVideoFormatDescriptionCreateForImageBuffer(nullptr, pixel, &format)) {
                CMSampleTimingInfo time = {kCMTimeInvalid, CMClockGetTime(CMClockGetHostTimeClock()),
                                           kCMTimeInvalid};
                CMSampleBufferRef sample = nullptr;
                if (!CMSampleBufferCreateReadyWithImageBuffer(nullptr, pixel, format, &time, &sample)) {
                    auto list = CMSampleBufferGetSampleAttachmentsArray(sample, true);
                    auto attrs = (CFMutableDictionaryRef)CFArrayGetValueAtIndex(list, 0);
                    CFDictionarySetValue(attrs, kCMSampleAttachmentKey_DisplayImmediately, kCFBooleanTrue);
                    if (submitted != link->displayedRevision ||
                        display.status == AVQueuedSampleBufferRenderingStatusFailed ||
                        !display.readyForMoreMediaData)
                        [display flush];
                    [display enqueueSampleBuffer:sample];
                    link->displayedSource = screen;
                    link->displayedRevision = submitted;
                    // Repainting a real image after a prediction expires is not a new frame.
                    if (generated || stamp != Clock::time_point{})
                        link->presentedFrame(stamp, generated);
                    CFRelease(sample);
                }
                CFRelease(format);
            }
        }
        CVPixelBufferRelease(pixel);
    }

  public:
    Presenter(AVSampleBufferDisplayLayer* layer, Connection c) : display(layer), link(std::move(c)) {}
    ~Presenter() {
        if (latest)
            CVPixelBufferRelease(latest);
    }
    void switchTo(uint32_t id, uint32_t version) {
        std::lock_guard guard(lock);
        if (latest)
            CVPixelBufferRelease(std::exchange(latest, nullptr));
        revision = version;
        source = id;
    }
    // Keep decoding reference frames in the background. Only a single real
    // frame is retained for immediate repaint, without scheduling UI work.
    void setPaused(bool paused) {
        {
            std::lock_guard guard(lock);
            if (link->presentationPaused.exchange(paused) == paused)
                return;
            if (paused) {
                if (latest && interpolated)
                    CVPixelBufferRelease(std::exchange(latest, nullptr));
                received = {};
                return;
            }
        }
        present();
    }
    void offer(CVPixelBufferRef buffer, bool middle = false, Clock::time_point stamp = {}) {
        std::lock_guard guard(lock);
        const bool parked = link->presentationPaused;
        if (parked && middle)
            return;
        interpolated = middle;
        received = parked ? Clock::time_point{} : stamp;
        auto old = std::exchange(latest, CVPixelBufferRetain(buffer));
        if (old) {
            if (!parked)
                ++link->replaced;
            CVPixelBufferRelease(old);
            return;
        }
        if (parked)
            return;
        auto strong = shared_from_this();
        dispatch_async(dispatch_get_main_queue(), ^{
          strong->present();
        });
    }
};
using PixelLease = std::shared_ptr<std::remove_pointer_t<CVPixelBufferRef>>;
static bool readNV12(CVPixelBufferRef b, Size dim, NVPicture& picture) {
    auto type = CVPixelBufferGetPixelFormatType(b);
    if (type != kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange || CVPixelBufferGetPlaneCount(b) != 2 ||
        CVPixelBufferGetWidthOfPlane(b, 0) < dim.w || CVPixelBufferGetHeightOfPlane(b, 0) < dim.h ||
        CVPixelBufferGetWidthOfPlane(b, 1) < dim.w / 2 || CVPixelBufferGetHeightOfPlane(b, 1) < dim.h / 2 ||
        CVPixelBufferLockBaseAddress(b, kCVPixelBufferLock_ReadOnly) != kCVReturnSuccess)
        return false;
    bool ok = picture.copy(dim, (const uint8_t*)CVPixelBufferGetBaseAddressOfPlane(b, 0),
                           CVPixelBufferGetBytesPerRowOfPlane(b, 0),
                           (const uint8_t*)CVPixelBufferGetBaseAddressOfPlane(b, 1),
                           CVPixelBufferGetBytesPerRowOfPlane(b, 1));
    CVPixelBufferUnlockBaseAddress(b, kCVPixelBufferLock_ReadOnly);
    return ok;
}
static PixelLease createIntermediate(const NVPicture& frame, CVPixelBufferRef original) {
    auto size = frame.dim;
    CVPixelBufferRef b = nullptr;
    auto attrs = @{(__bridge NSString*)kCVPixelBufferIOSurfacePropertiesKey : @{}};
    if (CVPixelBufferCreate(nullptr, size.w, size.h, kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,
                            (__bridge CFDictionaryRef)attrs, &b) != kCVReturnSuccess)
        return {};
    PixelLease owner(b, CVPixelBufferRelease);
    CVBufferPropagateAttachments(original, b);
    if (CVPixelBufferLockBaseAddress(b, 0) != kCVReturnSuccess)
        return {};
    const uint8_t* src = frame.data.data();
    for (size_t plane = 0; plane < 2; ++plane) {
        auto* dst = (uint8_t*)CVPixelBufferGetBaseAddressOfPlane(b, plane);
        size_t stride = CVPixelBufferGetBytesPerRowOfPlane(b, plane);
        for (unsigned row = 0; row < (size.h >> plane); row++, src += size.w)
            memcpy(dst + stride * row, src, size.w);
    }
    CVPixelBufferUnlockBaseAddress(b, 0);
    return owner;
}
static void displayFrames(Connection link, std::shared_ptr<Presenter> sink, Error error) {
    @autoreleasepool {
        SlowFrames<PixelLease> pace(link);
        GapFrames<PixelLease> gaps;
        Clock::time_point received{}, deferred{};
        unsigned revision = 0;
        Decoder decoder([&](CVPixelBufferRef buffer) {
            if (ld_display_revision(link->s) != revision || ld_displays(link->s).pending)
                return;
            link->decodedFrame();
            link->exact = false;
            if (link->presentationPaused) {
                gaps.reset();
                pace.reset();
                sink->offer(buffer);
                return;
            }
            Size size{link->width.load(), link->height.load()};
            if (link->allowMotion())
                gaps.record(PixelLease(CVPixelBufferRetain(buffer), CVPixelBufferRelease), size, true);
            else
                gaps.reset();
            auto mid = pace.prepare(size, [&](NVPicture& target) { return readNV12(buffer, size, target); });
            if (mid && link->allowMotion()) {
                if (auto image = createIntermediate(*mid, buffer)) {
                    sink->offer(image.get(), true);
                    deferred = received;
                    pace.defer(PixelLease(CVPixelBufferRetain(buffer), CVPixelBufferRelease));
                    return;
                }
            }
            sink->offer(buffer, false, received);
        });
        bool waiting = true;
        unsigned failures = 0;
        while (!link->stop) {
            @autoreleasepool {
                Media f;
                auto present = [&](const PixelLease& b) {
                    sink->offer(b.get(), false, deferred);
                    return true;
                };
                bool pending = ld_displays(link->s).pending != 0;
                if (!pending)
                    pace.flush(present);
                // The first independently decodable frame commits the new
                // revision inside receive_video. Keep draining during a switch.
                int r = ld_receive_video(link->s, &f, pending ? 30 : gaps.wait(pace.wait(60)),
                                         !pending && link->allowMotion());
                if (r < 0)
                    break;
                const auto current = ld_display_revision(link->s);
                const auto list = ld_displays(link->s);
                if (list.pending) {
                    pace.reset();
                    gaps.reset();
                    continue;
                }
                if (current != revision) {
                    decoder.close();
                    pace.reset();
                    gaps.reset();
                    waiting = true;
                    failures = 0;
                    revision = current;
                    sink->switchTo(list.active, current);
                } else {
                    pace.flush(present);
                }
                if (!r) {
                    Size size{link->width.load(), link->height.load()};
                    gaps.tick(
                        link->allowMotion(),
                        [&](const PixelLease& b, NVPicture& p) { return readNV12(b.get(), size, p); },
                        [&](const NVPicture& p, const PixelLease& real) {
                            auto image = createIntermediate(p, real.get());
                            if (!image || !link->allowMotion())
                                return false;
                            sink->offer(image.get(), true);
                            return true;
                        },
                        [&](const PixelLease& b) { sink->offer(b.get()); });
                    continue;
                }
                received = Clock::now();
                if (waiting && !f.key)
                    continue;
                if (f.codec >= LD_BGRA) {
                    if (f.codec == LD_PREDICTED && !link->allowMotion())
                        continue;
                    if (f.codec == LD_RGB && f.key) {
                        decoder.close();
                        waiting = false;
                        failures = 0;
                        link->dimensions(f.width, f.height, LD_RGB);
                    }
                    if (waiting || f.width != link->width || f.height != link->height ||
                        f.len != size_t(f.width) * f.height * 4)
                        continue;
                    pace.reset();
                    gaps.reset();
                    CVPixelBufferRef bgra = nullptr;
                    auto attrs = @{(__bridge NSString*)kCVPixelBufferIOSurfacePropertiesKey : @{}};
                    if (CVPixelBufferCreate(nullptr, f.width, f.height, kCVPixelFormatType_32BGRA,
                                            (__bridge CFDictionaryRef)attrs, &bgra) == noErr) {
                        if (CVPixelBufferLockBaseAddress(bgra, 0) == noErr) {
                            auto p = static_cast<uint8_t*>(CVPixelBufferGetBaseAddress(bgra));
                            auto stride = CVPixelBufferGetBytesPerRow(bgra);
                            for (unsigned row = 0; row < f.height; row++)
                                memcpy(p + row * stride, f.data + row * f.width * 4, f.width * 4);
                            CVPixelBufferUnlockBaseAddress(bgra, 0);
                            const bool synthetic = f.codec == LD_PREDICTED;
                            link->exact = !synthetic;
                            if (f.codec < LD_PREDICTED)
                                link->decodedFrame();
                            sink->offer(bgra, synthetic,
                                        f.codec == LD_RESTORE ? Clock::time_point{} : received);
                        }
                        CVPixelBufferRelease(bgra);
                    }
                    continue;
                }
                link->dimensions(f.width, f.height, f.codec);
                if (!decoder.feed(f)) {
                    pace.reset();
                    gaps.reset();
                    decoder.close();
                    waiting = true;
                    ld_request_key(link->s);
                    if (++failures >= 4) {
                        error("无法解码画面，请尝试 H.264 或较低分辨率");
                        break;
                    }
                } else {
                    if (f.key)
                        link->path = decoder.hardware() ? VideoPath::Hardware : VideoPath::Software;
                    waiting = false;
                    failures = 0;
                }
            }
        }
    }
}
} // namespace
} // namespace luma

@implementation LDCanvas {
    luma::Connection _link;
    std::shared_ptr<luma::Presenter> _sink;
    AVSampleBufferDisplayLayer* _video;
    luma::Viewport _viewport;
    BOOL _relative, _readOnly, _files, _fileKey, _nativeKey;
    NSTrackingArea* _tracking;
    bool _pressed[232];
    CGFloat _dx, _dy;
}
- (BOOL)isFlipped {
    return YES;
}
- (BOOL)acceptsFirstResponder {
    return YES;
}
- (BOOL)acceptsFirstMouse:(NSEvent*)e {
    return YES;
}
- (void)attach:(luma::Connection)link config:(LDConfig)cfg error:(luma::Error)error {
    _link = link;
    _readOnly = (cfg.flags & LD_VIEW_ONLY) != 0;
    _files = !_readOnly && (cfg.flags & LD_FILES);
    self.wantsLayer = YES;
    self.layer.backgroundColor = NSColor.blackColor.CGColor;
    self.layer.masksToBounds = YES;
    _video = [AVSampleBufferDisplayLayer layer];
    _video.videoGravity = AVLayerVideoGravityResizeAspect;
    _video.frame = self.bounds;
    [self.layer addSublayer:_video];
    self.window.acceptsMouseMovedEvents = YES;
    [self.window makeFirstResponder:self];
    _sink = std::make_shared<luma::Presenter>(_video, link);
    std::thread(luma::displayFrames, link, _sink, std::move(error)).detach();
}
- (BOOL)presentationPaused {
    return _link && _link->presentationPaused;
}
- (void)setPresentationPaused:(BOOL)paused {
    if (_sink)
        _sink->setPaused(paused);
}
- (BOOL)nativePixels {
    return _viewport.nativePixels;
}
- (void)toggleNativePixels {
    _viewport.toggle();
    self.needsLayout = YES;
    [self layoutSubtreeIfNeeded];
    [self.window makeFirstResponder:self];
}
- (void)viewDidChangeBackingProperties {
    [super viewDidChangeBackingProperties];
    self.needsLayout = YES;
}
- (void)layout {
    [super layout];
    if (!_link || !_video)
        return;
    auto scale = std::max<CGFloat>(1, self.window.backingScaleFactor);
    auto r =
        _viewport.bounds(NSWidth(self.bounds), NSHeight(self.bounds), _link->width, _link->height, scale);
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    _video.contentsScale = scale;
    _video.frame = _viewport.nativePixels && r.w > 0 ? NSMakeRect(r.x, r.y, r.w, r.h) : self.bounds;
    [CATransaction commit];
}
- (void)updateTrackingAreas {
    [super updateTrackingAreas];
    if (_tracking)
        [self removeTrackingArea:_tracking];
    _tracking = [[NSTrackingArea alloc]
        initWithRect:NSZeroRect
             options:NSTrackingMouseMoved | NSTrackingActiveInKeyWindow | NSTrackingInVisibleRect
               owner:self
            userInfo:nil];
    [self addTrackingArea:_tracking];
}
- (void)detach {
    [self releaseInput];
    self.presentationPaused = YES;
    _sink.reset();
    [_video flushAndRemoveImage];
    [_video removeFromSuperlayer];
    _video = nil;
    _link.reset();
}
- (void)releaseInput {
    if (_relative)
        [self toggleRelative];
    else if (_link)
        _link->input(LD_RESET);
    _fileKey = _nativeKey = NO;
    memset(_pressed, 0, sizeof(_pressed));
}
- (BOOL)relative {
    return _relative;
}
- (void)toggleRelative {
    if (_readOnly || !_link)
        return;
    if (_relative) {
        CGAssociateMouseAndMouseCursorPosition(true);
        [NSCursor unhide];
        _relative = NO;
        if (_link)
            _link->setGameMode(false);
        memset(_pressed, 0, sizeof(_pressed));
    } else if (self.window.keyWindow) {
        [self.window makeFirstResponder:self];
        NSPoint center = [self convertPoint:NSMakePoint(NSMidX(self.bounds), NSMidY(self.bounds)) toView:nil];
        center = [self.window convertPointToScreen:center];
        CGWarpMouseCursorPosition(
            CGPointMake(center.x, NSMaxY(NSScreen.screens.firstObject.frame) - center.y));
        if (CGAssociateMouseAndMouseCursorPosition(false) == kCGErrorSuccess) {
            [NSCursor hide];
            _relative = YES;
            if (_link)
                _link->setGameMode(true);
            memset(_pressed, 0, sizeof(_pressed));
            _dx = _dy = 0;
        }
    }
}
- (BOOL)displayReady {
    return _link && !_readOnly && !_link->stop && !_link->presentationPaused &&
           !ld_displays(_link->s).pending && ld_display_revision(_link->s) == _link->displayedRevision;
}
- (BOOL)move:(NSEvent*)e dragging:(BOOL)drag {
    if (![self displayReady] || !self.window.keyWindow)
        return NO;
    if (_relative) {
        _dx += e.deltaX;
        _dy += e.deltaY;
        int x = (int)_dx, y = (int)_dy;
        _dx -= x;
        _dy -= y;
        if (x || y)
            _link->input(LD_DELTA, x, y);
        return YES;
    }
    NSPoint p = [self convertPoint:e.locationInWindow fromView:nil];
    auto width = NSWidth(self.bounds), height = NSHeight(self.bounds);
    auto scale = std::max<CGFloat>(1, self.window.backingScaleFactor);
    if (!drag && _viewport.pan(p.x, p.y, width, height, _link->width, _link->height, scale)) {
        self.needsLayout = YES;
        [self layoutSubtreeIfNeeded];
    }
    auto rect = _viewport.bounds(width, height, _link->width, _link->height, scale);
    if (_viewport.nativePixels) {
        rect = {rect.x * scale, rect.y * scale, rect.w * scale, rect.h * scale};
        p.x *= scale;
        p.y *= scale;
    }
    int x, y;
    if (!luma::translate(rect, p.x, p.y, drag, x, y))
        return NO;
    _link->input(LD_MOVE, x, y);
    return YES;
}
- (void)mouseMoved:(NSEvent*)e {
    [self move:e dragging:NO];
}
- (void)mouseDragged:(NSEvent*)e {
    [self move:e dragging:YES];
}
- (void)rightMouseDragged:(NSEvent*)e {
    [self move:e dragging:YES];
}
- (void)otherMouseDragged:(NSEvent*)e {
    [self move:e dragging:YES];
}
- (void)button:(NSEvent*)e down:(BOOL)down {
    if (![self displayReady] || e.buttonNumber > 4)
        return;
    if (down)
        [self.window makeFirstResponder:self];
    if (!_relative && ![self move:e dragging:!down] && down)
        return;
    _link->input(LD_BUTTON, (int)e.buttonNumber + 1, down);
}
- (void)mouseDown:(NSEvent*)e {
    [self button:e down:YES];
}
- (void)mouseUp:(NSEvent*)e {
    [self button:e down:NO];
}
- (void)rightMouseDown:(NSEvent*)e {
    [self button:e down:YES];
}
- (void)rightMouseUp:(NSEvent*)e {
    [self button:e down:NO];
}
- (void)otherMouseDown:(NSEvent*)e {
    [self button:e down:YES];
}
- (void)otherMouseUp:(NSEvent*)e {
    [self button:e down:NO];
}
- (void)scrollWheel:(NSEvent*)e {
    if (![self displayReady])
        return;
    double scale = e.hasPreciseScrollingDeltas ? 3. : 120.;
    int h = (int)lround(-e.scrollingDeltaX * scale), v = (int)lround(e.scrollingDeltaY * scale);
    if (h || v)
        _link->input(LD_WHEEL, std::clamp(h, -12000, 12000), std::clamp(v, -12000, 12000));
}
- (void)key:(NSEvent*)e down:(BOOL)down {
    int k = luma::fromMac(e.keyCode);
    if (!k || !_link)
        return;
    constexpr auto modifiers = NSEventModifierFlagCommand | NSEventModifierFlagControl |
                               NSEventModifierFlagOption | NSEventModifierFlagShift;
    if (down && e.keyCode == kVK_ANSI_M && (e.modifierFlags & modifiers) == NSEventModifierFlagCommand &&
        [self.window.delegate respondsToSelector:@selector(minimizeViewer:)]) {
        if (!e.isARepeat)
            [(id<LDViewerActions>)self.window.delegate minimizeViewer:self];
        return;
    }
    if (k == 62 && _files) {
        if (_fileKey) {
            if (!down)
                _fileKey = NO;
            return;
        }
        if (down && !e.isARepeat &&
            !(e.modifierFlags &
              (NSEventModifierFlagCommand | NSEventModifierFlagOption | NSEventModifierFlagControl))) {
            auto info = ld_file_info(_link->s);
            if (e.modifierFlags & NSEventModifierFlagShift)
                _fileKey = ld_file_cancel(_link->s) != 0;
            else if (info.state == LD_FILES_AVAILABLE)
                _fileKey = ld_file_accept(_link->s) != 0;
            else if (info.state == LD_FILES_OFFERED)
                _fileKey = ld_file_paste(_link->s) != 0;
            if (_fileKey)
                return;
        }
    }
    if (k == 64) {
        if (down && !e.isARepeat && [self displayReady])
            _link->input(LD_IME);
        return;
    }
    if (k == 63) {
        if (down && !e.isARepeat)
            _nativeKey = !(e.modifierFlags & (NSEventModifierFlagCommand | NSEventModifierFlagControl |
                                              NSEventModifierFlagShift | NSEventModifierFlagOption));
        if (_nativeKey) {
            if (down && !e.isARepeat)
                [self toggleNativePixels];
            if (!down)
                _nativeKey = NO;
            return;
        }
    }
    if (k == 66) {
        if (down && !e.isARepeat)
            _link->smoothing = !_link->smoothing;
        return;
    }
    if (k == 67 && _link->soundState) {
        if (down && !e.isARepeat)
            _link->muted = !_link->muted;
        return;
    }
    if (k == 65 || k == 68) {
        if (down && !e.isARepeat) {
            if (k == 65)
                [self toggleRelative];
            else
                [self.window toggleFullScreen:nil];
        }
        return;
    }
    if (![self displayReady])
        return;
    if ((!down || e.isARepeat) && !_pressed[k])
        return;
    // Poll the new local copy before Command+V can overtake the UI timer.
    if (down && !_pressed[k] && k == 25 && (e.modifierFlags & modifiers) == NSEventModifierFlagCommand &&
        !_readOnly && !_link->gameMode &&
        [self.window.delegate respondsToSelector:@selector(prepareRemotePaste)])
        [(id<LDViewerActions>)self.window.delegate prepareRemotePaste];
    if (down && !_pressed[k] && k == 25 && !_readOnly && !_link->gameMode &&
        (e.modifierFlags & modifiers) == (NSEventModifierFlagCommand | NSEventModifierFlagOption) &&
        [self.window.delegate respondsToSelector:@selector(prepareRemoteMove)])
        [(id<LDViewerActions>)self.window.delegate prepareRemoteMove];
    _pressed[k] = down;
    _link->input(LD_KEY, k, down);
}
- (void)keyDown:(NSEvent*)e {
    [self key:e down:YES];
}
- (void)keyUp:(NSEvent*)e {
    [self key:e down:NO];
}
- (BOOL)performKeyEquivalent:(NSEvent*)e {
    if (_link && (!_readOnly || e.keyCode == kVK_ANSI_M) && self.window.firstResponder == self &&
        e.type == NSEventTypeKeyDown && luma::fromMac(e.keyCode)) {
        [self key:e down:YES];
        return YES;
    }
    return [super performKeyEquivalent:e];
}
- (void)flagsChanged:(NSEvent*)e {
    if (![self displayReady])
        return;
    int k = luma::fromMac(e.keyCode);
    if (k == 57) {
        _link->input(LD_KEY, k, 1);
        _link->input(LD_KEY, k, 0);
        return;
    }
    if (k < 224 || k > 231)
        return;
    static const NSEventModifierFlags flags[] = {NSEventModifierFlagControl, NSEventModifierFlagShift,
                                                 NSEventModifierFlagOption, NSEventModifierFlagCommand};
    bool down = (e.modifierFlags & flags[k % 4]) && !_pressed[k];
    _pressed[k] = down;
    _link->input(LD_KEY, k, down);
    // AppKit sometimes withholds the key-up event for Command shortcuts.
    if ((k == 227 || k == 231) && !down && !_pressed[227] && !_pressed[231]) {
        for (int i = 4; i < 224; ++i)
            if (_pressed[i]) {
                _pressed[i] = false;
                _link->input(LD_KEY, i, 0);
            }
    }
}
@end
