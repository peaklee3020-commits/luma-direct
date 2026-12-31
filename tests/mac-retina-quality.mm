// Synthetic raster comparison only. No displays, capture APIs, video codecs or network.
// The same 1920 x 1080 point scene is rasterized at three densities. The 4x
// raster supplies an independent area-averaged reference for both outputs.
#import <Foundation/Foundation.h>
#import <CoreText/CoreText.h>
#import <Accelerate/Accelerate.h>
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <vector>

namespace {
constexpr int width = 1920, height = 1080;
struct Rect {
    int x, y, w, h;
};
constexpr Rect window{168, 120, 1584, 840}, text{444, 210, 1260, 321}, icons{444, 570, 1260, 78},
    lines{444, 690, 1260, 159};
struct Picture {
    int w, h;
    std::vector<uint8_t> gray;
    Picture(int w, int h) : w(w), h(h), gray(w * h, 255) {}
    int at(int x, int y) const { return gray[y * w + x]; }
    vImage_Buffer buffer() { return {gray.data(), vImagePixelCount(h), vImagePixelCount(w), size_t(w)}; }
    Rect pixels(Rect r) const {
        // All measured boundaries are aligned even at 4/3 output scale.
        auto convert = [&](int n) {
            assert(n * w % width == 0);
            return n * w / width;
        };
        return {convert(r.x), convert(r.y), convert(r.w), convert(r.h)};
    }
};
struct Layout {
    std::vector<double> advances;
    void label(CGContextRef c, NSString* value, double x, double baseline, double points) {
        auto font = CTFontCreateWithName(CFSTR("PingFangSC-Regular"), points, nullptr);
        assert(font && CTFontGetSize(font) == points);
        NSDictionary* attributes = @{
            (__bridge id)kCTFontAttributeName : (__bridge id)font,
            (__bridge id)kCTForegroundColorFromContextAttributeName : @YES
        };
        auto string = [[NSAttributedString alloc] initWithString:value attributes:attributes];
        auto line = CTLineCreateWithAttributedString((__bridge CFAttributedStringRef)string);
        assert(line && CTLineGetGlyphCount(line) > 0);
        for (id item in (__bridge NSArray*)CTLineGetGlyphRuns(line)) {
            auto run = (__bridge CTRunRef)item;
            std::vector<CGGlyph> glyphs(CTRunGetGlyphCount(run));
            CTRunGetGlyphs(run, CFRangeMake(0, 0), glyphs.data());
            for (auto glyph : glyphs)
                assert(glyph != 0);
        }
        auto advance = CTLineGetTypographicBounds(line, nullptr, nullptr, nullptr);
        assert(advance > 0 && x + advance < window.x + window.w - 24);
        advances.push_back(advance);
        CGContextSetTextPosition(c, x, height - baseline);
        CTLineDraw(line, c);
        CFRelease(line);
        CFRelease(font);
    }
};
Picture draw(int density, Layout& layout) {
    Picture image(width * density, height * density);
    auto colors = CGColorSpaceCreateDeviceGray();
    auto c =
        CGBitmapContextCreate(image.gray.data(), image.w, image.h, 8, image.w, colors, kCGImageAlphaNone);
    assert(c);
    CGColorSpaceRelease(colors);
    CGContextScaleCTM(c, density, density);
    CGContextSetShouldSmoothFonts(c, false);
    CGContextSetAllowsFontSubpixelQuantization(c, false);
    CGContextSetShouldSubpixelPositionFonts(c, true);
    auto fill = [&](Rect r, double gray) {
        CGContextSetGrayFillColor(c, gray, 1);
        CGContextFillRect(c, CGRectMake(r.x, height - r.y - r.h, r.w, r.h));
    };
    fill(window, .08);
    fill({window.x + 3, window.y + 3, window.w - 6, window.h - 6}, 1);
    fill({171, 123, 240, 834}, .94);
    CGContextSetGrayFillColor(c, .08, 1);
    layout.label(c, @"远程桌面", 213, 169, 18);
    layout.label(c, @"显示与输入", 465, 174, 21);
    for (int n = 0; n < 10; ++n) {
        auto value = [NSString stringWithFormat:@"%02d   远程桌面   键盘与鼠标   中文输入法切换   "
                                                @"复制粘贴   文件和文件夹   画面清晰度   主屏与副屏",
                                                n + 1];
        layout.label(c, value, 465, 240 + n * 30, 11 + n % 6);
    }
    CGContextSetGrayStrokeColor(c, .08, 1);
    for (int i = 0; i < 18; ++i) {
        double x = 474 + i * 66.5;
        double y = height - 607;
        CGContextSetLineWidth(c, 1.25);
        if (i % 2 == 0) {
            CGContextStrokeRect(c, CGRectMake(x, y - 8, 23, 15));
            CGContextStrokeRect(c, CGRectMake(x + 10, y - 12, 3, 4));
        } else {
            CGContextStrokeEllipseInRect(c, CGRectMake(x, y - 8, 16, 16));
            CGContextMoveToPoint(c, x + 14, y - 6);
            CGContextAddLineToPoint(c, x + 22, y - 14);
            CGContextStrokePath(c);
        }
    }
    for (int i = 0; i < 9; ++i) {
        double y = height - 708 - i * 15.25;
        CGContextSetLineWidth(c, .75 + .25 * (i % 3));
        CGContextMoveToPoint(c, 465, y);
        CGContextAddLineToPoint(c, 1041, y);
        CGContextAddLineToPoint(c, 1665, y - 10);
        CGContextStrokePath(c);
    }
    CGContextRelease(c);
    return image;
}
// Both candidates go through the same high-quality resampler. A 1:1
// match copies the source pixels without an unnecessary filtering pass.
Picture resize(Picture& src, int w, int h) {
    if (src.w == w && src.h == h)
        return src;
    Picture out(w, h);
    auto from = src.buffer(), to = out.buffer();
    assert(vImageScale_Planar8(&from, &to, nullptr, kvImageHighQualityResampling) == kvImageNoError);
    return out;
}
Picture reference(const Picture& src, int w, int h) {
    int n = src.w / w;
    assert((n == 2 || n == 3) && w * n == src.w && h * n == src.h);
    Picture out(w, h);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            unsigned sum = 0;
            for (int j = 0; j < n; ++j)
                for (int i = 0; i < n; ++i)
                    sum += src.at(n * x + i, n * y + j);
            out.gray[y * w + x] = (sum + n * n / 2) / (n * n);
        }
    return out;
}
Rect bounds(const Picture& image, Rect region) {
    auto r = image.pixels(region);
    int left = image.w, top = image.h, right = 0, bottom = 0;
    for (int y = r.y; y < r.y + r.h; ++y)
        for (int x = r.x; x < r.x + r.w; ++x)
            if (image.at(x, y) < 160) {
                left = std::min(left, x);
                right = std::max(right, x + 1);
                top = std::min(top, y);
                bottom = std::max(bottom, y + 1);
            }
    assert(left < right && top < bottom);
    return {left, top, right - left, bottom - top};
}
void verifyLayout(const Picture& image, const Picture& original) {
    // Check real raster extents too. A drawing call using the right font
    // with the wrong scale or clipping rectangle must not pass this test.
    auto outer = bounds(image, {0, 0, width, height});
    auto expected = image.pixels(window);
    assert(outer.x == expected.x && outer.y == expected.y && outer.w == expected.w && outer.h == expected.h);
    const double scale = double(image.w) / width;
    for (int row = 0; row < 10; ++row) {
        Rect area{444, 219 + row * 30, 1260, 30};
        auto src = bounds(original, area), out = bounds(image, area);
        assert(src.w > 300 && src.h >= 9 && src.h <= 19);
        // At most two logical pixels for antialiasing at the two edges.
        assert(std::abs(out.x / scale - src.x) <= 2 && std::abs(out.y / scale - src.y) <= 2);
        assert(std::abs(out.w / scale - src.w) <= 2 && std::abs(out.h / scale - src.h) <= 2);
    }
}
void measure(const char* name, Rect region, const Picture& old, const Picture& dense, const Picture& ideal) {
    const auto r = ideal.pixels(region);
    uint64_t count = 0, oldError = 0, denseError = 0, edges = 0, oldEdge = 0, denseEdge = 0;
    for (int y = r.y; y < r.y + r.h; ++y)
        for (int x = r.x; x < r.x + r.w; ++x) {
            int ref = ideal.at(x, y), a = old.at(x, y), b = dense.at(x, y);
            // One common mask includes faint halos but excludes blank paper.
            if (std::min({ref, a, b}) > 247)
                continue;
            ++count;
            oldError += std::abs(a - ref);
            denseError += std::abs(b - ref);
            if (std::abs(ref - ideal.at(x + 1, y)) + std::abs(ref - ideal.at(x, y + 1)) >= 48) {
                ++edges;
                oldEdge += std::abs(a - ref);
                denseEdge += std::abs(b - ref);
            }
        }
    assert(count > 1000 && edges > 400 && oldError && oldEdge);
    printf("  %-6s samples=%llu edges=%llu  ink MAE %.2f -> %.2f  edge MAE %.2f -> %.2f\n", name,
           (unsigned long long)count, (unsigned long long)edges, double(oldError) / count,
           double(denseError) / count, double(oldEdge) / edges, double(denseEdge) / edges);
    assert(denseError < oldError && denseEdge < oldEdge);
}
} // namespace
int main() {
    @autoreleasepool {
        setbuf(stdout, nullptr);
        Layout standard, retina, super;
        auto a = draw(1, standard), b = draw(2, retina), s = draw(4, super);
        assert(standard.advances.size() == 12 && standard.advances == retina.advances &&
               standard.advances == super.advances);
        verifyLayout(a, a);
        for (int w : {2560, 3840}) {
            int h = w * 9 / 16;
            auto old = resize(a, w, h), dense = resize(b, w, h), ideal = reference(s, w, h);
            verifyLayout(old, a);
            verifyLayout(dense, a);
            verifyLayout(ideal, a);
            printf("Synthetic %d x %d, 1080p upscale -> 2x raster, reference 4x area average\n", w, h);
            measure("text", text, old, dense, ideal);
            measure("icons", icons, old, dense, ideal);
            measure("lines", lines, old, dense, ideal);
        }
        puts("PASS 1920 x 1080 logical layout, 1584 x 840 window and 11-16 pt text unchanged");
    }
}
