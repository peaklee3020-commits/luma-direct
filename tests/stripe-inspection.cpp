#include "stripe-inspection.hpp"
#include <cstdio>
using namespace stripeFixture;
int main() {
    for (auto v : sizes) {
        const auto n = size_t(v.w) * v.h;
        const unsigned pitch = (v.w * 4 + 255) & ~255u;
        luma::Bytes nv12(n * 3 / 2, 128), bgra(pitch * v.h, 0xfb);
        for (unsigned y = 0; y < v.h; ++y) {
            for (unsigned x = 0; x < v.w; ++x) {
                unsigned value = grey(x, y, 5);
                nv12[y * v.w + x] = uint8_t(value);
                auto p = bgra.data() + y * pitch + x * 4;
                p[0] = p[1] = p[2] = uint8_t(((value - 16) * 298 + 128) >> 8);
            }
        }
        assert(cleanNV12(nv12, v, 5));
        assert(cleanBGRA(bgra.data(), pitch, v, 5));
        assert(!cleanBGRA(bgra.data(), v.w * 4 - 1, v, 5));
        assert(!cleanNV12(nv12, v, 3)); // shift the moving pattern
        for (unsigned y = 0; y < v.h; ++y)
            for (unsigned x = 0; x < v.w; ++x)
                if (x % 16 < 4)
                    bgra[y * pitch + x * 4 + 1] = 0;
        assert(!cleanBGRA(bgra.data(), pitch, v, 5));
        memset(nv12.data() + n, 0xf0, v.w * 8);
        assert(!cleanNV12(nv12, v, 5));
        nv12.pop_back();
        assert(!cleanNV12(nv12, v, 5));
    }
    puts("PASS detector separates valid rows, shifted luma, incorrect UV plane, colored columns and short "
         "buffers");
}
