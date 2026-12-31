#pragma once
// Shared desktop input never goes through the normal accelerator, dialog
// or WM_COMMAND routes. A whitelisted gesture acts only on this dashboard
// or the limited panel opened by this session, never a local settings dialog.
static LRESULT CALLBACK dashboardChild(HWND w, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR key, DWORD_PTR) {
    // A nested Windows message loop can deliver a message directly to
    // the control, bypassing the application's queue prefilter.
    if (app.filterSharedInput(w, msg, wp, lp))
        return 0;
    if (sharedOrigin(ULONG_PTR(GetMessageExtraInfo())) &&
        (msg == BM_CLICK || msg == WM_COPY || msg == WM_CUT || msg == WM_PASTE || msg == WM_CLEAR ||
         msg == WM_CONTEXTMENU || (w == app.control(Pin) && (msg == WM_SETTEXT || msg == EM_REPLACESEL))))
        return 0;
    if (msg == WM_NCDESTROY)
        RemoveWindowSubclass(w, dashboardChild, key);
    return DefSubclassProc(w, msg, wp, lp);
}
static BOOL CALLBACK guardDashboardChild(HWND child, LPARAM) {
    SetWindowSubclass(child, dashboardChild, 1, 0);
    return TRUE;
}

static std::string dashboardAddress(App& owner, int id) {
    if (id == CopyIP) {
        if (!owner.listenIP.empty())
            return owner.listenIP;
        auto index = SendMessageW(owner.control(Addresses), CB_GETCURSEL, 0, 0);
        if (index >= 0 && size_t(index) < owner.shareChoices.size())
            return owner.shareChoices[index].ip;
    }
    for (int first : {CopyBase, TileBase})
        if (id >= first && id < first + int(ui::maxTiles))
            if (auto row = owner.directory.at(id - first))
                return row->source.ip;
    return {};
}

void App::resetHomePress() {
    bool captured = homePress.hit == HTCAPTION && homePress.target && GetCapture() == homePress.target;
    if (homePress.target && homePress.target != home && IsWindow(homePress.target))
        InvalidateRect(homePress.target, nullptr, FALSE);
    homePress = {};
    if (captured)
        ReleaseCapture();
}
void App::sharedAction(int id, const std::string& device) {
    searchSelected = id == DeviceSearch;
    displayHostStats(id == HostDetails && !showHostStats);
    if (id == Prefs || id == WebAccess || id == Access || id == Files) {
        openSharedPanel(id);
        return;
    }
    if (id == NavHome || id == HostDetails)
        closeSharedPanel();
    if (id == HostDetails) {
        message(showHostStats ? L"正在显示本机共享性能。再次点击返回。" : L"已返回设备主页。");
        return;
    }
    if (id == ParkHome) {
        park(home);
    } else if (id == DeviceSearch) {
        SetFocus(control(DeviceSearch));
        SendMessageW(control(DeviceSearch), EM_SETSEL, 0, -1);
        message(L"输入设备名称或 IP 筛选。按 Esc 清空。");
    } else if (id == CopyIP || (id >= CopyBase && id < CopyBase + int(ui::maxTiles))) {
        if (!inbound.ownsClipboard() || inbound.busyClipboard || outbound.link) {
            message(L"复制 IP 需要本次共享已开启剪贴板同步，且没有其他连接。", true);
        } else if (device.empty() || device != dashboardAddress(*this, id) ||
                   ui::sessionEndpoint(device) != endpointKey(device)) {
            message(L"地址已变化，请重新选择。", true);
        } else {
            bool ok = clipboard(home, wide(device));
            message(ok ? L"已复制 IP 地址。" : L"剪贴板不可用，请重试。", !ok);
        }
    } else if (id >= TileBase && id < TileBase + int(ui::maxTiles)) {
        // A trusted local button can start another session. Here selection
        // is a preview only: leave local credentials and target untouched.
        auto row = directory.at(id - TileBase);
        if (!row || row->connected() || row->source.ip != device || outbound.link) {
            message(L"设备状态已变化，请重新选择。");
            return;
        }
        previewDevice = device;
        layoutDevices();
        message(L"已选中 " + wide(device) + L"。连接另一台设备请在本机操作。");
    } else if (id == FindLan || id == DiscoverNow || id == Browse || id == NavHome || id == Refresh) {
        previewDevice.clear();
        if (id == Refresh)
            refresh();
        if (id != Refresh) {
            SetWindowTextW(control(DeviceSearch), L"");
            filterDevices(ui::Filter::All);
            if (id != NavHome)
                browsing = id != Browse || !browsing;
        }
        if (finder)
            finder->refresh();
        syncHome(false);
        message(id == Refresh   ? L"已刷新本机地址和设备列表。"
                : id == NavHome ? L"已显示全部设备。"
                : browsing      ? L"正在主页查找局域网与 VPN 设备。"
                                : L"已暂停查找。点击「局域网与 VPN」重新查找。");
    } else if ((id >= TabBase && id < TabBase + int(ui::filters.size())) || id == PrevPage ||
               id == NextPage) {
        previewDevice.clear();
        deviceCommand(id);
    } else {
        message(L"此操作仅限本机。远程可查看共享状态或调整性能与键鼠。", true);
    }
}

// Only edit this non-secret field, without invoking TranslateMessage,
// WM_PASTE, mnemonic keys or the local IME on the user's behalf.
static bool sharedSearch(HWND edit, WPARAM key, bool numeric = false) {
    if (GetKeyState(VK_MENU) < 0 || GetKeyState(VK_LWIN) < 0 || GetKeyState(VK_RWIN) < 0)
        return false;
    if (GetKeyState(VK_CONTROL) < 0) {
        if (key != 'A')
            return false;
        SendMessageW(edit, EM_SETSEL, 0, -1);
        return true;
    }
    DWORD left = 0, right = 0;
    SendMessageW(edit, EM_GETSEL, (WPARAM)&left, (LPARAM)&right);
    auto length = DWORD(GetWindowTextLengthW(edit));
    if (key == VK_HOME || key == VK_END || key == VK_LEFT || key == VK_RIGHT) {
        auto pos = key == VK_HOME   ? 0u
                   : key == VK_END  ? length
                   : key == VK_LEFT ? left - DWORD(left && left == right)
                                    : right + DWORD(right < length && left == right);
        SendMessageW(edit, EM_SETSEL, pos, pos);
        return true;
    }
    wchar_t value[2]{};
    if (key == VK_ESCAPE)
        SendMessageW(edit, EM_SETSEL, 0, -1);
    else if (key == VK_BACK || key == VK_DELETE) {
        if (left == right)
            SendMessageW(edit, EM_SETSEL, left - DWORD(key == VK_BACK && left),
                         right + DWORD(key == VK_DELETE && right < length));
    } else if ((!numeric && key >= 'A' && key <= 'Z') || (key >= '0' && key <= '9'))
        value[0] = wchar_t(key);
    else if (key >= VK_NUMPAD0 && key <= VK_NUMPAD9)
        value[0] = wchar_t('0' + key - VK_NUMPAD0);
    else if (numeric)
        return false;
    else if (key == VK_DECIMAL || key == VK_OEM_PERIOD)
        value[0] = '.';
    else if (key == VK_OEM_MINUS || key == VK_SUBTRACT)
        value[0] = '-';
    else if (key == VK_OEM_1)
        value[0] = ':';
    else if (key == VK_SPACE)
        value[0] = ' ';
    else
        return false;
    SendMessageW(edit, EM_REPLACESEL, FALSE, (LPARAM)value);
    return true;
}

// Native drop-down lists are separate top-level windows. Only the exact list
// of one of the non-editable performance controls may track a shared pointer.
static bool sharedChoice(HWND panel, HWND w, UINT msg, WPARAM wp) {
    if (!panel || !IsWindowVisible(panel) || !IsWindowEnabled(panel))
        return false;
    for (int id : {PROFILE, CODEC}) {
        auto combo = GetDlgItem(panel, id);
        if (!combo || !IsWindowEnabled(combo) || !IsWindowVisible(combo))
            continue;
        COMBOBOXINFO info{};
        info.cbSize = sizeof(info);
        if (w != combo && (!GetComboBoxInfo(combo, &info) || info.hwndList != w || !IsWindowVisible(w)))
            continue;
        return msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP || msg == WM_MOUSEMOVE || msg == WM_MOUSEWHEEL ||
               (msg == WM_KEYDOWN && GetFocus() == combo && (wp == VK_UP || wp == VK_DOWN));
    }
    return false;
}

bool App::filterSharedInput(HWND window, UINT msg, WPARAM wp, LPARAM lp) {
    if (!viewerInput::fromSharedDesktop(msg)) {
        if (homePress.target && (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP || msg == WM_NCLBUTTONDOWN ||
                                 msg == WM_NCLBUTTONUP))
            resetHomePress();
        return false;
    }
    const auto tag = ULONG_PTR(GetMessageExtraInfo());
    if (tag == sharedInputOrigin || tag != sharedPointerOrigin.load() || !home || !window ||
        !inbound.active() || inbound.readonly || inbound.recovering || inbound.link->stop ||
        (inbound.features & LD_VIEW_ONLY) || !inbound.link->s || exitAfter || editing || approval ||
        activeSettings || homeParked || !IsWindowVisible(home) || IsIconic(home) || !IsWindowEnabled(home) ||
        (filesWindow && IsWindowVisible(filesWindow) && GetWindow(filesWindow, GW_OWNER) == home)) {
        resetHomePress();
        return true;
    }
    if (homePress.target && homePress.origin != tag)
        resetHomePress();
    bool moving = msg == WM_MOUSEMOVE || msg == WM_NCMOUSEMOVE;
    const auto root = GetAncestor(window, GA_ROOT);
    const bool panel = sharedPanel && root == sharedPanel;
    if (moving && !homePress.target && (root == home || !sharedPanel))
        return true;
    if (ld_stats(inbound.link->s).recovering) {
        resetHomePress();
        return true;
    }
    if (root != home && sharedChoice(sharedPanel, window, msg, wp)) {
        resetHomePress();
        return false;
    }
    if (root != home && (!panel || !IsWindowEnabled(root) || !IsWindowVisible(root) || IsIconic(root))) {
        resetHomePress();
        return true;
    }
    if (msg >= WM_KEYFIRST && msg <= WM_KEYLAST) {
        if (panel) {
            if (msg == WM_KEYDOWN && GetFocus() == window) {
                if (wp == VK_ESCAPE)
                    closeSharedPanel();
                else if (window == GetDlgItem(root, RATE) && IsWindowEnabled(window))
                    sharedSearch(window, wp, true);
            }
            return true;
        }
        if (msg == WM_KEYDOWN) {
            if (window == control(DeviceSearch) && searchSelected && GetFocus() == window &&
                IsWindowEnabled(window) && IsWindowVisible(window) && sharedSearch(window, wp))
                filterDevices(directory.selected());
            else if (wp != VK_SHIFT && wp != VK_CONTROL) {
                displayHostStats(false);
                message(L"请先点击设备搜索框。连接与授权操作仅限本机。", true);
            }
        }
        return true;
    }
    bool nc = msg >= WM_NCMOUSEMOVE && msg <= WM_NCXBUTTONDBLCLK;
    bool wheel = msg == WM_MOUSEWHEEL;
    POINT point{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    if (!nc && !wheel && !ClientToScreen(window, &point)) {
        resetHomePress();
        return true;
    }
    bool down = msg == WM_NCLBUTTONDOWN || msg == WM_LBUTTONDOWN || msg == WM_LBUTTONDBLCLK;
    bool up = msg == WM_NCLBUTTONUP || msg == WM_LBUTTONUP;
    if (homePress.hit == HTCAPTION && (moving || up)) {
        if (homePress.target != root || GetCapture() != root || Clock::now() - homePress.started > 30s ||
            IsZoomed(root)) {
            resetHomePress();
            return true;
        }
        MONITORINFO monitor{};
        monitor.cbSize = sizeof(monitor);
        RECT bounds{};
        if (GetWindowRect(root, &bounds) &&
            GetMonitorInfoW(MonitorFromWindow(root, MONITOR_DEFAULTTOPRIMARY), &monitor)) {
            auto work = monitor.rcWork;
            auto left = homePress.corner.x + point.x - homePress.screen.x;
            auto top = homePress.corner.y + point.y - homePress.screen.y;
            left = std::clamp(left, work.left - (bounds.right - bounds.left) + px(140), work.right - px(140));
            top = std::clamp(top, work.top, work.bottom - px(48));
            SetWindowPos(root, nullptr, left, top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
        if (up)
            resetHomePress();
        return true;
    }
    auto actual = WindowFromPoint(point);
    if (wheel) {
        resetHomePress();
        if (!panel && GetAncestor(actual, GA_ROOT) == home && ScreenToClient(home, &point) &&
            point.x >= px(metrics.x) && point.x < px(metrics.right) && point.y >= px(metrics.grid - 55) &&
            point.y < px(metrics.height - 32)) {
            pageDelta += GET_WHEEL_DELTA_WPARAM(wp);
            if (std::abs(pageDelta) >= WHEEL_DELTA) {
                directory.advance(-pageDelta / WHEEL_DELTA);
                pageDelta %= WHEEL_DELTA;
                layoutDevices();
            }
        }
        return true;
    }
    // The desktop compositor owns parts of the native frame. For
    // non-client events the target HWND plus WM_NCHITTEST is authoritative.
    if ((!down && !up && !moving) || (!nc && actual != window) || !IsWindowVisible(window) ||
        !IsWindowEnabled(window) || (nc && window != root)) {
        resetHomePress();
        return true;
    }
    int hit = nc ? int(DefWindowProcW(root, WM_NCHITTEST, 0, lp)) : HTCLIENT;
    if (nc && (int(wp) != hit || (hit != HTCLOSE && hit != HTCAPTION &&
                                  (panel || (hit != HTMINBUTTON && hit != HTMAXBUTTON))))) {
        resetHomePress();
        return true;
    }
    auto id = window == root ? 0 : GetDlgCtrlID(window);
    if (!nc && (window == root || GetParent(window) != root || !id || GetDlgItem(root, id) != window)) {
        if (!panel && down && window != home)
            sharedAction(0, {});
        resetHomePress();
        return true;
    }
    if (down) {
        resetHomePress();
        if (GetCapture())
            return true;
        homePress.target = window;
        homePress.origin = tag;
        homePress.hit = hit;
        homePress.started = Clock::now();
        homePress.screen = point;
        if (hit == HTCAPTION && !IsZoomed(root)) {
            RECT r{};
            GetWindowRect(root, &r);
            homePress.corner = {r.left, r.top};
            SetCapture(root);
        } else {
            if (!panel)
                homePress.device = dashboardAddress(*this, id);
            if (hit == HTCLIENT)
                InvalidateRect(window, nullptr, FALSE);
        }
        return true;
    }
    if (homePress.target != window || homePress.hit != hit || Clock::now() - homePress.started > 3s) {
        resetHomePress();
        return true;
    }
    if (up) {
        auto device = homePress.device;
        resetHomePress();
        if (panel)
            sharedPanelAction(hit == HTCLOSE ? IDCANCEL : id);
        else if (hit == HTMINBUTTON || hit == HTCLOSE)
            park(home);
        else if (hit == HTMAXBUTTON)
            ShowWindow(home, IsZoomed(home) ? SW_RESTORE : SW_MAXIMIZE);
        else if (hit == HTCLIENT)
            sharedAction(id, device);
    }
    return true;
}
