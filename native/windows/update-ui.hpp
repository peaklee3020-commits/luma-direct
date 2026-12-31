#pragma once
// Included after the native panel helpers. A check never takes focus. The user
// must keep the update dialog open to authorize the final restart.
bool App::updateBusy() const {
    return exitAfter || outbound.link || inbound.live || inbound.closing || locked || approval ||
           (inbound.link && !ready) || (filesWindow && IsWindowVisible(filesWindow));
}
void App::checkRelease() {
    if (!updater || !updater->check())
        return;
    setNumber(L"UpdateLastChecked", DWORD(std::time(nullptr)));
    SetTimer(home, updateId, 350, nullptr);
}
void App::pollUpgrade(HWND dialog) {
    using namespace updates;
    if (!updater || exitAfter)
        return;
    auto state = updater->read();
    chrome::label(control(SoftwareUpdates), wide(updates::badge(state)));
    if (!dialog) {
        if (!editing && shouldCheck(std::time(nullptr), getNumber(L"UpdateLastChecked", 0, MAXDWORD),
                                    getNumber(L"AutomaticUpdates", 1, 1), state)) {
            checkRelease();
            return;
        }
        SetTimer(home, updateId, state.working() ? 500 : 1800000, nullptr);
        return;
    }
    if (updateRequested && state.phase == Phase::Ready) {
        updateRequested = false;
        if (!updateBusy()) {
            EndDialog(dialog, IDOK);
            return;
        }
    }
    if (state.phase == Phase::Failed)
        updateRequested = false;
    auto copy = describe(state, updateBusy());
    chrome::label(dialog, UPDATE_HEADING, wide(copy.title));
    chrome::label(dialog, UPDATE_DETAIL, wide(copy.detail));
    chrome::label(dialog, IDOK, wide(copy.action));
    EnableWindow(GetDlgItem(dialog, IDOK), copy.enabled);
}
static INT_PTR CALLBACK upgradePanel(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    if (auto handled = panel::message(w, msg, wp, lp))
        return handled;
    if (!app.updater)
        return FALSE;
    switch (msg) {
    case WM_INITDIALOG:
        chrome::label(w, UPDATE_VERSION, L"Luma Direct   ·   当前版本 " + wide(updates::currentVersion));
        CheckDlgButton(w, UPDATE_AUTO, getNumber(L"AutomaticUpdates", 1, 1) ? BST_CHECKED : BST_UNCHECKED);
        if (!app.updater->read().available())
            app.checkRelease();
        app.pollUpgrade(w);
        SetTimer(w, 1, 350, nullptr);
        return TRUE;
    case WM_TIMER:
        app.pollUpgrade(w);
        return TRUE;
    case WM_CLOSE:
        EndDialog(w, IDCANCEL);
        return TRUE;
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case IDCANCEL:
            EndDialog(w, IDCANCEL);
            return TRUE;
        case UPDATE_AUTO:
            setNumber(L"AutomaticUpdates", IsDlgButtonChecked(w, UPDATE_AUTO) == BST_CHECKED);
            return TRUE;
        case UPDATE_RELEASES:
            ShellExecuteW(w, L"open", wide(updates::releases).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            return TRUE;
        case IDOK: {
            auto state = app.updater->read();
            if (state.working())
                return TRUE;
            if (state.available()) {
                if (app.updateBusy())
                    return TRUE;
                if (state.phase == updates::Phase::Ready) {
                    EndDialog(w, IDOK);
                    return TRUE;
                }
                app.updateRequested = app.updater->download();
            } else
                app.checkRelease();
            app.pollUpgrade(w);
            return TRUE;
        }
        }
        break;
    }
    return FALSE;
}
void App::showUpdates() {
    if (!updater || !editingAllowed() || editing || sharedOrigin(ULONG_PTR(GetMessageExtraInfo())))
        return;
    reveal(home);
    editing = true;
    auto rc = DialogBoxParamW(instance, MAKEINTRESOURCEW(UPDATE_DIALOG), home, upgradePanel, 0);
    editing = false;
    if (exitAfter || !updater)
        return;
    if (rc != IDOK && updateRequested)
        updater->cancel();
    updateRequested = false;
    pollUpgrade();
    if (approval) {
        EnableWindow(home, FALSE);
        SetForegroundWindow(approval);
    }
    auto state = updater->read();
    if (rc != IDOK || state.phase != updates::Phase::Ready || !state.prepared)
        return;
    if (updateBusy() || (inbound.link && !ld_prepare_rebind(inbound.link->s))) {
        message(L"有设备正在接入，升级已暂停。请在空闲后再试。", false);
        return;
    }
    auto installer = std::static_pointer_cast<updates::WinPrepared>(state.prepared);
    if (installer->launch()) {
        quit();
        return;
    }
    updater->cancel();
    if (inbound.link) {
        retryDelay = 1;
        finish(inbound, L"升级未完成，正在恢复等待。");
    }
    pollUpgrade();
    message(L"无法启动安装程序，请检查安装位置和当前用户权限。", true);
}
