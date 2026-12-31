#pragma once
namespace webDialog {
using ui::WebForm;
// Kept distinct from IDOK, which only means that the user closed this dialog.
constexpr INT_PTR startSharing = WEB_COPY;
struct State final : WebForm {
    const bool startOnCopy;
    explicit State(bool sharing)
        : WebForm(app.vault, IsDlgButtonChecked(app.home, ViewOnly) == BST_CHECKED),
          startOnCopy(!sharing) {}
};
static State* get(HWND w) {
    return reinterpret_cast<State*>(GetWindowLongPtrW(w, DWLP_USER));
}
#if defined(LUMA_UI_TEST) || defined(LUMA_VAULT_TEST)
static std::atomic_bool simulateClipboardBusy = false;
#endif
static bool copy(HWND w, const std::string& url) {
#if defined(LUMA_UI_TEST) || defined(LUMA_VAULT_TEST)
    (void)w;
    return !url.empty() && !simulateClipboardBusy;
#else
    UINT exclude = RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing");
    auto n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, url.c_str(), -1, nullptr, 0);
    if (!exclude || n <= 1)
        return false;
    // Stage both allocations and the UTF-16 conversion before replacing the
    // clipboard. A busy clipboard or failed preparation must not clear it.
    struct Payload {
        size_t bytes;
        HGLOBAL flag = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(DWORD));
        HGLOBAL block = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes);
        ~Payload() {
            if (flag)
                GlobalFree(flag);
            if (block) {
                if (auto clear = GlobalLock(block)) {
                    SecureZeroMemory(clear, bytes);
                    GlobalUnlock(block);
                }
                GlobalFree(block);
            }
        }
    } data{size_t(n) * sizeof(wchar_t)};
    if (!data.flag || !data.block)
        return false;
    auto text = static_cast<wchar_t*>(GlobalLock(data.block));
    if (!text)
        return false;
    auto length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, url.c_str(), -1, text, n);
    GlobalUnlock(data.block);
    if (length != n || !OpenClipboard(w))
        return false;
    struct Close {
        ~Close() { CloseClipboard(); }
    } close;
    // Do not place a long-lived credential on an unprotected clipboard.
    if (!EmptyClipboard() || !SetClipboardData(exclude, data.flag))
        return false;
    data.flag = nullptr;
    if (!SetClipboardData(CF_UNICODETEXT, data.block))
        return false;
    data.block = nullptr;
    return true;
#endif
}
static void feedback(HWND w, const wstring& msg, bool error = false) {
    auto label = GetDlgItem(w, WEB_FEEDBACK);
    const auto tone = error ? -1 : 1;
    if (SetWindowLongPtrW(label, GWLP_USERDATA, tone) != tone)
        InvalidateRect(label, nullptr, FALSE);
    chrome::label(label, msg);
}
static void published(HWND w, const wstring& message) {
    if (app.refreshAccess())
        feedback(w, message);
    else
        feedback(w, L"设置已保存，当前共享尚未更新。请停止并重新开始共享后再使用。", true);
}
static void sync(HWND w, const WebForm& s) {
    for (auto id : {WEB_NAME, WEB_CONTROL, WEB_CREATE})
        chrome::enable(GetDlgItem(w, id), !s.full());
    for (auto id : {WEB_LIST, WEB_TOGGLE, WEB_ROTATE, WEB_REMOVE})
        chrome::enable(GetDlgItem(w, id), s.available());
    chrome::enable(GetDlgItem(w, WEB_RENEW), !s.fingerprint.empty());
    chrome::enable(GetDlgItem(w, WEB_COPY), s.canCopy());
    chrome::enable(GetDlgItem(w, WEB_COPY_ONLY), s.canCopy());
    chrome::enable(GetDlgItem(w, WEB_SITES), !s.addresses.empty());
    chrome::label(w, WEB_TITLE, wide(s.count()).c_str());
    chrome::label(w, WEB_TOGGLE, s.enabled() ? L"停用" : L"启用");
    chrome::label(w, WEB_RIGHTS, wide(s.details()).c_str());
    chrome::label(w, WEB_ADDRESS_NOTE, wide(s.shareHint()).c_str());
    auto& fp = s.fingerprint;
    chrome::label(w, WEB_FINGERPRINT,
                  fp.size() == 95 ? wide(fp.substr(0, 47) + "\r\n" + fp.substr(48)).c_str()
                                  : L"新建链接时会生成证书");
}
static void populate(HWND w, const WebForm& s, int changed = 0) {
    auto menu = [&](int id, size_t count, const wchar_t* empty, unsigned selection, auto label) {
        auto combo = GetDlgItem(w, id);
        SendMessageW(combo, CB_RESETCONTENT, 0, 0);
        if (count == 0)
            SendMessageW(combo, CB_ADDSTRING, 0, (LPARAM)empty);
        for (size_t i = 0; i < count; i++)
            SendMessageW(combo, CB_ADDSTRING, 0, (LPARAM)wide(label(i)).c_str());
        SendMessageW(combo, CB_SETCURSEL, selection, 0);
    };
    if (!changed || changed == WEB_LIST)
        menu(WEB_LIST, s.rows.size(), L"暂无链接", s.selection, [&](size_t i) { return s.title(i); });
    if (!changed || changed == WEB_SITES)
        menu(WEB_SITES, s.addresses.size(), L"等待网络", s.site, [&](size_t i) { return s.addresses[i]; });
    sync(w, s);
}
static void refreshSites(HWND w, WebForm& s) {
    auto previous = s.addresses;
    auto index = s.site;
    s.refreshAddresses();
    if (index != s.site || previous != s.addresses)
        populate(w, s, WEB_SITES);
}
static void add(HWND w, WebForm& s) {
    auto name = utf8(text(GetDlgItem(w, WEB_NAME)));
    if (name.empty() || name.size() > 103) {
        feedback(w, L"请输入简短的链接名称，最多 103 个英文字符或 34 个常用汉字。", true);
        SetFocus(GetDlgItem(w, WEB_NAME));
        return;
    }
    if (!s.add(name, IsDlgButtonChecked(w, WEB_CONTROL) == BST_CHECKED)) {
        feedback(w, L"新建失败。请检查链接名称、链接数量和 Windows 凭据存储状态。", true);
        return;
    }
    SetDlgItemTextW(w, WEB_NAME, L"");
    CheckDlgButton(w, WEB_CONTROL, BST_UNCHECKED);
    populate(w, s, WEB_LIST);
    published(w, L"链接已创建，尚未复制。请核对权限和访问地址。");
    SetFocus(GetDlgItem(w, WEB_LIST));
}
// A system message box runs its own modal loop, outside the dashboard's
// input filter. Keep confirmation local even when a peer is connected.
static INT_PTR CALLBACK confirm(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    if (viewerInput::fromSharedDesktop(msg) || viewerInput::sharedCommand(msg))
        return TRUE;
    if (msg == WM_INITDIALOG) {
        EnumChildWindows(w, guardDashboardChild, 0);
        SetDlgItemTextW(w, WEB_WARNING, reinterpret_cast<const wchar_t*>(lp));
        return TRUE;
    }
    if (msg == WM_CLOSE || (msg == WM_COMMAND && (LOWORD(wp) == IDOK || LOWORD(wp) == IDCANCEL))) {
        EndDialog(w, msg == WM_COMMAND && LOWORD(wp) == IDOK && app.editingAllowed() ? IDOK : IDCANCEL);
        return TRUE;
    }
    return FALSE;
}
static void change(HWND w, WebForm& s, WebForm::Action action) {
    if (!s.available())
        return;
    auto warning = WebForm::confirm(action);
    if (warning[0]) {
        auto prefix = action == WebForm::Renew ? wstring(L"重新签发 HTTPS 证书？")
                                               : wstring(action == WebForm::Rotate ? L"重新生成" : L"删除") +
                                                     L"链接「" + wide(s.rows[s.selection].name) + L"」？";
        auto prompt = prefix + L"\r\n\r\n" + wide(warning);
        if (DialogBoxParamW(app.instance, MAKEINTRESOURCEW(WEB_CONFIRM), w, confirm,
                            reinterpret_cast<LPARAM>(prompt.c_str())) != IDOK)
            return;
    }
    if (!s.edit(action)) {
        feedback(w, L"未能保存。请检查 Windows 凭据存储状态，原设置仍然有效。", true);
        return;
    }
    populate(w, s, WEB_LIST);
    published(w, wide(WebForm::success(action)));
    if (!s.available())
        SetFocus(GetDlgItem(w, WEB_NAME));
}
} // namespace webDialog
static INT_PTR CALLBACK webProc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    using namespace webDialog;
    if (msg == WM_INITDIALOG && lp) {
        // The panel reads its DPI-independent geometry once during initialization.
        // Merge the two slots before it records them for subsequent monitor changes.
        auto primary = GetDlgItem(w, WEB_COPY);
        auto secondary = GetDlgItem(w, WEB_COPY_ONLY);
        RECT a{}, b{};
        GetWindowRect(primary, &a);
        GetWindowRect(secondary, &b);
        ShowWindow(secondary, SW_HIDE);
        SetWindowPos(primary, nullptr, 0, 0, b.right - a.left, a.bottom - a.top,
                     SWP_NOMOVE | SWP_NOACTIVATE | SWP_NOZORDER);
    }
    // WM_CTLCOLOR* requires the actual HBRUSH, not a boolean. Returning
    // TRUE here uses the system's grey background behind every label.
    if (auto result = panel::message(w, msg, wp, lp))
        return result;
    if (msg == WM_INITDIALOG) {
        auto s = std::make_unique<webDialog::State>(lp != 0);
        SendDlgItemMessageW(w, WEB_NAME, EM_SETLIMITTEXT, 128, 0);
        SendDlgItemMessageW(w, WEB_NAME, EM_SETCUEBANNER, TRUE, (LPARAM)L"链接名称，如「家庭平板」");
        SetDlgItemTextW(w, WEB_ACCESS_NOTE, L"请保留 HTTPS 端口 49329，使用代理时将此 IP 设为直连。");
        if (!s->startOnCopy)
            SetDlgItemTextW(w, WEB_COPY, L"复制 HTTPS 链接");
        if (lp) {
            SetDlgItemTextW(w, WEB_FEEDBACK,
                            app.retrying ? L"正在等待共享网卡或服务就绪。可先管理链接。"
                            : app.inbound.active()
                                ? L"已有会话。可复制链接，待本机共享空闲后再访问。"
                                : L"本机共享保持运行。修改即时保存，复制链接不会中断共享。");
        } else {
            SetDlgItemTextW(w, WEB_FEEDBACK, L"当前未共享。「仅复制」不会启动共享。更改即时保存。");
        }
        populate(w, *s);
        SetWindowLongPtrW(w, DWLP_USER, (LONG_PTR)s.release());
        return TRUE;
    }
    auto s = webDialog::get(w);
    if (!s)
        return FALSE;
    if (msg == WM_NCDESTROY) {
        SetWindowLongPtrW(w, DWLP_USER, 0);
        delete s;
        return FALSE;
    }
    if (msg == WM_CLOSE) {
        EndDialog(w, IDCANCEL);
        return TRUE;
    }
    if (msg != WM_COMMAND)
        return FALSE;
    int id = LOWORD(wp);
    if (id == WEB_LIST || id == WEB_SITES) {
        if (HIWORD(wp) != CBN_SELCHANGE)
            return FALSE;
        unsigned selection = unsigned(SendDlgItemMessageW(w, id, CB_GETCURSEL, 0, 0));
        (id == WEB_LIST ? s->selection : s->site) = selection;
        sync(w, *s);
        feedback(w, id == WEB_LIST ? wide(s->details()) : L"已选择访问地址。请重新复制链接。");
        return TRUE;
    }
    if (HIWORD(wp) != BN_CLICKED)
        return FALSE;
    switch (id) {
    case IDCANCEL:
    case IDOK:
        EndDialog(w, id);
        break;
    case WEB_REFRESH:
        refreshSites(w, *s);
        feedback(w, s->addresses.empty() ? L"等待共享网卡上线。" : L"地址已刷新，请核对后复制链接。",
                 s->addresses.empty());
        break;
    case WEB_CREATE:
        add(w, *s);
        break;
    case WEB_TOGGLE:
        change(w, *s, s->enabled() ? WebForm::Disable : WebForm::Enable);
        break;
    case WEB_ROTATE:
        change(w, *s, WebForm::Rotate);
        break;
    case WEB_REMOVE:
        change(w, *s, WebForm::Remove);
        break;
    case WEB_RENEW:
        change(w, *s, WebForm::Renew);
        break;
    case WEB_COPY_ONLY:
    case WEB_COPY:
        if (id == WEB_COPY_ONLY && !s->startOnCopy)
            break;
        if (s->copy([&](auto& url) { return webDialog::copy(w, url); })) {
            if (id == WEB_COPY && s->startOnCopy && !app.sharing())
                EndDialog(w, startSharing);
            else
                feedback(w, app.sharing()
                                ? L"已复制 HTTPS 链接。请在共享就绪且空闲时通过此地址访问。"
                                : L"已复制 HTTPS 链接，未启动共享。需要连接时请在主页点击「开始共享」。");
        } else {
            refreshSites(w, *s);
            feedback(w, L"复制失败，请核对网卡、链接状态和剪贴板后重试。", true);
        }
        break;
    default:
        return FALSE;
    }
    return TRUE;
}
