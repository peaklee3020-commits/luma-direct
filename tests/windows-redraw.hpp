#pragma once
// Run on the fixture's UI thread. Collect messages and update regions from
// our synthetic windows only. No global hooks or desktop screenshots.
struct RedrawProbe {
    int positions = 0, labels = 0, resets = 0;
    HRGN painted{};
    void includeUpdate(HWND w) const {
        auto pending = CreateRectRgn(0, 0, 0, 0);
        assert(pending && GetUpdateRgn(w, pending, FALSE) != ERROR);
        assert(CombineRgn(painted, painted, pending, RGN_OR) != ERROR);
        DeleteObject(pending);
    }
    static LRESULT CALLBACK count(HWND w, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR ref) {
        auto& p = *reinterpret_cast<RedrawProbe*>(ref);
        if (msg == WM_PAINT && p.painted)
            p.includeUpdate(w);
        if (msg == WM_WINDOWPOSCHANGING)
            ++p.positions;
        if (msg == WM_SETTEXT)
            ++p.labels;
        if (msg == CB_RESETCONTENT)
            ++p.resets;
        if (msg == WM_NCDESTROY)
            RemoveWindowSubclass(w, count, id);
        return DefSubclassProc(w, msg, wp, lp);
    }
};

// Every pixel comes from WM_PRINTCLIENT / WM_DRAWITEM on a private test window,
// never from the contents of a window or desktop DC. Different sentinel colors
// catch unpainted backgrounds even when both render paths skip the same area.
struct TestPixels {
    RECT area{};
    HDC dc = CreateCompatibleDC(nullptr);
    HBITMAP bitmap{};
    HGDIOBJ old{};
    uint32_t* data{};
    explicit TestPixels(HWND w, uint32_t sentinel) {
        assert(dc && GetClientRect(w, &area) && !IsRectEmpty(&area));
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(info.bmiHeader);
        info.bmiHeader.biWidth = area.right;
        info.bmiHeader.biHeight = -area.bottom;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        void* pixels = nullptr;
        bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
        assert(bitmap && pixels);
        old = SelectObject(dc, bitmap);
        assert(old && old != HGDI_ERROR);
        data = static_cast<uint32_t*>(pixels);
        std::fill_n(data, area.right * area.bottom, sentinel);
    }
    TestPixels(const TestPixels&) = delete;
    TestPixels& operator=(const TestPixels&) = delete;
    ~TestPixels() {
        SelectObject(dc, old);
        DeleteObject(bitmap);
        DeleteDC(dc);
    }
    void compare(const TestPixels& full, const char* scenario) const {
        GdiFlush();
        assert(EqualRect(&area, &full.area));
        int count = 0;
        bool detail = false;
        RECT differences{area.right, area.bottom, 0, 0};
        for (long y = 0; y < area.bottom; ++y) {
            for (long x = 0; x < area.right; ++x) {
                auto i = y * area.right + x;
                // BI_RGB doesn't specify the high byte.
                detail |= ((full.data[i] ^ full.data[0]) & 0xffffff) != 0;
                if (!((data[i] ^ full.data[i]) & 0xffffff))
                    continue;
                ++count;
                differences.left = std::min(differences.left, x);
                differences.top = std::min(differences.top, y);
                differences.right = std::max(differences.right, x + 1);
                differences.bottom = std::max(differences.bottom, y + 1);
            }
        }
        if (count || !detail)
            fprintf(stderr, "Paint mismatch %s: %d pixels [%ld,%ld..%ld,%ld] detail=%d\n", scenario, count,
                    differences.left, differences.top, differences.right, differences.bottom, detail);
        assert(detail && !count);
    }
};
template <class Draw> static void checkClipping(HWND w, const char* name, Draw draw) {
    TestPixels full(w, 0x05fae2), tiled(w, 0xf50712);
    draw(full.dc);
    // Odd origins cut through corners, focus strokes and text. The same
    // drawing code runs after BeginPaint on a partially exposed control.
    auto width = full.area.right, height = full.area.bottom;
    long x = width / 2 | 1, y = height / 2 & ~1;
    for (auto r :
         {RECT{0, 0, x, y}, RECT{x, y, width, height}, RECT{x, 0, width, y}, RECT{0, y, x, height}}) {
        int saved = SaveDC(tiled.dc);
        assert(saved && IntersectClipRect(tiled.dc, r.left, r.top, r.right, r.bottom) != ERROR);
        draw(tiled.dc);
        assert(RestoreDC(tiled.dc, saved));
    }
    tiled.compare(full, name);
}
static void printClient(HWND w, HDC dc) {
    SendMessageW(w, WM_PRINTCLIENT, WPARAM(dc), PRF_CLIENT);
}
static void maskChildren(HWND w, HDC dc) {
    for (auto c = GetWindow(w, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) {
        if (!IsWindowVisible(c))
            continue;
        RECT r{};
        GetWindowRect(c, &r);
        MapWindowPoints(nullptr, w, reinterpret_cast<POINT*>(&r), 2);
        FillRect(dc, &r, (HBRUSH)GetStockObject(BLACK_BRUSH));
    }
}
template <class Change, class Draw = decltype(&printClient)>
static void checkUpdate(HWND w, const char* name, Change change, Draw draw = printClient) {
    RedrawWindow(w, nullptr, nullptr, RDW_UPDATENOW | RDW_ALLCHILDREN);
    TestPixels incremental(w, 0x05fae2), full(w, 0xf50712);
    draw(w, incremental.dc);
    // Mark old control positions. Moving or hiding them must expose freshly
    // painted content, or the old rectangles will be visible in the diff.
    maskChildren(w, incremental.dc);
    // Some native controls update synchronously while handling a click.
    // Include those regions as well as the work still pending on return.
    RedrawProbe updates;
    updates.painted = CreateRectRgn(0, 0, 0, 0);
    assert(updates.painted && SetWindowSubclass(w, RedrawProbe::count, 452, DWORD_PTR(&updates)));
    change();
    assert(RemoveWindowSubclass(w, RedrawProbe::count, 452));
    updates.includeUpdate(w);
    assert(SelectClipRgn(incremental.dc, updates.painted) != ERROR);
    DeleteObject(updates.painted);
    draw(w, incremental.dc);
    SelectClipRgn(incremental.dc, nullptr);
    draw(w, full.dc);
    // WS_CLIPCHILDREN means a parent's update region need not cover pixels
    // underneath a visible child. Control faces are checked independently.
    maskChildren(w, incremental.dc);
    maskChildren(w, full.dc);
    incremental.compare(full, name);
}

static void checkDashboardPixels() {
    using namespace luma;
    checkClipping(home, "home", [](HDC dc) { printClient(home, dc); });
    for (int id : {WebAccess, Connect, TabBase}) {
        auto button = app.control(id);
        checkClipping(button, "focused button", [&](HDC dc) {
            DRAWITEMSTRUCT d{};
            d.CtlType = ODT_BUTTON;
            d.CtlID = id;
            d.hwndItem = button;
            d.itemAction = ODA_DRAWENTIRE;
            d.itemState = ODS_FOCUS | ODS_SELECTED;
            d.hDC = dc;
            GetClientRect(button, &d.rcItem);
            SendMessageW(home, WM_DRAWITEM, id, LPARAM(&d));
        });
    }
    auto previous = GetFocus();
    for (int id : {Pin, DeviceSearch, Pin, Peer}) {
        auto field = app.control(id);
        checkUpdate(home, "input focus", [&] {
            SetFocus(field);
            assert(GetFocus() == field || GetParent(GetFocus()) == field);
        });
    }
    if (previous)
        SetFocus(previous);
    for (auto filter :
         {ui::Filter::Vpn, ui::Filter::Trusted, ui::Filter::Lan, ui::Filter::Online, ui::Filter::All})
        checkUpdate(home, "tab switch",
                    [&] { SendMessageW(home, WM_COMMAND, TabBase + unsigned(filter), 0); });
    for (auto value : {L"no-such-device", L"NetBird", L"no-such-device", L""})
        checkUpdate(home, "filter", [&] { SetDlgItemTextW(home, DeviceSearch, value); });
    assert(!app.inbound.link && !app.showHostStats);
    auto oldStatus = app.status;
    auto oldError = app.bad;
    app.inbound.stats = L"Test stream: 60 FPS";
    app.inbound.summary = L"Test receiver: 8 ms";
    app.sharedAction(HostDetails, {});
    checkUpdate(home, "return from host stats", [] { app.sharedAction(TabBase, {}); });
    app.inbound.stats.clear();
    app.inbound.summary.clear();
    app.message(oldStatus, oldError);
    const int original = dpi;
    for (int scale : {120, 144}) {
        app.setScale(scale);
        app.layoutHome();
        for (int turn = 0; turn < 3; ++turn) {
            for (auto filter : {ui::Filter::Vpn, ui::Filter::Trusted, ui::Filter::Online, ui::Filter::All})
                checkUpdate(home, "scaled tab clicks", [&] {
                    SendDlgItemMessageW(home, TabBase + unsigned(filter), BM_CLICK, 0, 0);
                    assert(app.directory.selected() == filter);
                });
        }
    }
    app.setScale(original);
    app.layoutHome();
    puts("PASS Windows 24 successive tab clicks at 125% and 150% match full redraws");
    puts("PASS Windows tiled dashboard rendering and incremental focus, filter and session text match full "
         "redraws");
}
static void checkMenuPixels(HWND method, HWND list) {
    auto menu = [&](HWND w, HDC dc) {
        SendMessageW(w, WM_ERASEBKGND, WPARAM(dc), 0);
        DRAWITEMSTRUCT d{};
        d.CtlType = ODT_COMBOBOX;
        d.CtlID = Method;
        d.hwndItem = method;
        d.itemAction = ODA_DRAWENTIRE;
        d.hDC = dc;
        for (unsigned row = 0; row < 3; ++row) {
            d.itemID = row;
            assert(SendMessageW(w, LB_GETITEMRECT, row, LPARAM(&d.rcItem)) != LB_ERR);
            SendMessageW(home, WM_DRAWITEM, Method, LPARAM(&d));
        }
    };
    checkClipping(method, "open combo", [&](HDC dc) { printClient(method, dc); });
    checkClipping(list, "combo rows", [&](HDC dc) { menu(list, dc); });
    // A native list can erase its background before issuing WM_DRAWITEM.
    // Owner-drawn rows should stay visible until their replacement is ready.
    TestPixels before(list, 0x05fae2), erased(list, 0x05fae2);
    menu(list, before.dc);
    menu(list, erased.dc);
    SendMessageW(list, WM_ERASEBKGND, WPARAM(erased.dc), 0);
    erased.compare(before, "menu background erase");
    for (int i : {0, 2, 1, 2, 0, 2, -1}) {
        checkUpdate(
            list, "moving menu highlight",
            [&] {
                RECT r{};
                if (i < 0)
                    SendMessageW(list, WM_MOUSELEAVE, 0, 0);
                else {
                    assert(SendMessageW(list, LB_GETITEMRECT, i, LPARAM(&r)) != LB_ERR);
                    SendMessageW(list, WM_MOUSEMOVE, 0, MAKELPARAM(10, (r.top + r.bottom) / 2));
                }
            },
            menu);
    }
    puts("PASS Windows popup row clipping, hover transitions and pointer exit match full redraws");
}
static void checkEditableCombo() {
    auto peer = app.control(Peer);
    COMBOBOXINFO info{};
    info.cbSize = sizeof(info);
    assert(GetComboBoxInfo(peer, &info) && info.hwndItem && info.hwndList);
    SendMessageW(peer, WM_MOUSELEAVE, 0, 0);
    RedrawWindow(peer, nullptr, nullptr, RDW_UPDATENOW | RDW_ALLCHILDREN);
    SendMessageW(peer, WM_MOUSEMOVE, 0, MAKELPARAM(4, 4));
    RECT r{};
    GetUpdateRect(info.hwndItem, &r, FALSE);
    printf("Address hover probe: edit dirty=%ld x %ld\n", r.right - r.left, r.bottom - r.top);
    assert(IsRectEmpty(&r));
    SendMessageW(peer, WM_MOUSELEAVE, 0, 0);
    if (!SendMessageW(peer, CB_GETCOUNT, 0, 0)) {
        SendMessageW(peer, CB_SHOWDROPDOWN, TRUE, 0);
        checkClipping(info.hwndList, "empty menu", [&](HDC dc) { printClient(info.hwndList, dc); });
        SendMessageW(peer, CB_SHOWDROPDOWN, FALSE, 0);
    }
}
static void checkDialogPixels(HWND dialog) {
    using namespace luma;
    auto buffered = [](HWND w, HDC dc) {
        RECT client{};
        GetClientRect(w, &client);
        chrome::buffered(dc, client, [&](HDC image) { printClient(w, image); });
    };
    auto checkbox = GetDlgItem(dialog, UNATTENDED);
    if (!panel::get(dialog)->contrast) {
        assert((GetWindowLongPtrW(checkbox, GWL_STYLE) & BS_TYPEMASK) == BS_AUTOCHECKBOX);
        checkClipping(checkbox, "checked box", [&](HDC dc) { buffered(checkbox, dc); });
        for (bool state : {true, false, true, false})
            checkUpdate(
                checkbox, "checkbox press", [&] { SendMessageW(checkbox, BM_SETSTATE, state, 0); }, buffered);
    }
    checkClipping(dialog, "access form", [&](HDC dc) { buffered(dialog, dc); });
    for (int i = 0; i < 4; ++i) {
        checkUpdate(
            dialog, "toggle access inputs", [&] { SendMessageW(checkbox, BM_CLICK, 0, 0); }, buffered);
    }
    puts("PASS Windows native checkbox press, release and access form updates match full redraws");
}
static void checkRefreshingWeb() {
    using namespace luma;
    auto w = CreateDialogParamW(app.instance, MAKEINTRESOURCEW(WEB_DIALOG), home, webProc, 0);
    assert(w && panel::get(w) && !app.editing);
    ShowWindow(w, SW_SHOWNOACTIVATE);
    RedrawProbe events;
    for (auto id : {WEB_LIST, WEB_SITES, WEB_FEEDBACK})
        assert(SetWindowSubclass(GetDlgItem(w, id), RedrawProbe::count, 451, DWORD_PTR(&events)));
    SendDlgItemMessageW(w, WEB_REFRESH, BM_CLICK, 0, 0);
    events = {};
    for (int i = 0; i < 4; ++i)
        SendDlgItemMessageW(w, WEB_REFRESH, BM_CLICK, 0, 0);
    printf("Browser probe: stable refresh resets=%d rewrites=%d\n", events.resets, events.labels);
    assert(!events.resets && !events.labels);
    DestroyWindow(w);
    // The read-only status page has no web link controls. Refreshing its
    // summary must not redraw unchanged labels or the window's title bar.
    w = CreateDialogParamW(app.instance, MAKEINTRESOURCEW(SHARED_STATUS), home, sharedPanelUI::procedure,
                           WebAccess);
    assert(w && w == app.sharedPanel);
    events = {};
    for (auto child : {w, GetDlgItem(w, WEB_TITLE), GetDlgItem(w, WEB_RIGHTS), GetDlgItem(w, SHARE_HINT)})
        assert(SetWindowSubclass(child, RedrawProbe::count, 451, DWORD_PTR(&events)));
    sharedPanelUI::status(w);
    printf("Shared status probe: stable refresh rewrites=%d\n", events.labels);
    assert(!events.labels);
    DestroyWindow(w);
    assert(!app.sharedPanel);
}
static void verifyRedraw() {
    using namespace luma;
    assert(app.home == home && app.directory.count() && !app.outbound.link);
    checkDashboardPixels();
    auto watch = {Peer,  Pin,          Method,    Addresses, Host,   Connect,
                  Prefs, DeviceSearch, WebAccess, NavHome,   TabBase};
    RedrawProbe events;
    for (int id : watch)
        assert(SetWindowSubclass(GetDlgItem(home, id), RedrawProbe::count, 451, DWORD_PTR(&events)));
    auto changed = [](HWND w) {
        RECT r{};
        GetUpdateRect(w, &r, FALSE);
        return r;
    };
    auto drain = [&] {
        RedrawWindow(home, nullptr, nullptr, RDW_UPDATENOW | RDW_ALLCHILDREN);
        events = {};
    };
    auto tab = [&](ui::Filter f) { SendMessageW(home, WM_COMMAND, TabBase + unsigned(f), 0); };
    drain();
    tab(ui::Filter::Vpn);
    const auto first = changed(home);
    const int moved = events.positions;
    assert(app.directory.selected() == ui::Filter::Vpn);
    drain();
    tab(ui::Filter::Vpn);
    const auto repeat = changed(home);
    const auto redundant = events.positions;
    drain();
    app.reloadDevices();
    const auto heartbeat = changed(home);
    const auto labels = events.labels;
    const auto refreshed = events.positions;
    drain();
    SendMessageW(home, WM_COMMAND, MAKEWPARAM(Pin, EN_SETFOCUS), LPARAM(GetDlgItem(home, Pin)));
    const auto focus = changed(home);
    drain();
    tab(ui::Filter::All);
    drain();
    assert(app.finder && app.browsing);
    SendMessageW(home, WM_COMMAND, Browse, 0);
    auto pause = changed(home);
    const int paused = events.positions;
    drain();
    SendMessageW(home, WM_COMMAND, Browse, 0);
    auto resume = changed(home);
    printf("Discovery probe: pause/resume geometry=%d/%d, first dirty row=%ld/%ld\n", paused,
           events.positions, pause.top, resume.top);
    assert(!paused && !events.positions && pause.top >= px(app.metrics.grid) - 1 &&
           resume.top >= px(app.metrics.grid) - 1);
    drain();
    auto method = app.control(Method);
    auto selected = SendMessageW(method, CB_GETCURSEL, 0, 0);
    COMBOBOXINFO info{};
    info.cbSize = sizeof(info);
    assert(GetComboBoxInfo(method, &info) && info.hwndList);
    auto list = info.hwndList;
    SendMessageW(method, CB_SHOWDROPDOWN, TRUE, 0);
    RECT row{}, bounds{};
    assert(SendMessageW(list, LB_GETITEMRECT, 1, LPARAM(&row)) != LB_ERR && GetClientRect(list, &bounds));
    assert(row.bottom > row.top && bounds.bottom >= row.bottom);
    SendMessageW(list, WM_MOUSELEAVE, 0, 0);
    RedrawWindow(list, nullptr, nullptr, RDW_UPDATENOW);
    ValidateRect(list, nullptr);
    SendMessageW(list, WM_MOUSEMOVE, 0, MAKELPARAM(10, (row.bottom + row.top) / 2));
    const auto menu = changed(list);
    checkMenuPixels(method, list);
    SendMessageW(method, CB_SHOWDROPDOWN, FALSE, 0);
    SendMessageW(method, CB_SETCURSEL, selected, 0);
    checkEditableCombo();
    for (int id : watch)
        assert(RemoveWindowSubclass(GetDlgItem(home, id), RedrawProbe::count, 451));
    printf("Redraw probe: tab geometry=%d, dirty=[%ld,%ld..%ld,%ld], repeat geometry=%d dirty=%ld, "
           "heartbeat geometry=%d labels=%d dirty=%ld, focus height=%ld, hover height=%ld/%ld\n",
           moved, first.left, first.top, first.right, first.bottom, redundant, repeat.bottom, refreshed,
           labels, heartbeat.bottom, focus.bottom - focus.top, menu.bottom - menu.top, bounds.bottom);
    // Exercise the actual dialog template off the modal path so we can inspect
    // the dirty rectangle before the dialog manager dispatches WM_PAINT.
    auto dialog = CreateDialogParamW(app.instance, MAKEINTRESOURCEW(ACCESS_DIALOG), home, accessProc, 0);
    assert(dialog && panel::get(dialog) && !app.editing);
    auto trust = GetDlgItem(dialog, TRUST_LIST);
    assert(SetWindowSubclass(trust, RedrawProbe::count, 451, DWORD_PTR(&events)));
    ShowWindow(dialog, SW_SHOWNOACTIVATE);
    RedrawWindow(dialog, nullptr, nullptr, RDW_UPDATENOW | RDW_ALLCHILDREN);
    events = {};
    SendDlgItemMessageW(dialog, UNATTENDED, BM_CLICK, 0, 0);
    auto dirty = changed(dialog);
    RECT form{};
    GetClientRect(dialog, &form);
    printf("Dialog probe: click invalidates %ld of %ld rows, trust list resets=%d\n",
           dirty.bottom - dirty.top, form.bottom, events.resets);
    checkDialogPixels(dialog);
    assert(RemoveWindowSubclass(trust, RedrawProbe::count, 451));
    DestroyWindow(dialog);
    app.draft.reset();
    checkRefreshingWeb();
    assert(!events.resets && dirty.bottom - dirty.top < form.bottom);
    assert(!moved && !redundant && !refreshed && !labels);
    assert(IsRectEmpty(&first) ||
           (first.left >= px(app.metrics.x) - 1 && first.top >= px(app.metrics.grid) - 1));
    assert(IsRectEmpty(&repeat) && IsRectEmpty(&heartbeat));
    assert(focus.bottom - focus.top <= px(48));
    assert(menu.bottom - menu.top < bounds.bottom);
    puts("PASS Windows tab, heartbeat, focus and menu hover leave unrelated controls intact");
}
