// Launch the installed build in a test prefix. Only interact with windows
// created by this child process. Never start a sharing session.
#include "../native/windows/platform.hpp"
#include "../native/windows/resource.h"
#include "../native/windows/tray.hpp"
#include <cstdio>
struct Search {
    DWORD pid;
    const wchar_t* cls;
    HWND result;
};
BOOL CALLBACK visit(HWND hwnd, LPARAM param) {
    Search& query = *reinterpret_cast<Search*>(param);
    DWORD owner = 0;
    GetWindowThreadProcessId(hwnd, &owner);
    if (owner == query.pid && IsWindowVisible(hwnd)) {
        wchar_t name[100]{};
        GetClassNameW(hwnd, name, 100);
        if (!wcscmp(name, query.cls)) {
            query.result = hwnd;
            return FALSE;
        }
    }
    return TRUE;
}
HWND findWindow(DWORD pid, const wchar_t* cls) {
    Search q{pid, cls, nullptr};
    for (int i = 0; i < 120 && !q.result; ++i) {
        Sleep(50);
        EnumWindows(visit, (LPARAM)&q);
    }
    return q.result;
}
// Check the accessible video surface of the installed process. Wine
// isolates GDI drawing contexts per process. Pixel tests run separately in
// the codec/renderer worker and use only generated data.
bool presented(HWND video) {
    wchar_t label[480]{};
    SendMessageW(video, WM_GETTEXT, 480, LPARAM(label));
    auto gen = wcsstr(label, L"其中补帧 ");
    auto shown = wcsstr(label, L"已提交 ");
    return wcsstr(label, L"640 × 360") && wcsstr(label, L"H.264") && wcsstr(label, L"已解码 45 帧") && gen &&
           shown && _wtoi(gen + wcslen(L"其中补帧 ")) >= 10 && _wtoi(shown + wcslen(L"已提交 ")) >= 55;
}
static bool owned(HWND w, DWORD process, const wchar_t* name) {
    DWORD pid = 0;
    wchar_t cls[64]{};
    return w && GetWindowThreadProcessId(w, &pid) && pid == process && GetClassNameW(w, cls, 64) &&
           !wcscmp(name, cls);
}
// Use only the viewer and child controls of the synthetic process. No desktop
// clicks or screen capture. The host stays alive while we change local chrome.
static bool viewerButtons(HWND home, HWND viewer, HWND video, DWORD pid) {
    auto windowMinimize = GetDlgItem(viewer, 248);
    SendDlgItemMessageW(viewer, 211, BM_CLICK, 0, 0);
    auto bar = FindWindowExW(viewer, nullptr, L"LumaViewerBar", nullptr);
    if (!windowMinimize || !owned(bar, pid, L"LumaViewerBar") || !IsWindowVisible(bar)) {
        puts("FAIL fullscreen has no visible local minimize and leave-fullscreen controls");
        SendMessageW(viewer, WM_COMMAND, 211, 0);
        return false;
    }
    auto minimize = GetDlgItem(bar, 248), leave = GetDlgItem(bar, 211), dashboard = GetDlgItem(bar, 238);
    assert(IsWindowVisible(minimize) && IsWindowVisible(leave) && !IsWindowVisible(windowMinimize));
    RECT full{}, bounds{}, before{}, after{};
    GetWindowRect(viewer, &full);
    GetWindowRect(bar, &bounds);
    assert(std::abs(bounds.left + bounds.right - full.left - full.right) <= 1);
    assert(IsWindowVisible(dashboard) && (!IsWindowVisible(home) || IsIconic(home)));
    SendMessageW(dashboard, BM_CLICK, 0, 0);
    assert(IsWindowVisible(home) && !IsIconic(home) && IsWindowVisible(video));
    SendMessageW(home, WM_CLOSE, 0, 0);
    assert((!IsWindowVisible(home) || IsIconic(home)) && IsWindowVisible(video));
    SendMessageW(home, WM_COMMAND, luma::tray::Desktop, 0);
    GetWindowRect(video, &before);
    SendMessageW(minimize, BM_CLICK, 0, 0);
    assert(owned(viewer, pid, L"LumaView") && (!IsWindowVisible(viewer) || IsIconic(viewer)));
    SendMessageW(home, WM_COMMAND, luma::tray::Desktop, 0);
    assert(IsWindowVisible(bar) && IsWindowVisible(video));
    GetWindowRect(video, &after);
    assert(EqualRect(&before, &after));
    SendMessageW(leave, BM_CLICK, 0, 0);
    assert(!IsWindowVisible(bar) && IsWindowVisible(windowMinimize));
    assert(GetWindowLongPtrW(viewer, GWL_STYLE) & WS_CAPTION);
    SendMessageW(windowMinimize, BM_CLICK, 0, 0);
    assert(owned(viewer, pid, L"LumaView") && (!IsWindowVisible(viewer) || IsIconic(viewer)));
    SendMessageW(home, WM_COMMAND, luma::tray::Desktop, 0);
    assert(IsWindowVisible(video) && IsWindowVisible(windowMinimize));
    puts("PASS installed viewer opens home, minimizes fullscreen or windowed, restores from tray and exits "
         "fullscreen");
    return true;
}
// A hidden renderer can still own its window. Ask for the dashboard only
// after teardown, then wait for the saved device list to repopulate.
static bool restored(const PROCESS_INFORMATION& child, HWND home, HWND viewer, const std::wstring& peer) {
    auto pid = child.dwProcessId;
    auto start = GetTickCount64();
    auto deadline = start + 3500;
    bool draining = false, recovering = false, requested = false;
    DWORD_PTR count = 0;
    bool saved = false;
    for (;;) {
        auto now = GetTickCount64();
        if (WaitForSingleObject(child.hProcess, 0) != WAIT_TIMEOUT || !owned(home, pid, L"LumaHome"))
            break;
        bool viewing = owned(viewer, pid, L"LumaView");
        if (viewing && IsWindowVisible(viewer)) {
            // If the peer vanished without GOODBYE, allow recovery only
            // when the app actually reports it. Healthy closes stay fast.
            auto overlay = FindWindowExW(viewer, nullptr, L"STATIC", nullptr);
            if (!recovering && overlay && IsWindowVisible(overlay)) {
                wchar_t text[128]{};
                DWORD_PTR size = 0;
                if (SendMessageTimeoutW(overlay, WM_GETTEXT, 128, LPARAM(text), SMTO_ABORTIFHUNG, 200,
                                        &size) &&
                    (wcsstr(text, L"正在重连") || wcsstr(text, L"网络暂时无响应"))) {
                    recovering = true;
                    // Heartbeat loss detection plus the 30 second
                    // authenticated reconnect window in session/resume.rs.
                    deadline = start + 40000;
                }
            }
        } else {
            if (!draining) {
                draining = true;
                deadline = now + 3500;
            }
            if (!viewing && !requested && (!IsWindowVisible(home) || IsIconic(home))) {
                requested = true;
                PostMessageW(home, WM_COMMAND, luma::tray::Home, 0);
            }
            auto address = GetDlgItem(home, 200);
            if (!viewing && IsWindowVisible(home) && !IsIconic(home) && IsWindowEnabled(home) &&
                IsWindowEnabled(address) && IsWindowEnabled(GetDlgItem(home, 214)) &&
                IsWindowEnabled(GetDlgItem(home, 202))) {
                DWORD_PTR match = 0;
                saved = SendMessageTimeoutW(address, CB_GETCOUNT, 0, 0, SMTO_ABORTIFHUNG, 200, &count) &&
                        count > 0 && count != DWORD_PTR(CB_ERR) &&
                        SendMessageTimeoutW(address, CB_FINDSTRINGEXACT, WPARAM(-1), LPARAM(peer.c_str()),
                                            SMTO_ABORTIFHUNG, 200, &match) &&
                        match != DWORD_PTR(CB_ERR);
                if (saved) {
                    printf("PASS dashboard restored in %llu ms after %s, peer retained\n",
                           GetTickCount64() - start, recovering ? "transport loss" : "disconnect");
                    return true;
                }
            }
        }
        if (now >= deadline)
            break;
        Sleep(20);
    }
    DWORD code = 0;
    GetExitCodeProcess(child.hProcess, &code);
    fprintf(stderr,
            "Viewer teardown after %llu ms: process=%lx home=%d viewer=%d visible=%d recovery=%d "
            "draining=%d method=%d connect=%d peer_count=%lld saved=%d\n",
            GetTickCount64() - start, code, owned(home, pid, L"LumaHome"), owned(viewer, pid, L"LumaView"),
            IsWindowVisible(viewer), recovering, draining, IsWindowEnabled(GetDlgItem(home, 214)),
            IsWindowEnabled(GetDlgItem(home, 202)), static_cast<long long>(count), saved);
    if (owned(viewer, pid, L"LumaView"))
        PostMessageW(viewer, WM_COMMAND, luma::tray::Disconnect, 0);
    return false;
}
bool liveTest(const PROCESS_INFORMATION& child, HWND home, const wchar_t* port, const wchar_t* pin,
              bool hd = false) {
    auto process = child.dwProcessId;
    std::wstring peer = L"127.0.0.1:";
    peer += port;
    SendDlgItemMessageW(home, 200, WM_SETTEXT, 0, (LPARAM)peer.c_str());
    SendDlgItemMessageW(home, 201, WM_SETTEXT, 0, (LPARAM)pin);
    PostMessageW(home, WM_COMMAND, MAKEWPARAM(202, BN_CLICKED), 0);
    auto viewer = findWindow(process, L"LumaView");
    if (!viewer) {
        puts("No viewer");
        return false;
    }
    auto video = FindWindowExW(viewer, nullptr, L"LumaVideo", nullptr);
    if (!video)
        return false;
    for (int n = 0; n < 50 && IsWindowVisible(home) && !IsIconic(home); ++n)
        Sleep(10);
    if ((IsWindowVisible(home) && !IsIconic(home)) || !IsWindowEnabled(GetDlgItem(home, 203)) ||
        !IsWindowEnabled(GetDlgItem(home, 202))) {
        puts("The dashboard must park automatically and keep hosting available while the viewer is open");
        PostMessageW(viewer, WM_COMMAND, luma::tray::Disconnect, 0);
        return false;
    }
    if (hd) {
        wchar_t label[480]{};
        unsigned decoded = 0, submitted = 0, generated = 0;
        unsigned nextLog = 1000;
        wchar_t probe[2]{};
        const bool park = GetEnvironmentVariableW(L"LUMA_TEST_PARK_VIEWER", probe, 2) == 1 && probe[0] == '1';
        constexpr ULONGLONG streamingMs = LUMA_TEST_HD_SECONDS * 1000ull;
        ULONGLONG hiddenAt = 0, lastProgress = 0;
        unsigned lastDecoded = 0;
        bool stalled = false;
        unsigned pausedDecoded = 0, pausedSubmitted = 0, pausedGenerated = 0;
        bool revealed = false, continued = false;
        unsigned switchAt = 0, compatAt = 0, normalAt = 0;
        bool switched = false;
        ULONGLONG start = GetTickCount64();
        while (GetTickCount64() - start < streamingMs + (park ? 1750 : 1400) && IsWindow(video)) {
            Sleep(200);
            if (!SendMessageW(video, WM_GETTEXT, 480, LPARAM(label)))
                continue;
            auto count = [&](const wchar_t* field) -> unsigned {
                auto ptr = wcsstr(label, field);
                return ptr ? _wtoi(ptr + wcslen(field)) : 0;
            };
            if (wcsstr(label, L"1920 × 1080") && wcsstr(label, L"H.264")) {
                decoded = count(L"已解码 ");
                submitted = count(L"已提交 ");
                generated = count(L"其中补帧 ");
                auto elapsed = GetTickCount64() - start;
                if (elapsed <= streamingMs) {
                    // A final total alone would miss a frozen window that later recovered.
                    if (elapsed > lastProgress + 5000 && !stalled) {
                        printf("FAIL no decoder progress for 5 s at %llu ms\n", elapsed);
                        stalled = true;
                    }
                    if (decoded > lastDecoded) {
                        lastProgress = elapsed;
                        lastDecoded = decoded;
                    }
                }
                if (elapsed >= nextLog) {
                    printf("HD viewer at %us: decoded %u, submitted %u, interpolated %u, discarded %u, gap "
                           "%u ms\n",
                           nextLog / 1000, decoded, submitted, generated, count(L"丢弃 "),
                           count(L"最大间隔 "));
                    nextLog += 1000;
                }
                if (!park && !switched) {
                    // Exercise conversion changes inside a real loopback stream.
                    // Require more than one frame in each mode on the same window.
                    bool compatibility = wcsstr(label, L"兼容显示") != nullptr;
                    if (!switchAt && elapsed >= 1800 && submitted >= 15) {
                        assert(!compatibility);
                        switchAt = submitted;
                        SendMessageW(viewer, WM_COMMAND, VIEW_COMPATIBLE_DISPLAY, 0);
                    } else if (switchAt && !compatAt && compatibility && submitted > switchAt) {
                        compatAt = submitted;
                    } else if (compatAt && !normalAt && compatibility && submitted >= compatAt + 12) {
                        normalAt = submitted;
                        SendMessageW(viewer, WM_COMMAND, VIEW_COMPATIBLE_DISPLAY, 0);
                    } else if (normalAt && !compatibility && submitted >= normalAt + 12) {
                        switched = true;
                        puts("PASS installed viewer continued in compatibility display and back on one "
                             "session");
                    }
                }
                if (!park || revealed)
                    continue;
                if (!hiddenAt && elapsed >= 8000 && decoded > 30) {
                    SendMessageW(viewer, WM_CLOSE, 0, 0);
                    assert(owned(viewer, process, L"LumaView") &&
                           (!IsWindowVisible(viewer) || IsIconic(viewer)));
                    hiddenAt = elapsed;
                } else if (hiddenAt && !pausedDecoded && elapsed >= hiddenAt + 1000) {
                    // Allow the accessibility counters to publish a complete hidden interval.
                    pausedDecoded = decoded;
                    pausedSubmitted = submitted;
                    pausedGenerated = generated;
                } else if (pausedDecoded && elapsed >= streamingMs + 400) {
                    // Restore after the host stops sending, without relying on new frames.
                    continued = decoded > pausedDecoded + 3 && submitted == pausedSubmitted &&
                                generated == pausedGenerated;
                    printf("%s parked viewer: decoded %u -> %u, submitted %u -> %u, synthetic %u -> %u\n",
                           continued ? "PASS" : "FAIL", pausedDecoded, decoded, pausedSubmitted, submitted,
                           pausedGenerated, generated);
                    SendMessageW(home, WM_COMMAND, luma::tray::Desktop, 0);
                    assert(owned(viewer, process, L"LumaView") && IsWindowVisible(viewer) &&
                           !IsIconic(viewer));
                    revealed = true;
                }
            }
        }
        printf("HD viewer decoded %u, submitted %u, interpolated %u\n", decoded, submitted, generated);
        bool resumed = continued && revealed && submitted > pausedSubmitted && generated == pausedGenerated;
        if (park)
            printf("%s parked viewer restored a real frame after host idle\n", resumed ? "PASS" : "FAIL");
        return restored(child, home, viewer, peer) && !stalled && lastProgress + 5000 >= streamingMs &&
               (park ? resumed : switched) && decoded > 120 && submitted > 120 &&
               submitted <= decoded + generated;
    }
    Sleep(1300);
    for (int n = 0; n < 40 && !presented(video); ++n)
        Sleep(50);
    bool ok = presented(video);
    if (ok) {
        SendMessageW(viewer, WM_SYSCOMMAND, SC_MINIMIZE, 0);
        assert(owned(viewer, process, L"LumaView") && (!IsWindowVisible(viewer) || IsIconic(viewer)));
        assert(!IsWindowEnabled(GetDlgItem(home, 214)));
        SendMessageW(home, WM_COMMAND, luma::tray::Desktop, 0);
        assert(owned(viewer, process, L"LumaView") && IsWindowVisible(viewer) && !IsIconic(viewer));
        assert(IsWindow(video));
        MoveWindow(viewer, 80, 80, 860, 550, TRUE);
        InvalidateRect(video, nullptr, FALSE);
        Sleep(260);
        ok = presented(video) && viewerButtons(home, viewer, video, process);
    }
    puts(ok ? "PASS installed viewer decoded 45 H.264 frames plus motion interpolation, resized, retained "
              "video status"
            : "Video probe failed");
    wchar_t label[480]{};
    SendMessageW(video, WM_GETTEXT, 480, LPARAM(label));
    puts(luma::utf8(label).c_str());
    // Window messages are addressed only to our own child test process.
    auto key = [&](unsigned vk, unsigned scan) {
        SendMessageW(viewer, WM_KEYDOWN, vk, 1 | (scan << 16));
        SendMessageW(viewer, WM_KEYUP, vk, 1 | (scan << 16) | 0xC0000000);
    };
    key(VK_F9, 0x43);
    for (int n = 0; n < 30; ++n) {
        Sleep(50);
        SendMessageW(video, WM_GETTEXT, 480, LPARAM(label));
        if (wcsstr(label, L"F9 关"))
            break;
    }
    if (!wcsstr(label, L"F9 关"))
        ok = false;
    else
        puts("PASS F9 disabled local interpolation");
    key(VK_CONTROL, 0x1d);
    key(VK_LWIN, 0x15b);
    for (unsigned ctrl : {0x1du, 0x11du}) {
        auto chord = [&](unsigned vk, unsigned scan) {
            SendMessageW(viewer, WM_KEYDOWN, VK_CONTROL, 1 | (ctrl << 16));
            key(vk, scan);
            SendMessageW(viewer, WM_KEYUP, VK_CONTROL, 1 | (ctrl << 16) | 0xC0000000);
        };
        chord(VK_SPACE, 0x39);
        chord('C', 0x2e);
        chord('V', 0x2f);
    }
    key(VK_F7, 0x41);
    return restored(child, home, viewer, peer) && ok;
}
int wmain(int argc, wchar_t** argv) {
    setbuf(stdout, nullptr);
    bool hd = argc == 5 && !wcscmp(argv[4], L"--hd");
    if (argc != 2 && argc != 4 && !hd)
        return 2;
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION p{};
    if (!CreateProcessW(argv[1], nullptr, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &p)) {
        printf("CreateProcess failed %lu\n", GetLastError());
        return 3;
    }
    auto w = findWindow(p.dwProcessId, L"LumaHome");
    if (!w) {
        DWORD code = 0;
        GetExitCodeProcess(p.hProcess, &code);
        printf("Window failed, process status %lx\n", code);
        return 4;
    }
    assert(IsWindowEnabled(GetDlgItem(w, 202)) && IsWindowEnabled(GetDlgItem(w, 203)));
    assert(!IsWindowEnabled(GetDlgItem(w, 207)));
    SendMessageW(w, WM_CLOSE, 0, 0);
    assert(WaitForSingleObject(p.hProcess, 120) == WAIT_TIMEOUT && owned(w, p.dwProcessId, L"LumaHome"));
    assert(!IsWindowVisible(w) || IsIconic(w));
    if (!IsWindowVisible(w)) {
        // The installed program hides its window only after the shell accepts
        // its icon. Exercise the callback on our own test process without
        // opening the desktop notification area or clicking another window.
        SendMessageW(w, luma::tray::callback, 0, MAKELPARAM(NIN_SELECT, luma::tray::id));
        assert(owned(w, p.dwProcessId, L"LumaHome") && IsWindowVisible(w) && !IsIconic(w));
        SendMessageW(w, WM_CLOSE, 0, 0);
        assert(owned(w, p.dwProcessId, L"LumaHome") && (!IsWindowVisible(w) || IsIconic(w)));
        puts("PASS installed tray registration and simulated click restored the dashboard");
    } else {
        puts("PASS installed fallback remains reachable as a minimized taskbar window");
    }
    PROCESS_INFORMATION other{};
    assert(CreateProcessW(argv[1], nullptr, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &other));
    assert(WaitForSingleObject(other.hProcess, 6000) == WAIT_OBJECT_0);
    DWORD otherExit = 99;
    assert(GetExitCodeProcess(other.hProcess, &otherExit) && otherExit == 0);
    CloseHandle(other.hThread);
    CloseHandle(other.hProcess);
    for (int n = 0; n < 60 && (!IsWindowVisible(w) || IsIconic(w)); ++n)
        Sleep(25);
    assert(owned(w, p.dwProcessId, L"LumaHome") && IsWindowVisible(w) && !IsIconic(w));
    puts("PASS Windows duplicate launch restores the original instance after closing to the tray");
    // The three access modes must not prefill any secret on startup.
    constexpr unsigned access = 213, method = 214, request = 215;
    assert(SendDlgItemMessageW(w, method, CB_GETCOUNT, 0, 0) == 3);
    assert((GetWindowLongW(GetDlgItem(w, 201), GWL_STYLE) & ES_PASSWORD) != 0);
    auto select = [&](unsigned m) {
        SendDlgItemMessageW(w, method, CB_SETCURSEL, m, 0);
        SendMessageW(w, WM_COMMAND, MAKEWPARAM(method, CBN_SELCHANGE), LPARAM(GetDlgItem(w, method)));
    };
    assert(SendDlgItemMessageW(w, method, CB_GETCURSEL, 0, 0) == 0);
    select(1);
    assert(IsDlgButtonChecked(w, request));
    assert(IsWindowEnabled(GetDlgItem(w, 201)));
    SendDlgItemMessageW(w, 201, WM_SETTEXT, 0, (LPARAM)L"dummy-only test");
    select(2);
    assert(!IsWindowEnabled(GetDlgItem(w, 201)) && !IsWindowEnabled(GetDlgItem(w, request)));
    select(0);
    assert(!IsDlgButtonChecked(w, request));
    assert(IsWindowEnabled(GetDlgItem(w, request)) && IsWindowEnabled(GetDlgItem(w, 201)));
    assert(SendDlgItemMessageW(w, 201, WM_GETTEXTLENGTH, 0, 0) == 0);
    PostMessageW(w, WM_COMMAND, MAKEWPARAM(access, BN_CLICKED), 0);
    auto privacy = findWindow(p.dwProcessId, L"#32770");
    assert(privacy && GetDlgItem(privacy, UNATTENDED));
    assert(!IsDlgButtonChecked(privacy, UNATTENDED) && !IsWindowEnabled(GetDlgItem(privacy, NEW_PASSWORD)));
    assert(GetDlgItem(privacy, LOGIN_ITEM));
    assert(SendDlgItemMessageW(privacy, SHARE_NETWORK, CB_GETCOUNT, 0, 0) >= 3);
    SendDlgItemMessageW(privacy, UNATTENDED, BM_CLICK, 0, 0);
    assert(IsDlgButtonChecked(privacy, PERSONAL_ACCESS));
    assert(!IsWindowEnabled(GetDlgItem(privacy, REQUIRE_PROMPT)));
    assert(IsWindowEnabled(GetDlgItem(privacy, NEW_PASSWORD)) &&
           IsWindowEnabled(GetDlgItem(privacy, REPEAT_PASSWORD)));
    assert(!IsWindowEnabled(GetDlgItem(privacy, REMOVE_DEVICE)));
    SendMessageW(privacy, WM_COMMAND, IDCANCEL, 0);
    puts("PASS access dialog, credential modes, no auto-share after cancel");
    PostMessageW(w, WM_COMMAND, MAKEWPARAM(209, BN_CLICKED), 0);
    auto dlg = findWindow(p.dwProcessId, L"#32770");
    if (!dlg) {
        PostMessageW(w, WM_COMMAND, luma::tray::Exit, 0);
        puts("Settings failed");
        return 5;
    }
    assert(SendDlgItemMessageW(dlg, PROFILE, CB_GETCOUNT, 0, 0) == 7);
    assert(SendDlgItemMessageW(dlg, CODEC, CB_GETCOUNT, 0, 0) == 3);
    assert(GetDlgItem(dlg, MAPPING) && GetDlgItem(dlg, SHARP));
    assert(SendDlgItemMessageW(dlg, LINK_MODE, CB_GETCOUNT, 0, 0) == 3);
    assert(SendDlgItemMessageW(dlg, LINK_MODE, CB_GETCURSEL, 0, 0) == 0);
    assert(IsDlgButtonChecked(dlg, SYSTEM_AUDIO) && !IsDlgButtonChecked(dlg, SYNC_CLIP));
    SendMessageW(dlg, WM_COMMAND, IDCANCEL, 0);
    bool ok = argc == 2 || liveTest(p, w, argv[2], argv[3], hd);
    if (ok && argc == 4) {
        Sleep(320);
        select(1);
        auto fixed = std::wstring(L"Loopback ") + argv[3] + L" 测试 ";
        assert(IsDlgButtonChecked(w, request));
        ok = liveTest(p, w, argv[2], fixed.c_str());
        if (ok) {
            assert(SendDlgItemMessageW(w, method, CB_GETCURSEL, 0, 0) == 2);
            puts("PASS installed viewer requested trust with fixed password");
            PostMessageW(w, WM_COMMAND, luma::tray::Exit, 0);
            assert(WaitForSingleObject(p.hProcess, 4000) == WAIT_OBJECT_0);
            CloseHandle(p.hThread);
            CloseHandle(p.hProcess);
            p = {};
            assert(CreateProcessW(argv[1], nullptr, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &p));
            w = findWindow(p.dwProcessId, L"LumaHome");
            assert(w && IsWindowEnabled(GetDlgItem(w, 202)));
            PostMessageW(w, WM_COMMAND, MAKEWPARAM(access, BN_CLICKED), 0);
            auto credentials = findWindow(p.dwProcessId, L"#32770");
            assert(credentials && IsWindowEnabled(GetDlgItem(credentials, REMOVE_DEVICE)));
            assert(SendDlgItemMessageW(credentials, TRUST_LIST, CB_GETCOUNT, 0, 0) == 1);
            assert(!IsDlgButtonChecked(credentials, UNATTENDED));
            SendMessageW(credentials, WM_COMMAND, IDCANCEL, 0);
            select(2);
            assert(SendDlgItemMessageW(w, 200, CB_GETCOUNT, 0, 0) == 1);
            wchar_t peer[128]{};
            SendDlgItemMessageW(w, 200, WM_GETTEXT, 128, LPARAM(peer));
            assert(peer == std::wstring(L"127.0.0.1:") + argv[2]);
            assert(!IsWindowEnabled(GetDlgItem(w, 201)));
            ok = liveTest(p, w, argv[2], L"");
            if (ok)
                puts("PASS installed viewer reloaded its device credential after restart and connected "
                     "without PIN, password or approval");
        }
    }
    if (owned(w, p.dwProcessId, L"LumaHome"))
        PostMessageW(w, WM_COMMAND, luma::tray::Exit, 0);
    if (WaitForSingleObject(p.hProcess, 4000) != WAIT_OBJECT_0)
        return 6;
    DWORD code = 0;
    GetExitCodeProcess(p.hProcess, &code);
    CloseHandle(p.hThread);
    CloseHandle(p.hProcess);
    if (code || !ok)
        return 7;
    puts("PASS installed Windows GUI, settings, default-off sharing, shutdown");
}
