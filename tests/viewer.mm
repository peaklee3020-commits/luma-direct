// Exercise the actual AppKit player on generated pixels. No desktop capture,
// global input, Accessibility privileges or persistent preferences involved.
#include "../native/mac/desktop.hpp"
#include "../native/mac/codec.hpp"
#include <thread>
#import <objc/runtime.h>
using namespace luma;

// AVSampleBufferDisplayLayer.status can remain Rendering after a flush.
// Count actual submissions on this test process's single offscreen layer.
static __weak AVSampleBufferDisplayLayer* watchedLayer;
static unsigned submissions = 0;
static int submittedBlue = -1;
@interface AVSampleBufferDisplayLayer (SubmissionProbe)
- (void)ldObserveSample:(CMSampleBufferRef)sample;
@end
@implementation AVSampleBufferDisplayLayer (SubmissionProbe)
- (void)ldObserveSample:(CMSampleBufferRef)sample {
    if (self == watchedLayer) {
        assert(NSThread.isMainThread);
        ++submissions;
        CVPixelBufferRef image = CMSampleBufferGetImageBuffer(sample);
        submittedBlue = -1;
        if (image && CVPixelBufferGetPixelFormatType(image) == kCVPixelFormatType_32BGRA) {
            assert(CVPixelBufferGetWidth(image) == 640);
            assert(!CVPixelBufferLockBaseAddress(image, kCVPixelBufferLock_ReadOnly));
            submittedBlue = static_cast<const uint8_t*>(CVPixelBufferGetBaseAddress(image))[700];
            CVPixelBufferUnlockBaseAddress(image, kCVPixelBufferLock_ReadOnly);
        }
    }
    [self ldObserveSample:sample];
}
@end
static void swapProbe() {
    auto original =
        class_getInstanceMethod(AVSampleBufferDisplayLayer.class, @selector(enqueueSampleBuffer:));
    auto probe = class_getInstanceMethod(AVSampleBufferDisplayLayer.class, @selector(ldObserveSample:));
    assert(original && probe);
    method_exchangeImplementations(original, probe);
}

static void pump(double seconds) {
    NSDate* until = [NSDate dateWithTimeIntervalSinceNow:seconds];
    [NSRunLoop.mainRunLoop runUntilDate:until];
}
static void expect(Connection c, unsigned kind) {
    for (unsigned i = 0; i < 400; ++i) {
        LDEvent e{};
        while (ld_poll(c->s, &e)) {
            if (e.kind == kind)
                return;
            if (e.kind == LD_END) {
                fprintf(stderr, "%s\n", e.text);
                abort();
            }
        }
        pump(.005);
    }
    abort();
}
static NSEvent* keyEvent(NSEventType type, NSEventModifierFlags flags, unsigned key, NSWindow* w) {
    return [NSEvent keyEventWithType:type
                            location:NSZeroPoint
                       modifierFlags:flags
                           timestamp:0
                        windowNumber:w.windowNumber
                             context:nil
                          characters:@"a"
         charactersIgnoringModifiers:@"a"
                           isARepeat:NO
                             keyCode:key];
}
int main() {
    @autoreleasepool {
        [NSApplication sharedApplication];
        [NSApp finishLaunching];
        unsigned port = 51000 + arc4random_uniform(7500);
        auto peer = "127.0.0.1:" + std::to_string(port + 1), ip = "127.0.0.1:" + std::to_string(port);
        auto pin = std::to_string(ld_pin());
        auto cfg = config(LD_WINDOWS, 0, 18, LD_AVC, LD_MAP | LD_SHARP);
        auto host = std::make_shared<Link>(ld_start(1, peer.c_str(), port, pin.c_str(), cfg));
        expect(host, LD_READY);
        cfg.platform = LD_MAC;
        auto client = std::make_shared<Link>(ld_start(0, ip.c_str(), port + 1, pin.c_str(), cfg));
        expect(host, LD_APPROVE);
        ld_approve(host->s);
        expect(host, LD_LIVE);
        expect(client, LD_LIVE);

        auto window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 640, 360)
                                                  styleMask:NSWindowStyleMaskTitled
                                                    backing:NSBackingStoreBuffered
                                                      defer:NO];
        window.releasedWhenClosed = NO;
        LDCanvas* canvas = [[LDCanvas alloc] initWithFrame:window.contentView.bounds];
        window.contentView = canvas;
        [canvas attach:client
                config:cfg
                 error:[](std::string error) {
                     fprintf(stderr, "%s\n", error.c_str());
                     abort();
                 }];
        auto layer = (AVSampleBufferDisplayLayer*)canvas.layer.sublayers.firstObject;
        assert([layer isKindOfClass:AVSampleBufferDisplayLayer.class]);
        watchedLayer = layer;
        swapProbe();
        Encoder encoder([host](const Bytes& b, unsigned codec, bool key) {
            assert(ld_video(host->s, b.data(), b.size(), 640, 360, codec, key));
        });
        assert(encoder.prepare({640, 360}, cfg));
        [canvas keyDown:keyEvent(NSEventTypeKeyDown, 0, 101, window)];
        [canvas keyUp:keyEvent(NSEventTypeKeyUp, 0, 101, window)];
        assert(client->smoothing && client->allowMotion());
        client->gameMode = true;
        assert(!client->allowMotion());
        client->gameMode = false;
        assert(client->allowMotion());
        auto sendFrame = [&](int i) {
            CVPixelBufferRef buffer = nullptr;
            NSDictionary* attrs = @{(__bridge NSString*)kCVPixelBufferIOSurfacePropertiesKey : @{}};
            assert(!CVPixelBufferCreate(nullptr, 640, 360, kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,
                                        (__bridge CFDictionaryRef)attrs, &buffer));
            CVPixelBufferLockBaseAddress(buffer, 0);
            auto* pixels = (uint8_t*)CVPixelBufferGetBaseAddressOfPlane(buffer, 0);
            auto stride = CVPixelBufferGetBytesPerRowOfPlane(buffer, 0);
            for (int y = 0; y < 360; y++)
                for (int x = 0; x < 640; x++)
                    pixels[y * stride + x] =
                        uint8_t(30 + (((x + 8 * i) / 17 + y / 13) % 2) * 95 + ((x + 8 * i) % 57));
            memset(CVPixelBufferGetBaseAddressOfPlane(buffer, 1), 128,
                   CVPixelBufferGetBytesPerRowOfPlane(buffer, 1) * 180);
            CVPixelBufferUnlockBaseAddress(buffer, 0);
            assert(encoder.submit(buffer, CMTimeMake(i, 30), !i, 18000));
            CVPixelBufferRelease(buffer);
            pump(.033);
        };
        for (int i = 0; i < 32; ++i)
            sendFrame(i);
        encoder.flush();
        pump(.1);
        printf("Mac renderer received %u, interpolated %u, submitted %u\n", client->decoded.load(),
               client->generated.load(), client->presented.load());
        assert(client->decoded == 32 && client->generated >= 15 && client->presented > 44);
        auto verifyPark = [&](auto send) {
            canvas.presentationPaused = YES;
            assert(canvas.presentationPaused && !client->allowMotion());
            auto presented = client->presented.load(), generated = client->generated.load();
            auto decoded = client->decoded.load();
            const auto initialSubmissions = submissions;
            assert(initialSubmissions >= presented);
            send();
            pump(.12);
            assert(client->decoded >= decoded + 6 && client->presented == presented &&
                   client->generated == generated);
            assert(submissions == initialSubmissions);
            // Restore a stationary window without sending another frame. A repaint
            // does not count as a received frame or add time spent hidden to RTT.
            canvas.presentationPaused = NO;
            assert(submissions == initialSubmissions + 1);
            pump(.075);
            assert(submissions == initialSubmissions + 1);
            assert(!canvas.presentationPaused && client->presented == presented);
            assert(layer.status == AVQueuedSampleBufferRenderingStatusRendering);
        };
        verifyPark([&] {
            for (int i = 32; i < 44; ++i)
                sendFrame(i);
            encoder.flush();
        });
        assert(client->allowMotion());
        auto shown = client->presented.load();
        sendFrame(44);
        encoder.flush();
        pump(.12);
        assert(client->presented > shown);
        puts("PASS hidden H.264 desktop decodes without drawing or prediction, resumes from retained frame");
        [canvas keyDown:keyEvent(NSEventTypeKeyDown, 0, 101, window)];
        [canvas keyUp:keyEvent(NSEventTypeKeyUp, 0, 101, window)];
        assert(!client->smoothing);
        assert(client->width == 640 && client->height == 360);
        assert(layer.status == AVQueuedSampleBufferRenderingStatusRendering);
        Bytes photo(640 * 360 * 4, 255);
        ld_still(host->s, photo.data(), 640 * 4, 640, 360);
        pump(.25);
        assert(layer.status == AVQueuedSampleBufferRenderingStatusRendering);
        auto stats = ld_stats(host->s);
        for (unsigned n = 0; n < 20 && !stats.viewer_fps; ++n) {
            pump(.025);
            stats = ld_stats(host->s);
        }
        printf("Mac viewer feedback, presented %u FPS, decoded %u, generated %u, average work %u us\n",
               stats.viewer_fps, stats.viewer_decoded, stats.viewer_generated, stats.viewer_work_us);
        assert(stats.viewer_fps > 0 && stats.viewer_decoded > 0 && stats.viewer_generated > 0 &&
               stats.viewer_work_us > 0);
        unsigned before = client->presented.load();
        unsigned exact = 0;
        for (unsigned i = 0; i < 14; ++i) {
            photo[700] = uint8_t(i);
            exact += ld_rgb(host->s, photo.data(), 640 * 4, 640, 360);
            pump(.025);
        }
        assert(exact >= 8 && client->presented >= before + 6);
        assert(layer.status == AVQueuedSampleBufferRenderingStatusRendering);
        verifyPark([&] {
            for (unsigned i = 0; i < 12; ++i) {
                photo[700] = uint8_t(i + 50);
                assert(ld_rgb(host->s, photo.data(), 640 * 4, 640, 360));
                pump(.032);
            }
        });
        assert(submittedBlue == 61);
        puts("PASS hidden RGB desktop keeps the latest real image with no presentation or smoothing");
        client->soundState = 1;
        [canvas keyDown:keyEvent(NSEventTypeKeyDown, 0, 109, window)];
        [canvas keyUp:keyEvent(NSEventTypeKeyUp, 0, 109, window)];
        assert(client->muted);
        [canvas keyDown:keyEvent(NSEventTypeKeyDown, 0, 109, window)];
        [canvas keyUp:keyEvent(NSEventTypeKeyUp, 0, 109, window)];
        assert(!client->muted);
        assert(![canvas nativePixels]);
        [canvas keyDown:keyEvent(NSEventTypeKeyDown, 0, 97, window)];
        [canvas keyUp:keyEvent(NSEventTypeKeyUp, 0, 97, window)];
        assert([canvas nativePixels]);
        [canvas keyDown:keyEvent(NSEventTypeKeyDown, 0, 97, window)];
        [canvas keyUp:keyEvent(NSEventTypeKeyUp, 0, 97, window)];
        assert(![canvas nativePixels]);
        [canvas keyDown:keyEvent(NSEventTypeKeyDown, 0, 98, window)];
        [canvas keyUp:keyEvent(NSEventTypeKeyUp, 0, 98, window)];
        [canvas flagsChanged:keyEvent(NSEventTypeFlagsChanged, NSEventModifierFlagControl, 59, window)];
        [canvas keyDown:keyEvent(NSEventTypeKeyDown, NSEventModifierFlagControl, 49, window)];
        [canvas keyUp:keyEvent(NSEventTypeKeyUp, NSEventModifierFlagControl, 49, window)];
        [canvas flagsChanged:keyEvent(NSEventTypeFlagsChanged, 0, 59, window)];
        Media language;
        assert(ld_receive(host->s, &language, 1000) == 1 && language.input.kind == LD_IME);
        assert(ld_receive(host->s, &language, 1000) == 1 && language.input.kind == LD_IME);
        // Decide whether F6 is local on key-down. If Shift is released
        // first, the remote F6 still needs its matching key-up.
        [canvas flagsChanged:keyEvent(NSEventTypeFlagsChanged, NSEventModifierFlagShift, 56, window)];
        [canvas keyDown:keyEvent(NSEventTypeKeyDown, NSEventModifierFlagShift, 97, window)];
        [canvas flagsChanged:keyEvent(NSEventTypeFlagsChanged, 0, 56, window)];
        [canvas keyUp:keyEvent(NSEventTypeKeyUp, 0, 97, window)];
        for (int expected : {225, 63, -225, -63}) {
            Media packet;
            assert(ld_receive(host->s, &packet, 1000) == 1 && packet.input.kind == LD_KEY &&
                   packet.input.x == std::abs(expected) && packet.input.y == (expected > 0));
        }
        assert(![canvas nativePixels]);
        [canvas flagsChanged:keyEvent(NSEventTypeFlagsChanged, NSEventModifierFlagCommand, 55, window)];
        assert([canvas
            performKeyEquivalent:keyEvent(NSEventTypeKeyDown, NSEventModifierFlagCommand, 0, window)]);
        [canvas releaseInput];
        Media e;
        assert(ld_receive(host->s, &e, 1000) == 1 && e.input.kind == LD_KEY && e.input.x == 224 && e.input.y);
        assert(ld_receive(host->s, &e, 1000) == 1 && e.input.kind == LD_KEY && e.input.x == 4 && e.input.y);
        assert(ld_receive(host->s, &e, 1000) == 1 && e.input.kind == LD_RESET);
        // Two displays intentionally have the same dimensions. A fresh
        // keyframe must replace every old reference even when parked.
        assert(ld_supports_displays(host->s));
        LDDisplayList monitors{2, 1, 0, {{1, 640, 360, LD_DISPLAY_MAIN}, {2, 640, 360, LD_DISPLAY_VIRTUAL}}};
        auto announce = [&](unsigned selected, int slot, bool parked) {
            monitors.active = selected;
            assert(ld_publish_displays(host->s, &monitors));
            for (int j = 0; j < 60 && ld_wants_frame(host->s) != 2; j++)
                pump(.003);
            const auto old = client->presented.load();
            const auto mid = client->generated.load();
            canvas.presentationPaused = parked;
            CVPixelBufferRef image = nullptr;
            auto attrs = @{(__bridge NSString*)kCVPixelBufferIOSurfacePropertiesKey : @{}};
            assert(!CVPixelBufferCreate(nullptr, 640, 360, kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,
                                        (__bridge CFDictionaryRef)attrs, &image));
            CVPixelBufferLockBaseAddress(image, 0);
            for (int plane = 0; plane < 2; ++plane)
                memset(CVPixelBufferGetBaseAddressOfPlane(image, plane), plane ? 128 : slot,
                       CVPixelBufferGetBytesPerRowOfPlane(image, plane) *
                           CVPixelBufferGetHeightOfPlane(image, plane));
            CVPixelBufferUnlockBaseAddress(image, 0);
            assert(encoder.submit(image, CMTimeMake(slot, 30), true, 18000));
            encoder.flush();
            CVPixelBufferRelease(image);
            for (int j = 0; j < 150 && ld_displays(client->s).active != selected; ++j)
                pump(.008);
            assert(ld_displays(client->s).active == selected && !ld_displays(client->s).pending);
            pump(.045);
            if (parked) {
                assert(client->presented == old && client->displayedSource != selected);
                canvas.presentationPaused = NO;
            }
            for (int j = 0; j < 125 && client->displayedSource != selected; ++j)
                pump(.008);
            assert(client->displayedSource == selected && client->generated == mid);
        };
        announce(1, 175, false);
        for (auto next : {2u, 1u}) {
            assert(ld_select_display(client->s, next));
            assert(ld_displays(client->s).pending == next);
            unsigned request = 0;
            for (int j = 0; j < 100 && !(request = ld_take_display(host->s)); ++j)
                pump(.005);
            assert(request == next);
            announce(next, next == 2 ? 195 : 215, next == 2);
        }
        puts("PASS same-size screen changes and parked first frame, no stale interpolation");
        watchedLayer = nil;
        swapProbe();
        [canvas detach];
        client->cancel();
        host->cancel();
        [window close];
        pump(.1);
        puts("PASS AppKit video presentation, F6 1:1, F7 / Control+Space IME, F9 interpolation, "
             "F10 mute, Command+A -> Ctrl+A, reset on focus loss");
    }
}
