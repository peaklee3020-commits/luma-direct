#pragma once
#include "platform.hpp"

namespace luma {
// A lock or secure prompt may temporarily put our desktop in the background.
// Never attach to, capture or switch another desktop.
inline bool desktopActive() {
    BOOL active = FALSE;
    auto current = GetThreadDesktop(GetCurrentThreadId());
    if (!current)
        return false;
    if (GetUserObjectInformationW(current, UOI_IO, &active, sizeof(active), nullptr))
        return active != FALSE;
    // Some compatibility runtimes lack UOI_IO. Only in that case compare
    // the two names within the same window station, using read-only access.
    auto error = GetLastError();
    if (error != ERROR_INVALID_PARAMETER && error != ERROR_CALL_NOT_IMPLEMENTED)
        return false;
    auto input = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    if (!input)
        return false;
    wchar_t a[256]{}, b[256]{};
    bool same = GetUserObjectInformationW(current, UOI_NAME, a, sizeof(a), nullptr) &&
                GetUserObjectInformationW(input, UOI_NAME, b, sizeof(b), nullptr) && a[0] &&
                wcsncmp(a, b, std::size(a)) == 0;
    CloseDesktop(input);
    return same;
}
} // namespace luma
