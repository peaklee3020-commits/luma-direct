// No screen, system power or input APIs are called by this fixture. The
// capture loop and OpenH264 keyframes use the same code as the installed app.
#include "../native/windows/codec.hpp"
#include "../native/windows/display-win.hpp"
#include "../native/windows/virtual-display.hpp"
#include "../native/shared/motion.hpp"
#include <cassert>
#include <cstdio>

namespace luma {
namespace fixture {
using namespace std::chrono_literals;
static Connection link;
enum Phase { locked, first, absent, resumed, stopping };
static Phase phase = locked;
static Clock::time_point start;
static unsigned seen[5]{}, scans = 0;
static bool failPower = false;
static std::vector<EXECUTION_STATE> power;
static EXECUTION_STATE requireAwake(EXECUTION_STATE state) {
    power.push_back(state);
    return failPower ? 0 : ES_CONTINUOUS;
}
static DWORD queryError = 0;
static bool alternate = false;
static int opened = 0, closed = 0;
[[maybe_unused]] static HDESK openDesk(DWORD flags, BOOL inherit, ACCESS_MASK access) {
    assert(!flags && !inherit && access == DESKTOP_READOBJECTS);
    ++opened;
    return reinterpret_cast<HDESK>(2);
}
[[maybe_unused]] static BOOL closeDesk(HDESK obj) {
    assert(obj == reinterpret_cast<HDESK>(2));
    ++closed;
    return TRUE;
}
static BOOL desktop(HDESK obj, int index, void* out, DWORD size, DWORD*) {
    if (index == UOI_NAME) {
        auto name = (alternate && obj == reinterpret_cast<HDESK>(2)) ? L"Other" : L"Test";
        assert(size >= 12);
        wcscpy(static_cast<wchar_t*>(out), name);
        return TRUE;
    }
    assert(index == UOI_IO && size == sizeof(BOOL));
    if (queryError) {
        SetLastError(queryError);
        return FALSE;
    }
    *static_cast<BOOL*>(out) = phase != locked && phase != stopping;
    return TRUE;
}
static void tick(DWORD ms) {
    if (phase == locked || phase == absent || phase == stopping) {
        assert(!link->display);
        assert(ms <= 1000);
    }
    Sleep(ms);
    auto age = Clock::now() - start;
    assert(age < 29s);
    if (phase == locked && age > 2s)
        phase = first;
    if (phase == absent && age > 21s)
        phase = resumed;
    if (phase == stopping && age > 1200ms)
        link->stop = true;
}
static bool video(const uint8_t* data, size_t len, unsigned w, unsigned h, unsigned codec, bool key) {
    // Only a new key picture may replace a protected desktop or prior source.
    assert(codec == LD_AVC && key && len && data && !link->display);
    if (phase == first || phase == resumed)
        assert(w == 640 && h == 360);
    else
        assert(w == 960 && h == 540);
    LDConfig cfg{LD_MAC, 1920, 60, 10, LD_AVC, 0};
    SoftwareAVC decoder;
    auto input = sampleWithBytes(data, len);
    assert(input && decoder.setup(false, {w, h}, cfg) && decoder.process(input.Get(), true, 0));
    ++seen[phase];
    return true;
}
} // namespace fixture
namespace displays {
inline Layout testLayout(const Layout&, bool) {
    ++fixture::scans;
    if (fixture::phase == fixture::absent)
        return {};
    const Bounds area{0, 0, 640, 360};
    return {{{L"Synthetic", 1, area, LD_DISPLAY_MAIN}}, area};
}
} // namespace displays
struct FakeDisplay {
    FakeDisplay(LDConfig, const Connection&) {}
    bool fallback() const { return false; }
    unsigned failureFlag(int, int) const { return 0; }
};
struct FakeDevice : Device {
    void init(const displays::Monitor* = nullptr) {}
};
class SyntheticScreen {
  public:
    SyntheticScreen(Device&) {}
    bool init(unsigned, const displays::Monitor&, bool) { return true; }
    Size dimensions() const { return {640, 360}; }
    bool usesGdi() const { return false; }
    bool available() const { return true; }
    bool sendStill(LDSession*, bool = false) const { return false; }
    Sample makeSample(bool) const {
        Bytes nv(640 * 360 * 3 / 2, 128);
        return sampleWithBytes(nv.data(), nv.size());
    }
    int acquire(unsigned, bool) {
        using namespace fixture;
        assert(phase == first || phase == resumed);
        if (!seen[phase])
            return 1;
        assert(fixture::link->display && fixture::link->width == 640);
        if (phase == resumed) {
            fixture::link->stop = true;
            return -1;
        }
        phase = absent;
        start = Clock::now();
        return -1;
    }
};
} // namespace luma

#define VirtualDisplay FakeDisplay
#define Device FakeDevice
#define Screen SyntheticScreen
#define enumerate testLayout
#define GetThreadDesktop(...) reinterpret_cast<HDESK>(1)
#define OpenInputDesktop(...) fixture::openDesk(__VA_ARGS__)
#define CloseDesktop(...) fixture::closeDesk(__VA_ARGS__)
#define GetUserObjectInformationW(...) fixture::desktop(__VA_ARGS__)
#define SetThreadExecutionState(...) fixture::requireAwake(__VA_ARGS__)
#define Sleep(ms) fixture::tick(ms)
#define ld_supports_displays(s) 0
#define ld_take_display(s) 0
#define ld_wants_frame(s) 1u
#define ld_stats(s)                                                                                          \
    LDStats {                                                                                                \
    }
#define ld_video(s, ...) fixture::video(__VA_ARGS__)
#include "../native/windows/stream.cpp"
#undef ld_video
#undef ld_stats
#undef ld_wants_frame
#undef ld_supports_displays
#undef ld_take_display
#undef Sleep
#undef SetThreadExecutionState
#undef GetUserObjectInformationW
#undef GetThreadDesktop
#undef OpenInputDesktop
#undef CloseDesktop
#undef enumerate
#undef Screen
#undef Device
#undef VirtualDisplay

int main() {
    using namespace luma;
    namespace f = luma::fixture;
    setbuf(stdout, nullptr);
    f::queryError = ERROR_ACCESS_DENIED;
    assert(!desktopActive() && f::opened == 0);
    f::queryError = ERROR_INVALID_PARAMETER;
    assert(desktopActive() && f::opened == 1 && f::closed == 1);
    f::alternate = true;
    assert(!desktopActive() && f::opened == 2 && f::closed == 2);
    f::queryError = 0;
    puts("PASS unavailable UOI_IO accepts only the same desktop; access denial never falls through");
    auto run = [] {
        f::link = std::make_shared<Link>(nullptr);
        f::start = Clock::now();
        capture(f::link, {LD_MAC, 1920, 60, 10, LD_AVC, 0}, [](std::string error) {
            fprintf(stderr, "Unexpected disconnect %s\n", error.c_str());
            abort();
        });
        assert(f::link->stop && !f::link->display);
        f::link.reset();
    };
    run();
    for (auto p : {f::locked, f::first, f::absent, f::resumed})
        assert(f::seen[p] == 1);
    assert(f::scans < 70);
    assert(f::power.size() == 2 && (f::power.front() & ES_DISPLAY_REQUIRED) &&
           f::power.back() == ES_CONTINUOUS);
    puts("PASS Windows locked startup, 21s no output, isolated wait IDRs, input gated and desktop resumed");
    f::phase = f::stopping;
    f::failPower = true;
    run();
    assert(f::power.size() == 3 && f::seen[f::stopping] == 1);
    puts("PASS power request denied, explicit disconnect stops waiting without overriding system settings");
}
