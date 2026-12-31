// No OS calls. The fake backend can expose intermediate CCD states that are
// unsafe to reproduce by changing the displays of a live Windows session.
#include "../native/windows/primary-desktop.hpp"
#include <cassert>
#include <cstdio>

using namespace luma::vdd;
namespace {
const std::wstring instance = L"ROOT\\LumaDirectDisplay\\0000";
constexpr Endpoint driver{30, 0, 300};
const Surface mainScreen{{10, 0, 100}, L"main", {0, 0, 1920, 1080, 60, 4, 1}, 1920, 1080, 60, 1, true};
const Surface right{{10, 1, 101}, L"right", {1920, -400, 1440, 2560, 75, 4, 2}, 2560, 1440, 75, 1, true};
const Surface left{{20, 0, 200}, L"left", {-1920, 0, 1920, 1080, 144, 4, 1}, 1920, 1080, 144, 1, false};
const Desktop original{right, mainScreen, left};
enum class Fault { none, reject, partial, wrongSize, extended, badSignal, invisible, unplug, stop };
struct Platform {
    struct Snapshot {
        Desktop desktop;
    };
    Desktop current = original;
    std::wstring id = instance;
    std::vector<unsigned> rates;
    std::optional<Endpoint> spare = driver;
    unsigned validates = 0, applies = 0, restores = 0, checks = 0, failedRestores = 0;
    bool only60 = false, stop = false, editOnValidate = false, editOnRestore = false;
    Fault fault = Fault::none;
    Snapshot read() const { return {current}; }
    bool cancelled() const { return stop; }
    void wait() const {}
    std::wstring owner() const { return id; }
    bool visible(const Desktop& desktop) const {
        return desktop.size() == original.size() && (fault != Fault::invisible || current == original);
    }
    std::vector<unsigned> nativeRates(const Snapshot&, unsigned, unsigned, unsigned) const { return rates; }
    std::optional<Endpoint> parked(const Snapshot&, const std::wstring& requested) {
        assert(requested == instance);
        ++checks;
        return spare;
    }
    bool set(const Snapshot& before, const Request* r, bool validate) {
        assert(before.desktop.size() == original.size());
        if (!r) {
            if (validate) {
                if (failedRestores) {
                    --failedRestores;
                    return false;
                }
                if (editOnRestore)
                    current[0].mode.hz = 90;
            } else {
                ++restores;
                current = before.desktop;
            }
            return true;
        }
        if (validate) {
            ++validates;
            if (editOnValidate)
                current[0].mode.y += 12;
            return fault != Fault::reject && (!only60 || r->rate == 60);
        }
        assert(validates > applies && !stop);
        ++applies;
        current = r->desktop;
        auto& primary = current[1];
        assert(primary.primary() && primary.connector == L"main");
        assert(current[0].mode.x == int(primary.mode.width));
        assert(current[0].mode.y == -400 && current[0].mode.rotation == 2 && current[0].mode.hz == 75);
        assert(current[2] == left);
        if (r->mirror) {
            assert(*r->mirror == driver);
            Surface extra{driver,  L"MttVDD", primary.mode, primary.mode.width, primary.mode.height,
                          r->rate, 1,         true};
            extra.mode.hz = r->rate;
            if (fault == Fault::extended)
                extra.mode.x = 6000;
            if (fault == Fault::badSignal)
                extra.panelWidth = 1920;
            current.push_back(extra);
        } else {
            primary.mode.hz = r->rate;
            primary.panelWidth = primary.mode.width;
            primary.panelHeight = primary.mode.height;
        }
        if (fault == Fault::wrongSize)
            current[1].mode.width = 1280;
        if (fault == Fault::unplug)
            current.erase(current.begin());
        if (fault == Fault::stop)
            stop = true;
        return fault != Fault::partial;
    }
};
void nativeAndMirror() {
    for (auto [w, h] : {std::pair{2560u, 1440u}, std::pair{3840u, 2160u}}) {
        Platform panel;
        panel.rates = {120, 60};
        panel.id.clear();
        {
            Lease lease(panel);
            assert(lease.start(w, h, 120) == Result::ready);
            assert(panel.applies == 1 && !panel.checks && panel.current.size() == 3);
            assert(panel.current[1].mode.width == w && panel.current[1].mode.height == h);
        }
        assert(panel.restores == 1 && panel.current == original);
        Platform clone;
        clone.only60 = true;
        {
            Lease lease(clone);
            assert(lease.start(w, h, 120) == Result::ready);
            assert(clone.validates == 2 && clone.applies == 1 && clone.current.size() == 4);
            auto& primary = clone.current[1];
            auto& helper = clone.current.back();
            assert(primary.primary() && helper.primary() && primary.mode == helper.mode);
            assert(primary.panelWidth == 1920 && helper.panelWidth == w && helper.panelHeight == h);
        }
        assert(clone.restores == 1 && clone.current == original);
    }
    Platform exact;
    exact.current = resizePrimary(original, 3840, 2160);
    Lease lease(exact);
    assert(lease.start(3840, 2160, 120) == Result::ready && !exact.validates && !exact.checks);
}
void failures() {
    for (auto error : {Fault::reject, Fault::partial, Fault::wrongSize, Fault::extended, Fault::badSignal,
                       Fault::invisible, Fault::stop}) {
        Platform d;
        d.fault = error;
        {
            Lease lease(d);
            assert(lease.start(3840, 2160, 60) == Result::unavailable);
            assert(d.current == original);
        }
        assert(d.applies == d.restores && d.applies == unsigned(error != Fault::reject));
    }
    Platform noDriver;
    noDriver.id.clear();
    Lease absent(noDriver);
    assert(absent.start(2560, 1440, 60) == Result::needsDriver && !noDriver.applies);
    for (int i = 0; i < 7; ++i) {
        Platform d;
        switch (i) {
        case 0:
            d.stop = true;
            break;
        case 1:
            d.spare.reset();
            break;
        case 2:
            d.id = L"ROOT\\Display\\0001";
            break;
        case 3:
            d.current[1].virtualAware = false;
            break;
        case 4:
            d.spare = mainScreen.key;
            break;
        case 5:
            d.editOnValidate = true;
            break;
        case 6:
            d.current[0].mode.x = 100;
            break;
        }
        Lease lease(d);
        assert(lease.start(2560, 1440, 120) == Result::unavailable && !d.applies);
    }
    Platform unsupported;
    Lease ignore(unsupported);
    assert(ignore.start(2048, 1080, 60) == Result::unavailable && !unsupported.validates);
    Platform limitedEncoder;
    limitedEncoder.failedRestores = 2;
    Lease retry(limitedEncoder);
    assert(retry.start(3840, 2160, 60) == Result::ready);
    assert(retry.fallback() && limitedEncoder.current == original);
    assert(!retry.fallback() && limitedEncoder.restores == 1);
}
void edits() {
    for (int i = 0; i < 6; ++i) {
        Platform d;
        {
            Lease lease(d);
            assert(lease.start(2560, 1440, 60) == Result::ready);
            switch (i) {
            case 0:
                d.current[0].mode.rotation = 3;
                break;
            case 1:
                d.current[1].mode.hz = 144;
                break;
            case 2:
                d.current[1].connector = L"replacement";
                break;
            case 3:
                d.id.clear();
                break;
            case 4:
                d.editOnRestore = true;
                break;
            case 5:
                d.current.pop_back();
                break;
            }
        }
        assert(!d.restores && d.current != original);
    }
    Platform unplugged;
    unplugged.fault = Fault::unplug;
    Lease lease(unplugged);
    assert(lease.start(2560, 1440, 60) == Result::unavailable && !unplugged.restores);
}
void geometry() {
    auto bottom = left;
    bottom.mode.x = 0;
    bottom.mode.y = 1080;
    auto below = bottom;
    below.key.target++;
    below.mode.y = 2160;
    auto moved = resizePrimary({bottom, mainScreen, below}, 3840, 2160);
    assert(moved.size() == 3 && moved[0].mode.y == 2160 && moved[2].mode.y == 3240);
    auto overlapping = original;
    overlapping[0].mode.x = 0;
    assert(resizePrimary(overlapping, 2560, 1440).empty());
    auto detached = original;
    detached[0].mode.x = 32000;
    assert(resizePrimary(detached, 2560, 1440).empty());
    auto same = mainScreen;
    same.key = driver;
    assert(resizePrimary({mainScreen, same}, 2560, 1440).empty());
}

struct Installer {
    Topology layout{{{L"main", mainScreen.mode, false, false, true, false, true},
                     {L"spare", right.mode, true, true, false, false, true}}};
    unsigned saves = 0;
    bool race = false;
    void wait() const {}
    Topology read(const std::wstring&) const { return layout; }
    bool detach(const std::wstring& name, bool validate) {
        assert(name == L"spare");
        if (validate) {
            if (race)
                layout.outputs.back().owned = false;
            return true;
        }
        ++saves;
        layout.outputs.back().mode = {};
        layout.outputs.back().visible = false;
        return true;
    }
};
void installer() {
    Installer d;
    assert(park(d, instance) && d.saves == 1);
    assert(park(d, instance) && d.saves == 1);
    Installer race;
    race.race = true;
    assert(!park(race, instance) && !race.saves);
    Installer primary;
    primary.layout.outputs.back().primary = true;
    assert(!park(primary, instance) && !primary.saves);
    assert(!park(primary, L"Root\\MttVDD\\0000"));
}
} // namespace
int main() {
    nativeAndMirror();
    failures();
    edits();
    geometry();
    installer();
    puts(
        "PASS Windows primary desktop, exact native modes, virtual clone, readback, rollback and user edits");
}
