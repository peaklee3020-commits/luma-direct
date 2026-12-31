#pragma once
#include "../native/shared/keyboard.hpp"

// Windows sends the shortcut while the synthetic local clipboard is still
// locked by the producer. The worker cannot have polled this copy yet.
#ifdef _WIN32
static void trackTestCopies(const luma::Connection& c) {
    ld_copy_observed(c->s, local_board::change.load(), 0);
    c->pasteKey = [](LDSession* session, LDInput event) {
        ld_input_at_copy(session, event, local_board::change.load());
    };
}
static void pasteImmediately(const luma::Connection& c) {
    bool pressed[232]{};
    luma::routeViewerKey(c, pressed, VK_CONTROL, 0x1du << 16, true);
    luma::routeViewerKey(c, pressed, 'V', 0x2fu << 16, true);
    luma::routeViewerKey(c, pressed, 'V', 0x2fu << 16, false);
    luma::routeViewerKey(c, pressed, VK_CONTROL, 0x1du << 16, false);
}
#else
static void expectAfterWrite(const luma::Connection& c, bool last = true, bool retry = false) {
    // The original modifier has been released before the remote system
    // can confirm the write. A fresh, complete Command+V must follow.
    const LDInput expected[] = {{LD_KEY, 227, 1}, {LD_KEY, 227, 0}, {LD_KEY, 227, 1},
                                {LD_KEY, 25, 1},  {LD_KEY, 25, 0},  {LD_KEY, 227, 0}};
    unsigned index = 0;
    for (auto key : expected) {
        luma::Media m;
        if (retry && index++ == 2) {
            // The first paste expired. The Windows test will issue a fresh
            // Ctrl+V 950 ms after delivery, well beyond this quiet interval.
            assert(ld_receive(c->s, &m, 260) == 0);
        }
        assert(ld_receive(c->s, &m, 2400) == 1);
        assert(m.input.kind == key.kind && m.input.x == key.x && m.input.y == key.y);
    }
    if (last) {
        luma::Media duplicate;
        assert(ld_receive(c->s, &duplicate, 30) == 0);
    }
    puts(retry ? "PASS expired Ctrl+V stays canceled, only the new paste arrives"
               : "PASS early Windows Ctrl+V defers exactly one Mac Command+V until the native write");
}
#endif
