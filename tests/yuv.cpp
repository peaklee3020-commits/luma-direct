#include "../native/windows/yuv.hpp"
#include <cassert>
#include <chrono>
#include <cstdio>
#include <vector>

using namespace luma::color;
int main() {
    uint32_t random = 43219;
    for (unsigned w : {2, 6, 8, 10, 14, 16, 18, 640, 854, 1920, 2560, 3840}) {
        const unsigned h = w < 1920 ? 38 : 1080;
        const size_t stride = w + 14;
        std::vector<uint8_t> data(stride * (h + h / 2) + 3);
        for (auto& component : data) {
            random = random * 1664525u + 1013904223u;
            component = uint8_t(random >> 24);
        }
        auto y = data.data() + 3, uv = y + stride * h;
        std::vector<uint32_t> out(size_t(w) * h + 2, 0xfeedfeed);
        convert(y, uv, stride, out.data() + 1, w, h);
        assert(out.front() == 0xfeedfeed && out.back() == 0xfeedfeed);
        for (unsigned j = 0; j < h; j++)
            for (unsigned i = 0; i < w; i++)
                assert(out[1 + j * w + i] == pixel(y[j * stride + i], uv + (j / 2) * stride + (i & ~1u)));
        if (w == 1920) {
            auto now = std::chrono::steady_clock::now();
            for (unsigned i = 0; i < 80; i++) {
                y[0] = uint8_t(i);
                convert(y, uv, stride, out.data() + 1, w, h);
            }
            auto ms =
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - now).count() /
                80;
            assert(out[1] == pixel(y[0], uv));
            printf("1920x1080 NV12 -> BGRX %.2f ms\n", ms);
        }
    }
    puts("PASS BT.709 matches scalar for padded inputs, tails, extreme colors and unaligned data");
}
