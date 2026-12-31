#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include "../../native/windows/virtual-display-id.hpp"
#include <optional>
#include <string>
#include <string_view>

namespace luma::setup {
enum class Action { install, remove };
enum class Result {
    ready,
    installed,
    restart,
    removed,
    removeRestart,
    alreadyInstalled,
    absent,
    foreign,
    conflict,
    stale,
    cleared,
    rollbackFailed,
    rollbackRestart
};
using vdd::deviceName;
using vdd::hardwareId;
using vdd::registryKey;
using vdd::same;
using Token = std::array<std::uint8_t, 16>;
struct Receipt {
    std::wstring id;
    Token token{};
    bool operator==(const Receipt&) const = default;
};
inline bool ours(std::wstring_view id) {
    return vdd::rootInstance(id);
}
inline bool valid(const Receipt& record) {
    return ours(record.id) && record.token != Token{};
}
inline bool vendorId(std::wstring_view id) {
    return same(id, hardwareId) || same(id, L"MttVDD");
}

// No command-line operation exists. The GUI invokes this transaction only
// after the corresponding local button is pressed. Keep it platform-neutral
// so rollback, ownership and restart handling can be tested without PnP.
template <class System> Result execute(System& os, Action action) {
    os.requireAdmin();
    auto record = os.receipt();
    if (record) {
        if (!valid(*record))
            return Result::conflict;
        if (!os.open(record->id)) {
            if (action == Action::install)
                return Result::stale;
            os.clear(*record);
            return Result::cleared;
        }
        if (!os.matches(*record))
            return Result::conflict;
        if (action == Action::install)
            return Result::alreadyInstalled;
        const bool reboot = os.remove(*record);
        os.clear(*record);
        return reboot ? Result::removeRestart : Result::removed;
    }
    if (action == Action::remove)
        return Result::absent;
    if (os.foreign())
        return Result::foreign;
    os.stage();
    if (os.foreign() || os.receipt())
        return Result::conflict;
    // create() allocates an unregistered information element. Only the
    // successful register call below permits rollback of this exact node.
    auto fresh = os.create();
    if (!valid(fresh))
        return Result::conflict;
    os.registerNode();
    bool reboot = false;
    try {
        os.mark(fresh);
        reboot = os.bind();
        // If the marker disappeared during PnP binding we no longer have
        // sufficient proof to remove or claim this instance.
        if (!os.matches(fresh))
            return Result::rollbackFailed;
        os.save(fresh);
    } catch (...) {
        if (!os.rollback(fresh))
            return Result::rollbackFailed;
        if (os.restartRequired())
            return Result::rollbackRestart;
        throw;
    }
    const bool parked = os.park(fresh.id);
    if (reboot)
        return Result::restart;
    return parked ? Result::ready : Result::installed;
}
} // namespace luma::setup
