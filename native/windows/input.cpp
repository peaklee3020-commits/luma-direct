#include "platform.hpp"
#include "display-win.hpp"
#include "display-input.hpp"
#include "desktop-active.hpp"
#include "../shared/keyboard.hpp"

namespace luma {
static INPUT keyEvent(LDInput i) {
    INPUT event{};
    unsigned scan = toScan(i.x);
    if (!scan)
        return event;
    event.type = INPUT_KEYBOARD;
    event.ki.dwExtraInfo = sharedPointerOrigin.load();
    event.ki.wScan = WORD(scan & 0xff);
    event.ki.dwFlags =
        KEYEVENTF_SCANCODE | (i.y ? 0 : KEYEVENTF_KEYUP) | ((scan & 0x100) ? KEYEVENTF_EXTENDEDKEY : 0);
    return event;
}
static void nextInputSource() {
    sharedShell::action(sharedPointerOrigin.load());
    constexpr auto chord = inputSourceKeys(LD_WINDOWS);
    INPUT events[chord.size()]{};
    for (size_t i = 0; i < chord.size(); ++i)
        events[i] = keyEvent(chord[i]);
    // One SendInput call avoids interleaving the Win+Space sequence.
    const UINT sent = SendInput(UINT(chord.size()), events, sizeof(INPUT));
    if (sent == 1)
        SendInput(1, events + 3, sizeof(INPUT));
    else if (sent > 1 && sent < chord.size())
        SendInput(UINT(chord.size()) - sent, events + sent, sizeof(INPUT));
}
static void sendInput(LDInput i) {
    INPUT event{};
    // keyEvent sets the corresponding keyboard member for LD_KEY.
    event.mi.dwExtraInfo = sharedPointerOrigin.load();
    switch (i.kind) {
    case LD_IME:
        nextInputSource();
        return;
    case LD_KEY: {
        event = keyEvent(i);
        if (event.type != INPUT_KEYBOARD)
            return;
        sharedShell::action(event.ki.dwExtraInfo);
        break;
    }
    case LD_MOVE:
    case LD_DELTA:
        event.type = INPUT_MOUSE;
        event.mi.dx = i.x;
        event.mi.dy = i.y;
        event.mi.dwFlags =
            MOUSEEVENTF_MOVE | (i.kind == LD_MOVE ? MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK
                                                  : MOUSEEVENTF_MOVE_NOCOALESCE);
        break;
    case LD_BUTTON: {
        const DWORD down[] = {0,
                              MOUSEEVENTF_LEFTDOWN,
                              MOUSEEVENTF_RIGHTDOWN,
                              MOUSEEVENTF_MIDDLEDOWN,
                              MOUSEEVENTF_XDOWN,
                              MOUSEEVENTF_XDOWN};
        const DWORD up[] = {0,
                            MOUSEEVENTF_LEFTUP,
                            MOUSEEVENTF_RIGHTUP,
                            MOUSEEVENTF_MIDDLEUP,
                            MOUSEEVENTF_XUP,
                            MOUSEEVENTF_XUP};
        if (i.x < 1 || i.x > 5)
            return;
        sharedShell::action(event.mi.dwExtraInfo, i.x == 1, i.y != 0);
        event.type = INPUT_MOUSE;
        event.mi.dwFlags = i.y ? down[i.x] : up[i.x];
        if (i.x > 3)
            event.mi.mouseData = i.x == 4 ? XBUTTON1 : XBUTTON2;
        break;
    }
    case LD_WHEEL:
        event.type = INPUT_MOUSE;
        if (i.y) {
            event.mi.dwFlags = MOUSEEVENTF_WHEEL;
            event.mi.mouseData = DWORD(i.y);
            SendInput(1, &event, sizeof(event));
        }
        if (!i.x)
            return;
        event.mi.dwFlags = MOUSEEVENTF_HWHEEL;
        event.mi.mouseData = DWORD(i.x);
        break;
    default:
        return;
    }
    SendInput(1, &event, sizeof(event));
}
void inject(Connection link) {
    DisplayInput state;
    while (!link->stop) {
        {
            std::lock_guard guard(link->displayMutex);
            state.bind(link->display, sendInput);
        }
        Media event;
        int received = ld_receive(link->s, &event, 20);
        if (received < 0 || link->stop)
            break;
        // Keep the display stable until SendInput returns. A receive can
        // straddle a change even for two monitors with identical dimensions.
        std::lock_guard guard(link->displayMutex);
        auto& active = link->display;
        const bool sameDesktop = state.bind(active, sendInput);
        if (!sameDesktop || !received || link->stop ||
            (event.input.kind != LD_RESET && event.input_revision != ld_display_revision(link->s)))
            continue;
        if (!desktopActive()) {
            state.reset(sendInput);
            continue;
        }
        auto& monitor = active->monitor;
        if (!displays::attached(monitor) || active->desktop != displays::desktopBounds()) {
            state.reset(sendInput);
            continue;
        }
        state.route(event.input, sendInput, [&] {
            POINT p{};
            return GetCursorPos(&p) && monitor.area.contains(p.x, p.y);
        });
    }
    state.reset(sendInput);
}
} // namespace luma
