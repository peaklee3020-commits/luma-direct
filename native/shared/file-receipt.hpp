#pragma once
#include "clipboard_data.hpp"
#include <vector>

namespace luma::filemove {
// Native move completion is a separate event from committing CF_HDROP or
// file URLs. Watch only the local roots created for this exact delivery.
template <class Witness> class Receipt {
    Witness witness;
    uint32_t serial = 0;
    Clock::time_point expiry{}, next{};

  public:
    bool active() const { return serial != 0 && Clock::now() < expiry; }
    void clear() {
        witness.clear();
        serial = 0;
    }
    bool prepare(const LDCopy& item) {
        clear();
        if (item.kind != LD_LOCAL_CUT || !item.serial)
            return false;
        std::vector<std::string> paths;
        if (!deliveredPaths(item,
                            [&](std::string_view p) {
                                paths.emplace_back(p);
                                return true;
                            }) ||
            !witness.begin(paths))
            return false;
        serial = item.serial;
        next = Clock::now();
        expiry = next + std::chrono::minutes(5);
        return true;
    }
    void tick(LDSession* s, bool immediate = false) {
        if (!serial)
            return;
        const auto now = Clock::now();
        if (now >= expiry) {
            clear();
            return;
        }
        if (!immediate && now < next)
            return;
        next = now + std::chrono::milliseconds(110);
        if (witness.completed() && ld_file_moved(s, serial))
            clear();
    }
};
} // namespace luma::filemove
