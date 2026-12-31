#pragma once
// Modeless so the user can switch to Explorer or return to the remote
// window to paste. The panel never reads the system clipboard itself.
inline void refreshFilePanel(HWND w, SessionSlot& slot) {
    auto panel = slot.files();
    auto live = slot.active();
    const bool shared = w == app.sharedPanel;
    auto update = [&](int id, const wstring& value) { chrome::label(w, id, value); };
    bool busy = live && slot.busyClipboard;
    if (!busy) {
        update(FILE_STATUS, live ? wide(panel.status()) : L"连接后即可传输文件和文件夹");
        update(FILE_ENTRY, !panel.title().empty() ? wide(panel.title())
                           : shared               ? L"在任一端复制文件后，这里会显示文件名。"
                                                  : L"在任一端复制或剪切文件，直接到另一端粘贴。");
        update(FILE_BYTES, live ? wide(panel.details()) : L"两端都需启用文件传输");
    }
    update(FILE_ACCEPT, wide(panel.action()));
    HWND accept = GetDlgItem(w, FILE_ACCEPT);
    bool actionable = !shared && !busy && panel.canAct();
    if (!!(GetWindowLongPtrW(accept, GWL_STYLE) & WS_VISIBLE) != actionable)
        ShowWindow(accept, actionable ? SW_SHOWNA : SW_HIDE);
    chrome::enable(accept, actionable);
    chrome::enable(GetDlgItem(w, FILE_CANCEL),
                   !slot.busyClipboard && (!shared || !app.outbound.ownsClipboard()) && panel.canCancel());
    chrome::enable(GetDlgItem(w, FILE_CONFIG), app.editingAllowed() && (shared || !live));
    if (SendDlgItemMessageW(w, FILE_PROGRESS, PBM_GETPOS, 0, 0) != LRESULT(panel.progress()))
        SendDlgItemMessageW(w, FILE_PROGRESS, PBM_SETPOS, panel.progress(), 0);
    if (busy) {
        update(FILE_STATUS, L"另一路会话已占用剪贴板");
        update(FILE_ENTRY, L"本次会话已禁用剪贴板和文件传输。");
        update(FILE_BYTES, L"请先断开使用剪贴板的会话，再重新连接本次会话。");
        update(FILE_CLIPBOARD, L"会话之间不会自动转发剪贴板和文件");
        update(FILE_HINT, L"为避免误发，只有先启用同步的会话可以访问本机剪贴板。");
        return;
    }
    if (live) {
        if (slot.features & LD_CLIP) {
            auto count = ld_copy_counts(slot.link->s);
            update(FILE_CLIPBOARD, wide(copyStatus(slot.link, slot.hosting, false)) + L"  ·  已发 " +
                                       to_wstring(count.sent) + L"  ·  已收 " + to_wstring(count.received));
        } else {
            update(FILE_CLIPBOARD, slot.readonly      ? L"仅查看模式不传输剪贴板"
                                   : app.options.copy ? L"本次未启用，请检查对端设置并重连"
                                                      : L"本机双向剪贴板已关闭");
        }
    } else {
        update(FILE_CLIPBOARD, app.options.copy ? (app.options.files ? L"已允许剪贴板、文件和文件夹"
                                                                     : L"已允许文字、富文本和图片")
                                                : L"双向剪贴板已关闭");
    }
    update(FILE_HINT,
           shared && panel.available() ? L"文件会自动同步。可查看进度或取消本次共享的传输。"
           : panel.available()
               ? L"请直接粘贴到目标位置。剪切备份在「下载 / Luma Direct / 剪切备份」。"
               : L"请在两端「性能与键鼠」中开启剪贴板及文件权限，然后重新连接。仅查看模式下不可用。");
}
inline void refreshFilePanel(HWND w) {
    if (app.fileOwner)
        refreshFilePanel(w, *app.fileOwner);
}
inline INT_PTR CALLBACK transferProc(HWND w, UINT msg, WPARAM wp, LPARAM) {
    if (viewerInput::fromSharedDesktop(msg) || viewerInput::sharedCommand(msg))
        return TRUE;
    switch (msg) {
    case WM_INITDIALOG:
        app.filesWindow = w;
        EnumChildWindows(w, guardDashboardChild, 0);
        if (app.fileOwner && app.fileOwner->link)
            SetWindowTextW(w,
                           app.fileOwner->hosting ? L"文件与剪贴板 · 本机共享" : L"文件与剪贴板 · 远程桌面");
        SendDlgItemMessageW(w, FILE_PROGRESS, PBM_SETRANGE32, 0, 100);
        refreshFilePanel(w);
        SetTimer(w, 1, 350, nullptr);
        return TRUE;
    case WM_TIMER:
        refreshFilePanel(w);
        return TRUE;
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case IDCANCEL:
            DestroyWindow(w);
            return TRUE;
        case FILE_CONFIG:
            DestroyWindow(w);
            PostMessageW(app.home, WM_COMMAND, Prefs, 0);
            return TRUE;
        case FILE_ACCEPT:
        case FILE_CANCEL:
            if (app.fileOwner && app.fileOwner->active() && !app.fileOwner->busyClipboard)
                app.fileOwner->files().run(app.fileOwner->link->s, LOWORD(wp) == FILE_CANCEL);
            refreshFilePanel(w);
            return TRUE;
        }
        break;
    case WM_CLOSE:
        DestroyWindow(w);
        return TRUE;
    case WM_DESTROY:
        KillTimer(w, 1);
        if (app.parkedPanel == w)
            app.parkedPanel = nullptr;
        app.filesWindow = nullptr;
        if (app.fileOwner == &app.outbound && app.viewer && app.outbound.active() && !app.viewerParked)
            SetFocus(app.viewer);
        app.fileOwner = nullptr;
        return TRUE;
    }
    return FALSE;
}
inline void App::transferWindow(SessionSlot& owner) {
    if (approval || owner.closing)
        return;
    if (filesWindow && fileOwner != &owner)
        DestroyWindow(filesWindow);
    if (!filesWindow) {
        fileOwner = &owner;
        filesWindow = CreateDialogW(instance, MAKEINTRESOURCEW(TRANSFER_DIALOG),
                                    owner.hosting || !viewer ? home : viewer, transferProc);
        if (!filesWindow)
            fileOwner = nullptr;
    }
    if (filesWindow) {
        ShowWindow(filesWindow, SW_SHOWNORMAL);
        SetForegroundWindow(filesWindow);
    }
}
inline void App::viewerTools() {
    auto link = outbound.link;
    if (!viewer || !outbound.active())
        return;
    auto menu = CreatePopupMenu();
    if (!menu)
        return;
    auto add = [&](int id, const wchar_t* name, bool checked = false) {
        AppendMenuW(menu, MF_STRING | (checked ? MF_CHECKED : 0), id, name);
    };
    auto line = [&] { AppendMenuW(menu, MF_SEPARATOR, 0, nullptr); };
    add(ManageSessions, L"显示 Luma 主页与本机共享");
    line();
    // A popup has a nested message loop. Keep the IDs it displayed even
    // when another screen arrives, disappears or changes position.
    const auto snapshot = displays;
    appendDisplays(menu, snapshot, changingDisplay());
    if (!outbound.readonly) {
        add(SwitchIME, L"切换远端输入法\tF7");
        add(SwitchApplication, L"切换远端应用");
        add(Relative, L"游戏鼠标与原始按键\tF8", relative);
        add(Transfer, L"文件与剪贴板");
        line();
    }
    add(NativePixels, L"原始像素，沿边缘平移\tF6", viewport.nativePixels);
    add(Smoothing, L"自动运动补帧\tF9", link->smoothing);
    add(CompatibleDisplay, L"兼容显示（排查花屏）", link->compatibility);
    if (outbound.features & LD_AUDIO)
        add(Mute, L"静音\tF10", link->muted);
    add(Full, L"全屏\tF11", fullscreen);
    line();
    add(Details, L"连接性能");
    RECT bounds{};
    auto owner = fullscreen ? GetDlgItem(viewer, viewerBar::panel) : viewer;
    GetWindowRect(GetDlgItem(owner, ViewTools), &bounds);
    auto chosen = TrackPopupMenu(
        menu, TPM_RETURNCMD | TPM_RIGHTALIGN | TPM_NONOTIFY | (fullscreen ? TPM_TOPALIGN : TPM_BOTTOMALIGN),
        bounds.right, fullscreen ? bounds.bottom + vpx(6) : bounds.top - vpx(6), 0, viewer, nullptr);
    DestroyMenu(menu);
    if (!viewer || link != outbound.link || !outbound.active() || viewerParked)
        return;
    SetFocus(viewer);
    if (chosen >= viewerBar::menuBase && unsigned(chosen - viewerBar::menuBase) < displayUI::count(snapshot))
        selectDisplay(snapshot.displays[chosen - viewerBar::menuBase].id);
    else if (chosen)
        command(chosen);
}
