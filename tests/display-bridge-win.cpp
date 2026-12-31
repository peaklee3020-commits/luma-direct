// Production playback, decoder, NV12 conversion and GDI paint. Disable
// desktop adapter discovery and redirect only the final blit to a memory DC.
#include "../native/windows/gpu.hpp"
#include "../native/windows/display-win.hpp"
#include "../native/shared/keyboard.hpp"
#include "display-bridge.hpp"
namespace bridge {
struct Checks {
    std::atomic<unsigned> frames{0}, marker{0}, error{0};
};
static std::array<Checks, route.size()> seen;
static std::atomic<unsigned> waiting = 0;
static Pair* pair;

// The offscreen DIB is the only bitmap whose pixels this test can read.
struct Output {
    HDC dc = CreateCompatibleDC(nullptr);
    HBITMAP bitmap{};
    HGDIOBJ previous{};
    void* bits{};
    int width{}, height{};
    ~Output() {
        clear();
        DeleteDC(dc);
    }
    void clear() {
        if (bitmap) {
            SelectObject(dc, previous);
            DeleteObject(bitmap);
            bitmap = nullptr;
        }
    }
    void resize(int w, int h, const BITMAPINFO* info) {
        if (width == w && height == h)
            return;
        clear();
        width = w;
        height = h;
        bitmap = CreateDIBSection(dc, info, DIB_RGB_COLORS, &bits, nullptr, 0);
        assert(dc && bitmap && bits);
        previous = SelectObject(dc, bitmap);
        assert(previous && previous != HGDI_ERROR);
    }
};
static unsigned difference(unsigned pixel, YUV src) {
    // Independent BT.709 limited-range reference. Leave room for the actual
    // lossy H.264 round trip and integer rounding in the SSE conversion.
    const auto y = 1.164 * (src.y - 16), u = src.u - 128., v = src.v - 128.;
    auto delta = [](unsigned value, double expected) {
        return unsigned(abs(int(value & 255) - std::clamp(int(std::lround(expected)), 0, 255)));
    };
    return std::max({delta(pixel, y + 2.112 * u), delta(pixel >> 8, y - .213 * u - .533 * v),
                     delta(pixel >> 16, y + 1.793 * v)});
}
static int inspect(HDC, int, int, int, int, int sx, int sy, int w, int h, const void* rgb,
                   const BITMAPINFO* info, UINT mode, DWORD op) {
    auto s = pair->link->s;
    const auto rev = ld_display_revision(s);
    if (!rev && pair->edge == 3840 && w == 960 && h == 540) {
        assert(info->bmiHeader.biWidth == 960 && info->bmiHeader.biHeight == -540);
        ++waiting;
        return h;
    }
    assert(rev && rev <= route.size());
    const auto step = rev - 1;
    const auto size = dimensions(pair->edge, step);
    const auto header = info->bmiHeader;
    assert(unsigned(w) == size.w && unsigned(h) == size.h && header.biWidth == w && header.biHeight == -h &&
           header.biBitCount == 32);
    static thread_local Output out;
    out.resize(w, h, info);
    int result = StretchDIBits(out.dc, 0, 0, w, h, sx, sy, w, h, rgb, info, mode, op);
    assert(result == h);
    GdiFlush();
    auto pixels = static_cast<const uint32_t*>(out.bits);
    auto& checks = seen[step];
    unsigned error = 0;
    for (int j = 1; j < 16; j += 2) {
        for (int i = 1; i < 24; i += 2) {
            int x = w * i / 24, y = h * j / 16;
            if (x < 128 && y < 128)
                continue;
            auto expected = tile(step, x >= w / 2, y >= h / 2);
            auto pixel = pixels[x + y * w];
            unsigned delta = difference(pixel, expected);
            if (delta > 18) {
                fprintf(stderr, "Bad frame: rev=%u x=%d y=%d rgb=%06x max delta=%u\n", rev, x, y,
                        pixel & 0xffffffu, delta);
                abort();
            }
            error = std::max(error, delta);
        }
    }
    auto level = pixels[48 * w + 48] & 255;
    assert(level < 70 || level > 190);
    checks.marker |= level > 128 ? 2u : 1u;
    checks.error = std::max(checks.error.load(), error);
    ++checks.frames;
    return result;
}
} // namespace bridge

#define CreateDXGIFactory1(...) E_NOTIMPL
#define StretchDIBits bridge::inspect
#include "../native/windows/gpu.cpp"
#undef StretchDIBits
#undef CreateDXGIFactory1

int main(int argc, char** argv) {
    using namespace bridge;
    Pair session(argc, argv);
    pair = &session;
    auto c = session.link;
    auto s = c->s;
    HWND wnd = CreateWindowW(L"STATIC", L"Memory output", WS_POPUP, 0, 0, 320, 180, nullptr, nullptr,
                             GetModuleHandleW(nullptr), nullptr);
    assert(wnd && !IsWindowVisible(wnd));
    std::thread render(playback, c, session.cfg, wnd, [](std::string error) {
        fprintf(stderr, "Playback failed: %s\n", error.c_str());
        abort();
    });
    assert(!ld_select_display(s, 0));
    if (session.edge == 3840 && std::string(argv[2]) == "quic") {
        auto begin = Clock::now();
        while (Clock::now() - begin < 19s) {
            MSG msg;
            while (PeekMessageW(&msg, wnd, 0, 0, PM_REMOVE))
                DispatchMessageW(&msg);
            if (Clock::now() - begin > 8s)
                assert(waiting && c->width == 960 && c->height == 540 && !c->stop);
            Sleep(8);
        }
        puts("PASS Windows decoded waiting picture before display selection and beyond first-frame timeout");
    }
    for (unsigned step = 0; step < route.size(); ++step) {
        auto start = Clock::now();
        auto& checks = seen[step];
        while (checks.frames < 4 || checks.marker != 3 || c->displayedSource != route[step]) {
            MSG msg;
            while (PeekMessageW(&msg, wnd, 0, 0, PM_REMOVE))
                DispatchMessageW(&msg);
            if (Clock::now() > start + 14s) {
                fprintf(stderr,
                        "Viewer timeout on step %u, active=%u pending=%u displayed=%u "
                        "revision=%u decoded=%u stage frames=%u marker=%u\n",
                        step, ld_displays(s).active, ld_displays(s).pending, c->displayedSource.load(),
                        ld_display_revision(s), c->decoded.load(), checks.frames.load(),
                        checks.marker.load());
                abort();
            }
            Sleep(2);
        }
        const auto screens = ld_displays(s);
        const auto expected = directory(session.edge, step);
        auto size = dimensions(session.edge, step);
        assert(!memcmp(&screens, &expected, sizeof(expected)) && ld_display_revision(s) == step + 1);
        assert(c->width == size.w && c->height == size.h && c->codec == LD_AVC);
        assert(!c->videoFallbacks && !c->skippedVideo && !c->generated);
        printf("Windows revision=%u id=%u %ux%u verified=%u max RGB error=%u decoder=%s\n", step + 1,
               route[step], size.w, size.h, checks.frames.load(), checks.error.load(),
               c->path == VideoPath::OpenH264 ? "OpenH264" : "Media Foundation");
        if (step + 1 < route.size()) {
            // Minimize on the last transition, then restore after several
            // real decoded frames. The viewer may retain one new sample,
            // but must never repaint the previous desktop on restore.
            const bool park = step + 2 == route.size();
            if (park)
                c->presentationPaused = true;
            c->input(LD_RESET);
            assert(ld_select_display(s, route[step + 1]));
            if (park) {
                auto deadline = Clock::now() + 6s;
                while (ld_display_revision(s) != step + 2) {
                    assert(Clock::now() < deadline);
                    Sleep(2);
                }
                const auto target = c->decoded.load() + 2;
                while (c->decoded < target) {
                    assert(Clock::now() < deadline);
                    Sleep(2);
                }
                assert(c->displayedSource == 0 && !seen[step + 1].frames);
                c->presentationPaused = false;
                c->redraw = true;
            }
        }
    }
    // Feed synthetic Windows scan codes through the viewer's real routing.
    // A repeat from a key held on the previous screen must be discarded.
    bool pressed[232]{};
    routeViewerKey(c, pressed, 'B', 0x40300001, true);
    routeViewerKey(c, pressed, 'B', 0xc0300001, false);
    routeViewerKey(c, pressed, VK_CONTROL, 0x001d0001, true);
    routeViewerKey(c, pressed, VK_SPACE, 0x00390001, true);
    routeViewerKey(c, pressed, VK_SPACE, 0xc0390001, false);
    routeViewerKey(c, pressed, VK_CONTROL, 0xc01d0001, false);
    waitFor(s, LD_END);
    c->cancel();
    render.join();
    DestroyWindow(wnd);
    printf("PASS Windows %s edge=%u decoded=%u presented=%u, all four display epochs correct\n", argv[2],
           session.edge, c->decoded.load(), c->presented.load());
    return 0;
}
