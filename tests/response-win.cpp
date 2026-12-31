// Measure the sender and the receiver on the same monotonic clock. Hook
// the test build only, *after* real playback has submitted an RGB surface.
#include "../native/windows/platform.hpp"
#include "../native/windows/codec.hpp"
#include "quality-common.hpp"
#include <cassert>
#include <cmath>

namespace luma {
static std::atomic<Clock::rep> start;
static std::atomic<int> acknowledged{-1};
static std::vector<double> elapsed;
static std::vector<double> drawing;
static uint64_t transferBytes = 0, fullBytes = 0;
class MeasuredRenderer : public Renderer {
  public:
    using Renderer::Renderer;
    bool showStill(const LDMedia& f) {
        auto before = Clock::now();
        bool ok = Renderer::showStill(f);
        if (!ok || f.codec != LD_RGB)
            return ok;
        auto now = Clock::now();
        if (filtered()) {
            transferBytes += textureBytes();
            fullBytes += f.len;
            drawing.push_back(std::chrono::duration<double, std::milli>(now - before).count());
        }
        assert(f.width == quality::w && f.height == quality::h && f.len == size_t(f.width) * f.height * 4);
        uint32_t pixels[8];
        memcpy(pixels, f.data, sizeof pixels);
        assert((pixels[0] & 0xffffff00u) == 0xffa63000u);
        for (auto x : pixels)
            assert(x == pixels[0]);
        int value = pixels[0] & 255;
        auto prior = acknowledged.load();
        if (value == prior)
            return ok;
        assert(value == prior + 1);
        if (value) {
            auto sent = Clock::time_point(Clock::duration(start.load()));
            assert(now >= sent);
            elapsed.push_back(std::chrono::duration<double, std::milli>(now - sent).count());
        }
        acknowledged.store(value);
        return ok;
    }
};
} // namespace luma
// Compile the existing playback worker against a test-only renderer subclass.
#define Renderer MeasuredRenderer
#include "../native/windows/stream.cpp"
#undef Renderer
using namespace quality;
int main(int argc, char** argv) {
    assert(argc == 4);
    setbuf(stdout, nullptr);
    auto port = unsigned(atoi(argv[1])), count = unsigned(atoi(argv[3]));
    assert(count > 0 && count <= 100);
    const bool shaped = std::getenv("LUMA_RESPONSE_SHAPED");
    auto peer = "127.0.0.1:" + std::to_string(port + (shaped ? 2 : 0));
    auto cfg =
        config(LD_WINDOWS, test_canvas::profile, test_canvas::mbps, LD_AVC, LD_MAP | LD_ADAPTIVE | LD_SHARP);
    if (std::getenv("LUMA_DETAIL_TCP"))
        cfg.flags |= LD_TCP_ONLY;
    auto c = std::make_shared<Link>(ld_start(0, peer.c_str(), port + 1, argv[2], cfg));
    cfg = wait(c, LD_LIVE).config;
    assert(cfg.max_edge == w);
    c->smoothing = true;
    unsigned width = shaped ? 1716 : w, height = shaped ? 966 : h;
    if (auto view = std::getenv("LUMA_TEST_VIEW")) {
        assert(shaped);
        if (strcmp(view, "1234x694") == 0) {
            width = 1234;
            height = 694;
        } else if (strcmp(view, "1920x1080") == 0) {
            width = 1920;
            height = 1080;
        } else
            assert(false);
    }
    auto wnd = CreateWindowW(L"STATIC", L"Test viewer", WS_POPUP, 0, 0, width, height, nullptr, nullptr,
                             GetModuleHandleW(nullptr), nullptr);
    assert(wnd);
    std::atomic<bool> failed = false;
    std::thread render(playback, c, cfg, wnd, [&](std::string reason) {
        printf("Renderer error: %s\n", reason.c_str());
        failed = true;
    });
    bool progress = false;
    auto until = [&](int value, std::chrono::milliseconds timeout) {
        auto deadline = Clock::now() + timeout;
        while (acknowledged.load() < value && !failed && Clock::now() < deadline) {
            if (!value && !progress)
                progress = ld_stats(c->s).first_percent != 0;
            MSG msg;
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
                DispatchMessageW(&msg);
            Sleep(1);
        }
        assert(!failed && acknowledged.load() == value);
    };
    until(0, 8000ms);
    if (std::getenv("LUMA_DETAIL_BORDER"))
        assert(progress);
    Sleep(850);
    auto started = Clock::now();
    auto initial = c->presented.load() - c->generated.load();
    for (unsigned i = 1; i <= count; ++i) {
        c->input(LD_MOVE, 31000 + i, 21000);
        c->input(LD_BUTTON, 1, 1);
        Sleep(32);
        start.store(Clock::now().time_since_epoch().count());
        c->input(LD_BUTTON, 1, 0);
        until(int(i), 2500ms);
        Sleep(66 + (i * 17) % 50);
    }
    double duration = std::chrono::duration<double>(Clock::now() - started).count();
    auto served = c->presented.load() - c->generated.load() - initial;
    auto stats = ld_stats(c->s);
    printf("Windows real=%.2f fps generated=%u rtt=%u ms codec=%u filtered=%u\n", served / duration,
           c->generated.load(), stats.rtt_ms, c->codec.load(), unsigned(c->filtered.load()));
    if (shaped) {
        assert(stats.transport == (std::getenv("LUMA_DETAIL_TCP") ? 2u : 1u));
        if (std::getenv("LUMA_REQUIRE_SCALER"))
            assert(c->filtered.load());
    }
    c->cancel();
    render.join();
    DestroyWindow(wnd);
    if (shaped && std::getenv("LUMA_REQUIRE_SCALER")) {
        assert(drawing.size() >= count && transferBytes > 0 && transferBytes < fullBytes);
    }
    if (!drawing.empty()) {
        std::sort(drawing.begin(), drawing.end());
        printf(
            "DXGI %ux%u samples=%zu texture_bytes=%llu full_bytes=%llu show_ms_p50=%.3f show_ms_p95=%.3f\n",
            width, height, drawing.size(), (unsigned long long)transferBytes, (unsigned long long)fullBytes,
            drawing[drawing.size() / 2], drawing[(drawing.size() * 95 - 1) / 100]);
    }
    assert(elapsed.size() == count);
    std::sort(elapsed.begin(), elapsed.end());
    printf("Windows %dx%d release to RGB submission ms n=%u p50=%.2f p90=%.2f max=%.2f samples", w, h, count,
           (elapsed[(count - 1) / 2] + elapsed[count / 2]) / 2, elapsed[(count * 9 + 9) / 10 - 1],
           elapsed.back());
    for (double x : elapsed)
        printf(" %.2f", x);
    puts("");
}
