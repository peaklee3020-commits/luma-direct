// Use the real Windows playback loop and a private hidden HWND. No clipboard,
// input injection or desktop capture. Simulated clicks stay inside the fixture.
#include "../native/windows/platform.hpp"
#include "sustain-transport.hpp"
using namespace quality;

// Sample the real renderer counters on the message loop. Intervals are
// observed at its ~5 ms cadence. Never count predicted frames as new media.
struct Delivery {
    Clock::time_point start = Clock::now(), last = start;
    unsigned frames = 0, baseline = 0, peak = 0;
    std::vector<unsigned> intervals;

    void sample(const Link& c) {
        auto shown = c.presented.load(), generated = c.generated.load();
        auto actual = shown - std::min(shown, generated);
        if (actual <= frames)
            return;
        assert(c.width == w && c.height == h);
        auto now = Clock::now();
        auto gap = unsigned(std::chrono::duration_cast<std::chrono::milliseconds>(now - last).count());
        peak = std::max(peak, gap);
        intervals.push_back(gap);
        last = now;
        frames = actual;
    }

    void finish(unsigned route) {
        auto now = Clock::now();
        double seconds = std::chrono::duration<double>(now - start).count();
        auto tail = unsigned(std::chrono::duration_cast<std::chrono::milliseconds>(now - last).count());
        auto delivered = frames - baseline;
        std::sort(intervals.begin(), intervals.end());
        unsigned p95 = intervals.empty() ? 0 : intervals[(intervals.size() - 1) * 95 / 100];
        printf("viewer %s %.3f s real=%u %.1f FPS gap p95=%u max=%u ms\n", route == 4 ? "TCP" : "UDP",
               seconds, delivered, delivered / seconds, p95, std::max(peak, tail));
        if (route == 4) {
            assert(seconds > 1 && delivered > seconds * 10);
            assert(std::max(peak, tail) < 1500);
        }
        start = now;
        baseline = frames;
        peak = 0;
        intervals.clear();
    }
};

int main(int argc, char** argv) {
    const auto mode = sustain::mode(argc, argv);
    const bool routed = mode == sustain::Mode::routed;
    setbuf(stdout, nullptr);
    unsigned port = atoi(argv[1]);
    auto peer = "127.0.0.1:" + std::to_string(port + 2);
    const auto duration = unsigned(atoi(argv[3])), outages = unsigned(atoi(argv[4]));
    auto cfg =
        config(LD_WINDOWS, test_canvas::profile, test_canvas::mbps, LD_AVC, LD_MAP | LD_SHARP | LD_ADAPTIVE);
    auto c = sustain::open(mode, false, peer.c_str(), port + 1, argv[2], cfg);
    cfg = wait(c, LD_LIVE).config;
    assert(cfg.max_edge == w);
    c->smoothing = true;
    auto wnd = CreateWindowW(L"STATIC", L"Private viewer", WS_POPUP, 0, 0, w, h, nullptr, nullptr,
                             GetModuleHandleW(nullptr), nullptr);
    assert(wnd);
    std::atomic<bool> failed = false;
    std::thread render(playback, c, cfg, wnd, [&](std::string error) {
        printf("playback error: %s\n", error.c_str());
        failed = true;
    });
    auto deadline = Clock::now() + std::chrono::seconds(duration + 12);
    unsigned pauses = 0, returns = 0;
    sustain::Routes routes;
    Delivery delivery;
    unsigned receipts = 0;
    const bool expire = std::getenv("LUMA_SUSTAIN_EXPIRE") != nullptr;
    Clock::time_point gestureAt{};
    bool pending = false;
    bool finished = false;
    while (Clock::now() < deadline && !finished && !failed) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
            DispatchMessageW(&msg);
        LDEvent e{};
        while (ld_poll(c->s, &e)) {
            if (routed)
                assert(e.kind != LD_LIVE && e.kind != LD_RECONNECTING && e.kind != LD_RESUMED);
            if (e.kind == LD_RECONNECTING) {
                ++pauses;
                auto s = ld_stats(c->s);
                printf("viewer paused (silence %u ms)\n", s.silence_ms);
                // The earlier outage detector may now signal long before
                // the last two seconds of the blackout. Test a fresh click
                // near its end and a stale click in an independent run.
                assert(!pending);
                pending = true;
                const unsigned delay = expire || s.silence_ms >= 3700 ? 0 : 3700 - s.silence_ms;
                gestureAt = Clock::now() + std::chrono::milliseconds(delay);
            }
            if (e.kind == LD_RESUMED) {
                ++returns;
                auto s = ld_stats(c->s);
                printf("viewer returned replayed=%u expired=%u attempts=%u\n", s.replayed, s.expired,
                       s.attempt);
                assert(!pending);
                assert(s.replayed == (expire ? 1u : 3u) && s.expired == (expire ? 2u : 0u));
            }
            if (e.kind == LD_END)
                finished = true;
        }
        if (routed && !finished) {
            delivery.sample(*c);
            const auto previous = routes.current;
            if (routes.observe(ld_stats(c->s))) {
                delivery.finish(previous);
                assert(routes.changes <= outages * 2 && receipts + 1 == routes.changes);
                const int key = 4 + receipts;
                c->input(LD_RAW_KEY, key, 1);
                c->input(LD_RAW_KEY, key, 0);
                c->input(LD_BUTTON, 1, 1);
                c->input(LD_BUTTON, 1, 0);
            }
            LDCopy echo{};
            while (ld_copy_read(c->s, &echo)) {
                assert(receipts < routes.changes && echo.kind == LD_TEXT && echo.len == 1);
                assert(echo.data[0] == 'A' + receipts);
                ++receipts;
                ld_copy_result(c->s, echo.serial, 1);
                ld_copy_free(&echo);
            }
        }
        if (pending && Clock::now() >= gestureAt) {
            assert(ld_stats(c->s).recovering);
            c->input(LD_MOVE, 100, 250);
            c->input(LD_BUTTON, 1, 1);
            c->input(LD_BUTTON, 1, 0);
            pending = false;
        }
        Sleep(5);
    }
    c->cancel();
    render.join();
    DestroyWindow(wnd);
    printf("Windows finished=%d reconnects=%u/%u decoded=%u submitted=%u generated=%u\n", finished, returns,
           pauses, c->decoded.load(), c->presented.load(), c->generated.load());
    assert(c->generated > 0 && c->generated < c->presented / 10);
    const unsigned reconnects = routed ? 0u : outages;
    assert(finished && !failed && returns == reconnects && pauses == reconnects &&
           c->presented > duration * 10);
    if (routed) {
        delivery.finish(routes.current);
        printf("viewer verified %u ordered key/click round trips\n", receipts);
        assert(routes.current == 0 && routes.changes == outages * 2 && receipts == routes.changes);
    }
}
