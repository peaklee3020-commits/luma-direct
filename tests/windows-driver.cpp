// No Windows APIs or packages. All state transitions below run in memory.
#include "../packaging/windows-display/plan.hpp"
#include <cassert>
#include <cstdio>
#include <string>

using namespace luma::setup;
namespace {
const Receipt created{L"ROOT\\LUMADIRECTDISPLAY\\0002", Token{1, 9, 8, 4}};
enum class Step { none, admin, stage, create, registration, mark, bind, save, remove };
struct Desktop {
    std::optional<Receipt> record;
    Receipt allocated = created;
    bool registered = false, marked = false, bound = false;
    bool foreignDevice = false, race = false, reboot = false, parked = false;
    bool noPark = false, mismatched = false, rollbackFails = false;
    unsigned installs = 0, removals = 0, cleanups = 0, attempts = 0;
    Step failAt = Step::none;
    std::string log;

    void step(Step step, char letter) {
        log += letter;
        if (failAt == step)
            throw step;
    }
    void requireAdmin() { step(Step::admin, 'A'); }
    auto receipt() const { return record; }
    bool open(const std::wstring& id) const {
        assert(record && id == record->id);
        return registered;
    }
    bool matches(const Receipt& r) const { return registered && marked && !mismatched && r == created; }
    void clear(const Receipt& r) {
        assert(!registered && record == r);
        record.reset();
    }
    bool remove(const Receipt& r) {
        assert(matches(r) && r == record);
        step(Step::remove, 'X');
        registered = false;
        ++removals;
        return reboot;
    }
    bool foreign() const { return foreignDevice; }
    void stage() {
        step(Step::stage, 'S');
        foreignDevice = race;
    }
    Receipt create() {
        step(Step::create, 'C');
        assert(!foreignDevice && !record);
        return allocated;
    }
    void registerNode() {
        assert(!registered);
        step(Step::registration, 'R');
        registered = true;
    }
    void mark(const Receipt& r) {
        assert(registered && !record && r == created);
        step(Step::mark, 'M');
        marked = true;
    }
    bool bind() {
        assert(registered && marked && !record);
        step(Step::bind, 'B');
        bound = true;
        ++installs;
        return reboot;
    }
    void save(const Receipt& r) {
        assert(bound && matches(r) && !record);
        step(Step::save, 'W');
        record = r;
    }
    bool park(const std::wstring& id) {
        assert(record && id == record->id && bound);
        log += 'P';
        ++attempts;
        parked = !noPark;
        return parked;
    }
    bool rollback(const Receipt& r) {
        assert(r == created && registered && !record && !parked);
        ++cleanups;
        if (rollbackFails)
            return false;
        registered = marked = bound = false;
        return true;
    }
    bool restartRequired() const { return reboot; }
};

void lifecycle() {
    Desktop d;
    assert(execute(d, Action::remove) == Result::absent && d.log == "A");
    d.log.clear();
    assert(execute(d, Action::install) == Result::ready);
    assert(d.log == "ASCRMBWP" && d.record == created && d.installs == 1);
    assert(execute(d, Action::install) == Result::alreadyInstalled);
    assert(d.attempts == 1 && d.installs == 1);
    assert(execute(d, Action::remove) == Result::removed && !d.record && d.removals == 1);
    assert(execute(d, Action::remove) == Result::absent && d.removals == 1);
    Desktop pending;
    pending.reboot = true;
    assert(execute(pending, Action::install) == Result::restart && pending.record && pending.attempts == 1);
    assert(execute(pending, Action::remove) == Result::removeRestart && !pending.record);
    Desktop noPark;
    noPark.noPark = true;
    assert(execute(noPark, Action::install) == Result::installed && noPark.record == created);
    assert(execute(noPark, Action::install) == Result::alreadyInstalled && noPark.attempts == 1);
}
void ownership() {
    assert(vendorId(L"root\\MttVDD") && vendorId(L"MttVDD") && !vendorId(L"MttVDD2"));
    assert(ours(L"Root\\LumaDirectDisplay\\0000"));
    for (auto id : {L"", L"ROOT\\MttVDD\\0000", L"PCI\\LumaDirectDisplay\\0000",
                    L"ROOT\\LumaDirectDisplay\\0000\\bogus", L"ROOT\\LumaDirectDisplay\\123"}) {
        Desktop d;
        d.record = Receipt{id, created.token};
        assert(execute(d, Action::remove) == Result::conflict && !d.removals && d.record);
    }
    Desktop d;
    d.record = Receipt{created.id, {}};
    assert(execute(d, Action::remove) == Result::conflict && !d.removals);
    d.record = created;
    d.registered = true;
    assert(execute(d, Action::remove) == Result::conflict && !d.removals);
    d.marked = true;
    d.record->token[0] ^= 1;
    assert(execute(d, Action::remove) == Result::conflict && !d.removals);
    d.record = created;
    d.registered = false;
    assert(execute(d, Action::install) == Result::stale && !d.installs && d.record);
    assert(execute(d, Action::remove) == Result::cleared && !d.record && !d.removals);
    Desktop other;
    other.foreignDevice = true;
    assert(execute(other, Action::install) == Result::foreign && other.log == "A");
    Desktop race;
    race.race = true;
    assert(execute(race, Action::install) == Result::conflict && race.log == "AS");
    Desktop wrong;
    wrong.allocated.id = L"ROOT\\DISPLAY\\0001";
    assert(execute(wrong, Action::install) == Result::conflict && !wrong.registered);
}
void rollback() {
    for (auto point :
         {Step::admin, Step::stage, Step::create, Step::registration, Step::mark, Step::bind, Step::save}) {
        Desktop d;
        d.failAt = point;
        try {
            execute(d, Action::install);
            assert(false);
        } catch (Step actual) {
            assert(actual == point);
        }
        assert(!d.record && !d.registered && !d.removals && !d.attempts);
        assert(d.cleanups == unsigned(point >= Step::mark));
    }
    Desktop d;
    d.mismatched = true;
    assert(execute(d, Action::install) == Result::rollbackFailed && !d.cleanups && !d.record);
    Desktop blocked;
    blocked.rollbackFails = true;
    blocked.failAt = Step::bind;
    assert(execute(blocked, Action::install) == Result::rollbackFailed && blocked.cleanups == 1);
    Desktop reboot;
    reboot.reboot = true;
    reboot.failAt = Step::save;
    assert(execute(reboot, Action::install) == Result::rollbackRestart && !reboot.record);
    Desktop keep;
    assert(execute(keep, Action::install) == Result::ready);
    keep.failAt = Step::remove;
    try {
        execute(keep, Action::remove);
        assert(false);
    } catch (Step actual) {
        assert(actual == Step::remove);
    }
    assert(keep.record == created && keep.registered && !keep.removals);
}
} // namespace
int main() {
    lifecycle();
    ownership();
    rollback();
    puts("PASS Windows display setup transaction, identity, protected removal, restart and rollback");
}
