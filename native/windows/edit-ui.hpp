#pragma once
// Border and decoration around real Edit controls. Typing, passwords, IME,
// text selection and assistive technology are handled by Windows.
namespace entry {
enum class Icon { None, Link, Lock, Search };
constexpr COLORREF ring = RGB(59, 130, 246), halo = RGB(219, 234, 254), hover = RGB(161, 161, 170);
struct Style {
    HWND window{};
    RECT bounds{};
    unsigned scale = 96;
    Icon icon = Icon::None;
    COLORREF behind = paper;
    bool hot = false, contrast = false;
    void updateColors() {
        HIGHCONTRASTW hc{};
        hc.cbSize = sizeof(hc);
        contrast = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0) &&
                   (hc.dwFlags & HCF_HIGHCONTRASTON);
    }
    int dip(int n) const { return MulDiv(n, scale, 96); }
    int left() const { return dip(icon == Icon::None ? 12 : 35); }
    RECT haloBounds() const {
        auto r = bounds;
        InflateRect(&r, dip(3), dip(3));
        return r;
    }
    void redraw() const {
        auto area = haloBounds();
        InvalidateRect(GetParent(window), &area, FALSE);
    }
    void over(bool flag) {
        if (flag != hot) {
            hot = flag;
            redraw();
        }
    }
};
static LRESULT CALLBACK edit(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
static Style* style(HWND w) {
    DWORD_PTR p = 0;
    if (w)
        GetWindowSubclass(w, edit, key, &p);
    return reinterpret_cast<Style*>(p);
}
// Small antialiased monochrome link, lock and search symbols in the same
// coordinates at 100%, 125% and Retina-class screen densities.
static void icon(HDC dc, Icon shape, int x, int y, int size, COLORREF color, COLORREF fill) {
    auto line = [](double x, double y, double u, double v, double a, double b) {
        double dx = a - u, dy = b - v;
        auto t = std::clamp(((x - u) * dx + (y - v) * dy) / (dx * dx + dy * dy), 0., 1.);
        return std::hypot(x - u - t * dx, y - v - t * dy);
    };
    double scale = size / 16.;
    for (int j = 0; j < size; ++j)
        for (int i = 0; i < size; ++i) {
            double u = (i + .5) / scale, v = (j + .5) / scale, d = 20;
            if (shape == Icon::Search) {
                d = std::min(std::abs(std::hypot(u - 6.8, v - 6.8) - 5.1),
                             line(u, v, 10.6, 10.6, 14.6, 14.6));
            } else if (shape == Icon::Lock) {
                auto dx = std::abs(u - 8) - 4, dy = std::abs(v - 10.6) - 2.5;
                auto box =
                    std::hypot(std::max(0., dx), std::max(0., dy)) + std::min(0., std::max(dx, dy)) - 1.5;
                d = std::min(std::abs(box), line(u, v, 8, 10, 8, 11.4));
                if (v <= 4.8)
                    d = std::min(d, std::abs(std::hypot(u - 8, v - 4.8) - 3.25));
                else if (v < 7.)
                    d = std::min(d, std::abs(std::abs(u - 8) - 3.25));
            } else if (shape == Icon::Link) {
                auto q = std::abs(u - 8);
                d = line(u, v, 5.5, 8, 10.5, 8);
                if (q >= 3.4)
                    d = std::min(d, std::abs(std::hypot(q - 3.4, v - 8) - 3.5));
                else if (q >= 1.25)
                    d = std::min(d, std::abs(std::abs(v - 8) - 3.5));
            }
            double a = .5 + (.72 - d) * scale;
            if (a > 0)
                SetPixelV(dc, x + i, y + j, blend(fill, color, a));
        }
}
static void render(HDC dc, const Style& s, bool enabled, bool focus) {
    int radius = s.dip(9);
    auto bg = enabled ? paper : cloud;
    auto outline = !enabled ? line : focus ? ring : s.hot ? hover : RGB(218, 218, 224);
    if (s.contrast) {
        auto edge = GetSysColor(!enabled ? COLOR_GRAYTEXT : focus ? COLOR_HIGHLIGHT : COLOR_WINDOWTEXT);
        rounded(dc, s.bounds, radius, s.behind, GetSysColor(COLOR_WINDOW), edge, s.dip(focus ? 2 : 1));
        return;
    }
    if (focus && enabled)
        rounded(dc, s.haloBounds(), radius + s.dip(3), s.behind, halo, halo, 0);
    rounded(dc, s.bounds, radius, focus && enabled ? halo : s.behind, bg, outline, std::max(1, s.dip(1)));
    if (s.icon != Icon::None) {
        int dim = s.dip(16);
        icon(dc, s.icon, s.bounds.left + s.dip(11), (s.bounds.top + s.bounds.bottom - dim) / 2, dim,
             !enabled ? faint
             : focus  ? accent
                      : muted,
             bg);
    }
}
static void paint(HWND w, HDC dc) {
    if (auto s = style(w))
        render(dc, *s, IsWindowEnabled(w), GetFocus() == w);
}
static int lineHeight(HWND w, int maxHeight) {
    auto dc = GetDC(w);
    auto old = SelectObject(dc, (HFONT)SendMessageW(w, WM_GETFONT, 0, 0));
    TEXTMETRICW m{};
    GetTextMetricsW(dc, &m);
    SelectObject(dc, old);
    ReleaseDC(w, dc);
    return std::min(maxHeight, std::max(1, int(m.tmHeight) + 1));
}
static LRESULT CALLBACK host(HWND w, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR) {
    if (msg == WM_NCDESTROY)
        RemoveWindowSubclass(w, host, id);
    if ((msg == WM_CTLCOLORSTATIC || msg == WM_CTLCOLOREDIT) && style((HWND)lp)) {
        HDC dc = (HDC)wp;
        auto enabled = IsWindowEnabled((HWND)lp);
        if (style((HWND)lp)->contrast) {
            SetBkColor(dc, GetSysColor(COLOR_WINDOW));
            SetTextColor(dc, GetSysColor(enabled ? COLOR_WINDOWTEXT : COLOR_GRAYTEXT));
            return (LRESULT)GetSysColorBrush(COLOR_WINDOW);
        }
        auto fill = enabled ? paper : cloud;
        SetDCBrushColor(dc, fill);
        SetBkColor(dc, fill);
        SetTextColor(dc, enabled ? ink : muted);
        return (LRESULT)GetStockObject(DC_BRUSH);
    }
    if (msg == WM_LBUTTONDOWN || msg == WM_MOUSEMOVE || msg == WM_MOUSELEAVE) {
        POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        bool hit = false;
        for (int n : std::initializer_list<int>{Pin, DeviceSearch, NEW_PASSWORD, REPEAT_PASSWORD, PUNCH, RATE,
                                                WEB_NAME}) {
            auto s = style(GetDlgItem(w, n));
            if (!s)
                continue;
            bool inside = msg != WM_MOUSELEAVE && PtInRect(&s->bounds, p) && IsWindowEnabled(s->window);
            s->over(inside);
            if (!inside)
                continue;
            if (msg == WM_LBUTTONDOWN) {
                SetFocus(s->window);
                return 0;
            }
            hit = true;
        }
        if (hit) {
            TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, w, 0};
            TrackMouseEvent(&track);
            SetCursor(LoadCursorW(nullptr, IDC_IBEAM));
        }
    }
    return DefSubclassProc(w, msg, wp, lp);
}
static LRESULT CALLBACK edit(HWND w, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR ref) {
    auto s = reinterpret_cast<Style*>(ref);
    if (msg == WM_NCDESTROY) {
        RemoveWindowSubclass(w, edit, id);
        delete s;
        return DefSubclassProc(w, msg, wp, lp);
    }
    if (msg == WM_SETTINGCHANGE || msg == WM_SYSCOLORCHANGE) {
        s->updateColors();
        s->redraw();
    }
    if (msg == WM_MOUSEMOVE && !s->hot) {
        TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, w, 0};
        if (TrackMouseEvent(&track))
            s->over(true);
    } else if (msg == WM_MOUSELEAVE)
        s->over(false);
    else if (msg == WM_SETFOCUS || msg == WM_KILLFOCUS || msg == WM_ENABLE)
        s->redraw();
    return DefSubclassProc(w, msg, wp, lp);
}
static void place(HWND w, RECT bounds, unsigned scale, Icon marker, COLORREF behind) {
    auto s = style(w);
    if (!s) {
        auto owned = std::make_unique<Style>();
        owned->window = w;
        if (!SetWindowSubclass(w, edit, key, (DWORD_PTR)owned.get()))
            return;
        s = owned.release();
        s->updateColors();
        SetWindowSubclass(GetParent(w), host, key, 0);
        if (GetWindowLongPtrW(w, GWL_STYLE) & ES_PASSWORD)
            SendMessageW(w, EM_SETPASSWORDCHAR, L'•', 0);
        SendMessageW(w, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, 0);
    }
    s->bounds = bounds;
    s->scale = scale;
    s->behind = behind;
    s->icon = bounds.right - bounds.left >= s->dip(156) ? marker : Icon::None;
    int height = lineHeight(w, bounds.bottom - bounds.top - s->dip(5));
    int x = bounds.left + s->left();
    SetWindowPos(w, nullptr, x, (bounds.top + bounds.bottom - height + 1) / 2, bounds.right - x - s->dip(11),
                 height, SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
}
} // namespace entry
