#pragma once
#include "../native/shared/common.hpp"
#include "quality-size.hpp"
#include <fstream>
#include <thread>
#include <cstdio>
namespace quality {
using namespace luma;
using namespace std::chrono_literals;
constexpr int w = test_canvas::width, h = test_canvas::height, count = 180;
using Pixels = std::vector<uint32_t>;
inline void write(const char* name, const uint32_t* p) {
    std::ofstream file(name, std::ios::binary);
    assert(file.write((const char*)p, w * h * 4));
}
inline Pixels read(const char* name) {
    Pixels data(w * h);
    std::ifstream file(name, std::ios::binary);
    assert(file.read((char*)data.data(), w * h * 4));
    return data;
}
constexpr int px(int points) {
#ifdef LUMA_TEST_DENSITY
    return int((int64_t(points) * w + 960) / 1920);
#else
    return points;
#endif
}
// A busy, fixed border outside a scrolling pane. Deliberately breaks
// full-row reuse and exercises incremental opening progress.
inline void border(Pixels& page) {
    uint32_t state = 852;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            if (x >= px(36) && y < h - px(38))
                continue;
            state = state * 1664525u + 1013904223u;
            page[y * w + x] = 0xff000000u | (state >> 8);
        }
    }
}
inline void draw(Pixels& p, const Pixels& src, int i) {
    // A small status region, a scrolling code editor with narrow sidebars,
    // reversed direction, a pause for typing and another scrolling period.
    int displacement = i < 50 ? i * 6 : i < 92 ? 300 - (i - 50) * 5 : i < 125 ? 90 : 90 + (i - 125) * 9;
    displacement = px(displacement);
    int start = px(22), end = h - px(50);
    for (int y = start; y < end; ++y) {
        int sy = (y - start + displacement) % (end - start) + start;
        memcpy(p.data() + y * w + px(188), src.data() + sy * w + px(188), px(1370) * 4);
    }
    for (int y = px(682); y < px(709); ++y) {
        auto caret = p.data() + y * w + px(1350);
        std::fill(caret, caret + px(100), 0xff161616);
        caret[px(i % 100)] = 0xff2fe3be;
    }
}
inline LDEvent wait(Connection c, unsigned kind) {
    auto end = Clock::now() + 12s;
    while (Clock::now() < end) {
        LDEvent e{};
        if (ld_poll(c->s, &e)) {
            if (e.kind == kind)
                return e;
            if (e.kind == LD_END) {
                fprintf(stderr, "unexpected end %s\n", e.text);
                abort();
            }
        }
        std::this_thread::sleep_for(2ms);
    }
    fprintf(stderr, "timeout waiting for event %u\n", kind);
    abort();
}
} // namespace quality
