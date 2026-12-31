#pragma once
#include "../native/windows/display-ui.hpp"
#include "../native/windows/display-stream.hpp"
#include <cassert>
#include <cstdio>

// No HWND, registry, transport or GPU. Exercise the same layout and labels
// used by the bottom bar, fullscreen controls and connection details.
static void displayDetailsTest() {
    using namespace luma;
    using namespace displayUI;
    using std::wstring;
    static_assert(std::size(profiles) == 7 && profiles[1].maxEdge == 2560 && profiles[4].maxEdge == 2560);
    LDDisplayList screens{};
    const Profile cap{2560, 60, 64};
    auto summary = [&](Size received, Size area, bool native = false) {
        return resolution(cap, received, area, native, screens);
    };
    assert(profileName(2560) == L"2K (1440p)");
    assert(profileName(3840) == L"4K");
    auto small = summary({1920, 1080}, {1280, 720});
    for (auto text : {L"2K (1440p)", L"长边 2560", L"60 FPS", L"64 Mbps", L"1920 × 1080", L"1280 × 720",
                      L"66.7%", L"低于", L"F6"})
        assert(small.find(text) != wstring::npos);
    assert(small.find(L"驱动") == wstring::npos && small.find(L"物理") == wstring::npos);
    auto exact = summary({1440, 2560}, {1440, 2560});
    assert(exact.find(L"100%") != wstring::npos && exact.find(L"低于") == wstring::npos);
    auto crop = summary({1440, 2560}, {1080, 1920}, true);
    for (auto text : {L"1080 × 1920", L"100%", L"平移", L"F6"})
        assert(crop.find(text) != wstring::npos);
    assert(crop.find(L"缩小") == wstring::npos);
    assert(summary({}, {}).find(L'%') == wstring::npos);
    assert(summary({2560, 1440}, {}).find(L'%') == wstring::npos);
    assert(summary({2560, 1440}, {3840, 2160}).find(L"150%") != wstring::npos);

    screens.count = 1;
    screens.active = 304;
    screens.displays[0] = {304, 1920, 1080, LD_DISPLAY_MAIN | LD_DISPLAY_NEEDS_DRIVER};
    assert(summary({1920, 1080}, {1920, 1080}).find(L"驱动") != wstring::npos);
    screens.displays[0].flags = LD_DISPLAY_MAIN | LD_DISPLAY_UNAVAILABLE;
    auto unavailable = summary({1920, 1080}, {1920, 1080});
    assert(unavailable.find(L"主屏的实际分辨率") != wstring::npos &&
           unavailable.find(L"驱动") == wstring::npos);
    assert(tabs(screens, 5).count == 0);
    screens.displays[0].flags = LD_DISPLAY_MAIN;
    screens.count = LD_MAX_DISPLAYS;
    for (unsigned i = 1; i < LD_MAX_DISPLAYS; ++i)
        screens.displays[i] = {3000 + i, 1920, 1080, 0};
    screens.displays[15] = {2789, 2560, 1440, LD_DISPLAY_VIRTUAL};
    screens.active = screens.displays[14].id;
    screens.pending = 2789;
    assert(name(screens, 0) == L"主屏" && name(screens, 1).starts_with(L"副屏") &&
           name(screens, 15) == L"虚拟屏");
    assert(name(screens, 1) != name(screens, 2));
    auto busy = summary({1920, 1080}, {1920, 1080});
    assert(busy.find(L"切换") != wstring::npos && busy.find(L"虚拟屏") != wstring::npos);
    for (unsigned slots = 2; slots <= 5; ++slots) {
        auto visible = tabs(screens, slots);
        assert(visible.count == slots);
        assert(visible.has(14) && visible.has(15));
        for (unsigned i = 1; i < slots; ++i)
            assert(visible.indices[i] > visible.indices[i - 1]);
    }
    screens.pending = 0;
    assert(tabs(screens, 2).has(14));
    assert(tabs(screens, 0).count == 0);
    DisplayStream playback;
    assert(playback.observe(screens, 1));
    assert(!playback.observe(screens, 1));
    screens.displays[4].width = 1440;
    assert(!playback.observe(screens, 1)); // unrelated monitor
    screens.pending = screens.displays[1].id;
    assert(playback.observe(screens, 1) && playback.pending);
    assert(!playback.observe(screens, 1));
    screens.active = std::exchange(screens.pending, 0u);
    assert(playback.observe(screens, 2) && !playback.pending);
    assert(playback.source == screens.displays[1].id);
    assert(playback.observe(screens, 3)); // same size and ID, new video epoch
    assert(!playback.observe(screens, 3));
    puts("PASS Windows stream limits, received and visible pixels, F6 crop, display priority and fallback");
}
