#pragma once
#include "common.hpp"
#include <array>
#include <limits>
namespace luma {
// Decoder-independent NV12 interpolation. Search for a symmetric offset
// between two real frames, so each estimate is centered on the output tile.
// No future reads, scene model, neural runtime or extra network traffic.
struct NVPicture {
    Size dim{};
    Bytes data;
    bool copy(Size size, const uint8_t* y, size_t yStride, const uint8_t* uv, size_t uvStride) {
        if (!y || !uv || !size.w || !size.h || (size.w | size.h) & 1 || size.w > 4096 || size.h > 4096 ||
            yStride < size.w || uvStride < size.w)
            return false;
        dim = size;
        auto pixels = size_t(size.w) * size.h;
        data.resize(pixels + pixels / 2);
        auto plane = [&](uint8_t* dst, const uint8_t* src, size_t stride, unsigned rows) {
            if (stride == size.w)
                memcpy(dst, src, size_t(size.w) * rows);
            else
                for (unsigned i = 0; i < rows; ++i)
                    memcpy(dst + i * size.w, src + i * stride, size.w);
        };
        plane(data.data(), y, yStride, size.h);
        plane(data.data() + pixels, uv, uvStride, size.h / 2);
        return true;
    }
};
namespace motion {
// Match the desktop pixel budget for both orientations. Gate before retaining
// a decoder surface or reading it back, including padded or invalid dimensions.
inline bool supported(Size size, unsigned minimum) {
    return size.w >= minimum && size.h >= minimum && size.w <= 4096 && size.h <= 4096 &&
           !((size.w | size.h) & 1) && size.w * size.h <= 3840u * 2160u;
}
struct Shift {
    int dx = 0, dy = 0;
};
struct Match {
    Shift best{};
    unsigned cost = UINT32_MAX;
    void take(Shift candidate, unsigned value) {
        if (value < cost) {
            best = candidate;
            cost = value;
        }
    }
};
// An inexpensive global translation seed handles text scrolling and panning.
// Sparse comparison reduces cache pressure; local matches can override it.
inline Shift pan(const uint8_t* a, const uint8_t* b, int w, int h) {
    if (w < 160 || h < 160)
        return {};
    Match result;
    auto test = [&](int dx, int dy) {
        auto step = dy * w + dx;
        unsigned sad = unsigned(std::abs(dx) + std::abs(dy)) * 18;
        for (int y = 45; y < h - 40; y += std::max(13, h / 13)) {
            for (int x = 41 + (y % 19); x < w - 40; x += std::max(13, w / 18)) {
                auto p = y * w + x;
                sad += unsigned(std::abs(int(a[p - step]) - b[p + step]));
            }
            if (sad >= result.cost)
                return;
        }
        result.take({dx, dy}, sad);
    };
    test(0, 0);
    // Test scrolling independently; vertical and horizontal displacement
    // are especially common for remote applications and browser pages.
    for (int i = 1; i <= 32; ++i) {
        test(0, i);
        test(0, -i);
        test(i, 0);
        test(-i, 0);
    }
    // A fine search around zero avoids aliasing thin text and grid lines
    // when both axes move by a few pixels at once.
    for (int dy = -8; dy <= 8; ++dy)
        for (int dx = -8; dx <= 8; ++dx)
            if (dx && dy)
                test(dx, dy);
    for (int dy = -18; dy <= 18; dy += 3)
        for (int dx = -18; dx <= 18; dx += 3)
            if (dx && dy)
                test(dx, dy);
    for (int n : {2, 1}) {
        auto c = result.best;
        for (int y = c.dy - n; y <= c.dy + n; y += n)
            for (int x = c.dx - n; x <= c.dx + n; x += n)
                test(x, y);
    }
    return result.best;
}
inline unsigned difference(const uint8_t* a, const uint8_t* b, int stride, int cutoff = INT32_MAX) {
    unsigned sum = 0;
    for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 4; ++j)
            sum += unsigned(std::abs(int(a[i * 8 * stride + j * 8]) - b[i * 8 * stride + j * 8]));
        if (sum >= unsigned(cutoff))
            break;
    }
    return sum;
}
// Luma agreement alone is insufficient for UI graphics. Two different
// colours can have the same Y, especially when a video pane opens or text
// changes on top of a scroll. Check the corresponding NV12 pairs before
// moving either plane. A rejected tile keeps the newest complete image.
inline bool matchingUV(const uint8_t* a, const uint8_t* b, int stride, int width, int rows) {
    unsigned error = 0, samples = 0;
    for (int y = 0; y < rows; y += 4) {
        for (int x = 0; x + 1 < width; x += 8) {
            const auto i = y * stride + x;
            auto du = unsigned(std::abs(int(a[i]) - b[i]));
            auto dv = unsigned(std::abs(int(a[i + 1]) - b[i + 1]));
            if (du + dv > 76)
                return false;
            error += du + dv;
            ++samples;
        }
    }
    return samples && error <= samples * 23;
}
inline void average(uint8_t* dst, const uint8_t* a, const uint8_t* b, int stride, int width, int rows) {
    for (int y = 0; y < rows; ++y) {
        for (int x = 0; x < width; ++x)
            dst[y * stride + x] = uint8_t((unsigned(a[y * stride + x]) + b[y * stride + x] + 1) / 2);
    }
}
inline bool halfway(const NVPicture& older, const NVPicture& newer, NVPicture& mid) {
    const int w = int(newer.dim.w), h = int(newer.dim.h);
    if (!supported(newer.dim, 64) || older.dim.w != newer.dim.w || older.dim.h != newer.dim.h ||
        older.data.size() != newer.data.size() || newer.data.size() != size_t(w * h * 3 / 2))
        return false;
    const auto a = older.data.data(), b = newer.data.data();
    Shift global = pan(a, b, w, h);
    // Identity is exact in static UI regions. Occlusions, low-confidence
    // matches, cut scenes and narrow edge fragments retain the real pixels.
    mid.dim = newer.dim;
    mid.data = newer.data;
    auto dst = mid.data.data();
    unsigned moving = 0, reliable = 0;
    std::array<Shift, 128> above{};
    for (int y = 0; y + 32 <= h; y += 32) {
        Shift left = global;
        for (int x = 0; x + 32 <= w; x += 32) {
            const int pos = (y + 4) * w + x + 4;
            const unsigned zero = difference(a + pos, b + pos, w);
            if (zero < 16 * 4)
                continue;
            ++moving;
            Match match{{}, zero};
            auto attempt = [&](Shift s) {
                if (std::abs(s.dx) > std::min(x + 4, w - x - 29) ||
                    std::abs(s.dy) > std::min(y + 4, h - y - 29))
                    return;
                int delta = s.dy * w + s.dx;
                unsigned score = difference(a + pos - delta, b + pos + delta, w, int(match.cost));
                match.take(s, score + unsigned(std::abs(s.dx) + std::abs(s.dy)) / 2);
            };
            attempt(global);
            attempt(left);
            attempt(above[x / 32]);
            if (match.cost > 16 * 3) {
                for (int n : {8, 4, 2, 1}) {
                    auto c = match.best;
                    attempt({c.dx + n, c.dy});
                    attempt({c.dx - n, c.dy});
                    attempt({c.dx, c.dy + n});
                    attempt({c.dx, c.dy - n});
                    if (match.cost < 16)
                        break;
                }
            }
            if (match.cost > 16 * 20 || match.cost * 4 >= zero * 3)
                continue;
            auto shift = match.best;
            left = above[x / 32] = shift;
            int dx = shift.dx, dy = shift.dy;
            int x1 = std::max(x, (std::abs(dx) + 1) & ~1),
                x2 = std::min(x + 32, w - ((std::abs(dx) + 1) & ~1));
            int y1 = std::max(y, (std::abs(dy) + 1) & ~1),
                y2 = std::min(y + 32, h - ((std::abs(dy) + 1) & ~1));
            if (x1 >= x2 || y1 >= y2)
                continue;
            const int uv = w * h + (y1 / 2) * w + x1;
            const int offset = (dy / 2) * w + (dx / 2) * 2;
            if (!matchingUV(a + uv - offset, b + uv + offset, w, x2 - x1, (y2 - y1) / 2))
                continue;
            ++reliable;
            int p = y1 * w + x1, d = dy * w + dx;
            average(dst + p, a + p - d, b + p + d, w, x2 - x1, y2 - y1);
            average(dst + uv, a + uv - offset, b + uv + offset, w, x2 - x1, (y2 - y1) / 2);
        }
    }
    return reliable > 0 && reliable * 3 >= moving * 2;
}
// Extrapolate only regions for which a single pan explains the two real
// pictures. A still task bar, a scene cut, and newly exposed edges stay real.
inline bool extrapolate(const NVPicture& a, const NVPicture& b, NVPicture& out) {
    const int w = int(b.dim.w), h = int(b.dim.h);
    if (!supported(b.dim, 160) || a.dim.w != b.dim.w || a.dim.h != b.dim.h ||
        a.data.size() != b.data.size() || b.data.size() != size_t(w * h * 3 / 2))
        return false;
    auto old = a.data.data(), now = b.data.data();
    const auto s = pan(old, now, w, h);
    const int dx = s.dx * 2, dy = s.dy * 2, d = dy * w + dx;
    if ((!dx && !dy) || std::abs(dx) > 40 || std::abs(dy) > 40)
        return false;
    out.dim = b.dim;
    out.data = b.data;
    unsigned changed = 0, accepted = 0, total = 0;
    for (int y = 0; y + 32 <= h; y += 32) {
        for (int x = 0; x + 32 <= w; x += 32) {
            ++total;
            int p = y * w + x;
            unsigned still = difference(old + p, now + p, w);
            if (still < 16 * 4)
                continue;
            ++changed;
            if (x - dx < 0 || x + 32 - dx > w || y - dy < 0 || y + 32 - dy > h)
                continue;
            unsigned score = difference(old + p - d, now + p, w);
            if (score > 16 * 10 || score * 3 >= still)
                continue;
            const int uv = w * h + (y / 2) * w + x, offset = dy / 2 * w + dx;
            if (!matchingUV(old + uv - offset, now + uv, w, 32, 16))
                continue;
            if (x - 2 * dx >= 0 && x + 32 - 2 * dx <= w && y - 2 * dy >= 0 && y + 32 - 2 * dy <= h &&
                !matchingUV(old + uv - 2 * offset, now + uv - offset, w, 32, 16))
                continue;
            ++accepted;
            for (int r = 0; r < 32; ++r)
                memcpy(out.data.data() + p + r * w, now + p - d + r * w, 32);
            for (int r = 0; r < 16; ++r)
                memcpy(out.data.data() + uv + r * w, now + uv - offset + r * w, 32);
        }
    }
    return accepted * 6 >= total && accepted * 4 >= changed * 3;
}
} // namespace motion

// Keep references to at most two real decoder surfaces. No readback until a
// frame is late. One estimate only, then restore the last known real frame.
template <class Lease> class GapFrames {
    Lease previous{}, current{};
    NVPicture a, b, guess;
    Clock::time_point last{}, due{}, expiry{}, pause{};
    Clock::duration period{};
    bool armed = false, predicted = false;
    Size size{};

  public:
    void reset() {
        previous = {};
        current = {};
        last = {};
        period = {};
        armed = predicted = false;
    }
    void record(Lease real, Size dim, bool enabled, Clock::time_point now = Clock::now()) {
        using namespace std::chrono_literals;
        if (!enabled || now < pause || !motion::supported(dim, 160)) {
            reset();
            return;
        }
        if (dim.w != size.w || dim.h != size.h)
            reset();
        size = dim;
        auto gap = now - last;
        armed = current && gap >= 12ms && gap <= 42ms && period >= gap * 3 / 4 && period <= gap * 5 / 4;
        predicted = false;
        period = gap;
        last = now;
        previous = std::move(current);
        current = std::move(real);
        if (armed) {
            due = now + std::max<Clock::duration>(gap * 3 / 2, 23ms);
            expiry = now + std::min<Clock::duration>(gap * 3, 78ms);
        }
    }
    unsigned wait(unsigned limit, Clock::time_point now = Clock::now()) const {
        if (!armed && !predicted)
            return limit;
        auto us =
            std::chrono::duration_cast<std::chrono::microseconds>((predicted ? expiry : due) - now).count();
        return us <= 0 ? 0 : std::min(limit, unsigned((us + 999) / 1000));
    }
    template <class Read, class Draw, class Restore>
    void tick(bool enabled, Read read, Draw draw, Restore restore, Clock::time_point now = Clock::now()) {
        using namespace std::chrono_literals;
        if (predicted && (!enabled || now >= expiry)) {
            restore(current);
            reset();
            return;
        }
        if (!enabled) {
            reset();
            return;
        }
        if (!armed || now < due)
            return;
        armed = false;
        if (now + 4ms >= expiry) {
            reset();
            return;
        }
        auto start = Clock::now();
        // Stop early on costly readbacks instead of paying for both surfaces
        // and an estimate after the time available for the estimate has gone.
        bool ok = read(previous, a) && Clock::now() - start < 6ms && read(current, b) &&
                  Clock::now() - start < 6ms && motion::extrapolate(a, b, guess);
        previous = {};
        auto cost = Clock::now() - start;
        if (cost > 6ms) {
            pause = start + 2s;
            return;
        }
        if (ok && now + cost + 3ms < expiry)
            predicted = draw(guess, current);
    }
};

// At most one real frame may be pending. Service it from the decoder's own
// timed receive, so the network and decoder never sleep to pace a middle frame.
template <class Lease> class SlowFrames {
    Connection link;
    NVPicture older, newer, mid;
    Clock::time_point last{}, due{}, pause{};
    Lease pending{};
    bool primed = false;
    void clear() {
        if (!older.data.empty() || !newer.data.empty()) {
            older = NVPicture{};
            newer = NVPicture{};
            mid = NVPicture{};
        }
        primed = false;
    }

  public:
    explicit SlowFrames(Connection c) : link(std::move(c)) {}
    void reset() {
        pending = {};
        last = {};
        clear();
    }
    unsigned wait(unsigned limit) const {
        if (!pending)
            return limit;
        if (!link->allowMotion())
            return 0;
        // A click arriving during this wait should release the real frame
        // promptly. Uninterpolated video and idle peers never poll here.
        auto us = std::chrono::duration_cast<std::chrono::microseconds>(due - Clock::now()).count();
        return us <= 0 ? 0 : std::min({limit, 4u, unsigned((us + 999) / 1000)});
    }
    template <class Show> bool flush(Show show) {
        if (!pending || (Clock::now() < due && link->allowMotion()))
            return true;
        Lease frame = std::exchange(pending, Lease{});
        return link->stop || show(frame);
    }
    void defer(Lease real) { pending = std::move(real); }
    template <class Read> const NVPicture* prepare(Size size, Read read) {
        using namespace std::chrono_literals;
        auto start = Clock::now();
        if (pending) {
            pending = {};
            ++link->replaced;
        }
        auto gap = start - last;
        last = start;
        if (!link->allowMotion() || start < pause || !motion::supported(size, 64)) {
            clear();
            return nullptr;
        }
        // Do not slow down already fluent sources, generate repeats while
        // idle, or interpolate across a network stall or scene transition.
        if (gap < 24ms || gap > 67ms) {
            primed = false;
            return nullptr;
        }
        if (!read(newer)) {
            clear();
            pause = start + 2s;
            return nullptr;
        }
        due = start + std::min<Clock::duration>(gap / 2, 24ms);
        const auto afterRead = Clock::now();
        bool ok =
            primed && afterRead - start < 8ms && afterRead + 5ms < due && motion::halfway(older, newer, mid);
        std::swap(older, newer);
        primed = true;
        auto cost = Clock::now() - start;
        link->motionCost = unsigned(std::chrono::duration_cast<std::chrono::microseconds>(cost).count());
        // Slow hardware automatically falls back to untouched frames.
        if (cost > 8ms || start + cost + 5ms >= due) {
            pause = start + 2s;
            clear();
            return nullptr;
        }
        return ok ? &mid : nullptr;
    }
};
} // namespace luma
