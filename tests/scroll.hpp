#pragma once
#include <vector>
#import <Foundation/Foundation.h>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <cmath>
#include <algorithm>
#include <CoreVideo/CoreVideo.h>

namespace scrolling {
class Page {
    // A repeating 2048-line synthetic document. No captured desktop data.
    static constexpr unsigned w = 1920, h = 2048, view = 1080;
    std::vector<uint8_t> y, uv;
    CVPixelBufferPoolRef pool = nullptr;
    double squared = 0;
    uint64_t samples = 0;

  public:
    Page() : y(w * h), uv(w * h / 2) {
        auto attrs = @{
            (__bridge NSString*)kCVPixelBufferIOSurfacePropertiesKey : @{},
            (__bridge NSString*)kCVPixelBufferWidthKey : @(w),
            (__bridge NSString*)kCVPixelBufferHeightKey : @(view),
            (__bridge NSString*)
            kCVPixelBufferPixelFormatTypeKey : @(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange)
        };
        assert(CVPixelBufferPoolCreate(nullptr, nullptr, (__bridge CFDictionaryRef)attrs, &pool) ==
               kCVReturnSuccess);
        unsigned r = 18471;
        for (unsigned j = 0; j < h; j++) {
            for (unsigned i = 0; i < w; i++) {
                r = r * 1664525 + 1013904223;
                unsigned row = j & 511, column = i % 600;
                unsigned v = 219 + (r >> 30);
                int u = 128, c = 128;
                if (i < 228) {
                    v = 46;
                    u = 148;
                    c = 89;
                    if (j % 52 < 18 && i % 116 < 68 && (i / 5 + j / 4) % 5 < 3)
                        v = 203;
                } else if (row > 16 && row < 292 && column > 14) {
                    v = 44 + ((i / 4 + j / 3 + (i * 5 ^ j * 2) / 32) % 140) + (r >> 27);
                    c += int((j / 2 + i / 8) % 120) - 60;
                    u += int((i / 2 + j / 9) % 120) - 60;
                } else if (row > 312 && column > 18 && column < 560 && row % 31 < 15 && i % 9 < 7 &&
                           ((i / 9) * 79 + (j / 31) * 17 + (row % 31) / 3 + (i % 9)) % 10 <= 5)
                    v = 44;
                y[j * w + i] = uint8_t(v);
                if ((i | j) % 2 == 0) {
                    uv[(j / 2) * w + i] = uint8_t(u);
                    uv[(j / 2) * w + i + 1] = uint8_t(c);
                }
            }
        }
    }
    Page(const Page&) = delete;
    Page& operator=(const Page&) = delete;
    ~Page() { CVPixelBufferPoolRelease(pool); }
    void measure(CVPixelBufferRef decoded, unsigned frame) {
        assert(CVPixelBufferGetWidth(decoded) >= w && CVPixelBufferGetHeight(decoded) >= view);
        assert(CVPixelBufferGetPixelFormatType(decoded) == kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange);
        assert(CVPixelBufferLockBaseAddress(decoded, kCVPixelBufferLock_ReadOnly) == kCVReturnSuccess);
        auto pitch = CVPixelBufferGetBytesPerRowOfPlane(decoded, 0);
        auto image = static_cast<const uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(decoded, 0));
        for (unsigned j = 7; j < view; j += 23) {
            auto reference = y.data() + ((j + frame * 14) % h) * w;
            for (unsigned i = 11; i < w; i += 31) {
                auto delta = int(image[j * pitch + i]) - int(reference[i]);
                squared += delta * delta;
                ++samples;
            }
        }
        CVPixelBufferUnlockBaseAddress(decoded, kCVPixelBufferLock_ReadOnly);
    }
    double lumaPsnr() const {
        assert(samples);
        return 10 * std::log10(255.0 * 255.0 * samples / std::max(1e-7, squared));
    }
    CVPixelBufferRef next(unsigned frame) const {
        CVPixelBufferRef buffer = nullptr;
        assert(CVPixelBufferPoolCreatePixelBuffer(nullptr, pool, &buffer) == kCVReturnSuccess);
        assert(CVPixelBufferGetWidth(buffer) == w && CVPixelBufferGetHeight(buffer) == view);
        assert(CVPixelBufferLockBaseAddress(buffer, 0) == kCVReturnSuccess);
        unsigned offset = (frame * 14) % h;
        for (unsigned plane = 0; plane < 2; ++plane) {
            auto pitch = CVPixelBufferGetBytesPerRowOfPlane(buffer, plane);
            auto dst = (uint8_t*)CVPixelBufferGetBaseAddressOfPlane(buffer, plane);
            unsigned n = view >> plane;
            auto& src = plane ? uv : y;
            for (unsigned j = 0; j < n; ++j) {
                unsigned k = ((offset >> plane) + j) % (h >> plane);
                memcpy(dst + j * pitch, src.data() + k * w, w);
            }
        }
        CVPixelBufferUnlockBaseAddress(buffer, 0);
        return buffer;
    }
};
} // namespace scrolling
