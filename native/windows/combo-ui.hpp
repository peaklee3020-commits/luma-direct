#pragma once
// Use the original COMBOBOX, Edit and ComboLBox handles. The system still
// owns focus, IME composition, selection, accessibility, popup placement,
// type-to-select, mouse capture and keyboard navigation.
namespace choice {
constexpr UINT_PTR key = 1;
constexpr DWORD styles = CBS_OWNERDRAWFIXED | CBS_HASSTRINGS;
struct State {
    HWND box{}, edit{}, list{};
    unsigned scale = 96;
    bool hover = false, expanded = false, highContrast = false;
    int current = CB_ERR, hot = LB_ERR;
    int px(int v) const { return MulDiv(v, int(scale), 96); }
    int id() const { return GetDlgCtrlID(box); }
    bool secondary() const {
        return id() == Method || id() == Addresses || id() == WEB_LIST || id() == WEB_SITES ||
               id() == SHARE_NETWORK || id() == TRUST_LIST || id() == PROFILE || id() == CODEC ||
               id() == LINK_MODE;
    }
    bool focus() const {
        auto w = GetFocus();
        return expanded || w == box || (w && w == edit);
    }
    COLORREF fill() const {
        if (highContrast)
            return GetSysColor(COLOR_WINDOW);
        if (!IsWindowEnabled(box))
            return cloud;
        if (focus())
            return paper;
        return secondary() ? (hover ? line : cloud) : paper;
    }
};
static LRESULT CALLBACK procedure(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
static State* state(HWND w) {
    DWORD_PTR value = 0;
    if (w)
        GetWindowSubclass(w, procedure, key, &value);
    return reinterpret_cast<State*>(value);
}
static COLORREF blend(COLORREF a, COLORREF b, double t) {
    t = std::clamp(t, 0., 1.);
    auto mix = [&](int x, int y) { return int(x + (y - x) * t + .5); };
    return RGB(mix(GetRValue(a), GetRValue(b)), mix(GetGValue(a), GetGValue(b)),
               mix(GetBValue(a), GetBValue(b)));
}
// Smooth only the corners and the two tiny glyphs. The broad flat areas
// use ordinary GDI fills, so this adds no graphics or font dependency.
static void rounded(HDC dc, RECT r, int radius, COLORREF outside, COLORREF inside, COLORREF stroke,
                    int border) {
    int w = r.right - r.left, h = r.bottom - r.top;
    radius = std::min({radius, w / 2, h / 2});
    if (radius < 1)
        return;
    colorBox(dc, r, stroke);
    RECT inner = r;
    InflateRect(&inner, -border, -border);
    colorBox(dc, inner, inside);
    for (int y = 0; y < radius; ++y)
        for (int x = 0; x < radius; ++x) {
            double dx = radius - x - .5, dy = radius - y - .5;
            double distance = radius - std::sqrt(dx * dx + dy * dy);
            auto color = blend(outside, stroke, distance + .5);
            if (distance > 0)
                color = blend(color, inside, distance + .5 - border);
            for (auto a : {r.left + x, r.right - 1 - x})
                for (auto b : {r.top + y, r.bottom - 1 - y})
                    SetPixelV(dc, a, b, color);
        }
}
static void symbol(HDC dc, int cx, int cy, int size, COLORREF fg, COLORREF bg, bool check, bool up = false) {
    const double r = std::max(1, size) / 2.;
    auto lineDistance = [](double x, double y, double a, double b, double c, double d) {
        auto dx = c - a, dy = d - b;
        auto t = std::clamp(((x - a) * dx + (y - b) * dy) / (dx * dx + dy * dy), 0., 1.);
        return std::hypot(x - a - t * dx, y - b - t * dy);
    };
    int range = int(r * 1.4 + 1);
    for (int row = -range; row <= range; ++row)
        for (int col = -range; col <= range; ++col) {
            double x = col / r, y = row / r * (up ? -1. : 1.);
            double distance =
                check
                    ? std::min(lineDistance(x, y, -1., 0., -.32, .64), lineDistance(x, y, -.32, .64, 1., -.7))
                    : std::min(lineDistance(x, y, -1., -.48, 0., .52), lineDistance(x, y, 0., .52, 1., -.48));
            double coverage = .5 + (.167 - distance) * r;
            if (coverage > 0)
                SetPixelV(dc, cx + col, cy + row, blend(bg, fg, coverage));
        }
}
#include "edit-ui.hpp"
static void fitEdit(const State& s) {
    if (!s.edit)
        return;
    RECT r{};
    GetClientRect(s.box, &r);
    if (r.right < s.px(60) || r.bottom < s.px(14))
        return;
    int height = entry::lineHeight(s.edit, r.bottom - s.px(8));
    SetWindowPos(s.edit, nullptr, s.px(38), (r.bottom - height + 1) / 2, r.right - s.px(74), height,
                 SWP_NOACTIVATE | SWP_NOZORDER);
}
static void drawField(const State& s, HDC dc, RECT r) {
    auto w = s.box;
    bool focused = s.focus(), enabled = IsWindowEnabled(w);
    auto bg = s.fill();
    COLORREF behind = s.id() == Peer ? background : s.secondary() ? paper : GetSysColor(COLOR_3DFACE);
    auto fg = enabled ? ink : faint;
    auto edge = focused ? RGB(59, 130, 246) : s.hover ? faint : s.secondary() ? bg : line;
    if (s.highContrast) {
        fg = GetSysColor(enabled ? COLOR_WINDOWTEXT : COLOR_GRAYTEXT);
        edge = GetSysColor(focused ? COLOR_HIGHLIGHT : COLOR_WINDOWTEXT);
    }
    if (s.edit && !s.highContrast) {
        colorBox(dc, r, behind);
        RECT frame = r;
        InflateRect(&frame, -s.px(3), -s.px(3));
        entry::render(dc, {s.edit, frame, s.scale, entry::Icon::Link, behind, s.hover}, enabled, focused);
    } else
        rounded(dc, r, s.px(8), behind, bg, edge, std::max(1, s.px(1)));
    if (!s.edit) {
        auto area = r;
        area.left += s.px(10);
        area.right -= s.px(28);
        auto label = rawText(w);
        auto font = (HFONT)SendMessageW(w, WM_GETFONT, 0, 0);
        if (s.id() == Addresses) {
            auto previous = SelectObject(dc, font);
            SIZE total{};
            GetTextExtentPoint32W(dc, label.c_str(), int(label.size()), &total);
            SelectObject(dc, previous);
            if (total.cx > area.right - area.left)
                label = label.substr(0, label.find(L" · "));
        }
        draw(dc, label, font, area, fg);
    }
    symbol(dc, r.right - s.px(s.edit ? 20 : 16), r.bottom / 2, s.px(8),
           enabled && focused && !s.highContrast ? accent : fg, bg, false, s.expanded);
}
static void field(const State& s, HDC target) {
    auto w = s.box;
    RECT r{};
    if (!target || !GetClientRect(w, &r) || r.right < 4 || r.bottom < 4)
        return;
    int saved = SaveDC(target);
    if (s.edit && !IsIconic(w)) {
        RECT edit{};
        GetWindowRect(s.edit, &edit);
        MapWindowPoints(nullptr, w, (LPPOINT)&edit, 2);
        ExcludeClipRect(target, edit.left, edit.top, edit.right, edit.bottom);
    }
    chrome::buffered(target, r, [&](HDC dc) { drawField(s, dc, r); });
    if (saved)
        RestoreDC(target, saved);
}
static void menuItem(DRAWITEMSTRUCT* b) {
    auto s = state(b->hwndItem);
    if (!s)
        return;
    if ((b->itemState & ODS_COMBOBOXEDIT) || b->itemID == UINT(-1)) {
        field(*s, b->hDC);
        return;
    }
    auto box = s->box;
    auto item = b->itemID;
    auto len = SendMessageW(box, CB_GETLBTEXTLEN, item, 0);
    if (len < 0 || len > 4096)
        return;
    wstring label(size_t(len) + 1, 0);
    SendMessageW(box, CB_GETLBTEXT, item, (LPARAM)label.data());
    label.resize(size_t(len));
    bool check = s->current == int(item);
    bool marked = (b->itemState & ODS_SELECTED) || int(item) == s->hot;
    chrome::buffered(b->hDC, b->rcItem, [&](HDC dc) {
        auto rect = b->rcItem;
        auto outer = s->highContrast ? GetSysColor(COLOR_WINDOW) : paper;
        COLORREF bg = check ? sky : marked ? cloud : paper, fg = check ? accent : ink;
        if (s->highContrast) {
            bg = GetSysColor(marked ? COLOR_HIGHLIGHT : COLOR_WINDOW);
            fg = GetSysColor(marked ? COLOR_HIGHLIGHTTEXT : COLOR_WINDOWTEXT);
        }
        colorBox(dc, rect, outer);
        InflateRect(&rect, -s->px(4), -s->px(2));
        if (bg != outer)
            rounded(dc, rect, s->px(6), outer, bg, bg, 0);
        if (check)
            symbol(dc, rect.right - s->px(14), (rect.top + rect.bottom) / 2, s->px(9), fg, bg, true);
        rect.left += s->px(9);
        rect.right -= s->px(26);
        draw(dc, label, (HFONT)SendMessageW(box, WM_GETFONT, 0, 0), rect, fg);
    });
}
static bool ownerDraw(UINT msg, LPARAM lp) {
    if (msg == WM_MEASUREITEM) {
        auto item = reinterpret_cast<MEASUREITEMSTRUCT*>(lp);
        if (item->CtlType != ODT_COMBOBOX)
            return false;
        item->itemHeight = px(35);
        return true;
    }
    if (msg == WM_DRAWITEM) {
        auto item = reinterpret_cast<DRAWITEMSTRUCT*>(lp);
        if (item->CtlType != ODT_COMBOBOX)
            return false;
        menuItem(item);
        return true;
    }
    return false;
}
static void repaint(const State& s) {
    // Hover and expansion only change the frame. The native edit owns its
    // text, caret, selection and IME and invalidates itself as those change.
    RedrawWindow(s.box, nullptr, nullptr, RDW_INVALIDATE | RDW_NOCHILDREN);
}
static void mouse(HWND w, State& s, UINT msg) {
    if (msg == WM_MOUSEMOVE && !s.hover) {
        TRACKMOUSEEVENT event{sizeof(event), TME_LEAVE, w, 0};
        if (TrackMouseEvent(&event)) {
            s.hover = true;
            repaint(s);
        }
    }
    if (msg == WM_MOUSELEAVE && s.hover) {
        s.hover = false;
        repaint(s);
    }
}
static LRESULT CALLBACK editor(HWND w, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR ref) {
    if (msg == WM_NCDESTROY)
        RemoveWindowSubclass(w, editor, id);
    if (auto s = state((HWND)ref)) {
        mouse(w, *s, msg);
        if (msg == WM_SETFOCUS || msg == WM_KILLFOCUS)
            repaint(*s);
    }
    return DefSubclassProc(w, msg, wp, lp);
}
static void outline(HWND list, const State& s) {
    auto dc = GetWindowDC(list);
    if (!dc)
        return;
    RECT r{};
    GetWindowRect(list, &r);
    OffsetRect(&r, -r.left, -r.top);
    auto pen = CreatePen(PS_SOLID, 1, s.highContrast ? GetSysColor(COLOR_WINDOWTEXT) : RGB(212, 212, 216));
    auto old = SelectObject(dc, pen), brush = SelectObject(dc, GetStockObject(NULL_BRUSH));
    int d = s.px(16);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, d, d);
    SelectObject(dc, brush);
    SelectObject(dc, old);
    DeleteObject(pen);
    ReleaseDC(list, dc);
}
static LRESULT CALLBACK popup(HWND w, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR ref) {
    if (msg == WM_NCDESTROY)
        RemoveWindowSubclass(w, popup, id);
    auto s = state((HWND)ref);
    if (!s)
        return DefSubclassProc(w, msg, wp, lp);
    if (s->edit && (msg == WM_PAINT || msg == WM_PRINTCLIENT || msg == WM_ERASEBKGND) &&
        SendMessageW(w, LB_GETCOUNT, 0, 0) == 0) {
        // An empty history has no WM_DRAWITEM. Paint its hint once in the
        // existing paint cycle instead of drawing over an erased native list.
        if (msg == WM_ERASEBKGND)
            return TRUE;
        RECT r{};
        GetClientRect(w, &r);
        PAINTSTRUCT ps{};
        auto dc = msg == WM_PAINT ? BeginPaint(w, &ps) : HDC(wp);
        chrome::buffered(dc, r, [&](HDC image) {
            colorBox(image, r, s->highContrast ? GetSysColor(COLOR_WINDOW) : paper);
            auto label = r;
            label.left += s->px(13);
            draw(image, L"暂无最近连接", (HFONT)SendMessageW(s->box, WM_GETFONT, 0, 0), label,
                 s->highContrast ? GetSysColor(COLOR_WINDOWTEXT) : muted);
        });
        if (msg == WM_PAINT) {
            EndPaint(w, &ps);
            outline(w, *s);
        }
        return 0;
    }
    if (msg == WM_ERASEBKGND) {
        // Each owner-drawn row publishes an opaque image. Erasing those rows
        // first exposes a blank menu between hover and WM_DRAWITEM.
        auto count = SendMessageW(w, LB_GETCOUNT, 0, 0);
        RECT tail{}, last{};
        if (count > 0 && GetClientRect(w, &tail) &&
            SendMessageW(w, LB_GETITEMRECT, count - 1, LPARAM(&last)) != LB_ERR) {
            tail.top = std::max(tail.top, last.bottom);
            if (!IsRectEmpty(&tail))
                colorBox(HDC(wp), tail, s->highContrast ? GetSysColor(COLOR_WINDOW) : paper);
            return TRUE;
        }
    }
    if (msg == WM_SHOWWINDOW) {
        s->expanded = bool(wp);
        s->hot = LB_ERR;
        repaint(*s);
    }
    if (msg == WM_MOUSEMOVE || msg == WM_MOUSELEAVE || msg == WM_MOUSEWHEEL || msg == WM_KEYDOWN) {
        int hot = LB_ERR;
        if (msg == WM_MOUSEMOVE) {
            auto pos = SendMessageW(w, LB_ITEMFROMPOINT, 0, lp);
            if (!HIWORD(pos))
                hot = LOWORD(pos);
        }
        if (hot != s->hot) {
            if (s->hot == LB_ERR) {
                TRACKMOUSEEVENT event{sizeof(event), TME_LEAVE, w, 0};
                TrackMouseEvent(&event);
            }
            // The popup owns capture. An out-of-bounds move can leave the
            // list entirely; remove only the old highlight in that case.
            auto old = std::exchange(s->hot, hot);
            for (auto row : {old, hot}) {
                RECT item{};
                if (row != LB_ERR && SendMessageW(w, LB_GETITEMRECT, row, LPARAM(&item)) != LB_ERR)
                    InvalidateRect(w, &item, FALSE);
            }
        }
    }
    auto result = DefSubclassProc(w, msg, wp, lp);
    s = state((HWND)ref);
    if (!s)
        return result;
    if (msg == WM_SIZE && LOWORD(lp) && HIWORD(lp)) {
        RECT r{};
        GetWindowRect(w, &r);
        int d = s->px(16);
        auto region = CreateRoundRectRgn(0, 0, r.right - r.left + 1, r.bottom - r.top + 1, d, d);
        if (region && !SetWindowRgn(w, region, TRUE))
            DeleteObject(region);
    }
    if (msg == WM_NCPAINT || msg == WM_PAINT)
        outline(w, *s);
    return result;
}
static void size(HWND w, unsigned scale) {
    auto s = state(w);
    if (!s)
        return;
    s->scale = scale;
    int height = s->px(s->id() == Peer ? 44 : 31);
    int content = height - 6;
    SendMessageW(w, CB_SETITEMHEIGHT, 0, s->px(36));
    SendMessageW(w, CB_SETITEMHEIGHT, WPARAM(-1), content);
    RECT r{};
    GetClientRect(w, &r);
    if (std::abs(int(r.bottom) - height) <= s->px(10) && r.bottom != height)
        SendMessageW(w, CB_SETITEMHEIGHT, WPARAM(-1), content + height - r.bottom);
    if (s->id() == Addresses || s->id() == TRUST_LIST)
        SendMessageW(w, CB_SETDROPPEDWIDTH, s->px(s->id() == Addresses ? 328 : 540), 0);
    fitEdit(*s);
}
static LRESULT CALLBACK procedure(HWND w, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR ref) {
    auto& s = *reinterpret_cast<State*>(ref);
    mouse(w, s, msg);
    switch (msg) {
    case WM_NCDESTROY:
        RemoveWindowSubclass(w, procedure, id);
        delete &s;
        return DefSubclassProc(w, msg, wp, lp);
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        auto dc = BeginPaint(w, &ps);
        field(s, dc);
        EndPaint(w, &ps);
        return 0;
    }
    case WM_PRINTCLIENT:
        field(s, (HDC)wp);
        return 0;
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC: {
        auto dc = (HDC)wp;
        auto bg = s.fill();
        auto fg = s.highContrast ? GetSysColor(COLOR_WINDOWTEXT) : IsWindowEnabled(w) ? ink : faint;
        SetTextColor(dc, fg);
        SetBkColor(dc, bg);
        SetDCBrushColor(dc, bg);
        return (LRESULT)GetStockObject(DC_BRUSH);
    }
    case WM_SETCURSOR:
        if (IsWindowEnabled(w) && HWND(wp) != s.edit) {
            SetCursor(LoadCursorW(nullptr, IDC_HAND));
            return TRUE;
        }
        break;
    case WM_LBUTTONDOWN:
        if (s.edit) {
            COMBOBOXINFO ci{};
            ci.cbSize = sizeof(ci);
            if (GET_X_LPARAM(lp) < s.px(38)) {
                SetFocus(s.edit);
                return 0;
            }
            if (GetComboBoxInfo(w, &ci) && GET_X_LPARAM(lp) >= ci.rcButton.right - s.px(35))
                lp = MAKELPARAM((ci.rcButton.left + ci.rcButton.right) / 2,
                                (ci.rcButton.top + ci.rcButton.bottom) / 2);
        }
        break;
    }
    auto result = DefSubclassProc(w, msg, wp, lp);
    if (!state(w))
        return result;
    switch (msg) {
    case WM_SIZE:
    case WM_SETFONT:
    case CB_SETITEMHEIGHT:
        fitEdit(s);
        break;
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
    case WM_ENABLE:
    case WM_LBUTTONUP:
    case WM_LBUTTONDOWN:
    case WM_KEYDOWN:
    case WM_MOUSEWHEEL:
    case CB_SETCURSEL:
    case CB_RESETCONTENT:
    case CB_SHOWDROPDOWN:
        repaint(s);
        if (msg == WM_ENABLE && s.edit)
            InvalidateRect(s.edit, nullptr, FALSE);
        break;
    }
    return result;
}
static void attach(HWND box, unsigned dpi) {
    COMBOBOXINFO ci{};
    ci.cbSize = sizeof(ci);
    if (!GetComboBoxInfo(box, &ci))
        return;
    auto s = new State;
    s->box = box;
    s->list = ci.hwndList;
    if ((GetWindowLongPtrW(box, GWL_STYLE) & 3) == CBS_DROPDOWN)
        s->edit = ci.hwndItem;
    HIGHCONTRASTW hc{};
    hc.cbSize = sizeof(hc);
    if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0))
        s->highContrast = hc.dwFlags & HCF_HIGHCONTRASTON;
    if (!SetWindowSubclass(box, procedure, key, (DWORD_PTR)s)) {
        delete s;
        return;
    }
    if (s->edit) {
        SetWindowSubclass(s->edit, editor, key, (DWORD_PTR)box);
        auto style = GetWindowLongPtrW(s->edit, GWL_STYLE);
        auto exStyle = GetWindowLongPtrW(s->edit, GWL_EXSTYLE);
        SetWindowLongPtrW(s->edit, GWL_STYLE, style & ~WS_BORDER);
        SetWindowLongPtrW(s->edit, GWL_EXSTYLE, exStyle & ~WS_EX_CLIENTEDGE);
        SendMessageW(s->edit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, 0);
    }
    if (s->list)
        SetWindowSubclass(s->list, popup, key, (DWORD_PTR)box);
    size(box, dpi);
}
static void notify(UINT code, HWND w) {
    if (code != CBN_DROPDOWN && code != CBN_CLOSEUP)
        return;
    if (auto s = state(w)) {
        s->expanded = code == CBN_DROPDOWN;
        s->current = int(SendMessageW(w, CB_GETCURSEL, 0, 0));
        s->hot = LB_ERR;
        repaint(*s);
    }
}
} // namespace choice
