#pragma once
#include "display-layout.hpp"

namespace luma {
class DisplayInput {
    std::shared_ptr<HostDisplay> source;
    Held held;
    bool positioned = false;

  public:
    template <class Send> void reset(Send send) {
        held.release(send);
        positioned = false;
    }
    // Identity changes even when two screens have identical pixel sizes.
    // A receive that crossed that boundary must discard its old action.
    template <class Send> bool bind(const std::shared_ptr<HostDisplay>& next, Send send) {
        if (source == next)
            return bool(source);
        reset(send);
        source = next;
        return false;
    }
    template <class Send, class Inside> void route(LDInput input, Send send, Inside inside) {
        if (!source)
            return;
        switch (input.kind) {
        case LD_RESET:
            reset(send);
            return;
        case LD_MOVE:
            if (!source->absolute(input))
                return;
            positioned = true;
            break;
        case LD_DELTA:
            // Game mode has no absolute movement. Establish an origin on
            // this display without changing the raw relative motion.
            if (!positioned && !inside()) {
                LDInput centre{LD_MOVE, 32768, 32768};
                if (!source->absolute(centre))
                    return;
                send(centre);
            }
            positioned = true;
            break;
        case LD_BUTTON:
            if (input.x < 1 || unsigned(input.x) >= std::size(held.buttons))
                return;
            // Suppress a stale down, but release an existing drag even
            // when the host cursor has since left the captured monitor.
            if (input.y ? !inside() : !held.buttons[input.x])
                return;
            break;
        case LD_WHEEL:
            if (!inside())
                return;
            break;
        case LD_KEY:
            if (input.x < 4 || unsigned(input.x) >= std::size(held.keys) ||
                (!input.y && !held.keys[input.x]))
                return;
            break;
        case LD_IME:
            break;
        default:
            return;
        }
        held.track(input);
        send(input);
    }
};
} // namespace luma
