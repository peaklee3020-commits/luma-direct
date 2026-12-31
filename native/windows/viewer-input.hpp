#pragma once
#include "platform.hpp"
#include <imm.h>
#include <optional>

namespace luma::viewerInput {
inline bool surface(HWND viewer, HWND video, HWND w) {
    return w && (w == viewer || w == video);
}
inline bool focused(HWND viewer, HWND video) {
    return viewer && GetForegroundWindow() == viewer && surface(viewer, video, GetFocus());
}
inline bool key(UINT msg) {
    return msg == WM_KEYDOWN || msg == WM_KEYUP || msg == WM_SYSKEYDOWN || msg == WM_SYSKEYUP;
}
inline bool fromSharedDesktop(UINT msg) {
    const bool input = (msg >= WM_KEYFIRST && msg <= WM_KEYLAST) ||
                       (msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST) ||
                       (msg >= WM_NCMOUSEMOVE && msg <= WM_NCXBUTTONDBLCLK);
    return input && sharedOrigin(ULONG_PTR(GetMessageExtraInfo()));
}
inline bool sharedCommand(UINT msg) {
    return (msg == WM_SYSCOMMAND || msg == WM_COMMAND || msg == WM_HOTKEY || msg == WM_CLOSE ||
            msg >= WM_APP) &&
           sharedOrigin(ULONG_PTR(GetMessageExtraInfo()));
}
// Only the two non-editable remote surfaces consume physical scan codes.
// Dialogs, the home screen, and local text fields still use normal translation.
inline bool directKey(HWND viewer, HWND video, const MSG& msg) {
    return key(msg.message) && surface(viewer, video, msg.hwnd);
}

inline std::optional<LRESULT> localComposition(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE:
    case WM_SETFOCUS:
        // Never close or modify the shared default IME context. Detach this
        // window only, including when a language change restored the default.
        ImmAssociateContext(w, nullptr);
        break;
    case WM_INPUTLANGCHANGE: {
        auto result = DefWindowProcW(w, msg, wp, lp);
        ImmAssociateContext(w, nullptr);
        return result;
    }
    case WM_IME_SETCONTEXT:
        return DefWindowProcW(w, msg, wp, 0);
    // A late IME notification must not cause DefWindowProc to open the
    // candidate UI or synthesize a second key alongside the physical key.
    case WM_IME_STARTCOMPOSITION:
    case WM_IME_COMPOSITION:
    case WM_IME_ENDCOMPOSITION:
    case WM_IME_CHAR:
    case WM_IME_KEYDOWN:
    case WM_IME_KEYUP:
    case WM_IME_NOTIFY:
    case WM_IME_REQUEST:
    case WM_CHAR:
    case WM_SYSCHAR:
    case WM_DEADCHAR:
    case WM_SYSDEADCHAR:
        return 0;
    case WM_UNICHAR:
        return wp == UNICODE_NOCHAR;
    }
    return std::nullopt;
}
} // namespace luma::viewerInput
