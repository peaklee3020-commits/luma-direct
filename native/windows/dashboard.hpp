#pragma once
// This dashboard remains visible and usable while either direction is live.
constexpr UINT browseId = 14;
constexpr DWORD homeStyle = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN;
constexpr int minWidth = 860, minHeight = 540;
constexpr COLORREF line = RGB(228, 228, 231), cloud = RGB(244, 244, 245), strip = RGB(239, 239, 241),
                   accent = RGB(29, 78, 216), sky = RGB(239, 246, 255), green = RGB(21, 128, 61),
                   faint = RGB(161, 161, 170), dock = RGB(24, 24, 27);
static UINT windowDpi(HWND window) {
    using GetDpi = UINT(WINAPI*)(HWND);
    static auto get =
        reinterpret_cast<GetDpi>(GetProcAddress(GetModuleHandleW(L"user32"), "GetDpiForWindow"));
    auto value = get ? get(window) : 0;
    return value ? value : UINT(dpi);
}
static void adjustFrame(RECT* r, DWORD style, UINT preferred) {
    using Adjust = BOOL(WINAPI*)(LPRECT, DWORD, BOOL, DWORD, UINT);
    static auto adjust =
        reinterpret_cast<Adjust>(GetProcAddress(GetModuleHandleW(L"user32"), "AdjustWindowRectExForDpi"));
    if (!adjust || !adjust(r, style, FALSE, 0, preferred))
        AdjustWindowRect(r, style, FALSE);
}
#include "combo-ui.hpp"
static UINT homeDpi(HWND w, UINT preferred) {
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    if (!GetMonitorInfoW(MonitorFromWindow(w, MONITOR_DEFAULTTOPRIMARY), &info))
        return preferred;
    auto& area = info.rcWork;
    // On small displays leave enough room for the frame and taskbar.
    return std::max(72u, std::min({preferred, UINT((area.right - area.left) * 96 / (minWidth + 19)),
                                   UINT((area.bottom - area.top) * 96 / (minHeight + 46))}));
}
// Draw the small line icons in logical coordinates. No external font or
// icon-pack dependency, including on enterprise Windows installations.
enum Glyph {
    Monitor,
    Laptop,
    Folder,
    Shield,
    Sliders,
    Network,
    Reload,
    Duplicate,
    Search,
    List,
    Left,
    Right
};
static void glyph(HDC dc, Glyph g, int x, int y, int size, COLORREF c) {
    auto X = [&](int k) { return px(x) + MulDiv(px(size), k, 24); };
    auto Y = [&](int k) { return px(y) + MulDiv(px(size), k, 24); };
    auto pen = CreatePen(PS_SOLID, std::max(1, px(size / 13)), c);
    auto op = SelectObject(dc, pen), ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
    auto segment = [&](int a, int b, int e, int f) {
        MoveToEx(dc, X(a), Y(b), nullptr);
        LineTo(dc, X(e), Y(f));
    };
    auto box = [&](int a, int b, int e, int f) { RoundRect(dc, X(a), Y(b), X(e), Y(f), px(4), px(4)); };
    switch (g) {
    case Monitor:
    case Laptop:
        box(2, 4, 22, 18);
        if (g == Laptop)
            segment(0, 19, 24, 19);
        else {
            segment(12, 17, 12, 21);
            segment(6, 21, 18, 21);
        }
        break;
    case Folder:
        box(2, 7, 22, 20);
        segment(2, 10, 2, 4);
        segment(2, 4, 9, 4);
        segment(9, 4, 12, 7);
        break;
    case Shield:
        segment(12, 2, 4, 5);
        segment(4, 5, 4, 14);
        segment(4, 14, 12, 22);
        segment(12, 22, 20, 14);
        segment(20, 14, 20, 5);
        segment(20, 5, 12, 2);
        segment(8, 11, 11, 14);
        segment(11, 14, 16, 9);
        break;
    case Sliders:
        for (int j : {5, 12, 19}) {
            int at = j == 12 ? 7 : 16;
            segment(2, j, at - 2, j);
            segment(at + 2, j, 23, j);
            Ellipse(dc, X(at - 2), Y(j - 2), X(at + 3), Y(j + 3));
        }
        break;
    case Network:
        Ellipse(dc, X(2), Y(2), X(22), Y(22));
        Ellipse(dc, X(7), Y(2), X(17), Y(22));
        segment(3, 9, 21, 9);
        segment(3, 15, 21, 15);
        break;
    case Reload:
        Arc(dc, X(3), Y(3), X(21), Y(21), X(21), Y(7), X(21), Y(13));
        segment(21, 2, 21, 8);
        segment(21, 8, 15, 8);
        break;
    case Duplicate:
        box(3, 8, 16, 22);
        segment(8, 6, 8, 2);
        segment(8, 2, 21, 2);
        segment(21, 2, 21, 16);
        segment(21, 16, 18, 16);
        break;
    case Search:
        Ellipse(dc, X(2), Y(2), X(17), Y(17));
        segment(15, 15, 22, 22);
        break;
    case List:
        for (int j : {5, 12, 19}) {
            segment(2, j, 5, j);
            segment(8, j, 22, j);
        }
        break;
    case Left:
    case Right: {
        int a = g == Left ? 16 : 8;
        segment(a, 4, 24 - a, 12);
        segment(24 - a, 12, a, 20);
        break;
    }
    }
    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(pen);
}
static LRESULT CALLBACK hoverButton(HWND w, UINT m, WPARAM p, LPARAM l, UINT_PTR key, DWORD_PTR ref) {
    if (m == WM_ERASEBKGND && (GetWindowLongPtrW(w, GWL_STYLE) & BS_TYPEMASK) == BS_OWNERDRAW)
        return 1;
    if (m == WM_MOUSEMOVE && !ref) {
        TRACKMOUSEEVENT event{sizeof(event), TME_LEAVE, w, 0};
        if (TrackMouseEvent(&event)) {
            SetWindowSubclass(w, hoverButton, key, 1);
            InvalidateRect(w, nullptr, FALSE);
        }
    } else if (m == WM_MOUSELEAVE) {
        SetWindowSubclass(w, hoverButton, key, 0);
        InvalidateRect(w, nullptr, FALSE);
    } else if (m == WM_SETCURSOR && IsWindowEnabled(w)) {
        SetCursor(LoadCursorW(nullptr, IDC_HAND));
        return TRUE;
    } else if (m == WM_NCDESTROY)
        RemoveWindowSubclass(w, hoverButton, key);
    return DefSubclassProc(w, m, p, l);
}
void App::setScale(unsigned scale) {
    if (title && int(scale) == dpi)
        return;
    dpi = int(scale);
    HFONT previous[] = {title, heading, regular, small, mono, digits, action, sub, badge};
    title = font(24, FW_BOLD);
    heading = font(18, FW_BOLD);
    regular = font(14);
    small = font(13);
    mono = font(16, FW_NORMAL, L"Consolas");
    digits = font(21, FW_BOLD, L"Consolas");
    action = font(15, FW_BOLD);
    sub = font(12);
    badge = font(11, FW_BOLD, L"Consolas");
    if (control(Peer)) {
        for (int id :
             {ViewOnly, AnnounceLan, Request, DeviceSearch, AutoDiscover, Method, Addresses, Peer, Pin}) {
            auto target = control(id);
            auto face = id == Pin || id == Peer ? regular : id == Addresses ? sub : small;
            SendMessageW(target, WM_SETFONT, (WPARAM)face, FALSE);
        }
        for (int id : {Method, Addresses, Peer})
            choice::size(control(id), scale);
    }
    for (auto f : previous)
        if (f)
            DeleteObject(f);
}
void App::create() {
    // Create at zero size. layoutHome positions all controls before first paint.
    auto combo = [&](int id, DWORD flags, HFONT face) {
        auto w = make(home, L"COMBOBOX", L"", flags | WS_VSCROLL | choice::styles, 0, 0, 0, 240, id, face);
        choice::attach(w, dpi);
        return w;
    };
    auto check = [&](int id, const wchar_t* label, bool value) {
        auto w = make(home, L"BUTTON", label, BS_AUTOCHECKBOX, 0, 0, 0, 24, id, small);
        Button_SetCheck(w, value ? BST_CHECKED : BST_UNCHECKED);
    };
    auto push = [&](int id, const wchar_t* label) {
        make(home, L"BUTTON", label, BS_OWNERDRAW, 0, 0, 0, 0, id);
    };
    auto peer = combo(Peer, CBS_DROPDOWN | CBS_AUTOHSCROLL, regular);
    SendMessageW(peer, CB_LIMITTEXT, 128, 0);
    COMBOBOXINFO info{};
    info.cbSize = sizeof(info);
    if (GetComboBoxInfo(peer, &info))
        SendMessageW(info.hwndItem, EM_SETCUEBANNER, TRUE, (LPARAM)L"输入 IP 或选择设备");
    auto method = combo(Method, CBS_DROPDOWNLIST, small);
    for (auto item : {L"临时配对码", L"固定密码", L"信任设备"})
        SendMessageW(method, CB_ADDSTRING, 0, (LPARAM)item);
    SendMessageW(method, CB_SETCURSEL, 0, 0);
    auto code = make(home, L"EDIT", L"", ES_AUTOHSCROLL | ES_PASSWORD, 0, 0, 0, 0, Pin, regular);
    SendMessageW(code, EM_SETLIMITTEXT, 270, 0);
    SendMessageW(code, EM_SETCUEBANNER, TRUE, (LPARAM)L"8 位数字");
    check(Request, L"请求对方信任本机", false);
    push(Connect, L"直连");
    push(RestoreAuto, L"恢复自动选路");
    push(FindLan, L"完整列表");
    push(ShowViewer, L"返回桌面");
    for (int i = 0; i < int(ui::filters.size()); ++i)
        push(TabBase + i, wide(ui::filters[i]).c_str());
    auto edit = make(home, L"EDIT", L"", ES_AUTOHSCROLL, 0, 0, 0, 0, DeviceSearch, small);
    SendMessageW(edit, EM_SETLIMITTEXT, 128, 0);
    SendMessageW(edit, EM_SETCUEBANNER, FALSE, (LPARAM)L"搜索设备或 IP");
    for (unsigned i = 0; i < ui::maxTiles; ++i) {
        push(CopyBase + i, L"复制 IP");
        push(TileBase + i, L"选择");
    }
    push(DiscoverNow, L"查找局域网与 VPN");
    push(Browse, L"局域网与 VPN");
    browsing = getNumber(L"AutoDiscover", 1, 1);
    check(AutoDiscover, L"自动查找", browsing);
    push(PrevPage, L"上一页");
    push(NextPage, L"下一页");
    push(NavHome, L"设备主页");
    push(SoftwareUpdates, L"检查更新");
    push(Files, L"文件与剪贴板");
    push(WebAccess, L"浏览器访问");
    push(Access, L"访问管理");
    push(Prefs, L"性能与键鼠");
    push(Refresh, L"刷新本机地址");
    push(CopyIP, L"复制本机地址");
    combo(Addresses, CBS_DROPDOWNLIST, sub);
    push(CopyPIN, L"复制");
    check(ViewOnly, L"仅允许查看屏幕", getNumber(L"ViewOnly", 0, 1));
    check(AnnounceLan, L"局域网可见", getNumber(L"LAN", 1, 1));
    push(Host, L"开始共享");
    push(HostDetails, L"共享详情");
    push(ParkHome, L"最小化");
    EnableWindow(control(CopyPIN), FALSE);
    setScale(homeDpi(home, windowDpi(home)));
    vault = readVault();
    if (!vault) {
        message(L"无法解密本机凭据。无人值守已暂停，仍可使用配对码。", true);
        SetWindowTextW(control(Request), L"凭据不可用，无法保存");
        EnableWindow(control(Request), FALSE);
    }
    readHistory();
    refresh();
    SetTimer(home, addressId, 3000, nullptr);
    updateMode();
    syncHome();
    SetFocus(peer);
}
static std::vector<std::string> recentAddresses(const std::vector<wstring>& history) {
    std::vector<std::string> recent;
    for (const auto& address : history)
        recent.push_back(utf8(address));
    return recent;
}

static constexpr int onlineTab = TabBase + int(ui::Filter::Online);
static constexpr int tabStrip = 442;

void App::syncHome(bool layout) {
    if (!control(NavHome))
        return;
    if (browsing && !homeParked && !IsIconic(home)) {
        if (!finder) {
            finder = std::make_shared<LanPicker>();
            finder->watchKnown(vault.get());
            finder->watchRecent(recentAddresses(history));
            finder->refresh();
            SetTimer(home, browseId, 700, nullptr);
        }
    } else {
        KillTimer(home, browseId);
        finder.reset();
    }
    if (finder)
        finder->watchKnown(vault.get());
    chrome::label(control(Browse), finder ? L"停止查找" : L"局域网与 VPN");
    reloadDevices(layout);
}
void App::reloadDevices(bool layout) {
    if (!control(NavHome))
        return;
    const auto recent = recentAddresses(history);
    if (finder)
        finder->watchRecent(recent);
    static const std::vector<LanItem> empty;
    directory.setConnections(inbound.active() ? inbound.origin : "",
                             outbound.active() ? outbound.destination : "");
    directory.refresh(finder ? finder->rows : empty, recent, trustedPeers(vault));
    chrome::label(control(TabBase), L"全部设备 (" + to_wstring(directory.total()) + L")");
    chrome::label(control(onlineTab), L"在线 (" + to_wstring(directory.online()) + L")");
    if (layout)
        layoutHome();
    else
        layoutDevices();
}
void App::filterDevices(ui::Filter selected) {
    auto previous = directory.selected();
    directory.filter(selected, utf8(text(control(DeviceSearch))));
    if (previous != selected) {
        InvalidateRect(control(TabBase + int(previous)), nullptr, FALSE);
        InvalidateRect(control(TabBase + int(selected)), nullptr, FALSE);
    }
    layoutDevices();
}
void App::chooseDevice(const LanItem& target, bool direct) {
    if (outbound.link || target.ip.empty())
        return;
    auto peers = trustedPeers(vault);
    const auto address = endpointKey(target.ip);
    if (inbound.active() && ui::sessionEndpoint(inbound.origin) == address) {
        message(L"此设备已连接到本机。");
        return;
    }
    previewDevice.clear();
    bool trusted =
        std::any_of(peers.begin(), peers.end(), [&](auto& p) { return endpointKey(p) == address; });
    SetWindowTextW(control(Peer), wide(target.ip).c_str());
    SendMessageW(control(Method), CB_SETCURSEL,
                 trusted ? unsigned(LD_TRUSTED) : (method() == LD_TRUSTED ? unsigned(LD_PIN) : method()), 0);
    changeMethod();
    SetFocus(control(trusted ? Connect : Pin));
    layoutDevices();
    if (direct && trusted && method() == LD_TRUSTED && text(control(Peer)) == wide(target.ip))
        begin(false);
    else if (target.checking)
        message(L"正在检测共享服务。可以先填写连接凭据。");
    else if (target.checked && !target.online)
        message(L"共享服务暂未响应。仍可尝试直连，或请对方检查共享和网卡设置。");
    else if (options.tcpOnly())
        message(L"已选设备。本次将使用 TCP。");
    else
        message(trusted ? L"已匹配信任设备，点击“直连”即可验证凭据。"
                        : L"已选设备，请输入配对码或选择固定密码。");
}
bool App::deviceCommand(int id) {
    bool tab = id >= TabBase && id < TabBase + int(ui::filters.size());
    bool copy = id >= CopyBase && id < CopyBase + int(ui::maxTiles);
    bool tile = id >= TileBase && id < TileBase + int(ui::maxTiles);
    if (!tab && !copy && !tile && id != PrevPage && id != NextPage && id != Browse && id != AutoDiscover &&
        id != DiscoverNow && id != NavHome)
        return false;
    if (tab)
        filterDevices(ui::Filter(id - TabBase));
    else if (copy || tile) {
        unsigned slot = unsigned(id - (copy ? CopyBase : TileBase));
        if (auto row = directory.at(slot)) {
            auto choice = row->source;
            if (finder && finder->refresh()) {
                reloadDevices();
                // A heartbeat can move this row out of the selected page
                // or filter, never let the click land on its replacement.
                auto next = directory.find(choice.ip);
                if (!next || next->source.provider != choice.provider || next->source.label != choice.label) {
                    message(L"设备状态已变化，请重新选择。", true);
                    return true;
                }
                choice = next->source;
            }
            auto current = directory.find(choice.ip);
            if (tile && (outbound.link || !current || current->connected())) {
                message(L"已有连接，请先查看当前会话。");
            } else if (copy) {
                clipboard(home, wide(choice.ip));
                message(L"已复制设备地址");
            } else
                chooseDevice(choice, true);
        }
    } else if (id == PrevPage || id == NextPage) {
        directory.advance(id == NextPage ? 1 : -1);
        layoutDevices();
    } else {
        if (id == NavHome || id == DiscoverNow || (id == Browse && !browsing)) {
            SetWindowTextW(control(DeviceSearch), L"");
            filterDevices(ui::Filter::All);
            SetFocus(control(Peer));
        }
        if (id == NavHome)
            return true;
        if (id == AutoDiscover) {
            browsing = Button_GetCheck(control(AutoDiscover)) == BST_CHECKED;
            setNumber(L"AutoDiscover", browsing);
        } else
            browsing = id == DiscoverNow || !browsing;
        syncHome(false);
        if (browsing && (!finder || !finder->valid()))
            message(L"无法启动设备查找。可直接输入对方 IP。", true);
        else if (id == AutoDiscover)
            message(browsing ? L"已开启自动查找。每次打开设备主页将自动显示局域网与 VPN 设备。"
                             : L"已关闭自动查找。仍可手动查找或输入 IP。");
        else
            message(browsing ? L"仅收到共享服务应答的设备会标为在线，状态自动更新。"
                             : L"已停止查找。仍可从最近连接或已信任记录选择设备。");
    }
    return true;
}

void App::layoutHome() {
    if (!control(NavHome) || IsIconic(home))
        return;
    RECT r{};
    GetClientRect(home, &r);
    metrics = ui::Layout(std::max(minWidth, MulDiv(r.right, 96, dpi)),
                         std::max(minHeight, MulDiv(r.bottom, 96, dpi)));
    auto& d = metrics;
    int nw = d.navWidth, h = d.height, x = d.x, y = d.localTop(), dy = (d.header() - 108) / 2;
    bool viewing = bool(outbound.link);
    directory.capacity(d.capacity(), utf8(text(control(Peer))));
    auto place = [&](int id, int x, int y, int w, int h, bool show = true) {
        if (!show) {
            ShowWindow(control(id), SW_HIDE);
            return;
        }
        SetWindowPos(control(id), nullptr, px(x), px(y), px(w), px(h),
                     SWP_NOACTIVATE | SWP_NOZORDER | SWP_SHOWWINDOW);
    };
    int top = 67;
    int pitch = std::min(41, (d.localTop() - top - 4) / 5);
    for (int id : {NavHome, Files, WebAccess, Access, Prefs}) {
        place(id, 15, top, nw - 31, pitch - 4);
        top += pitch;
    }
    place(SoftwareUpdates, nw - 75, 20, 64, 25);
    place(Refresh, nw - 93, y + 10, 29, 29);
    place(CopyIP, nw - 62, y + 10, 29, 29);
    place(Addresses, 25, y + 48, nw - 51, 236);
    place(CopyPIN, nw - 69, y + 110, 44, 29, !inbound.live);
    place(ViewOnly, 29, y + 153, nw - 66, 23);
    place(AnnounceLan, 29, y + 185, nw - 66, 23);
    place(HostDetails, 29, y + 208, nw - 59, 24, sharing());
    place(Host, 29, y + 236, nw - 59, 39);
    int peerWidth = std::clamp(d.mainWidth - 358, 198, 285);
    place(RestoreAuto, x + 135, 25 + dy, 118, 29, options.network && !viewing);
    place(ParkHome, nw - 98, y + 109, 72, 29, inbound.active());
    place(Peer, d.right - peerWidth - 103, 27 + dy, peerWidth + 6, 254);
    place(Connect, d.right - 90, 30 + dy, 90, 38);
    place(Method, x + 12, d.header() + 15, 131, 136, !viewing);
    int cred = std::clamp(d.mainWidth - 463, 134, 344);
    if (viewing)
        ShowWindow(control(Pin), SW_HIDE);
    else
        choice::entry::place(control(Pin), rect(x + 154, d.header() + 13, cred, 35), dpi,
                             choice::entry::Icon::Lock, paper);
    place(Request, x + 171 + cred, d.header() + 18, 162, 25, !viewing);
    place(FindLan, d.right - 125, d.header() + 15, 109, 31, !viewing);
    place(ShowViewer, d.right - 125, d.header() + 15, 109, 31, outbound.active() && viewer);
    int offset = x + 4;
    for (unsigned i = 0; i < ui::filters.size(); ++i) {
        int width = !i ? 98 : i == unsigned(ui::Filter::Online) ? 84 : 63;
        place(TabBase + i, offset, d.grid - 49, width, 31);
        offset += width;
    }
    int query = std::min(d.mainWidth - tabStrip - 14, 224);
    choice::entry::place(control(DeviceSearch), rect(d.right - query, d.grid - 51, query, 35), dpi,
                         choice::entry::Icon::Search, background);
    place(Browse, x, h - 69, 142, 31);
    place(AutoDiscover, x + 155, h - 65, 130, 24);
    layoutDevices(true);
    InvalidateRect(home, nullptr, FALSE);
}

// Updating a filter/heartbeat must not reposition the edit, combo or sidebar
// windows. These can synchronously erase their pixels or dismiss an open menu.
void App::layoutDevices(bool resize) {
    if (!control(NavHome) || IsIconic(home))
        return;
    auto& d = metrics;
    const auto selected = previewDevice.empty() ? utf8(text(control(Peer))) : previewDevice;
    const bool empty = !directory.count(),
               filtered = directory.selected() != ui::Filter::All || directory.searching();
    const bool online = directory.selected() == ui::Filter::Online && !directory.searching();
    int area = std::min(305, d.height - d.grid - 86);
    auto place = [&](int id, int x, int y, int width, int height, bool visible) {
        auto window = control(id);
        const bool shown = GetWindowLongPtrW(window, GWL_STYLE) & WS_VISIBLE;
        if (!visible) {
            if (shown)
                ShowWindow(window, SW_HIDE);
            return;
        }
        if (shown && !resize) {
            RECT current{};
            GetWindowRect(window, &current);
            MapWindowPoints(nullptr, home, (LPPOINT)&current, 2);
            if (current.left == px(x) && current.top == px(y) && current.right - current.left == px(width) &&
                current.bottom - current.top == px(height))
                return;
        }
        SetWindowPos(window, nullptr, px(x), px(y), px(width), px(height),
                     SWP_NOACTIVATE | SWP_NOZORDER | SWP_SHOWWINDOW);
    };
    if (resize || empty != shown.empty ||
        (empty && (filtered != shown.filtered || online != shown.online || bool(finder) != shown.finding))) {
        place(DiscoverNow, d.x + d.mainWidth / 2 - 92, d.grid + area / 2 + 53, 184, 36, !finder && empty);
        dirty(rect(d.x, d.grid, d.mainWidth, area));
    }
    shown.empty = empty;
    shown.filtered = filtered;
    shown.online = online;
    shown.finding = bool(finder);
    for (unsigned i = 0; i < ui::maxTiles; ++i) {
        auto item = directory.at(i);
        auto& last = shown.cards[i];
        auto p = d.tile(i);
        if (!resize && !item && !last)
            continue;
        if (!resize && item && last && *item == *last) {
            if ((item->source.ip == selected) != (item->source.ip == shown.selected))
                dirty(rect(p.x, p.y, p.w, p.h));
            continue;
        }
        bool visible = item != nullptr;
        bool connected = item && item->connected();
        if (item) {
            auto ip = wide(item->source.ip);
            auto label = (connected       ? L"已连接 "
                          : item->trusted ? L"直连 "
                                          : L"选择 ") +
                         wide(item->source.label) + L" " + ip;
            chrome::label(control(TileBase + i), label);
            chrome::label(control(CopyBase + i), L"复制 " + ip);
            last = *item;
        } else
            last.reset();
        place(CopyBase + i, p.x + p.w - (connected ? 70 : 144), p.y + p.h - 41, 49, 29, visible);
        place(TileBase + i, p.x + p.w - 86, p.y + p.h - 41, 65, 29, visible && !connected);
        chrome::enable(control(TileBase + i), visible && !connected && !outbound.link);
        dirty(rect(p.x, p.y, p.w, p.h));
    }
    shown.selected = selected;
    if (resize || shown.pages != directory.pages() || shown.page != directory.page()) {
        shown.pages = directory.pages();
        shown.page = directory.page();
        place(PrevPage, d.right - 138, d.height - 68, 30, 29, shown.pages > 1);
        place(NextPage, d.right - 30, d.height - 68, 30, 29, shown.pages > 1);
        chrome::enable(control(PrevPage), shown.page > 0);
        chrome::enable(control(NextPage), shown.page + 1 < shown.pages);
        dirty(rect(d.right - 138, d.height - 68, 138, 29));
    }
}
void App::paint(HDC destination) {
    PAINTSTRUCT ps{};
    auto target = destination ? destination : BeginPaint(home, &ps);
    RECT client{};
    GetClientRect(home, &client);
    if (destination)
        ps.rcPaint = client;
    chrome::buffered(target, ps.rcPaint, [&](HDC dc) { paintHome(dc, client); });
    if (!destination)
        EndPaint(home, &ps);
}
void App::paintHome(HDC dc, RECT client) {
    auto& d = metrics;
    int x = d.x, h = d.height, nw = d.navWidth, y = d.localTop(), dy = (d.header() - 108) / 2;
    colorBox(dc, client, background);
    auto visible = [&](RECT area) { return RectVisible(dc, &area); };
    if (visible(rect(0, 0, nw, h))) {
        colorBox(dc, rect(0, 0, nw, h), cloud);
        colorBox(dc, rect(nw - 1, 0, 1, h), line);
        colorBox(dc, rect(16, 18, 30, 30), ink, 8);
        glyph(dc, Monitor, 21, 23, 20, paper);
        draw(dc, L"Luma Direct", nw < 224 ? regular : action, rect(54, 18, nw - 133, 29), ink);
        colorBox(dc, rect(15, y, nw - 31, 291), paper, 10, line);
        auto shareTitle = inbound.closing ? L"停止中"
                          : inbound.live  ? L"共享中"
                          : retrying      ? L"等候中"
                          : inbound.link  ? (ready ? L"等待中" : L"准备中")
                                          : L"共享本机";
        draw(dc, shareTitle, action, rect(30, y + 10, 72, 29), ink);
        colorBox(dc, rect(104, y + 21, 8, 8),
                 inbound.active() || ready ? green
                 : sharing()               ? accent
                                           : faint,
                 4);
        auto pinLabel = inbound.live ? L"远端权限" : ready ? L"临时码 · 关闭设置后更新" : L"本机临时配对码";
        draw(dc, pinLabel, sub, rect(30, y + 88, nw - 59, 21), muted);
        wstring shown = pin.size() == 8 ? pin.substr(0, 4) + L" " + pin.substr(4) : L"•••• ••••";
        if (inbound.live)
            shown = inbound.readonly ? L"仅查看" : L"可控制";
        draw(dc, shown, inbound.live ? heading : digits, rect(30, y + 108, nw - 104, 31), ink);
    }
    if (visible(rect(x, 0, d.mainWidth, d.header()))) {
        draw(dc, L"设备主页", title, rect(x, 22 + dy, 132, 38), ink);
        bool showHost = !inbound.notice.empty() && (sharing() || inbound.failed);
        draw(dc,
             showHostStats && !inbound.stats.empty() ? inbound.stats
             : showHost                              ? inbound.notice
                                                     : mode,
             small, rect(x, 71 + dy, d.mainWidth, 21), showHost && inbound.failed ? red : muted);
    }
    if (visible(rect(x, d.header(), d.mainWidth, 61))) {
        colorBox(dc, rect(x, d.header(), d.mainWidth, 61), paper, 11, line);
        if (!outbound.link)
            choice::entry::paint(control(Pin), dc);
        else {
            auto state = outbound.closing    ? L"正在断开"
                         : !outbound.live    ? L"正在连接"
                         : outbound.readonly ? L"正在查看"
                                             : L"正在控制";
            colorBox(dc, rect(x + 17, d.header() + 17, 8, 8), outbound.active() ? green : accent, 4);
            draw(dc, state + std::wstring(L"   ·   ") + outbound.peer, action,
                 rect(x + 34, d.header() + 10, d.mainWidth - 171, 22), ink);
            draw(dc, outbound.stats.empty() ? outbound.notice : outbound.stats, sub,
                 rect(x + 34, d.header() + 32, d.mainWidth - 171, 20), muted);
        }
    }
    if (visible(rect(x, d.grid - 55, d.mainWidth, 44))) {
        colorBox(dc, rect(x, d.grid - 53, tabStrip, 39), strip, 9);
        choice::entry::paint(control(DeviceSearch), dc);
    }
    if (visible(rect(x, d.grid, d.mainWidth, h - d.grid - 33))) {
        if (!directory.count()) {
            int area = std::min(305, h - d.grid - 86), mid = d.grid + area / 2 + (finder ? 22 : 0);
            bool filtered = directory.selected() != ui::Filter::All || directory.searching();
            colorBox(dc, rect(x, d.grid, d.mainWidth, area), paper, 11, line);
            glyph(dc, filtered ? Search : Network, x + d.mainWidth / 2 - 18, mid - 73, 36, muted);
            bool liveOnly = directory.selected() == ui::Filter::Online && !directory.searching();
            auto headingText = liveOnly   ? L"还没有设备响应共享查询"
                               : filtered ? L"没有符合条件的设备"
                               : finder   ? L"正在查找附近设备"
                                          : L"连接另一台电脑";
            auto detail = liveOnly   ? (finder ? L"正在定期检测。请确认对方已开启共享。"
                                               : L"打开设备查找后将自动检测共享服务。")
                          : filtered ? L"清空搜索内容或选择「全部设备」查看其他设备。"
                          : finder   ? L"让对方开启共享和局域网可见，或检查本机 VPN 的连接状态。"
                                     : L"同一局域网、NetBird 或 Tailscale 可直接查找，也可填写对方 IP。";
            draw(dc, headingText, heading, rect(x + 12, mid - 22, d.mainWidth - 24, 26), ink, DT_CENTER);
            draw(dc, detail, small, rect(x + 12, mid + 11, d.mainWidth - 24, 22), muted, DT_CENTER);
        } else {
            auto chosen = text(control(Peer));
            for (unsigned i = 0; i < d.capacity(); ++i) {
                auto item = directory.at(i);
                if (!item)
                    break;
                auto p = d.tile(i);
                if (!visible(rect(p.x, p.y, p.w, p.h)))
                    continue;
                auto& source = item->source;
                bool connected = item->connected();
                bool selected = connected || (previewDevice.empty() ? wide(source.ip) == chosen
                                                                    : previewDevice == source.ip);
                int inset = p.w < 336 ? 14 : 21;
                int description = p.x + inset + 54, itemMid = p.y + (p.h - 52) / 2,
                    labelW = p.w - 2 * inset - 139;
                colorBox(dc, rect(p.x, p.y, p.w, p.h), paper, 11, selected ? accent : line);
                colorBox(dc, rect(p.x + inset, itemMid - 20, 40, 40), strip, 9);
                auto symbol = source.overlay ? Network : source.platform == LD_MAC ? Laptop : Monitor;
                glyph(dc, symbol, p.x + inset + 8, itemMid - 12, 24, ink);
                auto name = wide(source.label);
                draw(dc, name, action, rect(description, itemMid - 25, labelW, 24), ink);
                SIZE measured{};
                auto prev = SelectObject(dc, action);
                GetTextExtentPoint32W(dc, name.c_str(), (int)name.size(), &measured);
                SelectObject(dc, prev);
                auto dot = connected || item->live() ? green : faint;
                colorBox(dc,
                         rect(description + std::min(labelW, MulDiv(measured.cx, 96, dpi)) + 8, itemMid - 14,
                              8, 8),
                         dot, 4);
                auto address = wide(source.ip);
                auto ipRect = rect(description, itemMid, p.w - 2 * inset - 54, 21);
                prev = SelectObject(dc, mono);
                GetTextExtentPoint32W(dc, address.c_str(), int(address.size()), &measured);
                SelectObject(dc, prev);
                draw(dc, address, measured.cx > ipRect.right - ipRect.left ? small : mono, ipRect, muted);
                colorBox(dc, rect(p.x + p.w - inset - 68, itemMid - 22, 68, 22),
                         item->live() || connected ? sky : strip, 10);
                draw(dc, wide(source.provider), sub, rect(p.x + p.w - inset - 68, itemMid - 22, 68, 22),
                     item->live() || connected ? accent : muted, DT_CENTER);
                colorBox(dc, rect(p.x + inset, p.y + p.h - 53, p.w - 2 * inset, 1), line);
                auto state = connected ? (item->incoming && item->outgoing ? L"已连接 · 双向"
                                          : item->incoming                 ? L"已连接 · 共享本机"
                                                                           : L"已连接 · 远程桌面")
                                       : wide(item->status());
                draw(dc, state, sub,
                     rect(p.x + inset, p.y + p.h - 41, p.w - inset - (connected ? 75 : 147), 29),
                     connected || item->live() ? green : muted);
            }
            if (directory.pages() > 1) {
                auto page = to_wstring(directory.page() + 1) + L" / " + to_wstring(directory.pages());
                draw(dc, page, small, rect(d.right - 108, h - 68, 78, 29), muted, DT_CENTER);
            }
        }
    }
    if (!visible(rect(x, h - 32, d.mainWidth, 24)))
        return;
    glyph(dc, Shield, x, h - 27, 15, bad ? red : muted);
    draw(dc, showHostStats && !inbound.summary.empty() ? inbound.summary : status, sub,
         rect(x + 23, h - 32, d.mainWidth - 23, 24), bad ? red : muted);
}
void App::drawButton(DRAWITEMSTRUCT* b) {
    int id = int(b->CtlID);
    chrome::buffered(b->hDC, b->rcItem, [&](HDC dc) {
        auto r = b->rcItem;
        bool playback = b->hwndItem && GetParent(b->hwndItem) == viewer;
        bool nav = id == NavHome || id == Files || id == WebAccess || id == Access || id == Prefs;
        bool tab = id >= TabBase && id < TabBase + int(ui::filters.size());
        bool copy = id >= CopyBase && id < CopyBase + int(ui::maxTiles);
        bool tile = id >= TileBase && id < TileBase + int(ui::maxTiles);
        bool active = (id == Connect && outbound.link) || (id == Host && sharing());
        bool primary = tile || id == Connect || id == Host || id == DiscoverNow;
        bool page = id == PrevPage || id == NextPage;
        bool on = tab && directory.selected() == ui::Filter(id - TabBase);
        bool symbol = id == Refresh || id == CopyIP || page;
        bool transparent = copy || id == CopyPIN || id == Refresh || id == CopyIP;
        bool disabled = b->itemState & ODS_DISABLED;
        DWORD_PTR hover = 0;
        GetWindowSubclass(b->hwndItem, hoverButton, 1, &hover);
        COLORREF behind = playback ? dock
                          : nav    ? cloud
                          : tab    ? strip
                          : id == Connect || id == RestoreAuto || id == Browse || id == ParkHome || page
                              ? background
                              : paper;
        COLORREF bg = active || id == QuitView ? red
                      : playback               ? RGB(47, 47, 52)
                      : primary                ? ink
                      : tab                    ? (on ? paper : strip)
                      : nav                    ? (id == NavHome ? paper : cloud)
                      : id == Browse && finder ? sky
                      : id == FindLan || id == ShowViewer || id == HostDetails ? cloud
                                                                               : paper;
        COLORREF fg = primary || playback      ? paper
                      : id == Browse && finder ? accent
                      : on || id == NavHome    ? ink
                                               : muted;
        COLORREF stroke =
            id == NavHome || id == Browse || page || id == RestoreAuto || id == ParkHome ? line : 0;
        auto label = rawText(b->hwndItem);
        if (id == SoftwareUpdates) {
            behind = cloud;
            bg = label == L"有新版" ? accent : line;
            fg = label == L"有新版" ? paper : muted;
        }
        if (copy)
            label = L"复制";
        if (tile) {
            auto item = directory.at(id - TileBase);
            label = item && outbound.showing(item->source) ? L"返回"
                    : item && item->trusted                ? L"直连"
                                                           : L"选择";
        }
        if (disabled) {
            if (primary)
                bg = line;
            fg = faint;
        } else if ((b->itemState & ODS_SELECTED) || (homePress.target && homePress.target == b->hwndItem))
            bg = primary || playback ? RGB(63, 63, 70) : RGB(212, 212, 216),
            fg = primary || playback ? paper : ink;
        else if (hover)
            bg = primary || playback ? RGB(63, 63, 70) : transparent ? strip : line;
        colorBox(dc, r, behind);
        if (bg != behind || stroke)
            colorBox(dc, r, bg, 7, stroke);
        auto face = id == Connect || id == Host ? action : nav ? regular : tab ? sub : small;
        if (playback && viewerFont)
            face = viewerFont;
        if (symbol)
            glyph(dc,
                  id == Refresh    ? Reload
                  : id == CopyIP   ? Duplicate
                  : id == PrevPage ? Left
                                   : Right,
                  7, 7, 15, fg);
        else {
            if (nav) {
                glyph(dc,
                      id == NavHome     ? Monitor
                      : id == Files     ? Folder
                      : id == WebAccess ? Network
                      : id == Access    ? Shield
                                        : Sliders,
                      12, (MulDiv(r.bottom - r.top, 96, dpi) - 17) / 2, 17, fg);
                r.left += px(39);
            } else if (id == Browse || id == FindLan) {
                glyph(dc, id == Browse ? Network : List, id == Browse ? 21 : 17, 8, 15, fg);
                r.left += px(20);
            }
            draw(dc, label, face, r, fg, nav ? DT_LEFT : DT_CENTER);
        }
        if ((b->itemState & (ODS_FOCUS | ODS_NOFOCUSRECT)) == ODS_FOCUS) {
            r = b->rcItem;
            InflateRect(&r, -px(4), -px(4));
            DrawFocusRect(dc, &r);
        }
    });
}
