#pragma once

// A local child above the video, independent of the stream dimensions and
// input map. The native buttons own clicks and expose names to accessibility.
namespace viewerBar {
constexpr int panel = 991;
constexpr int width = 296;
constexpr int tabBase = 1000, menuBase = 1100;
constexpr int tabWidth = 78;
constexpr UINT_PTR dismiss = 1;
constexpr COLORREF backdrop = RGB(25, 26, 31);

static void rounded(HDC dc, RECT box, COLORREF fill, COLORREF line, int radius) {
    auto brush = CreateSolidBrush(fill);
    auto pen = CreatePen(PS_SOLID, 1, line);
    auto oldPen = SelectObject(dc, pen), oldBrush = SelectObject(dc, brush);
    RoundRect(dc, box.left, box.top, box.right, box.bottom, radius * 2, radius * 2);
    SelectObject(dc, oldPen);
    SelectObject(dc, oldBrush);
    DeleteObject(pen);
    DeleteObject(brush);
}
static bool isTab(unsigned id) {
    return id >= tabBase && id < tabBase + displayUI::Tabs{}.indices.size();
}
static void paintTab(const DRAWITEMSTRUCT& b) {
    const auto id = unsigned(GetWindowLongPtrW(b.hwndItem, GWLP_USERDATA));
    const bool active = id == app.displays.active;
    const bool pending = id == app.displays.pending || (active && app.displayBusy && !app.displays.pending);
    const auto index = displayUI::indexOf(app.displays, id);
    auto label = displayUI::name(app.displays, index);
    DWORD_PTR hover = 0;
    GetWindowSubclass(b.hwndItem, hoverButton, 1, &hover);
    const auto bg = pending  ? RGB(109, 79, 31)
                    : active ? RGB(37, 87, 181)
                    : (b.itemState & ODS_SELECTED) || (hover && !(b.itemState & ODS_DISABLED))
                        ? RGB(65, 69, 83)
                        : RGB(47, 50, 60);
    if (pending)
        label += L"…";
    else if (active)
        label = L"✓ " + label;
    chrome::buffered(b.hDC, b.rcItem, [&](HDC dc) {
        colorBox(dc, b.rcItem, GetParent(b.hwndItem) == app.viewer ? dock : backdrop);
        rounded(dc, b.rcItem, bg, b.itemState & ODS_FOCUS ? RGB(166, 197, 255) : bg, app.vpx(7));
        draw(dc, label, app.viewerFont, b.rcItem, pending ? RGB(255, 239, 201) : paper, DT_CENTER);
    });
}
static bool clickTab(HWND owner, WPARAM wp, LPARAM lp) {
    auto id = LOWORD(wp);
    if (!isTab(id))
        return false;
    auto button = GetDlgItem(owner, id);
    if (button && HWND(lp) == button && HIWORD(wp) == BN_CLICKED && IsWindowEnabled(button) &&
        (GetWindowLongPtrW(button, GWL_STYLE) & WS_VISIBLE))
        app.selectDisplay(unsigned(GetWindowLongPtrW(button, GWLP_USERDATA)));
    return true;
}
static void paintButton(const DRAWITEMSTRUCT& b) {
    if (isTab(b.CtlID))
        return paintTab(b);
    auto dc = b.hDC;
    auto r = b.rcItem;
    DWORD_PTR hover = 0;
    GetWindowSubclass(b.hwndItem, hoverButton, 1, &hover);
    const bool minimize = b.CtlID == MinimizeView;
    auto bg = b.itemState & ODS_SELECTED ? RGB(56, 83, 134)
              : hover                    ? RGB(66, 68, 79)
              : minimize                 ? RGB(47, 50, 60)
                                         : backdrop;
    colorBox(dc, r, backdrop);
    rounded(dc, r, bg, b.itemState & ODS_FOCUS ? RGB(132, 174, 253) : bg, app.vpx(8));
    auto px = [](int n) { return app.vpx(n); };
    const int cy = r.bottom / 2, cx = px(19);
    if (b.CtlID == ViewTools) {
        draw(dc, L"更多", app.viewerFont, r, paper, DT_CENTER);
        return;
    }
    if (b.CtlID == ManageSessions) {
        if (app.icon) {
            DrawIconEx(dc, px(8), cy - px(10), app.icon, px(20), px(20), 0, nullptr, DI_NORMAL);
            r.left = px(33);
        }
        draw(dc, L"主页", app.viewerFont, r, paper, app.icon ? DT_LEFT : DT_CENTER);
        return;
    }
    auto pen = CreatePen(PS_SOLID, px(2), RGB(223, 230, 246));
    auto old = SelectObject(dc, pen);
    if (minimize) {
        MoveToEx(dc, cx - px(6), cy, nullptr);
        LineTo(dc, cx + px(6), cy);
    } else {
        for (int x : {-1, 1})
            for (int y : {-1, 1}) {
                MoveToEx(dc, cx + x * px(6), cy + y * px(2), nullptr);
                LineTo(dc, cx + x * px(2), cy + y * px(2));
                LineTo(dc, cx + x * px(2), cy + y * px(6));
            }
    }
    SelectObject(dc, old);
    DeleteObject(pen);
    r.left = px(33);
    draw(dc, minimize ? L"最小化" : L"退出全屏", app.viewerFont, r, paper);
    if (!minimize) {
        r.right -= px(9);
        draw(dc, L"F11", app.viewerFont, r, RGB(168, 181, 208), DT_RIGHT);
    }
}
static bool canShow() {
    return app.fullscreen && app.outbound.active() && !app.viewerParked && !app.relative &&
           !app.mouseButtons && IsWindowEnabled(app.viewer);
}
static void show(bool wanted) {
    auto bar = app.viewer ? GetDlgItem(app.viewer, panel) : nullptr;
    if (!bar)
        return;
    bool visible = GetWindowLongPtrW(bar, GWL_STYLE) & WS_VISIBLE;
    if (wanted && canShow()) {
        if (!visible)
            SetWindowPos(bar, HWND_TOP, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        SetTimer(bar, dismiss, 2400, nullptr);
    } else if (visible) {
        KillTimer(bar, dismiss);
        ShowWindow(bar, SW_HIDE);
        if (app.outbound.link)
            app.outbound.link->redraw = true;
    }
}
static LRESULT CALLBACK barProc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    if (viewerInput::fromSharedDesktop(msg) || viewerInput::sharedCommand(msg))
        return 0;
    switch (msg) {
    case WM_ERASEBKGND:
        return TRUE;
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        auto dc = BeginPaint(w, &ps);
        RECT rect{};
        GetClientRect(w, &rect);
        chrome::buffered(dc, rect,
                         [&](HDC image) { rounded(image, rect, backdrop, RGB(79, 82, 97), app.vpx(12)); });
        EndPaint(w, &ps);
        return 0;
    }
    case WM_DRAWITEM:
        paintButton(*reinterpret_cast<const DRAWITEMSTRUCT*>(lp));
        return TRUE;
    case WM_COMMAND:
        if (!canShow() || !(GetWindowLongPtrW(w, GWL_STYLE) & WS_VISIBLE) || clickTab(w, wp, lp))
            return 0;
        if (HIWORD(wp) == BN_CLICKED &&
            (LOWORD(wp) == MinimizeView || LOWORD(wp) == Full || LOWORD(wp) == ManageSessions ||
             LOWORD(wp) == ViewTools) &&
            HWND(lp) && HWND(lp) == GetDlgItem(w, LOWORD(wp)))
            SendMessageW(app.viewer, WM_COMMAND, wp, lp);
        return 0;
    case WM_TIMER:
        if (wp == dismiss) {
            RECT rect{};
            POINT p{};
            if (canShow() && GetForegroundWindow() == app.viewer &&
                (IsChild(w, GetCapture()) ||
                 (GetWindowRect(w, &rect) && GetCursorPos(&p) && PtInRect(&rect, p))))
                SetTimer(w, dismiss, 500, nullptr);
            else
                show(false);
        }
        return 0;
    }
    return DefWindowProcW(w, msg, wp, lp);
}
// Native buttons can take focus before the parent receives BN_CLICKED.
// Block tagged input before it can release the viewer's held keys.
static LRESULT CALLBACK localButton(HWND w, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR key, DWORD_PTR) {
    if (viewerInput::fromSharedDesktop(msg) || (msg == BM_CLICK && viewerInput::sharedCommand(WM_COMMAND)))
        return 0;
    if (msg == WM_LBUTTONDOWN && isTab(GetDlgCtrlID(w)) && IsWindowEnabled(w))
        app.releaseDisplayInput();
    if (msg == WM_NCDESTROY)
        RemoveWindowSubclass(w, localButton, key);
    return DefSubclassProc(w, msg, wp, lp);
}
static void place(HWND button, int x, int y, int width, int height) {
    const bool visible = GetWindowLongPtrW(button, GWL_STYLE) & WS_VISIBLE;
    RECT r{};
    GetWindowRect(button, &r);
    MapWindowPoints(nullptr, GetParent(button), reinterpret_cast<POINT*>(&r), 2);
    if (!visible || r.left != x || r.top != y || r.right - r.left != width || r.bottom - r.top != height)
        SetWindowPos(button, nullptr, x, y, width, height, SWP_SHOWWINDOW | SWP_NOACTIVATE | SWP_NOZORDER);
}
// Create only the visible tabs. Reuse the HWNDs and leave their position
// and text alone when the host republishes an unchanged display directory.
static int layoutTabs(HWND owner, int left, int y, int space) {
    const int step = std::clamp(space / 2, app.vpx(60), app.vpx(tabWidth));
    const auto tabs = displayUI::tabs(app.displays, std::max(0, space) / step);
    for (unsigned i = 0; i < tabs.indices.size(); ++i) {
        auto button = GetDlgItem(owner, tabBase + i);
        if (i >= tabs.count) {
            if (button && (GetWindowLongPtrW(button, GWL_STYLE) & WS_VISIBLE))
                ShowWindow(button, SW_HIDE);
            continue;
        }
        const auto index = tabs.indices[i];
        const auto& d = app.displays.displays[index];
        if (!button) {
            button = CreateWindowW(L"BUTTON", L"", WS_CHILD | WS_TABSTOP | BS_OWNERDRAW, 0, 0, 0, 0, owner,
                                   HMENU(INT_PTR(tabBase + i)), app.instance, nullptr);
            if (!button)
                continue;
            SetWindowSubclass(button, hoverButton, 1, 0);
            SetWindowSubclass(button, localButton, 2, 0);
        }
        if (GetCapture() == button && unsigned(GetWindowLongPtrW(button, GWLP_USERDATA)) != d.id)
            SendMessageW(button, WM_CANCELMODE, 0, 0);
        SetWindowLongPtrW(button, GWLP_USERDATA, d.id);
        auto label = displayUI::sourceLabel(app.displays, index);
        if (d.id == app.displays.pending ||
            (app.displayBusy && !app.displays.pending && d.id == app.displays.active))
            label += L" 切换中";
        else if (d.id == app.displays.active)
            label += L" 当前显示";
        chrome::label(button, label);
        chrome::enable(button, !app.displayBusy && d.id != app.displays.active);
        place(button, left + step * i, y, step - app.vpx(4), app.vpx(30));
    }
    return int(tabs.count) * step;
}
static void create() {
    WNDCLASSW cls{};
    cls.lpfnWndProc = barProc;
    cls.hInstance = app.instance;
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.lpszClassName = L"LumaViewerBar";
    if (!RegisterClassW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        return;
    auto bar = CreateWindowExW(WS_EX_CONTROLPARENT, cls.lpszClassName, L"本机全屏控制",
                               WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, 0, 0, 0, 0, app.viewer,
                               HMENU(INT_PTR(panel)), app.instance, nullptr);
    if (!bar)
        return;
    app.make(bar, L"BUTTON", L"显示 Luma 主页", BS_OWNERDRAW, 0, 0, 1, 1, ManageSessions, app.viewerFont);
    app.make(bar, L"BUTTON", L"最小化", BS_OWNERDRAW, 0, 0, 1, 1, MinimizeView, app.viewerFont);
    app.make(bar, L"BUTTON", L"退出全屏 F11", BS_OWNERDRAW, 0, 0, 1, 1, Full, app.viewerFont);
    auto more = app.make(bar, L"BUTTON", L"更多", BS_OWNERDRAW, 0, 0, 1, 1, ViewTools, app.viewerFont);
    ShowWindow(more, SW_HIDE);
    for (auto button = GetWindow(bar, GW_CHILD); button; button = GetWindow(button, GW_HWNDNEXT))
        SetWindowSubclass(button, localButton, 2, 0);
}
static void layout(int available) {
    auto bar = GetDlgItem(app.viewer, panel);
    if (!bar)
        return;
    if (!app.fullscreen) {
        show(false);
        return;
    }
    auto px = [](int n) { return app.vpx(n); };
    const bool multiple = app.displays.count > 1;
    const int more = multiple ? px(58) : 0;
    const int reserve = more + 2 * px(tabWidth);
    // On small monitors keep the exit button and the full list in More.
    const int skip = !multiple || available >= reserve + px(width) ? 0
                     : available >= reserve + px(width - 74)       ? 74
                                                                   : 163;
    const int base = px(width - skip);
    const int budget = std::max(0, available - base - more);
    const int used = layoutTabs(bar, px(5), px(7), budget);
    int w = std::min(available, base + used + more), h = px(44);
    RECT old{};
    GetClientRect(bar, &old);
    SetWindowPos(bar, HWND_TOP, (available - w) / 2, px(8), w, h, SWP_NOACTIVATE);
    if (old.right != w || old.bottom != h) {
        auto corners = CreateRoundRectRgn(0, 0, w + 1, h + 1, px(24), px(24));
        if (corners && !SetWindowRgn(bar, corners, TRUE))
            DeleteObject(corners);
    }
    auto menu = GetDlgItem(bar, ViewTools);
    if (multiple)
        place(menu, used + px(5), px(5), more - px(4), h - 2 * px(5));
    else
        ShowWindow(menu, SW_HIDE);
    struct Button {
        int id, left, right;
    };
    for (auto item :
         {Button{ManageSessions, 5, 75}, Button{MinimizeView, 79, 164}, Button{Full, 168, width - 5}}) {
        auto button = GetDlgItem(bar, item.id);
        if (item.left < skip) {
            ShowWindow(button, SW_HIDE);
            continue;
        }
        SendMessageW(button, WM_SETFONT, WPARAM(app.viewerFont), FALSE);
        int x = used + more + MulDiv(w - used - more, item.left - skip, width - skip);
        int right = used + more + MulDiv(w - used - more, item.right - skip, width - skip);
        place(button, x, px(5), right - x, h - 2 * px(5));
    }
}
// Handle both the video child and the viewer's letterbox. Map the video
// offset back to the client area, including the cropped 1:1 mode.
static bool localPointer(HWND source, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg < WM_MOUSEFIRST || msg > WM_MOUSELAST || !canShow() || GetForegroundWindow() != app.viewer ||
        GetCapture())
        return false;
    POINT point{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    const bool wheel = msg == WM_MOUSEWHEEL || msg == WM_MOUSEHWHEEL;
    MapWindowPoints(wheel ? nullptr : source, app.viewer, &point, 1);
    if (point.y < 0 || point.y > app.vpx(54))
        return false;
    const auto bar = GetDlgItem(app.viewer, panel);
    RECT area{}, bounds{};
    if (!bar || !GetClientRect(app.viewer, &area) || !GetClientRect(bar, &bounds) ||
        std::abs(point.x - area.right / 2) > bounds.right / 2 + app.vpx(18))
        return false;
    const bool atEdge = point.y <= app.vpx(12);
    if (msg == WM_MOUSEMOVE && atEdge &&
        !(wp & (MK_LBUTTON | MK_MBUTTON | MK_RBUTTON | MK_XBUTTON1 | MK_XBUTTON2))) {
        show(true);
        return true;
    }
    // A fast click while the pointer is still in the gap above the bar
    // belongs to the local controls, just like a click on their padding.
    return (GetWindowLongPtrW(bar, GWL_STYLE) & WS_VISIBLE) &&
           (atEdge || std::abs(point.x - area.right / 2) <= bounds.right / 2);
}
} // namespace viewerBar
