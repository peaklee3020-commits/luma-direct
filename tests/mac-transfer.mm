// Compare the same stationary desktop through the raw BGRA and coded paths.
// Untagged test patterns alone conceal VideoToolbox's transfer conversion.
// No window, display capture, network or credentials are used.
#include "../native/mac/codec.hpp"
#include "../native/windows/yuv.hpp"
#include <CoreGraphics/CoreGraphics.h>
#include <cstdio>

namespace {
using namespace luma;
enum class Source { Untagged, SRGB, ExplicitSRGB, NV12 };
constexpr unsigned levels[]{0,  4,  8,  12,  16,  22,  24,  32,  40,  48,
                            60, 80, 96, 128, 163, 192, 210, 225, 235, 255};
constexpr unsigned columns = std::size(levels), bands = 4;
uint32_t swatch(unsigned x, unsigned y) {
    auto l = levels[x];
    if (!y)
        return l * 0x10101;
    if (y == 1)
        return (l << 16) | 0x2020;
    if (y == 2)
        return (l << 8) | 0x200040;
    return l | 0x303000;
}

CVPixelBufferRef picture(luma::Size s, Source source) {
    const bool video = source == Source::NV12;
    auto format = video ? kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange : kCVPixelFormatType_32BGRA;
    auto attrs = @{(__bridge NSString*)kCVPixelBufferIOSurfacePropertiesKey : @{}};
    CVPixelBufferRef image = nullptr;
    assert(!CVPixelBufferCreate(nullptr, s.w, s.h, format, (__bridge CFDictionaryRef)attrs, &image));
    if (source == Source::SRGB || source == Source::ExplicitSRGB) {
        auto space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        assert(space);
        CVBufferSetAttachment(image, kCVImageBufferCGColorSpaceKey, space, kCVAttachmentMode_ShouldPropagate);
        CGColorSpaceRelease(space);
    }
    if (source == Source::ExplicitSRGB || video) {
        CVBufferSetAttachment(image, kCVImageBufferColorPrimariesKey,
                              kCVImageBufferColorPrimaries_ITU_R_709_2, kCVAttachmentMode_ShouldPropagate);
        CVBufferSetAttachment(image, kCVImageBufferYCbCrMatrixKey, kCVImageBufferYCbCrMatrix_ITU_R_709_2,
                              kCVAttachmentMode_ShouldPropagate);
        CVBufferSetAttachment(image, kCVImageBufferTransferFunctionKey,
                              video ? kCVImageBufferTransferFunction_ITU_R_709_2
                                    : kCVImageBufferTransferFunction_sRGB,
                              kCVAttachmentMode_ShouldPropagate);
    }
    assert(!CVPixelBufferLockBaseAddress(image, 0));
    // Even widths and heights keep each chroma pair inside one swatch.
    const unsigned width = s.w / columns, height = s.h / bands;
    assert(columns * width == s.w && bands * height == s.h && !((width | height) & 1));
    for (unsigned y = 0; y < s.h; ++y) {
        for (unsigned x = 0; x < columns; ++x) {
            const auto v = swatch(x, y / height);
            if (!video) {
                auto p =
                    (uint8_t*)CVPixelBufferGetBaseAddress(image) + y * CVPixelBufferGetBytesPerRow(image);
                std::fill_n(reinterpret_cast<uint32_t*>(p) + x * width, width, 0xff000000u | v);
                continue;
            }
            // Native capture without RGB detail already supplies studio-range 709.
            auto row = [&](unsigned plane) {
                return (uint8_t*)CVPixelBufferGetBaseAddressOfPlane(image, plane) +
                       (y >> plane) * CVPixelBufferGetBytesPerRowOfPlane(image, plane) + x * width;
            };
            const double r = v >> 16, g = v >> 8 & 255, b = v & 255;
            const double l = .2126 * r + .7152 * g + .0722 * b;
            std::fill_n(row(0), width, uint8_t(lround(16 + l * 219 / 255)));
            if (!(y & 1)) {
                auto uv = row(1);
                auto u = uint8_t(lround(128 + (b - l) * 112 / (255 * .9278)));
                auto v = uint8_t(lround(128 + (r - l) * 112 / (255 * .7874)));
                for (unsigned i = 0; i < width; i += 2) {
                    uv[i] = u;
                    uv[i + 1] = v;
                }
            }
        }
    }
    assert(!CVPixelBufferUnlockBaseAddress(image, 0));
    return image;
}

struct ErrorStats {
    int maximum = 0, total = 0, count = 0;
    double mean() const { return double(total) / count; }
    void compare(uint32_t got, uint32_t expected) {
        for (auto shift : {0, 8, 16}) {
            int delta = std::abs(int(got >> shift & 255) - int(expected >> shift & 255));
            maximum = std::max(maximum, delta);
            total += delta;
            ++count;
        }
    }
};

void check(unsigned w, Source source, bool web = false, unsigned codec = LD_AVC) {
    const luma::Size s{w, w * 9 / 16};
    LDConfig cfg{LD_WINDOWS, w,
                 60,         w == 3840 ? 100u : w == 2560 ? 64u : 40u,
                 codec,      source == Source::NV12 ? 0u : unsigned(LD_SHARP)};
    ErrorStats grey, chroma;
    unsigned delivered = 0;
    Decoder decoder([&](CVPixelBufferRef frame) {
        assert(CVPixelBufferGetPixelFormatType(frame) == kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange);
        assert(CVPixelBufferGetWidth(frame) >= s.w && CVPixelBufferGetHeight(frame) >= s.h);
        assert(!CVPixelBufferLockBaseAddress(frame, kCVPixelBufferLock_ReadOnly));
        for (unsigned band = 0; band < bands; ++band) {
            auto y = (2 * band + 1) * s.h / (2 * bands);
            auto row = [&](unsigned plane) {
                return (const uint8_t*)CVPixelBufferGetBaseAddressOfPlane(frame, plane) +
                       (y >> plane) * CVPixelBufferGetBytesPerRowOfPlane(frame, plane);
            };
            for (unsigned i = 0; i < columns; ++i) {
                auto x = (2 * i + 1) * s.w / (2 * columns);
                auto got = color::pixel(row(0)[x], row(1) + (x & ~1u));
                (band ? chroma : grey).compare(got, swatch(i, band));
            }
        }
        assert(!CVPixelBufferUnlockBaseAddress(frame, kCVPixelBufferLock_ReadOnly));
        ++delivered;
    });
    Encoder encoder([&](const Bytes& bytes, unsigned fmt, bool key) {
        LDMedia m{bytes.data(), bytes.size(), s.w, s.h, fmt, unsigned(key), {}, 0, nullptr, {}};
        assert(decoder.feed(m));
    });
    assert(encoder.prepare(s, cfg, web));
    if (codec == LD_HEVC && encoder.codec() != codec) {
        puts("SKIP HEVC hardware unavailable");
        return;
    }
    assert(encoder.codec() == codec);
    auto image = picture(s, source);
    for (int i = 0; i < 3; ++i) {
        assert(encoder.submit(image, CMTimeMake(i, 60), i != 1, cfg.mbps * 1000));
        encoder.flush();
    }
    CVPixelBufferRelease(image);
    assert(encoder.idle() && delivered == 3);
    constexpr const char* names[]{"untagged", "sRGB", "sRGB+transfer", "709 NV12"};
    printf("%u %s %s %s hw=%d/%d grey max=%d mean=%.2f colour max=%d mean=%.2f\n", w, web ? "web" : "native",
           codec == LD_AVC ? "H.264" : "HEVC", names[unsigned(source)], encoder.hardware(),
           decoder.hardware(), grey.maximum, grey.mean(), chroma.maximum, chroma.mean());
    assert(grey.maximum <= 4 && grey.mean() <= 1.5 && chroma.maximum <= 8 && chroma.mean() <= 2.5);
}
} // namespace
int main() {
    @autoreleasepool {
        setbuf(stdout, nullptr);
        for (auto w : {1920u, 2560u, 3840u}) {
            check(w, Source::SRGB);
            check(w, Source::ExplicitSRGB);
        }
        check(3840, Source::Untagged);
        check(3840, Source::NV12);
        check(3840, Source::ExplicitSRGB, true);
        check(1920, Source::NV12, true);
        check(2560, Source::ExplicitSRGB, false, LD_HEVC);
    }
}
