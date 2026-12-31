#pragma once
// Modeless panels opened from a controlled dashboard. They have no path to
// the local access/web command handlers, even for native dialog accelerators.
namespace sharedPanelUI {
static int page(HWND w) {
    return int(GetWindowLongPtrW(w, DWLP_USER));
}
static void status(HWND w) {
    const bool web = page(w) == WebAccess;
    auto label = [&](int id, const wstring& value) {
        chrome::label(w, id, id == WEB_RIGHTS && !app.vault ? L"无法读取本机访问设置。" : value);
    };
    chrome::label(w, web ? L"浏览器访问 · 本机共享" : L"访问管理 · 本机共享");
    label(SHARE_HINT, app.listenIP.empty() ? L"全部网卡  ·  已连接"
                                           : wide(networkTitle(app.bindKey)) + L"\r\n" + wide(app.listenIP));
    if (web) {
        const auto links = webRows(app.vault);
        unsigned view = 0, control = 0;
        for (auto& row : links)
            if (row.enabled)
                ++(row.viewOnly ? view : control);
        label(WEB_TITLE,
              L"访问链接    " + to_wstring(links.size()) + L" / " + to_wstring(ui::WebForm::limit));
        label(WEB_RIGHTS, L"仅查看    " + to_wstring(view) + L"\r\n\r\n允许控制    " + to_wstring(control) +
                              L"\r\n\r\n已停用    " + to_wstring(links.size() - view - control));
        label(WEB_NOTE, L"创建、复制、停用或重新生成链接，请在这台电脑上打开「浏览器访问」。");
        label(VERIFY_TITLE, L"浏览器连接");
        label(WEB_ADDRESS_NOTE, !view && !control
                                    ? L"没有已启用的访问链接。"
                                    : L"HTTPS 端口 " + to_wstring(webPort) + L"\r\n本次会话结束后可连接。");
    } else {
        const auto flags = app.vault ? ld_vault_flags(app.vault.get()) : 0;
        auto login = loginState();
        label(WEB_TITLE, L"连接验证");
        label(WEB_RIGHTS, flags == LD_ACCESS_PERSONAL   ? L"无人值守已开启\r\n\r\n个人电脑模式"
                          : flags == LD_ACCESS_PASSWORD ? L"无人值守已开启\r\n\r\n固定密码验证通过后免确认"
                          : flags == LD_ACCESS_ASK      ? L"无人值守已开启\r\n\r\n固定密码仍需本机确认"
                                                        : L"无人值守已关闭");
        label(WEB_NOTE, L"更改密码、设备信任或共享网卡，请在这台电脑上打开「访问管理」。");
        label(VERIFY_TITLE, L"登录后自动启动");
        label(WEB_ADDRESS_NOTE, login == LoginState::On         ? L"已开启"
                                : login == LoginState::Off      ? L"已关闭"
                                : login == LoginState::Approval ? L"等待 Windows 批准"
                                                                : L"启动项不可用");
    }
}
static INT_PTR CALLBACK procedure(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    if (viewerInput::fromSharedDesktop(msg))
        return app.filterSharedInput(w, msg, wp, lp);
    if (viewerInput::sharedCommand(msg))
        return TRUE;
    if (msg == WM_INITDIALOG) {
        app.sharedPanel = w;
        SetWindowLongPtrW(w, DWLP_USER, lp);
        if (lp == Prefs) {
            // Reuse the layout and labels, never the local Save handler.
            settingsProc(w, WM_INITDIALOG, 0, 1);
            for (int id : {SYSTEM_AUDIO, SYNC_CLIP, SYNC_FILES, LINK_MODE, PUNCH, FORGET})
                EnableWindow(GetDlgItem(w, id), FALSE);
            SendDlgItemMessageW(w, PUNCH, EM_SETCUEBANNER, TRUE, (LPARAM)L"仅本机可见");
            SendDlgItemMessageW(w, RATE, EM_SETLIMITTEXT, 3, 0);
            SetDlgItemTextW(w, ACCESS_FOOTER, L"档位为串流上限，实际像素受共享屏幕限制。权限请在本机修改。");
        } else if (lp == Files) {
            SetWindowTextW(w, L"文件与剪贴板 · 本机共享");
            EnumChildWindows(w, guardDashboardChild, 0);
            SendDlgItemMessageW(w, FILE_PROGRESS, PBM_SETRANGE32, 0, 100);
            refreshFilePanel(w, app.inbound);
            SetTimer(w, 1, 350, nullptr);
        } else {
            panel::message(w, msg, wp, lp);
            status(w);
        }
        return TRUE;
    }
    if (w != app.sharedPanel)
        return FALSE;
    const int id = page(w);
    if (id != Files) {
        if (auto result = panel::message(w, msg, wp, lp))
            return result;
    }
    switch (msg) {
    case WM_TIMER:
        if (id == Files && wp == 1)
            refreshFilePanel(w, app.inbound);
        return TRUE;
    case WM_COMMAND:
        // Local clicks on these reduced panels are equally restricted.
        if (HIWORD(wp) == BN_CLICKED &&
            (LOWORD(wp) == IDCANCEL || LOWORD(wp) == IDOK || LOWORD(wp) == FILE_CONFIG ||
             LOWORD(wp) == FILE_CANCEL || LOWORD(wp) == WEB_REFRESH))
            app.sharedPanelAction(LOWORD(wp));
        return TRUE;
    case WM_CLOSE:
        app.closeSharedPanel();
        return TRUE;
    case WM_NCDESTROY:
        if (id == Files)
            KillTimer(w, 1);
        app.sharedPanel = nullptr;
        app.resetHomePress();
        break;
    }
    return FALSE;
}
} // namespace sharedPanelUI

void App::openSharedPanel(int id) {
    if (sharedPanel && sharedPanelUI::page(sharedPanel) == id) {
        SetForegroundWindow(sharedPanel);
        return;
    }
    closeSharedPanel();
    auto resource = id == Prefs ? SETTINGS : id == Files ? TRANSFER_DIALOG : SHARED_STATUS;
    auto w = CreateDialogParamW(instance, MAKEINTRESOURCEW(resource), home, sharedPanelUI::procedure, id);
    if (!w) {
        message(L"无法打开面板，请重试。", true);
        return;
    }
    ShowWindow(w, SW_SHOWNORMAL);
    SetForegroundWindow(w);
}
void App::sharedPanelAction(int id) {
    auto w = sharedPanel;
    if (!w)
        return;
    if (id == IDCANCEL) {
        closeSharedPanel();
        return;
    }
    if (!inbound.active() || inbound.readonly || inbound.recovering || inbound.link->stop ||
        !inbound.link->s || (inbound.features & LD_VIEW_ONLY) || !editingAllowed() || editing ||
        ld_stats(inbound.link->s).recovering)
        return;
    int page = sharedPanelUI::page(w);
    if (page == Prefs) {
        if (id == ADAPT || id == SHARP || id == SMOOTHING || id == MAPPING) {
            CheckDlgButton(w, id, !IsDlgButtonChecked(w, id));
        } else if (id == RATE) {
            SetFocus(GetDlgItem(w, RATE));
            SendDlgItemMessageW(w, RATE, EM_SETSEL, 0, -1);
        } else if (id == IDOK) {
            auto previous = options;
            if (!readPerformance(w, options)) {
                SetDlgItemTextW(w, ACCESS_FOOTER, L"码率请填 2 至 150 的整数，或留空使用画质默认值。");
                SetFocus(GetDlgItem(w, RATE));
                SendDlgItemMessageW(w, RATE, EM_SETSEL, 0, -1);
                return;
            }
            if (previous != options) {
                options.savePerformance();
                updateMode();
                if (previous.request(true, false).flags != options.request(true, false).flags)
                    settingsChanged();
            }
            closeSharedPanel();
            message(L"性能与键鼠设置已保存，下次连接生效。");
        }
    } else if (page == Files) {
        if (id == FILE_CONFIG) {
            openSharedPanel(Prefs);
        } else if (id == FILE_CANCEL && !inbound.busyClipboard && !outbound.ownsClipboard()) {
            inbound.files().run(inbound.link->s, true);
            refreshFilePanel(w, inbound);
        }
    } else if (id == WEB_REFRESH) {
        sharedPanelUI::status(w);
    } else if (id == IDOK) {
        closeSharedPanel();
    }
}
