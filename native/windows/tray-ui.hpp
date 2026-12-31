#pragma once
// This runs on the dashboard's UI thread. Hiding a window must not destroy
// the swap chain, stop session timers, or cancel a clipboard transfer.
wstring App::trayStatus() const {
    // Never copy a notice, peer name, address or pairing secret to Explorer.
    wstring status = inbound.closing      ? L"正在停止共享"
                     : retrying           ? L"等待恢复共享"
                     : inbound.recovering ? L"本机共享正在重连"
                     : inbound.active()   ? (inbound.readonly ? L"本机共享中（仅查看）" : L"本机共享中")
                     : approval           ? L"等待本机确认"
                     : inbound.link       ? (ready ? L"等待连接" : L"正在准备共享")
                                          : L"未开启共享";
    status += L"  ·  ";
    status += outbound.closing      ? L"正在断开远程桌面"
              : outbound.recovering ? L"远程桌面正在重连"
              : outbound.active()   ? (outbound.readonly ? L"远程桌面（仅查看）" : L"远程桌面已连接")
              : outbound.link       ? L"正在连接远程桌面"
                                    : L"远程桌面未连接";
    return status;
}
bool App::refreshTray(bool verify) {
    if (exitAfter || !trayIcon.owner)
        return false;
    if (trayIcon.update(L"Luma Direct\n" + trayStatus(), verify)) {
        if (std::exchange(pendingTrayTip, false) && (inbound.active() || outbound.active()))
            trayIcon.connected(inbound.active(), outbound.active());
        return true;
    }
    // A broken or restarting shell must never leave an unreachable process.
    // Minimize to the taskbar without revealing the user's desktop or PIN.
    if (!movingToTaskbar) {
        movingToTaskbar = true;
        if (homeParked && !IsWindowVisible(home))
            ShowWindow(home, SW_SHOWMINNOACTIVE);
        if (viewerParked && viewer && outbound.active() && !IsWindowVisible(viewer))
            ShowWindow(viewer, SW_SHOWMINNOACTIVE);
        movingToTaskbar = false;
    }
    return false;
}
void App::autoPark() {
    if (!pendingAutoPark || exitAfter || editing || activeSettings || approval || !IsWindowEnabled(home) ||
        (filesWindow && IsWindowVisible(filesWindow)))
        return;
    const bool outgoing = (pendingAutoPark & 2u) && outbound.active();
    pendingAutoPark = 0;
    if (!inbound.active() && !outbound.active())
        return;
    if (!homeParked && !IsIconic(home) && IsWindowVisible(home)) {
        park(home);
        homeAutoParkedForViewer = homeParked && outgoing;
    }
    pendingTrayTip = true;
    refreshTray(true);
}
void App::park(HWND window) {
    if (!window || movingToTaskbar || exitAfter || (window != home && window != viewer))
        return;
    if (!IsWindowEnabled(window)) {
        SetForegroundWindow(GetLastActivePopup(window));
        return;
    }
    bool remote = window == viewer;
    if (remote && !outbound.active())
        return;
    preferViewer = remote;
    if (remote) {
        viewerParked = true;
        viewerBar::show(false);
        outbound.link->presentationPaused = true;
        surfaceFocused = false;
        release();
    } else {
        homeAutoParkedForViewer = false;
        pendingAutoPark = 0;
        closeSharedPanel();
        resetHomePress();
        homeParked = true;
        syncHome();
    }
    if (filesWindow && GetWindow(filesWindow, GW_OWNER) == window && IsWindowVisible(filesWindow)) {
        parkedPanel = filesWindow;
        ShowWindow(filesWindow, SW_HIDE);
    }
    if (refreshTray(true))
        ShowWindow(window, SW_HIDE);
    else if (!IsIconic(window)) {
        movingToTaskbar = true;
        ShowWindow(window, SW_MINIMIZE);
        movingToTaskbar = false;
    }
}
void App::reveal(HWND window) {
    if (!window || exitAfter || (window != home && window != viewer))
        return;
    bool remote = window == viewer;
    if (remote && !outbound.active())
        return;
    if (remote)
        viewerParked = false;
    else {
        homeParked = false;
        homeAutoParkedForViewer = false;
        pendingAutoPark = 0;
        pendingTrayTip = false;
    }
    ShowWindow(window, IsIconic(window) ? SW_RESTORE : SW_SHOW);
    if (remote) {
        layout();
        outbound.link->presentationPaused = false;
        outbound.link->redraw = true;
        viewerBar::show(fullscreen);
    } else
        syncHome();
    if (filesWindow && parkedPanel == filesWindow && GetWindow(filesWindow, GW_OWNER) == window) {
        parkedPanel = nullptr;
        ShowWindow(filesWindow, SW_SHOWNOACTIVATE);
    }
    HWND target = IsWindowEnabled(window) ? window : GetLastActivePopup(window);
    if (approval)
        target = approval;
    SetForegroundWindow(target);
    if (target == viewer)
        SetFocus(viewer);
}
void App::activate() {
    reveal(preferViewer && viewer && outbound.active() ? viewer : home);
}
HMENU App::trayMenu() const {
    HMENU menu = CreatePopupMenu();
    if (!menu)
        return nullptr;
    auto item = [&](UINT cmd, const wchar_t* label, bool on = true) {
        AppendMenuW(menu, MF_STRING | (on ? MF_ENABLED : MF_GRAYED), cmd, label);
    };
    auto line = [&] { AppendMenuW(menu, MF_SEPARATOR, 0, nullptr); };
    item(0, trayStatus().c_str(), false);
    // Read on demand so neither the tray nor Explorer needs a new timer.
    // No peer, credentials, address or free-form notice enters the popup.
    for (const auto* slot : {&inbound, &outbound}) {
        if (!slot->active())
            continue;
        wstring role = slot->hosting ? L"来访 · " : L"远程 · ";
        LDStats stats{};
        if (slot->link->s)
            stats = ld_stats(slot->link->s);
        if (slot->recovering || stats.recovering) {
            item(0, (role + L"正在重连").c_str(), false);
        } else if (slot->link->s) {
            auto display = slot->hosting ? stats.viewer_fps : unsigned(slot->link->hz.presented);
            auto value = role + (slot->hosting ? L"发 " : L"收 ") + to_wstring(stats.fps) + L" / 显示 " +
                         to_wstring(display) + L" FPS";
            if (stats.rtt_ms)
                value += L" · " + to_wstring(stats.rtt_ms) + L" ms RTT";
            item(0, value.c_str(), false);
        }
    }
    line();
    item(tray::Home, L"显示主页");
    if (updater)
        item(SoftwareUpdates, updater->read().available() ? L"有可用更新…" : L"检查更新…");
    if (viewer && outbound.active())
        item(tray::Desktop, L"返回远程桌面");
    SetMenuDefaultItem(menu, preferViewer && viewer && outbound.active() ? tray::Desktop : tray::Home, FALSE);
    line();
    if (inbound.active())
        item(tray::EndVisitor, L"断开来访连接");
    item(tray::Stop, L"停止共享", sharing() && !inbound.closing);
    item(tray::Disconnect, L"断开远程桌面", outbound.link && !outbound.closing);
    line();
    item(tray::Exit, L"退出 Luma Direct");
    return menu;
}
void App::trayEvent(WPARAM wp, LPARAM lp) {
    if (!trayIcon.registered || exitAfter)
        return;
    // Version 4 posts the id in HIWORD(lParam). Older shells use wParam.
    bool modern = HIWORD(lp) != 0;
    if ((modern ? HIWORD(lp) : wp) != tray::id)
        return;
    auto origin = ULONG_PTR(GetMessageExtraInfo());
    bool tagged = sharedOrigin(origin);
    if (tagged || sharedShell::recent(sharedShell::lastAction.load())) {
        // A remote click can restore only the dashboard. Do not forward
        // tray commands, activate an outbound viewer or open a popup menu.
        auto marker = sharedPointerOrigin.load();
        if ((tagged && origin != marker) || !inbound.active() || inbound.readonly || inbound.recovering ||
            !inbound.link->s || inbound.link->stop || ld_stats(inbound.link->s).recovering || approval ||
            activeSettings || editing || !IsWindowEnabled(home) ||
            (filesWindow && IsWindowVisible(filesWindow)))
            return;
        auto event = LOWORD(lp);
        if ((event == NIN_SELECT || event == WM_LBUTTONUP || event == WM_LBUTTONDBLCLK ||
             event == NIN_BALLOONUSERCLICK) &&
            sharedShell::takeClick(marker))
            reveal(home);
        return;
    }
    switch (LOWORD(lp)) {
    case NIN_BALLOONUSERCLICK:
        reveal(home);
        return;
    case NIN_SELECT:
    case NIN_KEYSELECT:
    case WM_LBUTTONUP:
    case WM_LBUTTONDBLCLK:
        activate();
        return;
    case WM_CONTEXTMENU:
    case WM_RBUTTONUP:
        if (modern != (LOWORD(lp) == WM_CONTEXTMENU))
            return;
        break;
    default:
        return;
    }
    auto menu = trayMenu();
    if (!menu)
        return;
    POINT p{GET_X_LPARAM(wp), GET_Y_LPARAM(wp)};
    if (!modern || (p.x == -1 && p.y == -1))
        GetCursorPos(&p);
    auto owner = IsWindowEnabled(home) ? home : GetLastActivePopup(home);
    SetForegroundWindow(owner);
    auto id = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY | TPM_BOTTOMALIGN, p.x, p.y,
                             0, owner, nullptr);
    DestroyMenu(menu);
    if (IsWindow(home)) {
        PostMessageW(home, WM_NULL, 0, 0);
        if (id && !sharedOrigin(ULONG_PTR(GetMessageExtraInfo())) &&
            !sharedShell::recent(sharedShell::lastAction.load()))
            command(id);
    }
}
