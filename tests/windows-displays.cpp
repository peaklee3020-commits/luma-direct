// Platform-independent fixtures. No monitor enumeration, device setup,
// window, screen capture, injection, or network is used by these tests.
#include "../native/windows/display-input.hpp"
#include <cstdio>

using namespace luma;
using namespace luma::displays;

static const Monitor primary{L"DISPLAY1", 11, {0, 0, 1920, 1080}, LD_DISPLAY_MAIN};
static const Monitor portrait{L"DISPLAY2", 12, {-1440, -600, 0, 1960}};
static const Monitor above{L"DISPLAY3", 13, {240, -1080, 2160, 0}};
static const Monitor external{L"DISPLAY4", 14, {1920, 0, 4480, 1440}, LD_DISPLAY_VIRTUAL};
static const Monitor right{L"DISPLAY5", 15, {4480, 0, 8320, 2160}};
static const Layout layout{{portrait, external, primary, above, right}, {-1440, -1080, 8320, 2160}};

static void directory() {
    Directory d;
    assert(d.update(layout, 0));
    const auto list = d.published();
    assert(list.count == 4 && list.active && !list.pending);
    assert(list.displays[0].flags == LD_DISPLAY_MAIN && d.main().name == primary.name);
    assert(d.active().area == primary.area && d.active().flags == LD_DISPLAY_MAIN);
    unsigned virtuals = 0;
    for (unsigned i = 0; i < list.count; ++i) {
        auto m = list.displays[i];
        assert(m.id && d.find(m.id));
        assert(m.width == unsigned(d.find(m.id)->area.width()));
        assert(m.height == unsigned(d.find(m.id)->area.height()));
        virtuals += bool(m.flags & LD_DISPLAY_VIRTUAL);
        for (unsigned j = 0; j < i; ++j)
            assert(m.id != list.displays[j].id);
    }
    assert(!virtuals);
    auto id = [&](const Monitor& target) {
        for (auto& m : d.current().monitors)
            if (m.name == target.name)
                return m.id;
        return 0u;
    };
    auto second = id(portrait);
    assert(second);
    d.select(second);
    auto changed = layout;
    std::reverse(changed.monitors.begin(), changed.monitors.end());
    assert(d.update(changed, 0));
    assert(d.active().id == second && d.active().area.width() == 1440 && d.active().area.height() == 2560);
    d.select(UINT32_MAX);
    assert(d.active().id == second);
    auto previous = d.active();
    changed.monitors.back().area = {-1080, 0, 0, 1920};
    assert(d.update(changed, 0));
    assert(d.active().id == second && !d.active().sameSource(previous));
    changed.monitors.pop_back();
    assert(d.update(changed, 0));
    assert(!d.find(second) && d.active().id == d.main().id);
    assert(d.update(layout, 0));
    assert(id(portrait) != second);
    d.select(second);
    assert(d.active().id == d.main().id);
    auto removed = id(above);
    d.select(removed);
    auto replacement = layout;
    replacement.monitors[3].handle = 777;
    assert(d.update(replacement, 0));
    assert(!d.find(removed) && d.active().id == d.main().id);
    d.select(id(right));
    changed = layout;
    changed.monitors.pop_back();
    assert(d.update(changed, LD_DISPLAY_UNAVAILABLE));
    assert(d.active().id == d.main().id && (d.main().flags & LD_DISPLAY_UNAVAILABLE));
    assert(d.update(changed, LD_DISPLAY_NEEDS_DRIVER));
    assert(d.main().flags == (LD_DISPLAY_MAIN | LD_DISPLAY_NEEDS_DRIVER));
    assert(!d.update({}, 0));
    assert(!d.update({{primary, primary}, primary.area}, 0));
    assert(!d.update({{external}, external.area}, 0));
    assert(!d.update({{primary, portrait}, primary.area}, 0));
    assert(d.published().count == 3);
    // The logical primary can carry the driver's name. It stays the main
    // tab and the mirror must not appear as a second selectable monitor.
    auto clone = primary;
    clone.flags |= LD_DISPLAY_VIRTUAL;
    clone.area = {0, 0, 3840, 2160};
    auto helper = external;
    helper.area = clone.area;
    assert(d.update({{helper, clone, portrait}, {-1440, -600, 3840, 2160}}, 0));
    assert(d.published().count == 2 && d.active().name == primary.name);
    assert(d.main().flags == LD_DISPLAY_MAIN && d.main().area.width() == 3840);
    assert(!id(helper) && id(portrait));
    Directory capped;
    auto many = layout;
    for (unsigned i = 0; i < 20; ++i)
        many.monitors.push_back({L"Extra" + std::to_wstring(i), 80 + i, {0, 0, 640, 360}});
    assert(capped.update(many, 0));
    assert(capped.published().count == LD_MAX_DISPLAYS && capped.main().name == primary.name &&
           capped.active().name == primary.name);
}

static void coordinates() {
    auto desktop = layout.desktop;
    for (auto& monitor : layout.monitors) {
        HostDisplay screen{monitor, desktop};
        auto area = monitor.area;
        for (int n = 0; n <= 65535; ++n) {
            LDInput pos{LD_MOVE, n, 65535 - n};
            assert(screen.absolute(pos));
            auto x = desktop.left + int(int64_t(pos.x) * desktop.width() / 65536);
            auto y = desktop.top + int(int64_t(pos.y) * desktop.height() / 65536);
            assert(area.contains(x, y));
            assert(x == area.left + int(std::lround(n * (area.width() - 1) / 65535.)));
            assert(y == area.top + int(std::lround((65535 - n) * (area.height() - 1) / 65535.)));
        }
        LDInput outside{LD_MOVE, -1, 0};
        assert(!screen.absolute(outside));
        outside = {LD_MOVE, 0, 65536};
        assert(!screen.absolute(outside));
    }
    auto size = fitSize(1440, 2560, 1920);
    assert(size.w == 1080 && size.h == 1920);
    size = fitSize(3840, 2160, 2560);
    assert(size.w == 2560 && size.h == 1440);
    size = fitSize(1920, 1080, 3840);
    assert(size.w == 1920 && size.h == 1080);
    HostDisplay wide{above, {-60001, -60001, 60000, 60000}};
    for (int n : {0, 1, 32768, 65534, 65535}) {
        LDInput point{LD_MOVE, n, n};
        assert(wide.absolute(point));
        assert(above.area.contains(int(int64_t(point.x) * 120001 / 65536) - 60001,
                                   int(int64_t(point.y) * 120001 / 65536) - 60001));
    }
}

static void switching() {
    DisplayInput state;
    std::vector<LDInput> sent;
    auto push = [&](LDInput e) { sent.push_back(e); };
    auto event = [&](LDInput e, bool inside = true) { state.route(e, push, [=] { return inside; }); };
    auto first = std::make_shared<HostDisplay>(primary, layout.desktop);
    auto second = std::make_shared<HostDisplay>(above, layout.desktop);
    assert(first->monitor.area.width() == second->monitor.area.width());
    assert(first->monitor.area.height() == second->monitor.area.height());
    event({LD_KEY, 4, 1});
    assert(sent.empty());
    assert(!state.bind(first, push) && state.bind(first, push));
    event({LD_KEY, 224, 1});
    event({LD_BUTTON, 1, 1});
    // Clearing before the IDR releases only input held by this connection.
    assert(!state.bind({}, push));
    assert(sent.size() == 4 && sent[2].kind == LD_BUTTON && !sent[2].y && sent[3].kind == LD_KEY &&
           sent[3].x == 224 && !sent[3].y);
    sent.clear();
    event({LD_MOVE, 123, 234});
    event({LD_BUTTON, 1, 1});
    event({LD_IME, 0, 0});
    assert(sent.empty());
    assert(!state.bind(second, push) && state.bind(second, push));
    event({LD_BUTTON, 1, 0});
    event({LD_KEY, 224, 0});
    event({LD_BUTTON, 1, 1}, false);
    event({LD_WHEEL, 0, -120}, false);
    assert(sent.empty());
    event({LD_DELTA, 3, -5}, false);
    assert(sent.size() == 2 && sent[0].kind == LD_MOVE && sent[1].kind == LD_DELTA && sent[1].x == 3 &&
           sent[1].y == -5);
    event({LD_BUTTON, 1, 1});
    event({LD_BUTTON, 1, 0}, false);
    event({LD_IME, 0, 0});
    assert(sent.size() == 5 && sent.back().kind == LD_IME);
    event({LD_KEY, 225, 1});
    assert(!state.bind(first, push));
    assert(sent.size() == 7 && sent.back().kind == LD_KEY && !sent.back().y);
    event({LD_RESET, 0, 0});
    assert(sent.size() == 7);
}
int main() {
    directory();
    coordinates();
    switching();
    puts("PASS Windows physical tabs, primary clone, hotplug, portrait, absolute input and switch isolation");
}
