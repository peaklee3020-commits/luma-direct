#pragma once
#include "stripe-pattern.hpp"
namespace stripeFixture {
// Ignore hard tile borders. Quantization and chroma resampling at a border
// are not evidence of a bad row pitch. Flag a frame only when more than
// 0.4 percent of its interior probes fail the generous pixel tolerance.
template <class Check> inline bool inspect(luma::Size dims, unsigned index, Check matches) {
    if (dims.w < 64 || dims.h < 64 || dims.w > 4096 || dims.h > 4096 || (dims.w | dims.h) & 1)
        return false;
    unsigned total = 0, wrong = 0;
    for (unsigned y = 4; y < dims.h; y += 3) {
        if (y % 48 < 4 || y % 48 >= 44)
            continue;
        for (unsigned x = 4 + (y % 11); x < dims.w; x += 17) {
            const auto offset = (x + index * 8) % 64;
            if (offset < 6 || offset > 57)
                continue;
            ++total;
            if (!matches(x, y, int(grey(x, y, index))))
                ++wrong;
        }
    }
    return total && uint64_t(wrong) * 250 <= total;
}
inline bool cleanNV12(const luma::Bytes& nv12, luma::Size dims, unsigned index) {
    const auto pixels = size_t(dims.w) * dims.h;
    if (nv12.size() != pixels + pixels / 2)
        return false;
    return inspect(dims, index, [&](unsigned x, unsigned y, int level) {
        auto pair = nv12.data() + pixels + (y / 2) * dims.w + (x & ~1u);
        return std::abs(nv12[y * dims.w + x] - level) <= 22 && std::abs(pair[0] - 128) <= 12 &&
               std::abs(pair[1] - 128) <= 12;
    });
}
inline bool cleanBGRA(const void* data, size_t pitch, luma::Size dims, unsigned index) {
    if (!data || pitch < size_t(dims.w) * 4 || pitch > 65536)
        return false;
    auto base = static_cast<const uint8_t*>(data);
    return inspect(dims, index, [&](unsigned x, unsigned y, int level) {
        auto p = base + pitch * y + x * 4;
        const int expected = ((level - 16) * 298 + 128) >> 8;
        return std::abs(p[1] - expected) <= 30 && std::abs(p[0] - p[1]) <= 22 && std::abs(p[2] - p[1]) <= 22;
    });
}
} // namespace stripeFixture
