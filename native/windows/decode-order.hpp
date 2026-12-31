#pragma once
#include "gpu.hpp"
#include <deque>
#include <optional>

namespace luma {
// SlowFrames would present a midpoint now and hold the real frame for
// another half interval. When decoding already used that much of the
// interval, the next input can arrive first and displace the real frame.
inline bool canDeferPicture(Size size, unsigned codec, Clock::duration work, Clock::duration interval) {
    return codec != LD_AVC || std::max(size.w, size.h) < 2560 || work < interval / 2;
}

// Microsoft's H.264 decoder requires VT_UI4 for AVLowLatencyMode. Other
// transforms use VT_BOOL, including the encoder with the same codec.
template <typename Apply> bool setInteractiveLatency(bool encoder, unsigned codec, Apply apply) {
    if (!encoder && codec == LD_AVC) {
        VARIANT flag{};
        flag.vt = VT_UI4;
        flag.ulVal = 1;
        if (apply(flag))
            return true;
    }
    VARIANT flag{};
    flag.vt = VT_BOOL;
    flag.boolVal = VARIANT_TRUE;
    return apply(flag);
}

// Our encoders disable B frames. A Media Foundation decoder may consume a
// complete input without producing an output, so a FIFO alone is unable to
// associate a recovered picture with the IDR that was actually decoded.
class DecoderQueue {
    struct Submitted {
        Clock::time_point received;
        bool key;
        LONGLONG pts;
        bool superseded = false;
        bool skipped = false;
    };
    std::deque<Submitted> pending;
    unsigned late = 0;

  public:
    bool empty() const { return pending.empty(); }
    bool backlogged() const { return late >= 8; }
    void clear() {
        pending.clear();
        late = 0;
    }
    bool push(Clock::time_point received, bool key, LONGLONG pts) {
        if (pending.size() >= 24)
            return false;
        pending.push_back({received, key, pts});
        return true;
    }
    // A later exact desktop update replaces only already submitted pictures.
    void supersede() {
        late = 0;
        for (auto& frame : pending)
            frame.superseded = true;
    }
    std::optional<Submitted> take(IMFSample* output) {
        if (pending.empty() || !output)
            return {};
        auto hit = pending.begin();
        LONGLONG pts = 0;
        if (SUCCEEDED(output->GetSampleTime(&pts))) {
            hit = std::find_if(hit, pending.end(), [pts](const Submitted& f) { return f.pts == pts; });
            if (hit == pending.end())
                return {};
        } else if (pending.size() != 1) {
            // OpenH264 is synchronous and has exactly one submission. An
            // unstamped output with several candidates cannot prove an IDR.
            return {};
        }
        auto frame = *hit;
        frame.skipped = hit != pending.begin();
        pending.erase(pending.begin(), hit + 1);
        // Measure the distance behind the newest input, not wall-clock age.
        // One stalled frame, a static screen or a recent burst of packets is
        // insufficient evidence that the MFT is retaining reorder pictures.
        if (!frame.skipped && !frame.superseded && pending.size() >= 4 &&
            pending.back().received - frame.received >= std::chrono::milliseconds(95))
            late = std::min(8u, late + 1);
        else
            late = 0;
        return frame;
    }
};
} // namespace luma
