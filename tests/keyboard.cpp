// Translation only. No operating-system input or global event taps.
#include "../native/shared/keyboard.hpp"
#include <cassert>
#include <cstdio>
#include <vector>
using namespace luma;
struct Sink {
    std::vector<LDInput> keys;
    void input(unsigned kind, int x = 0, int y = 0) { keys.push_back({kind, x, y}); }
};
int main() {
    Sink sink;
    bool pressed[232]{};
    auto feed = [&](unsigned v, unsigned scan, bool down, bool repeat = false) {
        routeViewerKey(&sink, pressed, v, (scan << 16) | (unsigned(repeat) << 30), down);
    };
    feed(0x76, 0x41, true);
    feed(0x76, 0x41, true, true);
    feed(0x76, 0x41, false);
    assert(sink.keys.size() == 1 && sink.keys.front().kind == LD_IME);
    feed(0xa3, 0x11d, true);
    feed(0xa3, 0x11d, false);
    feed(0xa3, 0x11d, false);
    assert(sink.keys.size() == 3 && sink.keys[1].x == 228 && sink.keys[1].y == 1 && sink.keys[2].x == 228 &&
           sink.keys[2].y == 0);
    // A Windows IME can replace VK_F7 with VK_PROCESSKEY while preserving the
    // physical scan. A repeat or a normal VK_F7 release must not toggle again.
    sink.keys.clear();
    feed(0xe5, 0x41, true);
    feed(0xe5, 0x41, true, true);
    feed(0x76, 0x41, true);
    feed(0x76, 0x41, false);
    assert(sink.keys.size() == 1 && sink.keys[0].kind == LD_IME && !pressed[64]);
    feed(0xe5, 0x141, true);
    feed(0xe5, 0, true);
    assert(sink.keys.size() == 1);
    feed(0xe5, 0x1e, true);
    feed(0xe5, 0x1e, false);
    assert(sink.keys.size() == 3 && sink.keys[1].kind == LD_KEY && sink.keys[1].x == 4 &&
           sink.keys[2].kind == LD_KEY && sink.keys[2].y == 0);
    feed(0x76, 0x41, true);
    feed(0xe5, 0x41, false);
    assert(sink.keys.size() == 4 && sink.keys.back().kind == LD_IME && !pressed[64]);
    for (auto code : codes) {
        if (code.mac >= 0)
            assert(fromMac(code.mac) == int(code.hid));
        if (code.scan)
            assert(fromScan(code.scan) == int(code.hid));
    }
    assert(!fromScan(0));
    assert(fromMac(102) == 145 && fromMac(104) == 144);
    assert(fromMac(93) == 137 && fromMac(94) == 135);
    unsigned chosen = 0;
    assert(cycleInputSource(4, 1, [&](size_t k) {
        chosen = unsigned(k);
        return k != 2;
    }));
    assert(chosen == 3);
    assert(cycleInputSource(4, 3, [&](size_t k) {
        chosen = unsigned(k);
        return true;
    }));
    assert(chosen == 0);
    assert(!cycleInputSource(1, 0, [&](size_t) {
        assert(false);
        return true;
    }));
    assert(!cycleInputSource(0, 0, [&](size_t) {
        assert(false);
        return true;
    }));
    for (auto platform : {LD_MAC, LD_WINDOWS}) {
        auto chord = inputSourceKeys(platform);
        int mod = platform == LD_MAC ? 224 : 227;
        assert(chord[0].x == mod && chord[0].y == 1);
        assert(chord[1].x == 44 && chord[1].y == 1);
        assert(chord[2].x == 44 && chord[2].y == 0);
        assert(chord[3].x == mod && chord[3].y == 0);
    }
    // A held key generates repeat notices even after focus or screen changes.
    // Ignore an orphan repeat until a genuinely new press reaches the viewer.
    sink.keys.clear();
    feed(0x41, 0x1e, true, true);
    feed(0x41, 0x1e, false);
    assert(sink.keys.empty() && !pressed[4]);
    feed(0x41, 0x1e, true);
    feed(0x41, 0x1e, true, true);
    feed(0x41, 0x1e, false);
    assert(sink.keys.size() == 3 && !pressed[4]);
    puts("PASS viewer F7, right modifiers, paired releases and physical HID table");
}
