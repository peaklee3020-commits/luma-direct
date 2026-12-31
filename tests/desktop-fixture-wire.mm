// Real VideoToolbox, Rust/WebRTC and LDDesktop. The only frames are flat
// primary colors generated below. The only input sink is the fixture vector.
#define LUMA_DESKTOP_WIRE
#include "desktop-fixture.hpp"
#include "../native/shared/access.hpp"
#include <netinet/in.h>
#include <sys/stat.h>

static bool ownsListener() {
    for (int fd = 3; fd < 1024; ++fd) {
        sockaddr_in address{};
        socklen_t len = sizeof(address);
        // SO_ACCEPTCONN is not implemented on macOS. This host owns
        // exactly one stream socket with this local loopback address.
        int socketType = 0;
        socklen_t n = sizeof(socketType);
        if (!getsockname(fd, (sockaddr*)&address, &len) && address.sin_family == AF_INET &&
            ntohl(address.sin_addr.s_addr) == INADDR_LOOPBACK && ntohs(address.sin_port) == 49329 &&
            !getsockopt(fd, SOL_SOCKET, SO_TYPE, &socketType, &n) && socketType == SOCK_STREAM)
            return true;
    }
    return false;
}
static CMSampleBufferRef picture(unsigned w, unsigned h, unsigned screen) {
    CVPixelBufferRef pixel = nullptr;
    NSDictionary* options = @{(__bridge id)kCVPixelBufferIOSurfacePropertiesKey : @{}};
    assert(!CVPixelBufferCreate(nullptr, w, h, kCVPixelFormatType_32BGRA, (__bridge CFDictionaryRef)options,
                                &pixel));
    assert(!CVPixelBufferLockBaseAddress(pixel, 0));
    const uint32_t color = screen == host->main.id   ? 0xffff0000
                           : screen == host->side.id ? 0xff00ff00
                                                     : 0xff0000ff;
    for (unsigned y = 0; y < h; ++y) {
        auto line = (uint8_t*)CVPixelBufferGetBaseAddress(pixel) + y * CVPixelBufferGetBytesPerRow(pixel);
        std::fill_n((uint32_t*)line, w, color);
    }
    CVPixelBufferUnlockBaseAddress(pixel, 0);
    CMVideoFormatDescriptionRef format = nullptr;
    assert(!CMVideoFormatDescriptionCreateForImageBuffer(nullptr, pixel, &format));
    CMSampleBufferRef sample = nullptr;
    auto stamp = CMSampleTimingInfo{CMTimeMake(1, 30), kCMTimeZero, kCMTimeInvalid};
    assert(!CMSampleBufferCreateReadyWithImageBuffer(nullptr, pixel, format, &stamp, &sample));
    CFRelease(format);
    CVPixelBufferRelease(pixel);
    return sample;
}
int main() {
    @autoreleasepool {
        struct stat pipe{};
        if (fstat(1, &pipe) || (!S_ISFIFO(pipe.st_mode) && !S_ISSOCK(pipe.st_mode)))
            return 2;
        SyntheticDesktop trace;
        host = &trace;
        trace.web = true;
        const bool sleepy = getenv("LUMA_TEST_DISPLAY_SLEEP") != nullptr;
        trace.holdWake = trace.asleep = sleepy;
        luma::Clock::time_point wake{};
        luma::Vault vault(ld_vault_open(nullptr, 0));
        assert(vault && ld_web_add(vault.get(), "Fixture", 0));
        LDConfig cfg{LD_MAC, 3840, 60, 100, LD_AVC, LD_SHARP | LD_MAP};
        auto link = std::make_shared<luma::Link>(ld_connect_bound(
            1, "", 59475, std::to_string(ld_pin()).c_str(), cfg, vault.get(), LD_PIN, "127.0.0.1"));
        assert(link->s);
        LDDesktop* manager = nil;
        bool ready = false, granted = false, ended = false;
        CMSampleBufferRef sample = nullptr;
        auto start = luma::Clock::now(), next = start;
        unsigned source = 0;
        while (luma::Clock::now() - start < (sleepy ? 48s : 24s) && !ended) {
            @autoreleasepool {
                CFRunLoopRunInMode(kCFRunLoopDefaultMode, .003, true);
                LDEvent evt{};
                while (ld_poll(link->s, &evt)) {
                    if (evt.kind == LD_INFO && strstr(evt.text, "49329")) {
                        fprintf(stderr, "SKIP HTTPS port already occupied\n");
                        link->cancel();
                        return 77;
                    }
                    if (evt.kind == LD_READY)
                        ready = true;
                    if (evt.kind == LD_END)
                        ended = true;
                    if (evt.kind == LD_LIVE) {
                        assert(granted && !manager && ld_supports_displays(link->s) &&
                               ld_stats(link->s).transport == 3);
                        manager = [[LDDesktop alloc] initWithLink:link
                                                         settings:evt.config
                                                            error:[](std::string why) {
                                                                fprintf(stderr, "fixture: %s\n", why.c_str());
                                                                abort();
                                                            }];
                        wake = luma::Clock::now() + 21s;
                        [manager start];
                    }
                }
                if (!granted && ready && ownsListener()) {
                    char token[65]{};
                    assert(ld_web_token(vault.get(), 0, token, sizeof(token)) == 64);
                    printf("TOKEN %s\n", token);
                    fflush(stdout);
                    for (volatile char& byte : token)
                        byte = 0;
                    granted = true;
                }
                if (!granted && luma::Clock::now() - start > 2s) {
                    fprintf(stderr, "SKIP no owned listener. READY=%d\n", int(ready));
                    link->cancel();
                    return 77;
                }
                if (manager && trace.asleep && luma::Clock::now() >= wake) {
                    assert(trace.wakeRequests == 1 && !trace.current && !trace.created);
                    assert(link->width == 960 && link->height == 540 && trace.events.empty());
                    trace.asleep = false;
                }
                if (!trace.current || !trace.output || !trace.stream || luma::Clock::now() < next)
                    continue;
                if (source != trace.current) {
                    if (sample)
                        CFRelease(sample);
                    source = trace.current;
                    sample = picture(trace.width, trace.height, source);
                }
                [(LDDisplayStream*)trace.output stream:trace.stream
                                 didOutputSampleBuffer:sample
                                                ofType:SCStreamOutputTypeScreen];
                next = luma::Clock::now() + 33ms;
            }
        }
        link->cancel();
        [manager stop];
        manager = nil;
        if (sample)
            CFRelease(sample);
        auto limit = luma::Clock::now() + 2s;
        while ((trace.current || link.use_count() > 1) && luma::Clock::now() < limit)
            CFRunLoopRunInMode(kCFRunLoopDefaultMode, .005, true);
        assert(ended && !trace.current && link.use_count() == 1 && trace.removed == 1);
        unsigned count = 0;
        for (auto e : trace.events)
            if (e.type == kCGEventLeftMouseDown || e.type == kCGEventLeftMouseUp) {
                unsigned rev = count / 2 + 1;
                assert(e.revision == rev &&
                       e.type == (count % 2 ? kCGEventLeftMouseUp : kCGEventLeftMouseDown));
                assert(rev % 2 == 1 ? e.position.x >= 0 && e.position.x < trace.desired
                                    : e.position.x >= -1920 && e.position.x < 0);
                ++count;
            }
        assert(count == 8 && trace.started == 4);
        unsigned keys = 0;
        for (const auto& e : trace.events) {
            if (e.type != kCGEventKeyDown && e.type != kCGEventKeyUp)
                continue;
            // Verify Ctrl+C/V are still Mac shortcuts when there is no clipboard channel.
            assert(keys < 20 && e.revision == (keys < 10 ? 1u : 4u));
            unsigned step = keys % 10;
            unsigned expected[] = {0, 49, 49, 0, 0, 8, 8, 9, 9, 0};
            assert(e.key == (expected[step] ? expected[step] : keys < 10 ? 55u : 54u));
            assert(e.flags == (step == 3 || step == 9 ? 0 : kCGEventFlagMaskCommand));
            bool down = step == 0 || step == 1 || step == 4 || step == 5 || step == 7;
            assert(e.type == (down ? kCGEventKeyDown : kCGEventKeyUp));
            ++keys;
        }
        assert(keys == 20);
        fprintf(stderr,
                "PASS Chrome Windows left/right Ctrl+Space,C,V to Mac Command+Space,C,V over WebRTC\n");
        fprintf(stderr,
                "PASS real WebRTC control and input revisions 1-4 on high-res main and original secondary\n");
    }
}
