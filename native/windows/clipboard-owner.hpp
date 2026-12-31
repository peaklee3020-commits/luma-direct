#pragma once
#include "platform.hpp"

namespace luma::filemove {
// Preferred DropEffect alone is only a suggestion. Limit native cuts to
// the Windows shell. Unknown and third-party producers still copy normally.
inline bool explorerSelection() {
    HWND owner = GetClipboardOwner();
    DWORD pid = 0;
    if (!owner || !GetWindowThreadProcessId(owner, &pid) || !pid)
        return false;
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!p)
        return false;
    wchar_t executable[MAX_PATH]{}, directory[MAX_PATH]{};
    DWORD n = MAX_PATH;
    bool ok = QueryFullProcessImageNameW(p, 0, executable, &n) != 0;
    CloseHandle(p);
    auto size = GetWindowsDirectoryW(directory, MAX_PATH);
    if (!ok || !size || size >= MAX_PATH)
        return false;
    std::wstring shell(directory, size);
    shell += L"\\explorer.exe";
    return CompareStringOrdinal(executable, int(n), shell.c_str(), int(shell.size()), TRUE) == CSTR_EQUAL;
}
} // namespace luma::filemove
