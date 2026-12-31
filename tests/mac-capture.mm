// No display, TCC, application event loop, network or hardware encoder.
#include "../native/mac/capture-pacing.hpp"
#include <atomic>
#include <cassert>
#include <cstdio>
#include <thread>

using namespace luma::screen;
using namespace std::chrono_literals;

// Simulate a display that produces a new frame on every refresh. A fake
// capture provider enforces a minimum interval between accepted changes.
static void sequence(double hz, unsigned target, unsigned expected, double reported = -1) {
    auto minimum = sampleInterval(target, reported < 0 ? hz : reported);
    Cadence cadence(target, true);
    Time source = Time{} - 1s, wake = Time::max();
    int latest = -1, previous = -1;
    unsigned sent = 0;
    auto send = [&](Time t) {
        assert(latest > previous && cadence.due(t) <= t);
        previous = latest;
        cadence.sent(t, Action::Fresh);
        wake = Time::max();
        ++sent;
    };
    constexpr int jitterUs[] = {0, -1050, 1050, 860, -790, 425, -510};
    for (int i = 0;; ++i) {
        auto now = Time{} + std::chrono::nanoseconds(llround(i * 1e9 / hz)) +
                   std::chrono::microseconds(jitterUs[i % 7]);
        if (now >= Time{} + 10s)
            break;
        if (wake < now)
            send(wake);
        if (now - source < minimum)
            continue;
        source = now;
        latest = i;
        wake = cadence.due(now);
        if (wake <= now)
            send(now);
    }
    if (wake != Time::max())
        send(wake);
    printf("%.2f Hz -> %u FPS, 10s synthetic changes: %u, last=%d/%d\n", hz, target, sent, previous, latest);
    assert(previous == latest);
    assert(sent + 1 >= expected * 10 && sent <= expected * 10 + 2);
}

static void tailAndRepair() {
    Cadence pace(60, true);
    Time now{};
    pace.sent(now, Action::Fresh);
    // Final change arrives just after the last submission. There are no
    // more frames to trigger the retry after the encoder and network recover.
    auto wake = pace.due(now + 1ms);
    assert(wake > now + 15ms && wake < now + 19ms);
    for (unsigned i = 0; i < 40; ++i) {
        auto retry = pace.blocked(wake);
        assert(retry >= wake + 1ms && retry <= wake + 8ms);
        assert(pace.due(wake + 500us) == retry);
        wake = retry;
    }
    assert(pace.due(wake) == wake);
    pace.sent(wake, Action::Fresh);
    assert(pace.due(wake + 1ms) >= wake + 15ms);
    auto action = [&](auto elapsed) { return pace.action(wake + elapsed, false, false); };
    assert(action(90ms) == Action::Idle && action(160ms) == Action::Refine);
    pace.sent(wake + 160ms, Action::Refine);
    assert(action(320ms) == Action::Refine);
    pace.sent(wake + 320ms, Action::Refine);
    assert(action(470ms) == Action::Still);
    pace.stillSent();
    assert(action(1h) == Action::Idle);
    // A decoder reset after a previously sharp static desktop needs a new
    // keyframe and a fresh exact-colour repair even if the desktop is idle.
    assert(pace.action(wake + 1h, false, true) == Action::Key);
    pace.sent(wake + 1h, Action::Key);
    assert(action(1h + 200ms) == Action::Refine);
    pace.sent(wake + 1h + 200ms, Action::Refine, true);
    assert(action(2h) == Action::Idle);
    assert(pace.action(wake + 2h, true, false) == Action::Fresh);
    assert(pace.action(wake + 2h, true, true) == Action::Key);
}

static void webRepair() {
    const Time start{};
    Cadence web(60, true, true);
    web.sent(start, Action::Fresh);
    assert(web.action(start + 99ms, false, false) == Action::Idle);
    assert(web.action(start + 130ms, true, false) == Action::Fresh);
    assert(web.action(start + 130ms, false, true) == Action::Key);
    assert(web.action(start + 130ms, false, false) == Action::Still);
    web.stillSent();
    assert(web.action(start + 3s, false, false) == Action::Idle);
    web.sent(start + 4s, Action::Key);
    assert(web.action(start + 4200ms, false, false) == Action::Still);
    Cadence video(60, false, true);
    video.sent(start, Action::Fresh);
    assert(video.action(start + 200ms, false, false) == Action::Refine);
}

static void droppedTail() {
    Cadence pace(120, true);
    Time now{};
    pace.sent(now, Action::Fresh);
    for (unsigned n = 0; n < 3; ++n) {
        assert(pace.action(now + 90ms, false, false, true) == Action::Idle);
        now += 100ms;
        assert(pace.action(now, false, false, true) == Action::RetryKey);
        pace.sent(now, Action::RetryKey);
    }
    now += 100ms;
    assert(pace.action(now, false, false, true) == Action::Failed);
    assert(pace.action(now, true, false, true) == Action::Fresh);
    pace.sent(now, Action::Fresh);
    assert(pace.action(now + 100ms, false, false, true) == Action::RetryKey);
    assert(pace.action(now + 100ms, false, false) == Action::Idle);
    assert(pace.stalled(now + 4s));
}

static std::atomic<int> alive = 0;
static Pixel pixel() {
    CVPixelBufferRef ref = nullptr;
    auto bytes = new uint8_t[16 * 16 * 4]{};
    auto release = [](void*, const void* data) {
        --alive;
        delete[] static_cast<const uint8_t*>(data);
    };
    assert(CVPixelBufferCreateWithBytes(nullptr, 16, 16, kCVPixelFormatType_32BGRA, bytes, 64, release,
                                        nullptr, nullptr, &ref) == kCVReturnSuccess);
    ++alive;
    return Pixel(ref);
}

static void completionWake() {
    Latest latest;
    Cadence pace(60, false, true);
    auto start = Time{};
    pace.sent(start, Action::Fresh);
    assert(!latest.requestWake());
    assert(latest.publish(pixel().get()).notify);
    // A completion while the capture wake is queued must not enqueue again.
    assert(!latest.requestWake() && latest.beginWake());
    auto due = pace.due(start + 1ms);
    assert(due >= start + 15ms);
    // No more screen updates arrive. A slot becomes free just 100 us into
    // the wait. It should not acquire the network's 2-8 ms backoff.
    auto ready = due + 100us;
    assert(latest.requestWake() && latest.beginWake() && pace.due(ready) == ready);
    auto retry = pace.blocked(ready);
    assert(retry == ready + 2ms);
    assert(latest.requestWake() && latest.beginWake());
    assert(pace.due(ready + 250us) == retry);

    // A replacement arriving at the same time as a completion must win
    // ownership regardless of which one schedules the wake.
    CVPixelBufferRef last = nullptr;
    for (int i = 0; i < 64; ++i) {
        auto newest = pixel();
        last = newest.get();
        bool completion = false;
        std::thread finishing([&] { completion = latest.requestWake(); });
        auto post = latest.publish(newest.get());
        finishing.join();
        assert(post.accepted && post.replaced && post.notify != completion);
        assert(latest.beginWake() && latest.pending() && alive == 1);
    }
    auto frame = latest.take();
    assert(frame.fresh && frame.pixel.get() == last && !latest.requestWake());
    pace.sent(retry, Action::Fresh);
    // Ordinary jitter preserves the original 60 Hz phase.
    auto next = pace.due(retry + 1ms);
    assert(next >= start + 33ms && next < start + 35ms);
    assert(latest.publish(pixel().get()).notify);
    latest.close();
    assert(!latest.requestWake() && !latest.beginWake());
    frame.pixel.reset();
    assert(!alive);
}

static void ownership() {
    Latest latest;
    auto first = pixel();
    auto published = latest.publish(first.get());
    assert(published.notify && !published.replaced);
    first.reset();
    assert(latest.beginWake() && latest.pending());
    auto held = latest.take();
    assert(held.pixel && held.fresh && !latest.pending());
    // The consumer is busy with the first frame throughout this burst.
    std::thread producer([&] {
        for (int n = 0; n < 256; ++n) {
            auto r = latest.publish(pixel().get());
            assert(r.notify == (n == 0) && r.replaced == (n > 0));
            assert(alive == 2);
        }
    });
    producer.join();
    assert(latest.beginWake());
    auto final = pixel();
    auto r = latest.publish(final.get());
    assert(r.notify && r.replaced);
    auto frame = latest.take();
    assert(frame.fresh && frame.pixel.get() == final.get() && !latest.beginWake());
    assert(!latest.take().fresh);
    final.reset();
    latest.close();
    assert(alive == 2 && !latest.pending() && !latest.take().pixel);
    assert(!latest.publish(pixel().get()).accepted);
    frame.pixel.reset();
    held.pixel.reset();
    assert(!alive);
}
int main() {
    assert(sampleInterval(60, 120) > 12ms && sampleInterval(60, 120) < 16ms);
    assert(sampleInterval(60, 0) > 12ms);
    assert(sampleInterval(120, 120) == 0ns);
    sequence(120, 60, 60);
    sequence(119.88, 60, 60);
    sequence(120, 60, 60, 0);
    sequence(60, 60, 60);
    sequence(59.94, 60, 60);
    sequence(120, 120, 120);
    sequence(144, 60, 60);
    sequence(90, 60, 60);
    sequence(30, 120, 30);
    sequence(240, 30, 30);
    sequence(240, 120, 120);
    tailAndRepair();
    webRepair();
    droppedTail();
    completionWake();
    ownership();
    puts("PASS latest-only capture, coalesced completion, pacing, network backoff, static repair, shutdown");
}
