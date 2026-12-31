#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#ifdef __SSE2__
#include <emmintrin.h>
#endif

namespace luma::color {
// Limited range BT.709. GDI expects BGRX, with one UV pair per 2 x 2 block.
// Keep the scalar path for the right edge and targets without SSE2.
inline uint32_t pixel(uint8_t luma, const uint8_t* pair) {
    const int y = 298 * (int(luma) - 16);
    const int u = pair[0] - 128, v = pair[1] - 128;
    auto clip = [](int x) { return uint32_t(std::clamp((x + 128) >> 8, 0, 255)); };
    return clip(y + 541 * u) | (clip(y - 55 * u - 136 * v) << 8) | (clip(y + 459 * v) << 16);
}
inline void convert(const uint8_t* y, const uint8_t* uv, size_t stride, uint32_t* dst, unsigned width,
                    unsigned height) {
#ifdef __SSE2__
    const __m128i zero = _mm_setzero_si128(), bias = _mm_set1_epi16(128);
    const __m128i luma = _mm_setr_epi16(298, 1, 298, 1, 298, 1, 298, 1);
    const __m128i b = _mm_setr_epi16(541, 0, 541, 0, 541, 0, 541, 0);
    const __m128i g = _mm_setr_epi16(-55, -136, -55, -136, -55, -136, -55, -136);
    const __m128i r = _mm_setr_epi16(0, 459, 0, 459, 0, 459, 0, 459);
    auto wide = [&](const uint8_t* p) {
        return _mm_unpacklo_epi8(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(p)), zero);
    };
#endif
    for (unsigned j = 0; j < height; j += 2) {
        unsigned x = 0;
#ifdef __SSE2__
        for (; x + 8 <= width; x += 8) {
            const auto chroma = _mm_sub_epi16(wide(uv + x), bias);
            // The products exceed signed 16-bit range. Accumulate in 32 bits
            // before rounding, shifting and unsigned saturation.
            const auto blue = _mm_madd_epi16(chroma, b);
            const auto green = _mm_madd_epi16(chroma, g);
            const auto red = _mm_madd_epi16(chroma, r);
            auto row = [&](const uint8_t* src, uint32_t* out) {
                const auto value = _mm_sub_epi16(wide(src), _mm_set1_epi16(16));
                const auto lo = _mm_madd_epi16(_mm_unpacklo_epi16(value, bias), luma);
                const auto hi = _mm_madd_epi16(_mm_unpackhi_epi16(value, bias), luma);
                auto channel = [&](const __m128i c) {
                    const auto a = _mm_srai_epi32(_mm_add_epi32(lo, _mm_unpacklo_epi32(c, c)), 8);
                    const auto z = _mm_srai_epi32(_mm_add_epi32(hi, _mm_unpackhi_epi32(c, c)), 8);
                    return _mm_packus_epi16(_mm_packs_epi32(a, z), zero);
                };
                const auto bg = _mm_unpacklo_epi8(channel(blue), channel(green));
                const auto rx = _mm_unpacklo_epi8(channel(red), zero);
                _mm_storeu_si128(reinterpret_cast<__m128i*>(out), _mm_unpacklo_epi16(bg, rx));
                _mm_storeu_si128(reinterpret_cast<__m128i*>(out + 4), _mm_unpackhi_epi16(bg, rx));
            };
            row(y + x, dst + x);
            row(y + stride + x, dst + width + x);
        }
#endif
        for (; x < width; ++x) {
            auto pair = uv + (x & ~1u);
            dst[x] = pixel(y[x], pair);
            dst[width + x] = pixel(y[stride + x], pair);
        }
        if (j + 2 < height) {
            y += 2 * stride;
            uv += stride;
            dst += 2 * width;
        }
    }
}
} // namespace luma::color
