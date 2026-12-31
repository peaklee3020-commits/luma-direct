#pragma once
#include "../native/shared/common.hpp"
#include "../native/shared/keyboard.hpp"
#include <cstdio>
namespace luma {
// Use both native input tables and the actual encrypted transport. The
// host consumes the events without forwarding anything to the OS.
inline void exerciseKeys(const Connection& link, bool host, int local) {
    if (!host) {
        bool pressed[232]{};
        auto event = [&](int usage, bool down) {
            if (local == LD_WINDOWS) {
                routeViewerKey(link, pressed, usage == 64 ? 0x76u : 0u, toScan(usage) << 16, down);
            } else if (usage == 64) {
                if (down)
                    link->input(LD_IME);
            } else {
                int physical = fromMac(toMac(usage));
                assert(physical == usage);
                link->input(LD_KEY, physical, down);
            }
        };
        auto chord = [&](std::initializer_list<int> keys) {
            for (auto k : keys)
                event(k, true);
            for (auto p = keys.end(); p != keys.begin();)
                event(*--p, false);
        };
        chord({64});
        if (local == LD_WINDOWS) {
            // The controller IME can mask the first F7 message. A repeated
            // keydown and the unmasked keyup must not send a second switch,
            // leak a raw key, or leave a modifier held on the Mac.
            constexpr auto scan = 0x41u << 16;
            routeViewerKey(link, pressed, 0xe5u, scan, true);
            routeViewerKey(link, pressed, 0xe5u, scan | (1u << 30), true);
            routeViewerKey(link, pressed, 0x76u, scan, false);
            assert(!pressed[64]);
        }
        chord({224, 44});
        if (local == LD_WINDOWS) {
            chord({228, 44});      // Right Ctrl+Space -> Right Cmd+Space
            chord({227, 44});      // Win+Space still switches IME
            chord({224, 79});      // Ctrl+Right
            chord({224, 225, 74}); // Ctrl+Shift+Home
            chord({224, 28});      // Ctrl+Y
            chord({226, 80});      // Alt+Left
            chord({226, 61});      // Alt+F4
            chord({226, 43});      // Alt+Tab
        } else {
            chord({226, 79});      // Option+Right
            chord({227, 225, 82}); // Cmd+Shift+Up
            chord({227, 225, 29}); // Cmd+Shift+Z
            chord({227, 47});      // Cmd+[
            chord({227, 20});      // Cmd+Q
            chord({227, 43});      // Cmd+Tab
        }
        link->input(LD_SWITCH_APP);
        link->setGameMode(true);
        chord({224, 79});
        event(224, true);
        link->input(LD_WHEEL, 0, 120);
        event(224, false);
        link->setGameMode(false);
        chord({227});
        link->input(LD_MOVE, 4123, 7993);
        return;
    }
    using Chord = std::pair<unsigned, int>;
    const std::vector<Chord> mac = {{8, 44}, {128, 44}, {4, 79}, {10, 82}, {10, 29},
                                    {8, 47}, {8, 20},   {8, 43}, {8, 43},  {1, 79}};
    const std::vector<Chord> win = {{1, 79}, {3, 74}, {1, 28}, {4, 80}, {4, 61}, {4, 43}, {4, 43}, {1, 79}};
    std::vector<Chord> delivered;
    unsigned ime = 0, modifiers = 0, resets = 0, wheels = 0;
    bool held[224]{};
    auto verifyReleased = [&] {
        assert(!modifiers);
        for (bool key : held)
            assert(!key);
    };
    for (;;) {
        Media packet;
        assert(ld_receive(link->s, &packet, 1000) == 1);
        auto input = packet.input;
        if (input.kind == LD_MOVE) {
            assert(input.x == 4123 && input.y == 7993);
            break;
        }
        if (input.kind == LD_RESET) {
            verifyReleased();
            ++resets;
            continue;
        }
        if (input.kind == LD_IME) {
            verifyReleased();
            ++ime;
            continue;
        }
        if (input.kind == LD_WHEEL) {
            assert(modifiers == 1 && input.x == 0 && input.y == 120);
            ++wheels;
            continue;
        }
        assert(input.kind == LD_KEY && input.x >= 4 && input.x <= 231);
        if (input.x >= 224) {
            auto bit = 1u << (input.x - 224);
            assert(bool(modifiers & bit) != bool(input.y));
            modifiers ^= bit;
        } else {
            assert(held[input.x] != bool(input.y));
            held[input.x] = bool(input.y);
            if (input.y)
                delivered.emplace_back(modifiers, input.x);
        }
    }
    verifyReleased();
    assert(ime == (local == LD_MAC ? 3u : 2u) && resets == 2 && wheels == 1);
    assert(delivered == (local == LD_MAC ? mac : win));
    puts("PASS cross-OS Ctrl+Space -> Cmd+Space, F7, IME, word navigation, selection, redo, history, app "
         "switching, quit, physical "
         "keys");
}
} // namespace luma
