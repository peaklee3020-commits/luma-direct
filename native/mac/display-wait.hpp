#pragma once
#include "capture-pacing.hpp"
#include "codec.hpp"
#import <CoreMedia/CoreMedia.h>
#import <CoreText/CoreText.h>

namespace luma::screen {
// A sleeping display has no real surface. Send a single locally drawn IDR
// instead of reusing pixels from before the lock or letting first-frame
// watchdogs tear down the authenticated session. Keep only the encoded bytes.
class DisplayWait {
    static constexpr Size size{960, 540};
    Bytes key;
    unsigned codec = 0;
    bool delivered = false;

    static Pixel slate() {
        CVPixelBufferRef buffer = nullptr;
        auto options = @{(__bridge NSString*)kCVPixelBufferIOSurfacePropertiesKey : @{}};
        if (CVPixelBufferCreate(nullptr, size.w, size.h, kCVPixelFormatType_32BGRA,
                                (__bridge CFDictionaryRef)options, &buffer) != kCVReturnSuccess)
            return {};
        Pixel image(buffer);
        if (CVPixelBufferLockBaseAddress(buffer, 0) != kCVReturnSuccess)
            return {};
        auto space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        auto canvas = CGBitmapContextCreate(
            CVPixelBufferGetBaseAddress(buffer), size.w, size.h, 8, CVPixelBufferGetBytesPerRow(buffer),
            space, uint32_t(kCGBitmapByteOrder32Little) | kCGImageAlphaPremultipliedFirst);
        CGColorSpaceRelease(space);
        if (canvas) {
            CGContextSetRGBFillColor(canvas, .07, .08, .11, 1);
            CGContextFillRect(canvas, CGRectMake(0, 0, size.w, size.h));
            auto line = [&](NSString* text, CGFloat points, CGFloat y, CGFloat tone) {
                auto font = CTFontCreateWithName(CFSTR("PingFangSC-Regular"), points, nullptr);
                auto attrs = @{
                    (__bridge NSString*)kCTFontAttributeName : (__bridge id)font,
                    (__bridge NSString*)kCTForegroundColorFromContextAttributeName : @YES
                };
                auto str = [[NSAttributedString alloc] initWithString:text attributes:attrs];
                auto row = CTLineCreateWithAttributedString((__bridge CFAttributedStringRef)str);
                CGContextSetRGBFillColor(canvas, tone, tone, 1, 1);
                CGContextSetTextPosition(canvas, CTLineGetPenOffsetForFlush(row, .5, size.w), y);
                CTLineDraw(row, canvas);
                CFRelease(row);
                CFRelease(font);
            };
            line(@"Luma Direct", 20, 326, .65);
            line(@"正在等待 Mac 显示器恢复", 32, 266, 1);
            line(@"连接已保留，画面恢复后即可继续操作", 19, 217, .78);
            CGContextRelease(canvas);
        }
        CVPixelBufferUnlockBaseAddress(buffer, 0);
        if (!canvas)
            return {};
        return image;
    }

  public:
    // Called on the serial encode queue. Never keep an encoder or capture
    // surface alive during a long sleep. A reconnect can request the IDR again.
    void send(const Connection& link, LDConfig cfg, bool web, const std::atomic<bool>& closing) {
        if (closing || link->stop)
            return;
        auto demand = ld_wants_frame(link->s);
        if (!demand || (delivered && demand != 2))
            return;
        if (key.empty()) {
            auto frame = slate();
            if (!frame)
                return;
            Encoder encoder([this](const Bytes& data, unsigned format, bool sync) {
                if (!sync || data.empty())
                    return false;
                key = data;
                codec = format;
                return true;
            });
            if (!encoder.prepare(size, cfg, web) ||
                !encoder.submit(frame.get(), CMClockGetTime(CMClockGetHostTimeClock()), true, 4000))
                return;
            encoder.flush();
        }
        if (closing || link->stop || key.empty())
            return;
        delivered = ld_video(link->s, key.data(), key.size(), size.w, size.h, codec, 1) != 0;
        if (delivered) {
            link->dimensions(size.w, size.h, codec);
            link->exact = false;
        }
    }
};
} // namespace luma::screen
