#pragma once
#include "../shared/luma.h"

namespace luma {
// A directory change by itself need not disturb playback. A new picture
// source does, even when both displays have identical sizes and codecs.
struct DisplayStream {
    uint32_t source = 0, revision = 0;
    bool pending = false;
    bool observe(const LDDisplayList& list, uint32_t epoch) {
        bool reset = (!pending && list.pending) || list.active != source || revision != epoch;
        pending = list.pending != 0;
        source = list.active;
        revision = epoch;
        return reset;
    }
};
} // namespace luma
