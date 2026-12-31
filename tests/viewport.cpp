// Exercise integer pixel alignment, clipping and remote input coordinates.
#include "../native/shared/viewport.hpp"
#include <cstdio>
using namespace luma;
int main() {
    Viewport screen;
    auto small = screen.bounds(1280, 800, 1920, 1080);
    assert(small.y == 40 && small.w == 1280 && small.h == 720);
    screen.toggle();
    assert(screen.nativePixels);
    auto cropped = screen.bounds(1280, 800, 1920, 1080);
    assert(cropped.x == -320 && cropped.y == -140 && cropped.w == 1920 && cropped.h == 1080);
    int x = -1, y = -1;
    assert(translate(cropped, 640, 400, false, x, y));
    assert(std::abs(x - 32768) < 32 && std::abs(y - 32768) < 34);
    assert(!screen.pan(640, 400, 1280, 800, 1920, 1080));
    assert(screen.pan(0, 0, 1280, 800, 1920, 1080));
    auto top = screen.bounds(1280, 800, 1920, 1080);
    assert(top.x == 0 && top.y == 0 && translate(top, 0, 0, false, x, y) && x == 0 && y == 0);
    assert(screen.pan(1279, 799, 1280, 800, 1920, 1080));
    auto bottom = screen.bounds(1280, 800, 1920, 1080);
    assert(translate(bottom, 1279, 799, false, x, y) && x == 65535 && y == 65535);
    assert(!screen.pan(200, 200, 2560, 1440, 1920, 1080));
    auto center = screen.bounds(2560, 1440, 1920, 1080);
    assert(center.x == 320 && center.y == 180 && center.w == 1920 && center.h == 1080);
    auto retina = screen.bounds(1335.5, 720, 1920, 1080, 2);
    assert(retina.w == 960 && retina.h == 540 && std::floor(retina.x * 2) == retina.x * 2);
    screen.toggle();
    assert(!screen.pan(0, 0, 1280, 800, 1920, 1080));
    screen.toggle();
    assert(screen.bounds(1280, 800, 1920, 1080).x == -320);
    for (double scale : {1., 1.25, 1.5, 2.}) {
        for (int edge = 450; edge < 5000; edge += 17) {
            for (double a : {0., 0.25, 0.5, 0.75, 1.}) {
                screen.pan(edge * a, 480 * a, edge, 480, 3840, 2160, scale);
                auto r = screen.bounds(edge, 480, 3840, 2160, scale);
                assert(std::abs(r.w * scale - 3840) < 1e-7 && std::abs(r.h * scale - 2160) < 1e-7);
                assert(std::abs(r.x * scale - round(r.x * scale)) < 1e-7 &&
                       std::abs(r.y * scale - round(r.y * scale)) < 1e-7);
                if (edge * scale < 3840)
                    assert(r.x <= 0 && r.x + r.w > edge - 1);
            }
        }
    }
    puts("PASS fit and 1:1 at 100/125/150/200% DPI, viewport clipping and both pointer extremes");
}
