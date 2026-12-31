// The animated caret changes on every frame. A correction requiring a
// completely stationary desktop never runs on this page.
#include "../native/mac/codec.hpp"
#include "quality-size.hpp"
#include "../native/windows/yuv.hpp"
#import <CoreText/CoreText.h>
#ifdef LUMA_TEST_DENSITY
#import <Accelerate/Accelerate.h>
#endif
#include <cassert>
#include <thread>
#include <cstdio>
#include <cmath>
using namespace luma;
using namespace std::chrono_literals;
namespace {
constexpr int W = test_canvas::width, H = test_canvas::height;
constexpr int frames = 120;
using Page = std::vector<uint32_t>;
Page drawPage(int width, int height, int density) {
    Page p(width * height, 0xff161616);
    CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    auto ctx = CGBitmapContextCreate(p.data(), width, height, 8, width * 4, space,
                                     unsigned(kCGImageAlphaPremultipliedFirst) | kCGBitmapByteOrder32Little);
    assert(ctx);
    CGContextScaleCTM(ctx, density, density);
    for (int row = 0; row < 42; ++row) {
        auto font = CTFontCreateWithName(CFSTR("PingFangSC-Regular"), 12 + (row % 3), nullptr);
        auto fg = row % 3 == 0   ? CGColorCreateSRGB(.97, .33, .18, 1)
                  : row % 3 == 1 ? CGColorCreateSRGB(.35, .62, 1, 1)
                                 : CGColorCreateSRGB(.91, .91, .91, 1);
        NSDictionary* style = @{
            (__bridge id)kCTFontAttributeName : (__bridge id)font,
            (__bridge id)kCTForegroundColorAttributeName : (__bridge id)fg
        };
        auto text = [NSString stringWithFormat:@"%02d   高清桌面和键盘输入法切换    阅读中文小字    Remote "
                                               @"Layout %d × %d pt   选中、复制、粘贴    测试 0123456789",
                                               row, width / density, height / density];
        auto line = CTLineCreateWithAttributedString((
            __bridge CFAttributedStringRef)[[NSAttributedString alloc] initWithString:text attributes:style]);
        CGContextSetTextPosition(ctx, 240, height / density - 52 - row * 23);
        CTLineDraw(line, ctx);
        CFRelease(line);
        CGColorRelease(fg);
        CFRelease(font);
    }
    CGContextRelease(ctx);
    CGColorSpaceRelease(space);
    return p;
}
Page textPage() {
#ifdef LUMA_TEST_DENSITY
    // Same logical point coordinates in the three transport profiles.
    // vImage is an explicit fixture resampler, not a screen recording.
    if constexpr (W > 1920) {
        auto retina = drawPage(3840, 2160, 2);
        if constexpr (W == 3840)
            return retina;
        Page output(W * H);
        vImage_Buffer in{retina.data(), 2160, 3840, 3840 * 4};
        vImage_Buffer out{output.data(), H, W, W * 4};
        assert(vImageScale_ARGB8888(&in, &out, nullptr, kvImageHighQualityResampling) == kvImageNoError);
        return output;
    }
#endif
    return drawPage(W, H, 1);
}
void caret(Page& p, int i) {
    for (int y = 700; y < 722; y++) {
        auto row = p.data() + y * W + 1500;
        std::fill(row, row + 80, 0xff161616);
        row[i % 80] = 0xff23b8e2;
    }
}
CVPixelBufferRef picture(const Page& p) {
    CVPixelBufferRef b = nullptr;
    auto attrs = @{(__bridge NSString*)kCVPixelBufferIOSurfacePropertiesKey : @{}};
    assert(CVPixelBufferCreate(nullptr, W, H, kCVPixelFormatType_32BGRA, (__bridge CFDictionaryRef)attrs,
                               &b) == noErr);
    assert(CVPixelBufferLockBaseAddress(b, 0) == noErr);
    auto base = (uint8_t*)CVPixelBufferGetBaseAddress(b);
    for (int y = 0; y < H; y++)
        memcpy(base + y * CVPixelBufferGetBytesPerRow(b), p.data() + y * W, 4 * W);
    CVPixelBufferUnlockBaseAddress(b, 0);
    return b;
}
void waitFor(const Connection& c, unsigned event) {
    auto end = Clock::now() + 6s;
    while (Clock::now() < end) {
        LDEvent e{};
        if (ld_poll(c->s, &e)) {
            if (e.kind == event)
                return;
            if (e.kind == LD_END) {
                fprintf(stderr, "unexpected end %s\n", e.text);
                abort();
            }
        }
        std::this_thread::sleep_for(1ms);
    }
    abort();
}
struct Measure {
    const Page source = textPage();
    uint64_t error = 0, count = 0;
    int samples = 0;
    void add(const uint32_t* p, const Page& original) {
        for (int y = 28; y < 1000; y++)
            for (int x = 235; x < 1030; x++) {
                size_t offset = y * W + x;
                uint32_t wanted = original[offset];
                if ((wanted & 0xffffff) == 0x161616)
                    continue;
                for (int i = 0; i <= 16; i += 8) {
                    error += abs(int((p[offset] >> i) & 255) - int((wanted >> i) & 255));
                    count++;
                }
            }
        ++samples;
    }
    double mean() const { return count ? double(error) / count : 0; }
};
} // namespace
int main(int argc, char** argv) {
    @autoreleasepool {
        setbuf(stdout, nullptr);
        const bool plain = argc > 1 && !strcmp(argv[1], "video");
        const bool scroll = argc > 1 && strstr(argv[1], "scroll");
        const bool legacy = plain || (scroll && argc > 2);
        const unsigned mbps = legacy ? 18 : 40;
        const unsigned port = 50000 + arc4random_uniform(5500);
        const auto pin = std::to_string(ld_pin());
        const auto peer = "127.0.0.1:" + std::to_string(port),
                   target = "127.0.0.1:" + std::to_string(port + 1);
        LDConfig cfg{LD_MAC, W, 60, mbps, LD_AVC, legacy ? 0u : unsigned(LD_SHARP)};
        auto sender = std::make_shared<Link>(ld_start(1, target.c_str(), port, pin.c_str(), cfg));
        waitFor(sender, LD_READY);
        cfg.platform = LD_WINDOWS;
        auto receiver = std::make_shared<Link>(ld_start(0, peer.c_str(), port + 1, pin.c_str(), cfg));
        waitFor(sender, LD_APPROVE);
        ld_approve(sender->s);
        waitFor(sender, LD_LIVE);
        waitFor(receiver, LD_LIVE);
        Measure video, rgb;
        Page p = video.source;
        std::atomic<unsigned> framesEncoded = 0;
        std::atomic<size_t> bytes = 0;
        Encoder enc([&](const Bytes& b, unsigned c, bool key) {
            assert(ld_video(sender->s, b.data(), b.size(), W, H, c, key));
            ++framesEncoded;
            bytes += b.size();
        });
        assert(enc.prepare({W, H}, cfg));
        Decoder dec([&](CVPixelBufferRef b) {
            assert(CVPixelBufferLockBaseAddress(b, kCVPixelBufferLock_ReadOnly) == noErr);
            Page target(W * H);
            auto y = (const uint8_t*)CVPixelBufferGetBaseAddressOfPlane(b, 0);
            auto uv = (const uint8_t*)CVPixelBufferGetBaseAddressOfPlane(b, 1);
            assert(CVPixelBufferGetBytesPerRowOfPlane(b, 0) == CVPixelBufferGetBytesPerRowOfPlane(b, 1));
            color::convert(y, uv, CVPixelBufferGetBytesPerRowOfPlane(b, 0), target.data(), W, H);
            CVPixelBufferUnlockBaseAddress(b, kCVPixelBufferLock_ReadOnly);
            video.add(target.data(), p);
        });
        auto start = Clock::now();
        for (int i = 0; i < frames; i++) {
            @autoreleasepool {
                std::this_thread::sleep_until(start + std::chrono::microseconds(i * 1000000 / 60));
                auto deadline = Clock::now() + 2s;
                unsigned demand = 0;
                while (!(demand = ld_wants_frame(sender->s))) {
                    assert(Clock::now() < deadline);
                    std::this_thread::sleep_for(1ms);
                }
                if (scroll) {
                    // New regions and non-periodic row numbers enter the viewport.
                    unsigned dy = (i * 7) % H;
                    std::rotate_copy(video.source.begin(), video.source.begin() + dy * W, video.source.end(),
                                     p.begin());
                }
                caret(p, i);
                bool sent = false;
                if (!legacy && demand != 2)
                    sent = enc.rgb(sender->s, (const uint8_t*)p.data(), W * 4, W, H);
                if (!sent) {
                    auto frame = picture(p);
                    assert(enc.submit(frame, CMTimeMake(i, 60), demand == 2, mbps * 1000));
                    CVPixelBufferRelease(frame);
                }
                Media f;
                assert(ld_receive(receiver->s, &f, 1500) == 1);
                if (f.codec == LD_RGB) {
                    assert(f.len == p.size() * 4 && !memcmp(p.data(), f.data, f.len));
                    rgb.add((const uint32_t*)f.data, p);
                } else {
                    assert(f.codec == LD_AVC && dec.feed(f));
                }
            }
        }
        enc.flush();
        dec.close();
        assert(video.samples > 0 && video.samples + rgb.samples == frames);
        printf("%s %u Mbps ", scroll ? "Scrolling" : "Caret", mbps);
        printf("Text 1080p: H.264 %d frames, RGB %d exact frames, mean absolute error on glyph channels: "
               "%.2f (H.264), %.2f (RGB), %.2f (all), %zu encoded video bytes, %.2fs elapsed\n",
               video.samples, rgb.samples, video.mean(), rgb.mean(),
               double(video.error + rgb.error) / double(video.count + rgb.count), bytes.load(),
               std::chrono::duration<double>(Clock::now() - start).count());
        assert(video.count > 10000 && video.error > 0);
        if (!legacy)
            assert(rgb.samples >= 60 && rgb.error == 0);
    }
    return 0;
}
