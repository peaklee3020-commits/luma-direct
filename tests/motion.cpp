#include "../native/shared/motion.hpp"
#include <cstdio>
using namespace luma;
static uint8_t byteColor(unsigned x, unsigned y) {
    return 75 + uint8_t((x * 2 + y * 3) % 87);
}
static NVPicture pattern(Size s, int time) {
    NVPicture frame;
    frame.dim = s;
    frame.data.resize(size_t(s.w) * s.h * 3 / 2);
    for (unsigned y = 0; y < s.h; ++y) {
        for (unsigned x = 0; x < s.w; ++x) {
            unsigned u = x + time * 8, v = y + time * 4;
            unsigned grid = ((u / 17 + v / 13) % 2) * 80;
            frame.data[y * s.w + x] = uint8_t(30 + grid + ((u * 7 + v * 3) % 111));
        }
    }
    for (unsigned y = 0; y < s.h / 2; ++y) {
        for (unsigned x = 0; x < s.w; ++x)
            frame.data[s.w * s.h + y * s.w + x] = byteColor(x + 8 * time, y + 2 * time);
    }
    return frame;
}
int main(int argc, char**) {
    {
        using namespace std::chrono_literals;
        const auto now = Clock::now();
        Interaction activity;
        assert(!activity.active(now));
        activity.record(LD_BUTTON, now);
        assert(activity.active(now + 32ms));
        activity.record(LD_MOVE, now + 16ms);
        assert(activity.active(now + 100ms));
        assert(!activity.active(now + 200ms));
        for (unsigned kind : {LD_DELTA, LD_MOVE, LD_BUTTON, LD_WHEEL, LD_KEY, LD_IME, LD_SWITCH_APP}) {
            activity.record(kind, now + 250ms);
            assert(activity.active(now + 280ms));
            activity.record(LD_RESET, now + 290ms);
            assert(!activity.active(now + 290ms));
        }
        puts("PASS real-frame priority while interacting, automatic recovery after focus change or idle");
    }
    LDStats stat{};
    assert(recoveryNotice(stat, false, false).empty());
    stat.modern = 1;
    stat.silence_ms = 1850;
    assert(!recoveryNotice(stat, false, false).empty());
    stat.recovering = 1;
    stat.attempt = 7;
    assert(recoveryNotice(stat, false, false).find("7") != std::string::npos);
    stat.recovering = stat.silence_ms = 0;
    stat.rejoins = 1;
    stat.replayed = 4;
    stat.expired = 2;
    assert(recoveryNotice(stat, false, true).find("4") != std::string::npos);
    assert(recoveryNotice(stat, false, true).find("2") != std::string::npos);
    assert(recoveryNotice(stat, false, false).empty());
    // Same luma translation with an unrelated chroma plane. Estimating
    // either a midpoint or a further pan would paint conspicuous false
    // colours, even though the luma search has a perfect match.
    {
        Size dim{640, 360};
        auto a = pattern(dim, 0), b = pattern(dim, 2);
        auto luma = dim.w * dim.h;
        NVPicture mid, ahead;
        auto next = b;
        for (size_t i = luma; i < a.data.size(); i += 2) {
            a.data[i] = a.data[i + 1] = 16;
            next.data[i] = next.data[i + 1] = 235;
        }
        assert(!motion::halfway(a, next, mid));
        assert(!motion::extrapolate(a, next, ahead));
        a = pattern(dim, 0);
        // Keep a small newly revealed coloured panel exactly as received.
        for (unsigned i = 0; i < 16; ++i)
            std::fill_n(b.data.data() + luma + (64 + i) * dim.w + 128, 32, 235);
        assert(motion::halfway(a, b, mid));
        assert(motion::extrapolate(a, b, ahead));
        for (unsigned i = 0; i < 16; ++i)
            for (unsigned j = 0; j < 32; ++j) {
                auto p = luma + (64 + i) * dim.w + 128 + j;
                assert(mid.data[p] == 235 && ahead.data[p] == 235);
            }
        puts("PASS contradictory chroma rejected, new colour panel unmodified");
    }
    bool quick = argc > 1;
    for (Size dim : {Size{640, 360}, Size{1920, 1080}, Size{2560, 1440}, Size{3840, 2160}}) {
        NVPicture mid;
        auto a = pattern(dim, 0);
        auto b = pattern(dim, 2);
        auto truth = pattern(dim, 1);
        assert(!motion::halfway(a, a, mid));
        assert(!motion::halfway(a, NVPicture{}, mid));
        auto black = a;
        std::fill(black.data.begin(), black.data.end(), 16);
        assert(!motion::halfway(black, b, mid));
        auto start = Clock::now();
        auto repeats = quick ? 2 : 40;
        for (int i = 0; i < repeats; ++i)
            assert(motion::halfway(a, b, mid));
        double ms = std::chrono::duration<double, std::milli>(Clock::now() - start).count() / repeats;
        double midErr = 0, repeatErr = 0;
        unsigned correct = 0, n = 0;
        for (unsigned y = 35; y + 35 < dim.h; y++)
            for (unsigned x = 35; x + 35 < dim.w; x++) {
                size_t p = y * dim.w + x;
                midErr += std::abs(int(mid.data[p]) - truth.data[p]);
                repeatErr += std::abs(int(a.data[p]) - truth.data[p]);
                if (mid.data[p] == truth.data[p])
                    ++correct;
                ++n;
            }
        printf("%ux%u interpolation %.2f ms, exact center %.1f%%, mean luma error %.2f (repeat %.2f)\n",
               dim.w, dim.h, ms, 100. * correct / n, midErr / n, repeatErr / n);
        assert(midErr < repeatErr * .12);
        assert(mid.data[dim.w * dim.h + dim.w * 64 + 150] == truth.data[dim.w * dim.h + dim.w * 64 + 150]);
        NVPicture ahead;
        assert(!motion::extrapolate(a, a, ahead));
        assert(!motion::extrapolate(a, black, ahead));
        assert(!motion::extrapolate(a, NVPicture{}, ahead));
        assert(motion::extrapolate(a, truth, ahead));
        uint64_t predictedError = 0, repeatError = 0;
        for (unsigned y = 45; y + 45 < dim.h; y++)
            for (unsigned x = 45; x + 45 < dim.w; x++) {
                auto p = y * dim.w + x;
                predictedError += std::abs(int(ahead.data[p]) - b.data[p]);
                repeatError += std::abs(int(truth.data[p]) - b.data[p]);
            }
        assert(predictedError < repeatError / 6);
        assert(ahead.data[dim.w * dim.h + dim.w * 64 + 150] == b.data[dim.w * dim.h + dim.w * 64 + 150]);
        printf("Extrapolation %ux%u, center luma error %.3f vs repeated frame %.3f\n", dim.w, dim.h,
               double(predictedError) / ((dim.w - 90) * (dim.h - 90)),
               double(repeatError) / ((dim.w - 90) * (dim.h - 90)));
        NVPicture copy;
        assert(copy.copy(dim, a.data.data(), dim.w, a.data.data() + dim.w * dim.h, dim.w));
        assert(copy.data == a.data);
        assert(!copy.copy(dim, a.data.data(), dim.w - 1, nullptr, dim.w));
    }
    for (Size dim : {Size{64, 64}, Size{98, 130}, Size{182, 172}, Size{1280, 718}, Size{1182, 840}}) {
        auto a = pattern(dim, 3), b = pattern(dim, 1);
        NVPicture out;
        motion::halfway(a, b, out);
        assert(out.data.size() == a.data.size());
    }
    {
        using namespace std::chrono_literals;
        using Frame = std::shared_ptr<NVPicture>;
        GapFrames<Frame> gap;
        auto start = Clock::now();
        const Size size{640, 360};
        int reads = 0, generated = 0, restored = 0;
        auto tick = [&](auto at, bool on = true) {
            gap.tick(
                on,
                [&](const Frame& f, NVPicture& p) {
                    ++reads;
                    p = *f;
                    return true;
                },
                [&](const NVPicture&, const Frame&) {
                    ++generated;
                    return true;
                },
                [&](const Frame&) { ++restored; }, start + at);
        };
        for (int i = 0; i < 3; i++)
            gap.record(std::make_shared<NVPicture>(pattern(size, i)), size, true, start + 16ms * i);
        tick(54ms);
        assert(!reads && gap.wait(60, start + 54ms) == 2);
        tick(57ms);
        tick(68ms);
        tick(74ms);
        assert(generated == 1 && reads == 2 && !restored);
        tick(85ms);
        tick(110ms);
        tick(500ms);
        assert(generated == 1 && restored == 1);
        for (int i = 0; i < 3; i++)
            gap.record(std::make_shared<NVPicture>(pattern(size, i)), size, true, start + 600ms + 16ms * i);
        tick(659ms, false);
        assert(reads == 2);
    }
    {
        using namespace std::chrono_literals;
        using Lease = std::shared_ptr<int>;
        const auto start = Clock::now();
        for (auto size :
             {Size{3840, 2160}, Size{2160, 3840}, Size{3840, 2162}, Size{4098, 160}, Size{3839, 2160}}) {
            GapFrames<Lease> gap;
            for (int i = 0; i < 3; ++i)
                gap.record(std::make_shared<int>(i), size, true, start + 16ms * i);
            const bool uhd = size.w * size.h == 3840 * 2160;
            assert(gap.wait(60, start + 32ms) == (uhd ? 24u : 60u));
        }
        puts("PASS landscape and portrait UHD gap scheduling, oversized and odd layouts skipped");
    }
    puts("PASS NV12 motion, scene cuts, static content, odd tile boundaries and chroma");
}
