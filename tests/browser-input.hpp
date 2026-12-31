#pragma once
#include "../native/shared/luma.h"
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>

// Synthetic peer only. Check the actual host-side messages after Rust
// validation and translation, not just the bytes inspected by Chrome.
class BrowserInputProbe {
    unsigned target, chord = 0, right = 0;
    bool scrolled = false;
    bool controls;

  public:
    explicit BrowserInputProbe(unsigned platform) : target(platform) {
        const char* flag = std::getenv("LUMA_BROWSER_CONTROLS");
        controls = flag && !std::strcmp(flag, "1");
    }
    bool consume(const LDInput& event) {
        if (!controls)
            return false;
        if (event.kind == LD_WHEEL) {
            assert(event.y > 0 && !event.x);
            scrolled = true;
            return true;
        }
        if (event.kind == LD_BUTTON && event.x == 2) {
            assert(right < 2 && event.y == (right == 0));
            ++right;
            return true;
        }
        if (event.kind != LD_KEY || event.x == 4)
            return false;
        const int mod = target == LD_MAC ? 227 : 224;
        const int sequence[] = {mod, 6, 6, mod};
        assert(chord < 4 && event.x == sequence[chord] && event.y == (chord < 2));
        ++chord;
        return true;
    }
    void check(bool controlled, unsigned source) const {
        if (controls && controlled) {
            assert(source != target && chord == 4 && right == 2 && scrolled);
            fprintf(stderr, "PASS browser target chord %s, right click and wheel delivered across systems\n",
                    target == LD_MAC ? "Command+C" : "Ctrl+C");
        } else
            assert(!chord && !right && !scrolled);
    }
};
