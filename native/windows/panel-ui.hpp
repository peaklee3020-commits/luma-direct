#pragma once
// The dialog manager still owns native edit, password, button, checkbox and
// combo behavior, tab order, screen-reader names and keyboard activation.
namespace panel {
constexpr wchar_t property[] = L"Luma.Direct.Form";
constexpr UINT resizeMessage = WM_APP + 30;
struct Form;
static Form* get(HWND w) {
    return reinterpret_cast<Form*>(GetPropW(w, property));
}
static bool input(int id) {
    return id == WEB_NAME || id == RATE || id == PUNCH || id == NEW_PASSWORD || id == REPEAT_PASSWORD;
}
static bool heading(int id) {
    return id == UPDATE_HEADING || id == WEB_TITLE || id == WEB_ADDRESS_TITLE || id == WEB_TLS_TITLE || id == VIDEO_TITLE ||
           id == INPUT_TITLE || id == LINK_TITLE || id == VERIFY_TITLE || id == NETWORK_TITLE ||
           id == TRUST_TITLE;
}
static bool note(int id) {
    return id == UPDATE_VERSION || (id >= WEB_NOTE && id <= WEB_FEEDBACK) || id == ACCESS_HINT || id == LOGIN_HINT ||
           id == PERSONAL_HINT || id == ENROLL_HINT || id == ACCESS_FOOTER || id == SHARE_HINT ||
           id == TRUST_WARNING || (id >= RATE_NOTE && id <= PUNCH_NOTE);
}
static LRESULT CALLBACK checkbox(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
// DialogBox runs its own message loop. Filter this application's tagged
// input on the individual controls as well as on the dialog procedure.
static LRESULT CALLBACK localOnly(HWND w, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR) {
    if (viewerInput::fromSharedDesktop(msg) && app.filterSharedInput(w, msg, wp, lp))
        return 0;
    if (viewerInput::sharedCommand(msg)) {
        // The popup list notifies its owning combo to close after selection.
        // This notification must not reach other controls or the dialog.
        COMBOBOXINFO info{};
        info.cbSize = sizeof(info);
        if (msg != WM_COMMAND || !app.sharedPanel || GetParent(w) != app.sharedPanel ||
            (GetDlgCtrlID(w) != PROFILE && GetDlgCtrlID(w) != CODEC) || !GetComboBoxInfo(w, &info) ||
            info.hwndList != HWND(lp))
            return 0;
    }
    if (sharedOrigin(ULONG_PTR(GetMessageExtraInfo())) &&
        (msg == BM_CLICK || msg == WM_COPY || msg == WM_CUT || msg == WM_PASTE || msg == WM_CLEAR ||
         msg == WM_CONTEXTMENU ||
         (GetParent(w) != app.sharedPanel &&
          (msg == WM_SETTEXT || msg == EM_REPLACESEL || msg == BM_SETCHECK))))
        return 0;
    if (msg == WM_NCDESTROY)
        RemoveWindowSubclass(w, localOnly, id);
    return DefSubclassProc(w, msg, wp, lp);
}
struct Form {
    struct Item {
        HWND w;
        int id;
        RECT bounds;
        bool menu;
    };
    HWND owner;
    unsigned baseDpi, scale;
    RECT base{};
    LOGFONTW original{};
    HFONT body{}, bold{}, caption{};
    HBRUSH footer = CreateSolidBrush(background);
    std::vector<Item> controls;
    bool contrast = false;
    int px(int n) const { return MulDiv(n, scale, 96); }
    explicit Form(HWND w) : owner(w), baseDpi(windowDpi(w)), scale(baseDpi) {
        GetClientRect(owner, &base);
        auto face = (HFONT)SendMessageW(w, WM_GETFONT, 0, 0);
        if (!GetObjectW(face, sizeof(original), &original))
            GetObjectW(app.regular, sizeof(original), &original);
        HIGHCONTRASTW hc{};
        hc.cbSize = sizeof(hc);
        if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0))
            contrast = hc.dwFlags & HCF_HIGHCONTRASTON;
        for (auto item = GetWindow(w, GW_CHILD); item; item = GetWindow(item, GW_HWNDNEXT)) {
            int id = GetDlgCtrlID(item);
            RECT r{};
            GetWindowRect(item, &r);
            MapWindowPoints(nullptr, w, (LPPOINT)&r, 2);
            wchar_t cls[32]{};
            GetClassNameW(item, cls, 32);
            bool menu = !_wcsicmp(cls, L"ComboBox");
            if (menu)
                choice::attach(item, baseDpi);
            if (!_wcsicmp(cls, L"Button")) {
                if ((GetWindowLongPtrW(item, GWL_STYLE) & BS_TYPEMASK) == BS_AUTOCHECKBOX && !contrast)
                    SetWindowSubclass(item, checkbox, 1, 0);
                SetWindowSubclass(item, hoverButton, 1, 0);
            }
            SetWindowSubclass(item, localOnly, 1, 0);
            if (menu) {
                COMBOBOXINFO info{};
                info.cbSize = sizeof(info);
                if (GetComboBoxInfo(item, &info) && info.hwndList)
                    SetWindowSubclass(info.hwndList, localOnly, 1, 0);
            }
            controls.push_back({item, id, r, menu});
        }
    }
    ~Form() {
        if (footer)
            DeleteObject(footer);
        for (auto font : {body, bold, caption})
            if (font)
                DeleteObject(font);
    }
    // Store the original dialog units once. Recompute from that baseline
    // on each monitor change, instead of rounding the previous layout again.
    void fit(unsigned requested, RECT work) {
        RECT window{}, area{};
        GetWindowRect(owner, &window);
        GetClientRect(owner, &area);
        int frameX = window.right - window.left - area.right,
            frameY = window.bottom - window.top - area.bottom;
        int spare = 16;
        int maxX = MulDiv(work.right - work.left - frameX - spare, int(baseDpi), base.right);
        int maxY = MulDiv(work.bottom - work.top - frameY - spare, int(baseDpi), base.bottom);
        scale = std::max(64, std::min({int(requested), maxX, maxY}));
        auto units = [&](int x) { return MulDiv(x, scale, baseDpi); };
        int width = units(base.right) + frameX, height = units(base.bottom) + frameY;
        int x = std::clamp(int(window.left + (window.right - window.left - width) / 2), int(work.left),
                           std::max(int(work.left), int(work.right - width)));
        int y = std::clamp(int(window.top + (window.bottom - window.top - height) / 2), int(work.top),
                           std::max(int(work.top), int(work.bottom - height)));
        SetWindowPos(owner, nullptr, x, y, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
        auto log = original;
        HFONT old[] = {body, bold, caption};
        log.lfHeight = -std::max(11, px(13));
        log.lfQuality = CLEARTYPE_QUALITY;
        body = CreateFontIndirectW(&log);
        log.lfHeight = -std::max(10, px(12));
        caption = CreateFontIndirectW(&log);
        log.lfHeight = -std::max(12, px(15));
        log.lfWeight = FW_SEMIBOLD;
        bold = CreateFontIndirectW(&log);
        for (auto [w, id, r, menu] : controls) {
            auto face = heading(id) ? bold : note(id) ? caption : body;
            SendMessageW(w, WM_SETFONT, (WPARAM)face, FALSE);
            int top = units(r.top), height = menu ? px(264) : units(r.bottom) - top;
            if (input(id)) {
                auto marker = (id == RATE || id == WEB_NAME) ? choice::entry::Icon::None
                              : id == PUNCH                  ? choice::entry::Icon::Link
                                                             : choice::entry::Icon::Lock;
                int center = top + height / 2;
                RECT field{units(r.left) - px(10), center - px(35) / 2, units(r.right) + px(10),
                           center - px(35) / 2 + px(35)};
                choice::entry::place(w, field, scale, marker, paper);
                continue;
            }
            SetWindowPos(w, nullptr, units(r.left), top, units(r.right) - units(r.left), height,
                         SWP_NOACTIVATE | SWP_NOZORDER);
            if (menu) {
                choice::size(w, scale);
                if (id == SHARE_NETWORK || id == WEB_LIST || id == WEB_SITES)
                    SendMessageW(w, CB_SETDROPPEDWIDTH, px(417), 0);
                else if (id == PROFILE)
                    SendMessageW(w, CB_SETDROPPEDWIDTH, px(320), 0);
            }
        }
        for (auto f : old)
            if (f)
                DeleteObject(f);
        RedrawWindow(owner, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
    }
    void fit(unsigned requested) {
        MONITORINFO m{};
        m.cbSize = sizeof(m);
        if (GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &m))
            fit(requested, m.rcWork);
    }
    void paint(HDC dc) const {
        RECT bounds{};
        GetClientRect(owner, &bounds);
        colorBox(dc, bounds, background);
        if (GetDlgItem(owner, UPDATE_HEADING)) {
            bounds.bottom = MulDiv(bounds.bottom, 112, 154);
            colorBox(dc, bounds, paper);
            return;
        }
        for (RECT r : {RECT{11, 8, 240, 233}, RECT{251, 8, 481, 133}, RECT{251, 141, 481, 233}}) {
            r = {MulDiv(r.left, bounds.right, 492), MulDiv(r.top, bounds.bottom, 268),
                 MulDiv(r.right, bounds.right, 492), MulDiv(r.bottom, bounds.bottom, 268)};
            choice::rounded(dc, r, px(11), background, paper, line, std::max(1, px(1)));
        }
        for (auto& c : controls)
            if (input(c.id))
                choice::entry::paint(c.w, dc);
    }
    void button(DRAWITEMSTRUCT* d) const {
        bool web = (d->CtlID >= WEB_CREATE && d->CtlID <= WEB_RENEW) || d->CtlID == WEB_COPY_ONLY;
        bool danger = d->CtlID == REMOVE_DEVICE || d->CtlID == WEB_REMOVE;
        bool primary = d->CtlID == IDOK || d->CtlID == WEB_CREATE || d->CtlID == WEB_COPY;
        auto behind = web || danger ? paper : background;
        auto bg = danger ? RGB(254, 242, 242) : primary ? ink : web ? cloud : paper;
        auto fg = danger ? red : primary ? paper : ink;
        DWORD_PTR hover = 0;
        GetWindowSubclass(d->hwndItem, hoverButton, 1, &hover);
        if (d->itemState & ODS_DISABLED)
            bg = primary ? line : bg, fg = faint;
        else if (d->itemState & ODS_SELECTED)
            bg = primary ? RGB(63, 63, 70) : danger ? RGB(254, 226, 226) : RGB(212, 212, 216);
        else if (hover)
            bg = primary ? RGB(63, 63, 70) : line;
        bool focus = (d->itemState & (ODS_FOCUS | ODS_NOFOCUSRECT)) == ODS_FOCUS;
        auto edge = focus ? accent : d->CtlID == IDCANCEL ? line : bg;
        chrome::buffered(d->hDC, d->rcItem, [&](HDC dc) {
            choice::rounded(dc, d->rcItem, px(8), behind, bg, edge, px(focus ? 2 : 1));
            auto face = (HFONT)SendMessageW(d->hwndItem, WM_GETFONT, 0, 0);
            draw(dc, rawText(d->hwndItem), face, d->rcItem, fg, DT_CENTER);
        });
    }
    void check(HWND w, HDC dc) const {
        RECT r{};
        GetClientRect(w, &r);
        auto enabled = IsWindowEnabled(w);
        bool selected = Button_GetCheck(w) == BST_CHECKED;
        bool pressed = SendMessageW(w, BM_GETSTATE, 0, 0) & BST_PUSHED;
        bool focus = GetFocus() == w;
        DWORD_PTR hover = 0;
        GetWindowSubclass(w, hoverButton, 1, &hover);
        auto textColor = enabled ? ink : faint;
        auto fill = !enabled   ? cloud
                    : selected ? (pressed ? muted : ink)
                               : (hover || pressed ? cloud : paper);
        auto edge = !enabled ? line : selected ? fill : hover ? muted : faint;
        colorBox(dc, r, paper);
        int cy = r.bottom / 2, cx = px(10);
        auto square = [&](int half) {
            return RECT{cx - px(half), cy - px(half), cx + px(half), cy + px(half)};
        };
        if (focus)
            choice::rounded(dc, square(10), px(6), paper, paper, RGB(59, 130, 246), std::max(1, px(1)));
        choice::rounded(dc, square(7), px(4), paper, fill, edge, std::max(1, px(1)));
        if (selected)
            choice::symbol(dc, cx, cy, px(8), enabled ? paper : faint, fill, true);
        r.left += px(25);
        draw(dc, rawText(w), (HFONT)SendMessageW(w, WM_GETFONT, 0, 0), r, textColor);
    }
};
static LRESULT CALLBACK checkbox(HWND w, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR) {
    if (msg == WM_NCDESTROY)
        RemoveWindowSubclass(w, checkbox, id);
    auto frame = get(GetParent(w));
    if (frame && msg == WM_PAINT) {
        PAINTSTRUCT p{};
        auto dc = BeginPaint(w, &p);
        chrome::buffered(dc, p.rcPaint, [&](HDC image) { frame->check(w, image); });
        EndPaint(w, &p);
        return 0;
    }
    if (frame && msg == WM_PRINTCLIENT) {
        frame->check(w, (HDC)wp);
        return 0;
    }
    if (frame && msg == WM_ERASEBKGND)
        return 1;
    auto result = DefSubclassProc(w, msg, wp, lp);
    switch (msg) {
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
    case WM_UPDATEUISTATE:
    case WM_ENABLE:
    case BM_SETSTATE:
    case BM_SETCHECK:
    case WM_LBUTTONUP:
    case WM_KEYUP:
        if (IsWindow(w))
            InvalidateRect(w, nullptr, FALSE);
        break;
    }
    return result;
}
static INT_PTR message(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    if (viewerInput::fromSharedDesktop(msg) || viewerInput::sharedCommand(msg))
        return TRUE;
    if (choice::ownerDraw(msg, lp))
        return TRUE;
    if (msg == WM_INITDIALOG) {
        if (app.editing)
            app.activeSettings = w;
        auto frame = std::make_unique<Form>(w);
        if (SetPropW(w, property, frame.get()))
            frame.release()->fit(windowDpi(w));
        return FALSE;
    }
    if (msg == WM_NCDESTROY && w == app.activeSettings)
        app.activeSettings = nullptr;
    auto frame = get(w);
    if (!frame)
        return FALSE;
    switch (msg) {
    case WM_DPICHANGED:
        PostMessageW(w, resizeMessage, HIWORD(wp), 0);
        break;
    case resizeMessage:
        frame->fit(windowDpi(w));
        return TRUE;
    case WM_NCDESTROY:
        RemovePropW(w, property);
        delete frame;
        break;
    case WM_ERASEBKGND:
        return TRUE;
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        auto dc = BeginPaint(w, &ps);
        chrome::buffered(dc, ps.rcPaint, [&](HDC image) { frame->paint(image); });
        EndPaint(w, &ps);
        return TRUE;
    }
    case WM_PRINTCLIENT:
        frame->paint((HDC)wp);
        return TRUE;
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN:
    case WM_CTLCOLOREDIT: {
        auto item = (HWND)lp;
        auto dc = (HDC)wp;
        int id = GetDlgCtrlID(item);
        auto bg = id == WEB_FEEDBACK || id == ACCESS_FOOTER || (input(id) && !IsWindowEnabled(item))
                      ? background
                      : paper;
        auto fg = !IsWindowEnabled(item)                       ? faint
                  : (id == TRUST_WARNING || id == WEB_WARNING) ? RGB(146, 64, 14)
                  : note(id)                                   ? muted
                                                               : ink;
        if (id == WEB_FEEDBACK && GetWindowLongPtrW(item, GWLP_USERDATA) != 0)
            fg = GetWindowLongPtrW(item, GWLP_USERDATA) > 0 ? green : red;
        SetTextColor(dc, fg);
        SetBkColor(dc, bg);
        if (bg == background && frame->footer)
            return (INT_PTR)frame->footer;
        SetDCBrushColor(dc, bg);
        return (INT_PTR)GetStockObject(DC_BRUSH);
    }
    case WM_DRAWITEM:
        if (auto d = (DRAWITEMSTRUCT*)lp; d->CtlType == ODT_BUTTON) {
            frame->button(d);
            return TRUE;
        }
        break;
    case WM_COMMAND:
        choice::notify(HIWORD(wp), (HWND)lp);
        break;
    }
    return FALSE;
}
} // namespace panel
