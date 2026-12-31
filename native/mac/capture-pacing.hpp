#pragma once
#include <CoreVideo/CoreVideo.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <memory>
#include <mutex>
#include <type_traits>
#include <utility>

namespace luma::screen {
using Time = std::chrono::steady_clock::time_point;
using Nanos = std::chrono::nanoseconds;

// A hard 16.667 ms minimum can miss the second scan of a 120 Hz
// display on a slightly early update. Ask for the largest whole number
// of scans that still covers the target, leaving a little timing margin.
// Zero selects native refresh only when we need every available scan.
inline Nanos sampleInterval(unsigned fps, double refresh) {
    double period = 1e9 / std::max(1u, fps);
    // Keep a finite limit on variable-refresh modes reporting zero Hz.
    // Consecutive timestamps may jitter in opposite directions.
    constexpr double allowance = 2.25e6;
    if (!std::isfinite(refresh) || refresh < 1)
        return Nanos(llround(period - std::min(allowance, period * .15)));
    auto scans = std::floor(refresh / fps + .01);
    if (scans < 2)
        return Nanos::zero();
    double scan = 1e9 / refresh;
    auto margin = std::min(scan * .55, allowance);
    return Nanos(llround(std::min(period, scans * scan) - margin));
}

enum class Action { Idle, Fresh, Key, Refine, Still, RetryKey, Failed };

// Owned solely by the encoder queue. A new screen changes the pending
// picture but never pushes a previously scheduled deadline farther away.
class Cadence {
    Nanos period, slack;
    Time next{}, last{}, retry{};
    unsigned stalls = 0, refinements = 0, retries = 0;
    bool sharp, webDetail, started = false, still = false;

  public:
    explicit Cadence(unsigned fps = 60, bool sharp = false, bool web = false)
        : period((1000000000ull + fps / 2) / std::max(1u, fps)), slack(std::min(period / 8, Nanos(1500000))),
          sharp(sharp), webDetail(web && sharp) {}
    Time due(Time now) const {
        if (now < retry)
            return retry;
        // Accept slightly early samples immediately. If we have an earlier
        // pending scan, let a fresher near-deadline scan arrive before the
        // tail timer fires. A stopped animation still flushes its last frame.
        return started && now + slack < next ? next + slack / 2 : now;
    }
    Time blocked(Time now) {
        auto delay = std::min(8u, 2u + stalls / 4);
        stalls = std::min(stalls + 1, 32u);
        return retry = now + std::chrono::milliseconds(delay);
    }
    bool stalled(Time now) const { return started && now - last > std::chrono::seconds(3); }
    bool hasPicture() const { return started; }
    Action action(Time now, bool pending, bool key, bool dropped = false) const {
        if (key)
            return Action::Key;
        if (pending)
            return Action::Fresh;
        if (started && dropped && now - last >= std::chrono::milliseconds(100))
            return retries < 3 ? Action::RetryKey : Action::Failed;
        if (!started || now - last < std::chrono::milliseconds(webDetail ? 120 : 150))
            return Action::Idle;
        if (refinements)
            return Action::Refine;
        return still ? Action::Still : Action::Idle;
    }
    void sent(Time now, Action action, bool exact = false) {
        // Keep phase through normal jitter. After a stall or a quiet desktop,
        // restart from this picture instead of catching up with a burst.
        if (!started || now + slack < next || now > next + period / 3)
            next = now;
        next += period;
        started = true;
        last = now;
        retry = {};
        stalls = 0;
        retries = action == Action::RetryKey ? retries + 1 : 0;
        if (exact) {
            still = false;
            refinements = 0;
        } else if (action != Action::Refine) {
            still = sharp;
            // Don't put two new RTP pictures between a settled screen and
            // its exact browser image. A blinking caret can change it again.
            refinements = webDetail ? 0 : 2;
        } else if (refinements) {
            --refinements;
        }
    }
    void stillSent() { still = false; }
};

struct ReleasePixel {
    void operator()(CVPixelBufferRef p) const { CVPixelBufferRelease(p); }
};
using Pixel = std::unique_ptr<std::remove_pointer_t<CVPixelBufferRef>, ReleasePixel>;

// A single retained surface is shared between the ScreenCaptureKit
// callback and the encoder. Pixel processing and releases happen outside
// the lock. No queued block owns a surface, even while the encoder stalls.
class Latest {
    std::mutex lock;
    Pixel latest;
    bool fresh = false, notified = false, closed = false;

  public:
    struct Post {
        bool accepted, replaced, notify;
    };
    struct Frame {
        Pixel pixel;
        bool fresh;
    };
    Post publish(CVPixelBufferRef pixel) {
        Pixel p(CVPixelBufferRetain(pixel));
        std::lock_guard guard(lock);
        if (closed || !p)
            return {};
        latest.swap(p);
        return {true, std::exchange(fresh, true), !std::exchange(notified, true)};
    }
    // A completion and a fresh capture can race to schedule the same
    // pending surface. Neither event should enqueue a second wake.
    bool requestWake() {
        std::lock_guard guard(lock);
        return fresh && !std::exchange(notified, true);
    }
    bool beginWake() {
        std::lock_guard guard(lock);
        notified = false;
        return fresh;
    }
    bool pending() {
        std::lock_guard guard(lock);
        return fresh;
    }
    Frame take() {
        std::lock_guard guard(lock);
        return {Pixel(CVPixelBufferRetain(latest.get())), std::exchange(fresh, false)};
    }
    void close() {
        Pixel old;
        std::lock_guard guard(lock);
        closed = true;
        fresh = false;
        latest.swap(old);
    }
};
} // namespace luma::screen
