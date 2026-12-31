// Optional live GitHub check, only with the installed app in a clean Wine test prefix.
// No UI messages are sent to any other process and no sharing service is started.
#include "../native/windows/platform.hpp"
#include "../native/windows/resource.h"
#include "../native/windows/tray.hpp"
#include <cstdio>
#include <cassert>
using std::wstring;
struct TestWindow {
    DWORD pid;
    const wchar_t* type;
    HWND found = nullptr;
    static BOOL CALLBACK search(HWND w, LPARAM data) {
        auto* test = reinterpret_cast<TestWindow*>(data);
        DWORD process = 0;
        GetWindowThreadProcessId(w, &process);
        wchar_t name[128]{};
        if (process == test->pid && IsWindowVisible(w) && GetClassNameW(w, name, 128) &&
            !wcscmp(name, test->type)) {
            test->found = w;
            return FALSE;
        }
        return TRUE;
    }
    HWND wait() {
        for (unsigned i = 0; i < 200 && !found; i++) {
            EnumWindows(search, reinterpret_cast<LPARAM>(this));
            Sleep(50);
        }
        return found;
    }
};
wstring label(HWND w) {
    wchar_t s[512]{};
    SendMessageW(w, WM_GETTEXT, 512, (LPARAM)s);
    return s;
}
int wmain(int argc, wchar_t** argv) {
    if (argc != 2 || !GetProcAddress(GetModuleHandleW(L"ntdll"), "wine_get_version") ||
        !getenv("LUMA_UPDATE_FIXTURE"))
        return 2;
    setbuf(stdout, nullptr);
    for (int launch = 0; launch < 2; ++launch) {
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION p{};
        // A rollback must reach the main event loop without waiting for someone
        // to dismiss a modal message. The second run also exercises that path.
        wstring command = L"\"" + wstring(argv[1]) + L"\"";
        if (launch)
            command += L" --update-failed";
        assert(
            CreateProcessW(argv[1], command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &p));
        TestWindow main{p.dwProcessId, L"LumaHome"}, sheet{p.dwProcessId, L"#32770"};
        HWND home = main.wait();
        if (!home) {
            // Only clean up our own isolated test process if it is stalled.
            TerminateProcess(p.hProcess, 1);
            fputs("The installed client did not reach its home window unassisted\n", stderr);
            return 1;
        }
        auto button = GetDlgItem(home, UPDATE_ENTRY);
        assert(button && IsWindowVisible(button) && IsWindowEnabled(button));
        assert(label(button) == (launch ? L"升级失败" : L"检查更新"));
        PostMessageW(button, BM_CLICK, 0, 0);
        HWND dialog = sheet.wait();
        assert(dialog && GetDlgItem(dialog, UPDATE_HEADING));
        auto automatic = GetDlgItem(dialog, UPDATE_AUTO);
        assert(SendMessageW(automatic, BM_GETCHECK, 0, 0) == (launch ? BST_UNCHECKED : BST_CHECKED));
        SendMessageW(automatic, BM_CLICK, 0, 0);
        assert(SendMessageW(automatic, BM_GETCHECK, 0, 0) == (launch ? BST_CHECKED : BST_UNCHECKED));
        HWND action = GetDlgItem(dialog, IDOK);
        for (int n = 0; n < 440 && !IsWindowEnabled(action); ++n)
            Sleep(100);
        assert(IsWindowEnabled(action));
        assert(label(GetDlgItem(dialog, UPDATE_HEADING)) == L"已是最新版本");
        assert(label(action) == L"重新检查");
        SendMessageW(dialog, WM_COMMAND, IDCANCEL, 0);
        for (int n = 0; n < 30 && !IsWindowEnabled(home); ++n)
            Sleep(50);
        assert(IsWindowEnabled(home));
        PostMessageW(home, WM_SYSCOMMAND, luma::tray::Exit, 0);
        assert(WaitForSingleObject(p.hProcess, 12000) == WAIT_OBJECT_0);
        CloseHandle(p.hThread);
        CloseHandle(p.hProcess);
        printf("PASS installed WinHTTP update UI and saved checkbox after launch %d\n", launch + 1);
    }
}
