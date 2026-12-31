// Test-only Win32 host. Do not link native capture, input or sound workers.
#include "../native/windows/platform.hpp"
#include "host-fixture.hpp"
#include "../native/shared/nearby.hpp"
#include <shellapi.h>
#ifndef LUMA_VAULT_TEST
#error Use the private registry path
#endif
// Inspect the selected address without ever opening that adapter.
static std::atomic<unsigned> fixtureCalls = 0, fixtureNetBird = 0;
static std::atomic<unsigned> mockCode = 0;
static std::atomic<unsigned> accessPushes = 0;
static std::atomic_bool acceptUpdate = true;
static std::atomic_bool busyHandshake = false;
static std::atomic_uint rebindChecks = 0;
static std::atomic_bool responding = false, failGrant = false;
static std::atomic_uint rejectedGrant = 0;
struct SignalFixture : luma::LanSignal {
    void reset() {
        luma::LanSignal::reset();
        responding = false;
    }
    template <class... A> void advertise(A&&... args) {
        luma::LanSignal::advertise(std::forward<A>(args)...);
        responding = tag != 0;
    }
};
static bool storeGrant(luma::Vault& vault, const luma::Connection& c) {
    if (failGrant) {
        ++rejectedGrant;
        return false;
    }
    return luma::enroll(vault, c);
}
// The networking fixture never installs an HTTPS gateway. Validate which
// session receives a committed snapshot without opening a default port.
static LDSession* fixtureListener = nullptr;
// Keep transport and authentication real and loopback-only. Substitute the
// endpoint in the LIVE label so the production self-address filter still
// excludes localhost while the dashboard can show a synthetic remote card.
static std::atomic_uint fixtureAddress{0};
static int pollFixture(LDSession* session, LDEvent* event) {
    int ok = ld_poll(session, event);
    if (ok && session == fixtureListener && event->kind == LD_LIVE && fixtureAddress) {
        std::string raw(event->text);
        assert(raw.starts_with("127.0.0.1 · "));
        raw.replace(0, 9, fixtureAddress == 1 ? "192.168.1.36" : "100.90.12.35");
        assert(raw.size() < sizeof(event->text));
        memcpy(event->text, raw.c_str(), raw.size() + 1);
    }
    return ok;
}
static luma::Vault withoutBrowser(const LDVault* vault) {
    luma::Vault copy(ld_vault_clone(vault));
    LDWebInfo entry{};
    if (!copy)
        abort();
    while (ld_web_info(copy.get(), 0, &entry))
        if (!ld_web_change(copy.get(), 0, 4))
            abort();
    return copy;
}
static uint32_t refreshFixture(LDSession* listener, const LDVault* vault) {
    assert(listener && listener == fixtureListener && vault);
    ++accessPushes;
    auto copy = withoutBrowser(vault);
    return acceptUpdate && ld_refresh_access(listener, copy.get());
}
static uint32_t prepareFixture(LDSession* listener) {
    assert(listener && listener == fixtureListener);
    ++rebindChecks;
    return !busyHandshake && ld_prepare_rebind(listener);
}
static std::atomic<unsigned> playbackStarts = 0, clipboardOwners = 0, lastHostFlags = 0, lastViewerFlags = 0;
static std::atomic<bool> testDuplex = false;
static std::atomic<bool> simulatedStopShortcut = false;
static std::atomic_bool shellReady = true, registeredIcon = false;
static std::atomic<LPARAM> fixtureOrigin = 0;
// Deliver synthetic messages through run() before TranslateMessage and
// IsDialogMessage, as happens with tagged mouse and keyboard input. No
// SendInput, cursor moves, hooks, or messages to another process.
static constexpr UINT fixtureDispatch = WM_APP + 876;
static std::atomic_int fixturePending{0};
static std::function<void(MSG&)> fixtureStep;
static thread_local LPARAM queuedOrigin = 0;
static thread_local std::vector<MSG> fixtureGesture;
static BOOL getFixtureMessage(MSG* next, HWND window, UINT low, UINT high) {
    if (fixturePending == 2) {
        if (!fixtureGesture.empty()) {
            *next = fixtureGesture.front();
            fixtureGesture.erase(fixtureGesture.begin());
            return TRUE;
        }
        queuedOrigin = 0;
        fixturePending = 0;
    }
    auto result = GetMessageW(next, window, low, high);
    if (result > 0 && !next->hwnd && next->message == fixtureDispatch && fixturePending == 1) {
        *next = {};
        fixtureStep(*next);
        fixturePending = 2;
    }
    return result;
}
static std::atomic_uint additions = 0, removals = 0, connectedTips = 0;
static std::wstring fakeClipboard;
static HANDLE putFixtureText(UINT format, HGLOBAL block) {
    assert(format == CF_UNICODETEXT && block);
    auto text = static_cast<const wchar_t*>(GlobalLock(block));
    assert(text);
    fakeClipboard = text;
    GlobalUnlock(block);
    GlobalFree(block);
    return reinterpret_cast<HANDLE>(1);
}
static BOOL notifyFixture(DWORD action, NOTIFYICONDATAW* data) {
    assert(data && data->hWnd && data->uID);
    if (action == NIM_DELETE) {
        registeredIcon = false;
        ++removals;
        return TRUE;
    }
    if (!shellReady)
        return FALSE;
    if (action == NIM_SETVERSION)
        return data->uVersion == NOTIFYICON_VERSION_4;
    if (action == NIM_MODIFY && data->uFlags == NIF_INFO) {
        assert(registeredIcon && wcsstr(data->szInfoTitle, L"Luma Direct"));
        assert(wcsstr(data->szInfo, L"通知区域") && !wcspbrk(data->szInfo, L"0123456789#"));
        ++connectedTips;
        return TRUE;
    }
    assert((action == NIM_ADD || action == NIM_MODIFY) && data->hIcon && data->uCallbackMessage);
    assert(wcsstr(data->szTip, L"Luma Direct") && !wcspbrk(data->szTip, L"0123456789#"));
    if (action == NIM_MODIFY)
        return registeredIcon;
    if (registeredIcon)
        return FALSE;
    registeredIcon = true;
    ++additions;
    return TRUE;
}
static BOOL shortcut(HWND window, int id, bool install) {
    bool old = simulatedStopShortcut.exchange(install);
    assert(window && id == 901 && old != install);
    return TRUE;
}
static std::string fixturePeer() {
    return "127.0.0.1:" + std::to_string(host_fixture::port + 2);
}
static LDSession* boundFixture(uint32_t host, const char* peer, uint32_t port, const char* pin, LDConfig cfg,
                               const LDVault* vault, uint32_t method, const char* local) {
    ++fixtureCalls;
    if (!host) {
        assert(testDuplex && port == 0 && !local);
        // No peer other than the synthetic NetBird row or the saved loopback
        // address can reach the transport, even on a failed assertion.
        if (peer != fixturePeer() && std::string(peer) != "100.90.12.35")
            abort();
        cfg.flags &= ~LD_AUDIO;
        lastViewerFlags = cfg.flags;
        return host_fixture::loopbackLink(0, fixturePeer().c_str(), 0, pin, cfg, vault, method);
    }
    assert(!(cfg.flags & (LD_TCP_ONLY | LD_UDP_ONLY)));
    assert(port == LD_PORT);
    mockCode = unsigned(atoi(pin));
    // The UI may have just created a browser link. Do not start an HTTPS
    // gateway in this isolated native-session test, even while resuming.
    luma::Vault isolated;
    LDWebInfo entry{};
    if (host && vault && ld_web_info(vault, 0, &entry)) {
        isolated = withoutBrowser(vault);
        vault = isolated.get();
    }
    if (local && *local) {
        assert(host && std::string(local) == "100.64.0.10");
        ++fixtureNetBird;
    }
    if (testDuplex) {
        assert(host_fixture::target == peer && method == LD_PIN);
        cfg.flags &= ~LD_AUDIO;
        lastHostFlags = cfg.flags;
        return fixtureListener = host_fixture::loopbackLink(1, host_fixture::target.c_str(),
                                                            host_fixture::port, pin, cfg, vault, method);
    }
    assert(host_fixture::target == peer && method == LD_PIN);
    cfg.flags &= ~(LD_AUDIO | LD_CLIP);
    return fixtureListener = host_fixture::loopbackLink(1, peer, host_fixture::port, pin, cfg, vault, method);
}
#define ld_refresh_access refreshFixture
#define ld_poll pollFixture
#define enroll storeGrant
#define LanSignal SignalFixture
#define ld_prepare_rebind prepareFixture
#define Shell_NotifyIconW notifyFixture
#define wWinMain desktop_main
#define ld_connect host_fixture::localHost
#define ld_connect_preferred boundFixture
#define RegisterHotKey(owner, id, modifiers, key) shortcut(owner, id, true)
#define UnregisterHotKey(owner, id) shortcut(owner, id, false)
static DWORD fixtureClipboardSequence() { return 37u; }
#define GetClipboardSequenceNumber fixtureClipboardSequence
#define OpenClipboard(owner) ((void)(owner), TRUE)
#define CloseClipboard() TRUE
#define EmptyClipboard() TRUE
#define SetClipboardData putFixtureText
#define GetMessageExtraInfo() (queuedOrigin ? queuedOrigin : fixtureOrigin.load())
// Synthetic gestures have no modifiers. Keep host keyboard state out of them.
#define GetKeyState(key) (queuedOrigin ? SHORT(0) : GetKeyState(key))
#define GetMessageW getFixtureMessage
#include "../native/windows/main.cpp"
#undef GetMessageW
#undef GetKeyState
#undef GetMessageExtraInfo
#undef Shell_NotifyIconW
#undef ld_refresh_access
#undef ld_poll
#undef LanSignal
#undef enroll
#undef ld_prepare_rebind
#undef GetClipboardSequenceNumber
#undef OpenClipboard
#undef CloseClipboard
#undef EmptyClipboard
#undef SetClipboardData
#undef RegisterHotKey
#undef UnregisterHotKey
#undef ld_connect_preferred
#undef ld_connect
#undef wWinMain
namespace luma {
static std::weak_ptr<Link> capturedLink, playedLink;
void capture(Connection c, LDConfig cfg, Error) {
    assert(!(cfg.flags & LD_AUDIO) && (testDuplex || !(cfg.flags & LD_CLIP)));
    c->dimensions(640, 360, LD_AVC);
    capturedLink = c;
    ++host_fixture::starts;
}
void inject(Connection) {
}
void playback(Connection c, LDConfig cfg, HWND, Error) {
    assert(testDuplex && !(cfg.flags & LD_AUDIO));
    c->dimensions(1280, 720, LD_AVC);
    playedLink = c;
    ++playbackStarts;
}
void soundWorker(Connection, bool) {
    abort();
}
void clipboardWorker(Connection c, HWND, DWORD stamp) {
    auto owners = ++clipboardOwners;
    assert(testDuplex && stamp == 37 && owners == 1);
    while (!c->stop)
        Sleep(5);
    --clipboardOwners;
}
} // namespace luma
namespace {
using namespace host_fixture;
DWORD threadId;
HWND home;
template <typename F> void dispatchFixture(F step) {
    assert(!fixturePending);
    fixtureStep = std::move(step);
    fixturePending = 1;
    assert(PostThreadMessageW(threadId, fixtureDispatch, 0, 0));
    until([] { return !fixturePending; }, "shared input dispatch");
    fixtureStep = {};
}
static void tagged(HWND target, UINT msg, WPARAM w = 0, LPARAM l = 0, ULONG_PTR tag = 0) {
    dispatchFixture([&](MSG& next) {
        queuedOrigin = tag ? tag : sharedPointerOrigin.load();
        next.hwnd = target;
        next.message = msg;
        next.wParam = w;
        next.lParam = l;
        next.pt = {GET_X_LPARAM(l), GET_Y_LPARAM(l)};
        if (msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST && msg != WM_MOUSEWHEEL)
            ClientToScreen(target, &next.pt);
    });
}
static void taggedClick(HWND target, ULONG_PTR tag = 0) {
    RECT r{};
    assert(target && IsWindowVisible(target) && GetClientRect(target, &r));
    auto center = MAKELPARAM(r.right / 2, r.bottom / 2);
    tagged(target, WM_LBUTTONDOWN, MK_LBUTTON, center, tag);
    tagged(target, WM_LBUTTONUP, 0, center, tag);
}
static void taggedButton(int id, ULONG_PTR tag = 0) {
    taggedClick(GetDlgItem(home, id), tag);
}
static void checkConnectedCard(const std::string& ip, bool incoming, bool outgoing) {
    dispatchFixture([&](MSG&) {
        auto card = app.directory.find(ip);
        assert(card && card->incoming == incoming && card->outgoing == outgoing);
        for (unsigned slot = 0; slot < ui::maxTiles; ++slot) {
            if (app.directory.at(slot) != card)
                continue;
            auto btn = app.control(TileBase + slot);
            assert(IsWindowVisible(app.control(CopyBase + slot)));
            assert(bool(IsWindowVisible(btn)) == !card->connected());
            if (card->connected()) {
                assert(!IsWindowEnabled(btn) && card->status() == "已连接");
                assert(text(btn).starts_with(L"已连接 "));
            }
            return;
        }
        assert(false && "expected card on current page");
    });
}
static LPARAM captionPoint(HWND, int);
HWND findOwn(const wchar_t* name);
static void sharedChoiceClick(HWND w, int id, unsigned value) {
    auto combo = GetDlgItem(w, id);
    COMBOBOXINFO info{};
    info.cbSize = sizeof(info);
    assert(GetComboBoxInfo(combo, &info) && info.hwndList);
    taggedClick(combo);
    assert(SendMessageW(combo, CB_GETDROPPEDSTATE, 0, 0));
    RECT row{};
    assert(SendMessageW(info.hwndList, LB_GETITEMRECT, value, (LPARAM)&row) != LB_ERR);
    auto point = MAKELPARAM((row.left + row.right) / 2, (row.top + row.bottom) / 2);
    // Dispatch all three through the normal message loop, without pumping
    // unrelated system pointer moves while a native popup holds capture.
    dispatchFixture([&](MSG& next) {
        queuedOrigin = sharedPointerOrigin.load();
        assert(SendMessageW(info.hwndList, LB_ITEMFROMPOINT, 0, point) == value);
        next.hwnd = info.hwndList;
        next.message = WM_MOUSEMOVE;
        next.lParam = point;
        next.pt = {GET_X_LPARAM(point), GET_Y_LPARAM(point)};
        ClientToScreen(next.hwnd, &next.pt);
        fixtureGesture = {next, next};
        fixtureGesture[0].message = WM_LBUTTONDOWN;
        fixtureGesture[0].wParam = MK_LBUTTON;
        fixtureGesture[1].message = WM_LBUTTONUP;
    });
    const auto selected = SendMessageW(combo, CB_GETCURSEL, 0, 0);
    const auto dropped = SendMessageW(combo, CB_GETDROPPEDSTATE, 0, 0);
    if (selected != value || dropped)
        fprintf(stderr, "Combo %d expected row %u, selected %d, open %d, hit %d\n", id, value, int(selected),
                int(dropped), int(SendMessageW(info.hwndList, LB_ITEMFROMPOINT, 0, point)));
    assert(selected == value && !dropped);
}
static void sharedPanels() {
    const auto calls = fixtureCalls.load(), pushes = accessPushes.load();
    const auto clip = fakeClipboard;
    auto panel = [](int id, int child) {
        taggedButton(id);
        auto w = findOwn(L"#32770");
        assert(w && GetWindow(w, GW_OWNER) == home && GetDlgItem(w, child) &&
               "authenticated sidebar click did not open the requested panel");
        assert(IsWindowEnabled(home));
        return w;
    };
    auto done = [](HWND w, int id = IDOK) {
        taggedClick(GetDlgItem(w, id));
        assert(!IsWindow(w));
    };
    auto localOnly = [](HWND w, int id) {
        auto child = GetDlgItem(w, id);
        assert(!child || !IsWindowVisible(child) || !IsWindowEnabled(child));
        tagged(w, WM_COMMAND, id, (LPARAM)child);
        assert(IsWindowVisible(w));
    };
    auto web = panel(WebAccess, WEB_TITLE);
    assert(text(web).find(L"浏览器访问") != wstring::npos);
    for (auto id : {WEB_NAME, WEB_CREATE, WEB_CONTROL, WEB_TOGGLE, WEB_ROTATE, WEB_REMOVE, WEB_RENEW,
                    WEB_COPY, WEB_COPY_ONLY})
        localOnly(web, id);
    assert(!text(GetDlgItem(web, WEB_TITLE)).empty());
    taggedClick(GetDlgItem(web, WEB_REFRESH));
    done(web);
    auto access = panel(Access, VERIFY_TITLE);
    assert(text(access).find(L"访问管理") != wstring::npos);
    for (auto id : {NEW_PASSWORD, REPEAT_PASSWORD, UNATTENDED, PERSONAL_ACCESS, REQUIRE_PROMPT, LOGIN_ITEM,
                    SHARE_NETWORK, REMOVE_DEVICE, TRUST_ALLOW})
        localOnly(access, id);
    auto close = captionPoint(access, HTCLOSE);
    tagged(access, WM_NCLBUTTONDOWN, HTCLOSE, close);
    tagged(access, WM_NCLBUTTONUP, HTCLOSE, close);
    assert(!IsWindow(access));
    auto files = panel(Files, FILE_STATUS);
    localOnly(files, FILE_ACCEPT);
    localOnly(files, FILE_CANCEL);
    assert(!text(GetDlgItem(files, FILE_STATUS)).empty());
    done(files, IDCANCEL);
    auto settings = panel(Prefs, PROFILE);
    for (auto id : {SYNC_CLIP, SYNC_FILES, SYSTEM_AUDIO, LINK_MODE, PUNCH, FORGET})
        localOnly(settings, id);
    assert(SendDlgItemMessageW(settings, LINK_MODE, CB_GETCOUNT, 0, 0) == 1);
    assert(text(GetDlgItem(settings, LINK_MODE)) == L"由控制端选择");
    assert(text(GetDlgItem(settings, PUNCH)).empty());
    for (auto id : {PROFILE, CODEC, RATE, SHARP, ADAPT, MAPPING, SMOOTHING})
        assert(IsWindowEnabled(GetDlgItem(settings, id)));
    bool map = IsDlgButtonChecked(settings, MAPPING);
    const auto stale = sharedPointerOrigin.load();
    dispatchFixture([](MSG&) { renewPointerOrigin(); });
    taggedClick(GetDlgItem(settings, MAPPING), stale);
    dispatchFixture([](MSG&) { app.inbound.recovering = true; });
    taggedClick(GetDlgItem(settings, MAPPING));
    taggedClick(GetDlgItem(settings, IDOK));
    dispatchFixture([](MSG&) {
        app.inbound.recovering = false;
        app.inbound.features |= LD_VIEW_ONLY;
    });
    taggedClick(GetDlgItem(settings, MAPPING));
    taggedClick(GetDlgItem(settings, IDOK));
    dispatchFixture([](MSG&) { app.inbound.features &= ~LD_VIEW_ONLY; });
    assert(IsWindow(settings) && bool(IsDlgButtonChecked(settings, MAPPING)) == map);
    taggedClick(GetDlgItem(settings, MAPPING));
    assert(bool(IsDlgButtonChecked(settings, MAPPING)) != map);
    tagged(settings, WM_COMMAND, IDOK);
    assert(IsWindow(settings));
    done(settings, IDCANCEL);
    Options saved;
    dispatchFixture([&](MSG&) {
        assert(app.options.map == map && app.inbound.active() && !app.editing && !app.approval);
        saved = app.options;
    });
    files = panel(Files, FILE_CONFIG);
    taggedClick(GetDlgItem(files, FILE_CONFIG));
    settings = findOwn(L"#32770");
    assert(!IsWindow(files) && GetDlgItem(settings, RATE));
    auto rate = GetDlgItem(settings, RATE);
    taggedClick(rate);
    for (auto key : {'1', '5', '1', 'A'})
        tagged(rate, WM_KEYDOWN, key);
    assert(text(rate) == L"151");
    taggedClick(GetDlgItem(settings, IDOK));
    assert(IsWindow(settings) && text(GetDlgItem(settings, ACCESS_FOOTER)).find(L"150") != wstring::npos);
    auto adjust = [&](unsigned profile, unsigned codec, unsigned mbps) {
        sharedChoiceClick(settings, PROFILE, profile);
        sharedChoiceClick(settings, CODEC, codec);
        auto field = GetDlgItem(settings, RATE);
        taggedClick(field);
        tagged(field, WM_KEYDOWN, VK_BACK);
        if (mbps)
            for (auto digit : std::to_string(mbps))
                tagged(field, WM_KEYDOWN, digit);
        for (auto id : {MAPPING, ADAPT, SHARP, SMOOTHING})
            taggedClick(GetDlgItem(settings, id));
        done(settings);
    };
    auto expected = saved;
    expected.profile = saved.profile == 2 ? 1 : 2;
    expected.codec = saved.codec == 1 ? 2 : 1;
    expected.rate = 75;
    expected.adaptive = !saved.adaptive;
    expected.sharp = !saved.sharp;
    expected.map = !saved.map;
    expected.smoothing = !saved.smoothing;
    adjust(expected.profile, expected.codec, expected.rate);
    dispatchFixture([&](MSG&) {
        assert(app.options == expected && app.inbound.active() && !app.outbound.link);
        assert(getNumber(L"Profile", 99, 6) == expected.profile && getNumber(L"Rate", 0, 150) == 75);
    });
    settings = panel(Prefs, PROFILE);
    adjust(saved.profile, saved.codec, saved.rate);
    dispatchFixture([&](MSG&) { assert(app.options == saved && !app.pendingRebind); });
    puts("PASS Windows remote profile, codec, bitrate and keyboard edits preserve the current link");
    assert(fixtureCalls == calls && accessPushes == pushes && fakeClipboard == clip);
    puts("PASS Windows remote sidebar opens browser, access, files and keyboard panels without new grants");
}
static void taggedFrame(int hit) {
    auto point = captionPoint(home, hit);
    tagged(home, WM_NCLBUTTONDOWN, hit, point);
    tagged(home, WM_NCLBUTTONUP, hit, point);
}
static void sharedDashboard() {
    until([] { return connectedTips && registeredIcon && !IsWindowVisible(home); }, "automatic tray handoff");
    auto tips = connectedTips.load();
    SendMessageW(home, WM_COMMAND, tray::Home, 0);
    if (!IsDlgButtonChecked(home, AutoDiscover))
        SendDlgItemMessageW(home, AutoDiscover, BM_CLICK, 0, 0);
    SendMessageW(home, WM_COMMAND, NavHome, 0);
    checkConnectedCard("192.168.1.36", true, false);
    taggedButton(CopyBase);
    assert(fakeClipboard.empty());
    std::vector<std::wstring> saved;
    POINT scroll{};
    dispatchFixture([&](MSG&) {
        saved = app.history;
        for (int i = 1; i <= 10; ++i)
            app.history.push_back(L"192.168.55." + std::to_wstring(i));
        app.reloadDevices();
        assert(app.directory.pages() > 1 && app.directory.page() == 0);
        scroll = {px(app.metrics.x + 38), px(app.metrics.grid + 35)};
        ClientToScreen(home, &scroll);
    });
    auto wheel = MAKELPARAM(scroll.x, scroll.y);
    tagged(home, WM_MOUSEWHEEL, MAKEWPARAM(0, -60), wheel);
    dispatchFixture([](MSG&) { assert(app.directory.page() == 0); });
    tagged(home, WM_MOUSEWHEEL, MAKEWPARAM(0, -60), wheel);
    dispatchFixture([](MSG&) { assert(app.directory.page() == 1); });
    taggedButton(PrevPage);
    dispatchFixture([](MSG&) { assert(app.directory.page() == 0); });
    taggedButton(NextPage);
    tagged(home, WM_MOUSEWHEEL, MAKEWPARAM(0, 120), wheel);
    dispatchFixture([&](MSG&) {
        assert(app.directory.page() == 0);
        app.history = saved;
        app.reloadDevices();
    });
    auto calls = fixtureCalls.load();
    SetDlgItemTextW(home, Peer, L"192.168.1.36");
    SetDlgItemTextW(home, Pin, L"00123456");
    SendMessageW(home, WM_COMMAND, Connect, 0);
    assert(fixtureCalls == calls);
    taggedButton(TabBase + 2, sharedInputOrigin);
    auto stale = sharedPointerOrigin.load();
    dispatchFixture([](MSG&) { renewPointerOrigin(); });
    taggedButton(TabBase + 2, stale);
    dispatchFixture([](MSG&) { assert(app.directory.selected() == ui::Filter::All); });
    taggedButton(TabBase + int(ui::Filter::Vpn));
    dispatchFixture([](MSG&) {
        assert(app.directory.selected() == ui::Filter::Vpn &&
               "the dashboard swallowed an authenticated click");
    });
    taggedButton(TileBase);
    dispatchFixture([](MSG&) { assert(app.previewDevice == "100.90.12.35"); });
    assert(text(GetDlgItem(home, Peer)) == L"192.168.1.36" && text(GetDlgItem(home, Pin)) == L"00123456");
    taggedButton(NavHome);
    taggedButton(DeviceSearch);
    auto edit = GetDlgItem(home, DeviceSearch);
    for (auto key : {'N', 'E', 'T'})
        tagged(edit, WM_KEYDOWN, key);
    assert(text(edit) == L"NET");
    tagged(edit, WM_KEYDOWN, VK_BACK);
    assert(text(edit) == L"NE");
    tagged(edit, WM_KEYDOWN, VK_ESCAPE);
    assert(text(edit).empty());
    taggedButton(Browse);
    dispatchFixture([](MSG&) { assert(!app.finder); });
    checkConnectedCard("192.168.1.36", true, false);
    taggedButton(FindLan);
    dispatchFixture([](MSG&) { assert(app.finder); });
    taggedButton(Refresh);
    sharedPanels();
    taggedButton(HostDetails);
    dispatchFixture([](MSG&) { assert(app.showHostStats && !app.editing); });
    taggedButton(HostDetails);
    dispatchFixture([](MSG&) { assert(!app.showHostStats); });
    for (int id : {Host, Connect, Request, AutoDiscover, Pin}) {
        taggedButton(id);
        dispatchFixture([](MSG&) {
            assert(app.inbound.active() && !app.outbound.link && !app.approval && !app.editing);
            assert(app.status.find(L"仅限本机") != wstring::npos);
        });
    }
    tagged(home, WM_COMMAND, tray::Exit);
    tagged(home, WM_COMMAND, tray::EndVisitor);
    tagged(home, WM_COMMAND, WebAccess);
    tagged(home, WM_CLOSE);
    tagged(home, WM_HOTKEY, 901);
    tagged(home, WM_KEYDOWN, 'Q');
    tagged(GetDlgItem(home, Pin), WM_KEYDOWN, '8');
    dispatchFixture([](MSG&) {
        queuedOrigin = sharedPointerOrigin.load();
        SendDlgItemMessageW(home, Pin, WM_CHAR, 'X', 0);
        SendDlgItemMessageW(home, Pin, WM_SETTEXT, 0, (LPARAM)L"must not replace");
        auto was = IsDlgButtonChecked(home, AutoDiscover);
        SendDlgItemMessageW(home, AutoDiscover, BM_CLICK, 0, 0);
        assert(IsDlgButtonChecked(home, AutoDiscover) == was);
    });
    assert(text(GetDlgItem(home, Pin)) == L"00123456");
    assert(fixtureCalls == calls && IsWindowVisible(home));
    dispatchFixture([](MSG&) { app.inbound.recovering = true; });
    taggedButton(Prefs);
    assert(!findOwn(L"#32770"));
    taggedButton(ParkHome);
    taggedButton(TabBase + 2);
    dispatchFixture([](MSG&) {
        assert(app.directory.selected() == ui::Filter::All && !app.homeParked);
        app.inbound.recovering = false;
        app.inbound.readonly = true;
    });
    taggedButton(WebAccess);
    assert(!findOwn(L"#32770"));
    taggedButton(ParkHome);
    taggedButton(TabBase + 2);
    dispatchFixture([](MSG&) {
        assert(app.directory.selected() == ui::Filter::All && !app.homeParked);
        app.inbound.readonly = false;
    });
    taggedFrame(HTMAXBUTTON);
    assert(IsZoomed(home));
    taggedFrame(HTMAXBUTTON);
    assert(!IsZoomed(home));
    auto min = captionPoint(home, HTMINBUTTON);
    tagged(home, WM_NCLBUTTONDOWN, HTMINBUTTON, min);
    tagged(GetDlgItem(home, ParkHome), WM_LBUTTONUP, 0, MAKELPARAM(6, 6));
    assert(IsWindowVisible(home) && !IsIconic(home));
    auto caption = captionPoint(home, HTCAPTION);
    RECT before{}, after{};
    GetWindowRect(home, &before);
    tagged(home, WM_NCLBUTTONDOWN, HTCAPTION, caption);
    auto moved = MAKELPARAM(GET_X_LPARAM(caption) + 17, GET_Y_LPARAM(caption) + 9);
    tagged(home, WM_NCMOUSEMOVE, HTCAPTION, moved);
    tagged(home, WM_NCLBUTTONUP, HTCAPTION, moved);
    GetWindowRect(home, &after);
    assert(after.left == before.left + 17 && after.top == before.top + 9);
    for (int hit : {HTCLOSE, HTMINBUTTON, HTCLIENT}) {
        if (hit == HTCLIENT)
            taggedButton(ParkHome);
        else
            taggedFrame(hit);
        assert(!IsWindowVisible(home) && registeredIcon);
        auto marker = sharedPointerOrigin.load();
        tagged(home, tray::callback, 0, MAKELPARAM(NIN_SELECT, tray::id));
        assert(!IsWindowVisible(home));
        sharedShell::action(marker, true, true);
        sharedShell::action(marker, true, false);
        tagged(home, tray::callback, 0, MAKELPARAM(WM_CONTEXTMENU, tray::id));
        tagged(home, tray::callback, 0, MAKELPARAM(NIN_SELECT, tray::id + 1));
        assert(!IsWindowVisible(home));
        if (hit == HTCLIENT)
            SendMessageW(home, tray::callback, tray::id, WM_LBUTTONUP);
        else
            tagged(home, tray::callback, 0, MAKELPARAM(NIN_SELECT, tray::id));
        assert(IsWindowVisible(home) && !IsIconic(home));
        sharedShell::lastAction = 0;
    }
    registeredIcon = shellReady = false;
    SendMessageW(home, WM_TIMER, tray::check, 0);
    taggedButton(ParkHome);
    assert(IsIconic(home) && !registeredIcon);
    shellReady = true;
    SendMessageW(home, WM_TIMER, tray::check, 0);
    SendMessageW(home, WM_COMMAND, tray::Home, 0);
    assert(registeredIcon && !IsIconic(home) && connectedTips == tips && fixtureCalls == calls);
    SetDlgItemTextW(home, Pin, L"");
    puts("PASS Windows authenticated dashboard input, guarded commands, caption drag and taskbar fallback");
    puts("PASS Windows remote tray restore requires one current click and cannot open the command menu");
    // Leave an unsaved edit open across the disconnect. ready() must observe
    // its destruction before the next visitor is accepted.
    taggedButton(Prefs);
    auto temporary = findOwn(L"#32770");
    assert(temporary && GetDlgItem(temporary, MAPPING));
    taggedClick(GetDlgItem(temporary, MAPPING));
}
struct Lookup {
    const wchar_t* cls;
    HWND result{};
};
HWND findOwn(const wchar_t* name) {
    Lookup query{name};
    EnumThreadWindows(
        threadId,
        [](HWND w, LPARAM value) -> BOOL {
            auto& result = *reinterpret_cast<Lookup*>(value);
            wchar_t cls[80]{};
            if (IsWindowVisible(w) && GetClassNameW(w, cls, 80) && !wcscmp(cls, result.cls)) {
                result.result = w;
                return FALSE;
            }
            return TRUE;
        },
        (LPARAM)&query);
    return query.result;
}
HWND dialog() {
    HWND window = nullptr;
    until(
        [&] {
            window = findOwn(L"#32770");
            return window != nullptr;
        },
        "dialog");
    return window;
}
void command(HWND w, int id) {
    PostMessageW(w, WM_COMMAND, MAKEWPARAM(id, BN_CLICKED), LPARAM(GetDlgItem(w, id)));
}
void trayLifecycle() {
    assert(registeredIcon && additions == 1 && !removals);
    assert(GetMenuState(GetSystemMenu(home, FALSE), tray::Exit, MF_BYCOMMAND) != UINT(-1));
    SendMessageW(home, WM_SYSCOMMAND, SC_MINIMIZE, 0);
    assert(!IsWindowVisible(home) && registeredIcon);
    SendMessageW(home, tray::callback, tray::id + 1, WM_LBUTTONUP);
    assert(!IsWindowVisible(home));
    SendMessageW(home, tray::callback, tray::id, WM_LBUTTONUP);
    assert(IsWindowVisible(home) && !IsIconic(home));
    SendMessageW(home, WM_CLOSE, 0, 0);
    assert(IsWindow(home) && !IsWindowVisible(home));
    registeredIcon = false;
    SendMessageW(home, RegisterWindowMessageW(L"TaskbarCreated"), 0, 0);
    assert(!IsWindowVisible(home) && registeredIcon && additions == 2);
    registeredIcon = false;
    SendMessageW(home, WM_TIMER, tray::check, 0);
    assert(!IsWindowVisible(home) && registeredIcon && additions == 3);
    SendMessageW(home, tray::callback, 0, MAKELPARAM(NIN_KEYSELECT, tray::id));
    assert(IsWindowVisible(home) && !IsIconic(home));
    SendMessageW(home, WM_CLOSE, 0, 0);
    registeredIcon = shellReady = false;
    SendMessageW(home, WM_TIMER, tray::check, 0);
    assert(IsWindowVisible(home) && IsIconic(home) && !registeredIcon);
    SendMessageW(home, tray::activate, 0, 0);
    assert(IsWindowVisible(home) && !IsIconic(home));
    SendMessageW(home, WM_CLOSE, 0, 0);
    assert(IsWindowVisible(home) && IsIconic(home) && !registeredIcon);
    shellReady = true;
    SendMessageW(home, WM_TIMER, tray::check, 0);
    SendMessageW(home, WM_COMMAND, tray::Home, 0);
    assert(IsWindowVisible(home) && !IsIconic(home) && registeredIcon);
    SendMessageW(home, WM_COMMAND, tray::Stop, 0);
    assert(!fixtureCalls);
    puts("PASS Windows tray: close, minimize, mouse and keyboard restore, Explorer restart and fallback");
}
static LPARAM captionPoint(HWND window, int hit) {
    RECT r{};
    assert(GetWindowRect(window, &r));
    for (int y = 12; y < 70; y += 6) {
        for (int x = 8; x < 256; x += 5) {
            auto p = MAKELPARAM(r.right - x, r.top + y);
            if (SendMessageW(window, WM_NCHITTEST, 0, p) == hit)
                return p;
        }
    }
    assert(false && "home window needs a native caption hit");
    return 0;
}
void taggedTitleClick(bool allowed, HWND viewerWindow = nullptr) {
    SendMessageW(home, WM_COMMAND, tray::Home, 0);
    auto point = captionPoint(home, HTMINBUTTON);
    auto send = [](HWND window, UINT msg, WPARAM wp, LPARAM lp) {
        fixtureOrigin = sharedPointerOrigin.load();
        SendMessageW(window, msg, wp, lp);
        fixtureOrigin = 0;
    };
    send(home, WM_NCLBUTTONUP, HTMINBUTTON, point);
    send(home, WM_NCLBUTTONDOWN, HTMINBUTTON, 0);
    send(home, WM_NCLBUTTONUP, HTMINBUTTON, point);
    send(home, WM_NCLBUTTONDOWN, HTCLOSE, point);
    send(home, WM_NCLBUTTONUP, HTCLOSE, point);
    send(home, WM_SYSCOMMAND, SC_MINIMIZE, 0);
    send(home, WM_COMMAND, tray::Exit, 0);
    send(home, WM_CLOSE, 0, 0);
    assert(IsWindowVisible(home) && !IsIconic(home));
    if (viewerWindow) {
        auto v = captionPoint(viewerWindow, HTMINBUTTON);
        send(viewerWindow, WM_NCLBUTTONDOWN, HTMINBUTTON, v);
        send(viewerWindow, WM_NCLBUTTONUP, HTMINBUTTON, v);
        assert(IsWindowVisible(viewerWindow) && !IsIconic(viewerWindow));
    }
    send(home, WM_NCLBUTTONDOWN, HTMINBUTTON, point);
    send(home, WM_NCLBUTTONUP, HTMINBUTTON, point);
    assert(bool(IsWindowVisible(home)) == !allowed);
    if (allowed)
        SendMessageW(home, WM_COMMAND, tray::Home, 0);
    assert(IsWindowVisible(home) && registeredIcon);
}
void ready() {
    until(
        [] {
            return IsWindowEnabled(GetDlgItem(home, CopyPIN)) && IsWindowEnabled(GetDlgItem(home, Access)) &&
                   !findOwn(L"#32770");
        },
        "waiting for access");
}
HWND edit() {
    command(home, Access);
    HWND w = dialog();
    assert(GetDlgItem(w, UNATTENDED));
    return w;
}

void staleViewer() {
    using namespace luma;
    App a;
    a.home = CreateWindowW(L"STATIC", L"Test home", WS_OVERLAPPEDWINDOW, 0, 0, 180, 110, nullptr, nullptr,
                           nullptr, nullptr);
    a.viewer = CreateWindowW(L"STATIC", L"Test remote", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 0, 0, 180, 110,
                             nullptr, nullptr, nullptr, nullptr);
    assert(a.home && a.viewer && IsWindowVisible(a.viewer) && !IsWindowVisible(a.home));
    auto idle = a.trayMenu();
    assert(idle && GetMenuState(idle, tray::Stop, MF_BYCOMMAND) & MF_GRAYED);
    assert(GetMenuState(idle, tray::Desktop, MF_BYCOMMAND) == UINT(-1));
    assert(GetMenuState(idle, tray::Exit, MF_BYCOMMAND) != UINT(-1));
    DestroyMenu(idle);
    a.outbound.jobs = std::make_shared<Jobs>();
    a.outbound.jobs->count = 1; // A presentation thread still owns its swap chain.
    a.outbound.link = std::make_shared<Link>(nullptr);
    a.outbound.link->stop = true;
    a.outbound.live = true;
    a.outbound.peer = L"secret-should-not-be-shown";
    auto menu = a.trayMenu();
    assert(menu && GetMenuState(menu, tray::Desktop, MF_BYCOMMAND) != UINT(-1));
    assert(!(GetMenuState(menu, tray::Disconnect, MF_BYCOMMAND) & MF_GRAYED));
    assert(a.trayStatus().find(a.outbound.peer) == wstring::npos);
    DestroyMenu(menu);
    a.outbound.recovering = true;
    menu = a.trayMenu();
    wchar_t line[180]{};
    assert(GetMenuStringW(menu, 1, line, 180, MF_BYPOSITION));
    assert(wstring(line) == L"远程 · 正在重连" && (GetMenuState(menu, 1, MF_BYPOSITION) & MF_GRAYED));
    assert(a.trayStatus().find(a.outbound.peer) == wstring::npos);
    DestroyMenu(menu);
    a.outbound.recovering = false;
    a.ended(a.outbound, L"transport test ended", true);
    assert(!IsWindowVisible(a.viewer) && IsWindowVisible(a.home));
    assert(a.status.find(L"transport test ended") != std::wstring::npos);
    assert(a.outbound.closing && IsWindow(a.viewer));
    a.outbound.jobs->count = 0;
    a.tick();
    assert(!a.viewer && !a.outbound.link && !a.outbound.closing && IsWindowVisible(a.home));
    DestroyWindow(a.home);
    puts("PASS lost connection hides stale image while presentation drains and shows cause");
}
void firstFrameFailure() {
    using namespace luma;
    for (bool manual : {false, true}) {
        App a;
        auto style = WS_OVERLAPPEDWINDOW | WS_VISIBLE;
        a.home =
            CreateWindowW(L"STATIC", L"Test home", style, 0, 0, 180, 110, nullptr, nullptr, nullptr, nullptr);
        a.viewer =
            CreateWindowW(L"STATIC", L"Test view", style, 0, 0, 180, 110, nullptr, nullptr, nullptr, nullptr);
        assert(a.home && a.viewer);
        a.outbound.link = std::make_shared<Link>(nullptr);
        a.outbound.link->stop = true;
        a.outbound.live = true;
        a.outbound.jobs = std::make_shared<Jobs>();
        a.outbound.jobs->count = 1;
        a.trayIcon.attach(a.home, GetModuleHandleW(nullptr), nullptr);
        a.pendingAutoPark = 2;
        a.autoPark();
        assert(a.homeParked && !IsWindowVisible(a.home) && IsWindowVisible(a.viewer));
        if (manual)
            a.park(a.viewer);
        a.ended(a.outbound, L"已断开", false);
        assert(!IsWindowVisible(a.viewer));
        assert(a.homeParked == manual && !!IsWindowVisible(a.home) == !manual);
        a.outbound.jobs->count = 0;
        a.tick();
        assert(!a.viewer && !a.outbound.link && !!IsWindowVisible(a.home) == !manual);
        assert(a.bad && a.status.find(L"画面") != wstring::npos);
        a.trayIcon.detach();
        DestroyWindow(a.home);
    }
    additions = removals = connectedTips = 0;
    puts("PASS first-frame failure restores auto-parked home, retains the reason and respects manual hide");
}
void quitBoth() {
    using namespace luma;
    App a;
    a.home = CreateWindowW(L"STATIC", L"Test quit", WS_OVERLAPPEDWINDOW, 0, 0, 180, 110, nullptr, nullptr,
                           nullptr, nullptr);
    assert(a.home);
    for (auto slot : {&a.inbound, &a.outbound}) {
        slot->link = std::make_shared<Link>(nullptr);
        slot->link->stop = true;
        slot->live = true;
        slot->jobs = std::make_shared<Jobs>();
        slot->jobs->count = 1;
    }
    a.quit();
    assert(a.inbound.closing && a.outbound.closing && IsWindow(a.home));
    a.outbound.jobs->count = 0;
    a.tick();
    assert(!a.outbound.link && a.inbound.link && IsWindow(a.home));
    a.inbound.jobs->count = 0;
    a.tick();
    assert(!a.inbound.link && !IsWindow(a.home));
    puts("PASS Windows quit keeps the owner alive until both worker groups drain");
}
void unavailableCredentials() {
    using namespace luma;
    App a;
    a.home = CreateWindowW(L"STATIC", L"Unavailable credentials", WS_OVERLAPPEDWINDOW, 0, 0, 100, 80, nullptr,
                           nullptr, nullptr, nullptr);
    auto mode = a.make(a.home, L"COMBOBOX", L"", CBS_DROPDOWNLIST, 0, 0, 90, 50, Method);
    auto request = a.make(a.home, L"BUTTON", L"", BS_AUTOCHECKBOX, 0, 0, 90, 25, Request);
    auto input = a.make(a.home, L"EDIT", L"", ES_PASSWORD, 0, 0, 80, 22, Pin);
    assert(a.home && mode && request && input);
    for (auto method : {LD_PIN, LD_PASSWORD}) {
        SendMessageW(mode, CB_ADDSTRING, 0, LPARAM(L"test"));
        SendMessageW(mode, CB_SETCURSEL, method, 0);
        a.changeMethod();
        assert(!IsWindowEnabled(request) && !Button_GetCheck(request));
        assert(text(request).find(L"无法保存") != wstring::npos && IsWindowEnabled(input));
    }
    a.vault.reset(ld_vault_open(nullptr, 0));
    a.changeMethod();
    assert(IsWindowEnabled(request) && Button_GetCheck(request));
    DestroyWindow(a.home);
    puts("PASS locked store explains disabled trust saving, pairing code and password entry stay available");
}
void nativeCombo(HWND owner, int id, bool editable = false) {
    auto combo = GetDlgItem(owner, id);
    auto style = GetWindowLongPtrW(combo, GWL_STYLE);
    assert((style & CBS_OWNERDRAWFIXED) && (style & CBS_HASSTRINGS));
    assert((style & 3) == (editable ? CBS_DROPDOWN : CBS_DROPDOWNLIST));
    COMBOBOXINFO info{};
    info.cbSize = sizeof(info);
    assert(GetComboBoxInfo(combo, &info) && info.hwndList && (!editable || info.hwndItem));
    assert(SendMessageW(combo, CB_GETITEMHEIGHT, 0, 0) >= 25);
    if (editable) {
        for (int i = 0; i < 80; ++i) {
            auto entry = L"10.30.20." + std::to_wstring(i + 10);
            SendMessageW(combo, CB_ADDSTRING, 0, (LPARAM)entry.c_str());
        }
    }
    SendMessageW(combo, CB_SHOWDROPDOWN, TRUE, 0);
    assert(SendMessageW(combo, CB_GETDROPPEDSTATE, 0, 0));
    assert(SendMessageW(info.hwndList, LB_GETCOUNT, 0, 0) == SendMessageW(combo, CB_GETCOUNT, 0, 0));
    if (editable) {
        SendMessageW(combo, CB_SETCURSEL, 66, 0);
        assert(SendMessageW(combo, CB_GETTOPINDEX, 0, 0) > 0);
    }
    SendMessageW(combo, CB_SHOWDROPDOWN, FALSE, 0);
    if (editable) {
        SendMessageW(combo, CB_RESETCONTENT, 0, 0);
        SendMessageW(info.hwndItem, EM_REPLACESEL, TRUE, (LPARAM)L"192.0.2.1");
        assert(text(combo) == L"192.0.2.1");
        SendMessageW(combo, WM_SETTEXT, 0, (LPARAM)L"");
    }
}
void closeDialog(HWND w, int how = IDCANCEL) {
    command(w, how);
    until([&] { return !IsWindow(w); }, "closing dialog");
}
void nativeInput(HWND owner, int id, bool secret = false) {
    auto control = GetDlgItem(owner, id);
    assert(control);
    auto style = GetWindowLongPtrW(control, GWL_STYLE);
    assert(!(style & WS_BORDER) && (style & WS_TABSTOP) && (style & ES_AUTOHSCROLL));
    assert(!(GetWindowLongPtrW(control, GWL_EXSTYLE) & WS_EX_CLIENTEDGE));
    assert(bool(style & ES_PASSWORD) == secret);
    assert(bool(SendMessageW(control, EM_GETPASSWORDCHAR, 0, 0)) == secret);
}
#include "windows-redraw.hpp"
void dashboard() {
    {
        SessionSlot test(false);
        test.origin = "100.90.12.35 · 组网地址 · UDP / QUIC";
        test.destination = "100.90.12.35";
        LDStats s{};
        s.transport = s.route = 1;
        s.routes = s.netbird = 2;
        assert(test.updateRoute(s) && test.viewerTitle().find(L"局域网直连") != wstring::npos);
        assert(!test.updateRoute(s) && test.viewerTitle().find(L"100.90.") == wstring::npos);
        s.route = 3;
        assert(test.updateRoute(s) && test.viewerTitle().find(L"Luma 自动打洞") != wstring::npos);
        s.route = 4;
        s.transport = 2;
        assert(test.updateRoute(s) && test.viewerTitle().find(L"TCP 兜底") != wstring::npos);
        assert(test.viewerTitle().find(L"UDP") == wstring::npos &&
               test.viewerTitle().find(L"100.90.") == wstring::npos);
        s.transport = 1;
        s.route = 5;
        assert(test.updateRoute(s) && test.viewerTitle().find(L"组网中继") != wstring::npos);
        assert(test.viewerTitle().find(L"直连") == wstring::npos);
        s.route = 0;
        assert(test.updateRoute(s) && test.viewerTitle().find(L"100.90.12.35") != wstring::npos);
        assert(test.destination == "100.90.12.35");
    }
    nativeCombo(home, Peer, true);
    nativeInput(home, Pin, true);
    nativeInput(home, DeviceSearch);
    nativeCombo(home, Method);
    nativeCombo(home, Addresses);
    auto initial = bindingKey();
    for (const auto& key : std::vector<std::string>{"netbird", "tailscale", "auto", initial}) {
        auto items = shareMenu();
        auto pos = std::find_if(items.begin(), items.end(), [&](auto& row) { return row.key == key; });
        assert(pos != items.end());
        auto index = int(pos - items.begin());
        SendDlgItemMessageW(home, Addresses, CB_SETCURSEL, index, 0);
        SendMessageW(home, WM_COMMAND, MAKEWPARAM(Addresses, CBN_SELCHANGE),
                     LPARAM(GetDlgItem(home, Addresses)));
        assert(bindingKey() == key);
        command(home, Refresh);
        assert(SendDlgItemMessageW(home, Addresses, CB_GETCURSEL, 0, 0) == index);
        if (key == "netbird" || key == "auto") {
            auto ips = webAddresses();
            assert(ips.size() == 1 && ips.front() == "100.64.0.10");
        }
        if (key == "tailscale")
            assert(webAddresses().empty());
    }
    puts("PASS Windows sidebar selection matches HTTPS links and survives refresh");
    // A dropdown hover in Wine can change the highlighted row when the
    // popup is dismissed. Give the keyboard test a known starting row.
    assert(SendDlgItemMessageW(home, Method, CB_SETCURSEL, LD_PIN, 0) == LD_PIN);
    SendDlgItemMessageW(home, Method, WM_KEYDOWN, VK_DOWN, 0);
    assert(SendDlgItemMessageW(home, Method, CB_GETCURSEL, 0, 0) == LD_PASSWORD);
    assert(IsDlgButtonChecked(home, Request));
    SendDlgItemMessageW(home, Request, BM_CLICK, 0, 0);
    assert(!IsDlgButtonChecked(home, Request));
    SendDlgItemMessageW(home, Pin, WM_SETTEXT, 0, (LPARAM)L"temporary");
    auto card = GetDlgItem(home, TileBase);
    auto automatic = GetDlgItem(home, AutoDiscover);
    assert(Button_GetCheck(automatic));
    SendMessageW(automatic, BM_CLICK, 0, 0);
    assert(!Button_GetCheck(automatic));
    SendMessageW(automatic, BM_CLICK, 0, 0);
    assert(getNumber(L"AutoDiscover", 0, 1));
    until([&] { return IsWindowVisible(card); }, "inline device cards");
    dispatchFixture([](MSG&) { verifyRedraw(); });
    SendMessageW(home, WM_COMMAND, TabBase + 2, 0);
    assert(text(card).find(L"100.90.12.35") != std::wstring::npos);
    SendDlgItemMessageW(home, DeviceSearch, WM_SETTEXT, 0, (LPARAM)L"other");
    assert(!IsWindowVisible(card));
    SendDlgItemMessageW(home, DeviceSearch, WM_SETTEXT, 0, (LPARAM)L"NETBIRD");
    assert(IsWindowVisible(card));
    SendMessageW(home, WM_COMMAND, TileBase, 0);
    assert(text(GetDlgItem(home, Peer)) == L"100.90.12.35");
    assert(text(GetDlgItem(home, Pin)).empty() && IsWindowEnabled(GetDlgItem(home, Connect)));
    assert(SendDlgItemMessageW(home, Method, CB_GETCURSEL, 0, 0) == LD_PASSWORD);
    assert(!IsDlgButtonChecked(home, Request));
    puts("PASS password-mode refresh preserves the explicit choice not to remember this device");
    SendMessageW(automatic, BM_CLICK, 0, 0);
    assert(!getNumber(L"AutoDiscover", 1, 1));
    SendMessageW(home, WM_COMMAND, NavHome, 0);
    SendDlgItemMessageW(home, Method, WM_KEYDOWN, VK_UP, 0);
    assert(!IsDlgButtonChecked(home, Request));
    command(home, Files);
    auto transfer = dialog();
    assert(GetDlgItem(transfer, FILE_PROGRESS) && !IsWindowEnabled(GetDlgItem(transfer, FILE_ACCEPT)));
    assert(!IsWindowEnabled(GetDlgItem(transfer, FILE_CANCEL)));
    closeDialog(transfer);
    command(home, Prefs);
    auto prefs = dialog();
    nativeCombo(prefs, PROFILE);
    nativeCombo(prefs, CODEC);
    nativeCombo(prefs, LINK_MODE);
    nativeInput(prefs, RATE);
    nativeInput(prefs, PUNCH);
    auto selected = [&] { return unsigned(SendDlgItemMessageW(prefs, LINK_MODE, CB_GETCURSEL, 0, 0)); };
    auto choose = [&](unsigned index) {
        auto combo = GetDlgItem(prefs, LINK_MODE);
        SendMessageW(combo, CB_SETCURSEL, index, 0);
        SendMessageW(prefs, WM_COMMAND, MAKEWPARAM(LINK_MODE, CBN_SELCHANGE), LPARAM(combo));
        assert(selected() == index &&
               text(GetDlgItem(prefs, ACCESS_FOOTER)).find(wide(networkModes[index].hint)) != wstring::npos);
    };
    assert(SendDlgItemMessageW(prefs, LINK_MODE, CB_GETCOUNT, 0, 0) == 3 && selected() == 0);
    assert(text(GetDlgItem(prefs, LINK_TITLE)) == L"我控制其他设备时");
    choose(1);
    assert(!IsWindowEnabled(GetDlgItem(prefs, SYNC_FILES)));
    SendDlgItemMessageW(prefs, SYNC_CLIP, BM_CLICK, 0, 0);
    assert(IsWindowEnabled(GetDlgItem(prefs, SYNC_FILES)));
    SendDlgItemMessageW(prefs, SYNC_FILES, BM_CLICK, 0, 0);
    assert(IsDlgButtonChecked(prefs, SYNC_FILES));
    SendDlgItemMessageW(prefs, SYNC_CLIP, BM_CLICK, 0, 0);
    assert(!IsDlgButtonChecked(prefs, SYNC_FILES) && !IsWindowEnabled(GetDlgItem(prefs, SYNC_FILES)));
    closeDialog(prefs);
    assert(!Options{}.network);
    unsigned prior = 0;
    for (auto i : {1u, 2u, 0u}) {
        command(home, Prefs);
        prefs = dialog();
        assert(selected() == prior);
        choose(i);
        closeDialog(prefs, IDOK);
        auto saved = Options{};
        assert(saved.network == networkModes[i].flags);
        assert((saved.request(false, false).flags & (LD_TCP_ONLY | LD_UDP_ONLY)) == saved.network);
        assert(!(saved.request(true, false).flags & (LD_TCP_ONLY | LD_UDP_ONLY)));
        prior = i;
    }
    puts("PASS Windows network selection, cancel, persisted viewer-only policies");
    puts("PASS Windows native dropdown editing, keyboard and scrolling, NetBird filter, file permissions");
}
int networkRow(HWND w, const std::string& key) {
    auto opts = bindingOptions(bindingKey());
    auto list = GetDlgItem(w, SHARE_NETWORK);
    for (int i = 0; i < SendMessageW(list, CB_GETCOUNT, 0, 0); ++i) {
        unsigned index = unsigned(SendMessageW(list, CB_GETITEMDATA, i, 0));
        assert(index < opts.size());
        if (opts[index].key == key)
            return i;
    }
    return -1;
}
void chooseNetwork(HWND w, const std::string& key) {
    int i = networkRow(w, key);
    assert(i >= 0);
    SendDlgItemMessageW(w, SHARE_NETWORK, CB_SETCURSEL, i, 0);
    SendMessageW(w, WM_COMMAND, MAKEWPARAM(SHARE_NETWORK, CBN_SELCHANGE),
                 LPARAM(GetDlgItem(w, SHARE_NETWORK)));
}
void accessOptions() {
    auto w = edit();
    nativeCombo(w, SHARE_NETWORK);
    nativeInput(w, NEW_PASSWORD, true);
    nativeInput(w, REPEAT_PASSWORD, true);
    if (networkRow(w, "auto") >= 0) {
        chooseNetwork(w, "auto");
        assert(text(GetDlgItem(w, SHARE_HINT)).find(L"Tailscale") != std::wstring::npos);
    }
    assert(SendDlgItemMessageW(w, SHARE_NETWORK, CB_GETCOUNT, 0, 0) >= 3);
    SendDlgItemMessageW(w, LOGIN_ITEM, BM_CLICK, 0, 0);
    assert(IsDlgButtonChecked(w, UNATTENDED) && IsDlgButtonChecked(w, PERSONAL_ACCESS));
    chooseNetwork(w, "netbird");
    assert(text(GetDlgItem(w, SHARE_HINT)).find(L"网页") != std::wstring::npos);
    closeDialog(w);
    w = edit();
    assert(!IsDlgButtonChecked(w, LOGIN_ITEM) && !IsDlgButtonChecked(w, UNATTENDED));
    assert(SendDlgItemMessageW(w, SHARE_NETWORK, CB_GETCURSEL, 0, 0) == networkRow(w, ""));
    chooseNetwork(w, "netbird");
    closeDialog(w, IDOK);
    w = edit();
    assert(SendDlgItemMessageW(w, SHARE_NETWORK, CB_GETCURSEL, 0, 0) == networkRow(w, "netbird"));
    assert(!IsDlgButtonChecked(w, LOGIN_ITEM) && !IsDlgButtonChecked(w, UNATTENDED));
    chooseNetwork(w, "");
    closeDialog(w, IDOK);
    puts("PASS Windows startup and network changes staged until Save, NetBird without unattended access");
}
HWND openBrowser() {
    command(home, WebAccess);
    auto w = dialog();
    assert(GetDlgItem(w, WEB_NAME));
    for (auto [id, msg] : {std::pair{WEB_TITLE, WM_CTLCOLORSTATIC},
                           {WEB_FEEDBACK, WM_CTLCOLORSTATIC},
                           {WEB_CONTROL, WM_CTLCOLORBTN},
                           {WEB_NAME, WM_CTLCOLOREDIT}}) {
        HWND child = GetDlgItem(w, id);
        HDC dc = GetDC(child);
        auto brush = (HBRUSH)SendMessageW(w, msg, WPARAM(dc), LPARAM(child));
        assert(GetObjectType(brush) == OBJ_BRUSH);
        ReleaseDC(child, dc);
    }
    return w;
}
void confirmWebAction(HWND w, int id, bool yes) {
    command(w, id);
    HWND prompt = nullptr;
    until(
        [&] {
            prompt = GetWindow(w, GW_ENABLEDPOPUP);
            return prompt && prompt != w && IsWindowVisible(prompt) && GetDlgItem(prompt, IDOK);
        },
        "browser action confirmation");
    fixtureOrigin = sharedPointerOrigin.load();
    SendMessageW(prompt, WM_COMMAND, IDOK, LPARAM(GetDlgItem(prompt, IDOK)));
    fixtureOrigin = 0;
    assert(IsWindow(prompt) && IsWindowVisible(prompt) && "remote events cannot confirm a local change");
    command(prompt, yes ? IDOK : IDCANCEL);
    until([&] { return !IsWindow(prompt) && IsWindowEnabled(w); }, "browser action completed");
}
void browserAccess() {
    auto w = openBrowser();
    auto canCopy = [&] { return IsWindowEnabled(GetDlgItem(w, WEB_COPY)); };
    auto rights = [&] { return text(GetDlgItem(w, WEB_RIGHTS)); };
    auto feedback = [&] { return text(GetDlgItem(w, WEB_FEEDBACK)); };
    auto click = [&](int id) { SendDlgItemMessageW(w, id, BM_CLICK, 0, 0); };
    nativeInput(w, WEB_NAME);
    nativeCombo(w, WEB_SITES);
    assert(SendDlgItemMessageW(w, WEB_SITES, CB_GETCOUNT, 0, 0) == 2);
    assert(!canCopy() && !IsDlgButtonChecked(w, WEB_CONTROL));
    click(WEB_CREATE);
    assert(webRows(readVault()).empty());
    SetDlgItemTextW(w, WEB_NAME, L"家中平板");
    click(WEB_CREATE);
    auto rows = webRows(readVault());
    assert(rows.size() == 1 && rows[0].viewOnly && rows[0].enabled && canCopy());
    auto fingerprint = webFingerprint(readVault());
    assert(fingerprint.size() == 95);
    assert(rights().find(L"仅查看") != wstring::npos);
    nativeCombo(w, WEB_LIST);
    assert(text(GetDlgItem(w, WEB_COPY)) == L"复制并开始共享");
    assert(text(GetDlgItem(w, WEB_COPY_ONLY)) == L"仅复制");
    assert(IsWindowVisible(GetDlgItem(w, WEB_COPY_ONLY)) && IsWindowEnabled(GetDlgItem(w, WEB_COPY_ONLY)));
    click(WEB_COPY_ONLY); // LUMA_VAULT_TEST prevents touching the system clipboard.
    assert(IsWindow(w) && !fixtureCalls && feedback().find(L"开始共享") != wstring::npos);
    assert(feedback().find(L"已复制") != wstring::npos && feedback().find(L"#") == wstring::npos);
    webDialog::simulateClipboardBusy = true;
    click(WEB_COPY);
    webDialog::simulateClipboardBusy = false;
    assert(IsWindow(w) && !fixtureCalls && canCopy() && feedback().find(L"复制失败") != wstring::npos);
    click(WEB_TOGGLE);
    assert(!canCopy() && !IsWindowEnabled(GetDlgItem(w, WEB_COPY_ONLY)) && !webRows(readVault())[0].enabled);
    click(WEB_TOGGLE);
    SetDlgItemTextW(w, WEB_NAME, L"家中电脑");
    click(WEB_CONTROL);
    click(WEB_CREATE);
    rows = webRows(readVault());
    assert(rows.size() == 2 && rows.front().viewOnly && !rows.back().viewOnly);
    assert(!IsDlgButtonChecked(w, WEB_CONTROL) && rights().find(L"控制") != wstring::npos);
    confirmWebAction(w, WEB_REMOVE, false);
    assert(webRows(readVault()).size() == 2);
    confirmWebAction(w, WEB_ROTATE, true);
    until([&] { return feedback().find(L"已重新生成") != wstring::npos; }, "new link saved");
    confirmWebAction(w, WEB_RENEW, true);
    until([&] { return feedback().find(L"已重新签发") != wstring::npos; }, "certificate saved");
    assert(webFingerprint(readVault()) != fingerprint);
    confirmWebAction(w, WEB_REMOVE, true);
    until([&] { return SendDlgItemMessageW(w, WEB_LIST, CB_GETCOUNT, 0, 0) == 1; }, "remove first link");
    assert(saveBinding("tailscale"));
    click(WEB_COPY);
    assert(IsWindow(w) && !canCopy() && !IsWindowEnabled(GetDlgItem(w, WEB_COPY_ONLY)) && !fixtureCalls);
    assert(saveBinding(""));
    closeDialog(w, IDOK);
    assert(!fixtureCalls);
    w = openBrowser();
    click(WEB_COPY);
    until([&] { return !IsWindow(w) && IsWindowEnabled(GetDlgItem(home, CopyPIN)); },
          "manual browser sharing");
    assert(fixtureCalls == 1 && !enabled(readVault()) && bindingKey().empty() && !getNumber(L"TCP", 1, 1));
    auto checks = rebindChecks.load();
    for (auto i : {2u, 1u, 0u}) {
        command(home, Prefs);
        auto prefs = dialog();
        SendDlgItemMessageW(prefs, LINK_MODE, CB_SETCURSEL, i, 0);
        closeDialog(prefs, IDOK);
        assert(Options{}.network == networkModes[i].flags);
        assert(fixtureCalls == 1 && rebindChecks == checks && IsWindowEnabled(GetDlgItem(home, CopyPIN)));
    }
    puts("PASS Windows viewer preferences leave an active share and its browser service untouched");
    for (int id : {Connect, Peer, Method, Pin, FindLan, Browse, DeviceSearch, AutoDiscover})
        assert(IsWindowEnabled(GetDlgItem(home, id)));
    SendDlgItemMessageW(home, AutoDiscover, BM_CLICK, 0, 0);
    const int online = TabBase + int(ui::Filter::Online);
    SendMessageW(home, WM_COMMAND, online, 0);
    until([&] { return text(GetDlgItem(home, online)) == L"在线 (2)"; }, "heartbeat count");
    assert(IsWindowVisible(GetDlgItem(home, TileBase + 1)) &&
           !IsWindowVisible(GetDlgItem(home, TileBase + 2)));
    RECT onlineFrame{}, searchFrame{};
    assert(GetWindowRect(GetDlgItem(home, online), &onlineFrame));
    assert(GetWindowRect(GetDlgItem(home, DeviceSearch), &searchFrame));
    assert(onlineFrame.right <= searchFrame.left);
    puts("PASS Windows online filter excludes unresponsive VPN peers and fits next to search");
    SendMessageW(home, WM_COMMAND, TabBase + 2, 0);
    until([] { return IsWindowVisible(GetDlgItem(home, TileBase)); }, "VPN while sharing");
    SendMessageW(home, WM_COMMAND, TileBase, 0);
    assert(text(GetDlgItem(home, Peer)) == L"100.90.12.35");
    assert(fixtureCalls == 1 && IsWindowEnabled(GetDlgItem(home, CopyPIN)));
    SendDlgItemMessageW(home, AutoDiscover, BM_CLICK, 0, 0);
    SendMessageW(home, WM_COMMAND, NavHome, 0);
    puts("PASS Windows keeps VPN discovery, manual IP and authentication available while sharing");
    command(home, Host);
    until(
        [] {
            return IsWindowEnabled(GetDlgItem(home, Connect)) && !IsWindowEnabled(GetDlgItem(home, CopyPIN));
        },
        "stop manual sharing");
    w = openBrowser();
    confirmWebAction(w, WEB_REMOVE, true);
    until([&] { return !canCopy() && !IsWindowEnabled(GetDlgItem(w, WEB_RENEW)); }, "remove final link");
    assert(webRows(readVault()).empty());
    closeDialog(w, IDOK);
    puts("PASS Windows copy and share starts manual sharing, copy-only, Done and offline adapters stay idle");
    puts("PASS Windows browser links, creation, control opt-in, copy, rotation, confirmation and removal");
}
Connection outgoingServer(bool fromList) {
    SendMessageW(home, WM_COMMAND, tray::Home, 0);
    auto code = std::to_string(ld_pin());
    auto cfg = config(LD_MAC, 0, 5, LD_AVC, LD_MAP | LD_CLIP | LD_FILES);
    auto c = std::make_shared<Link>(
        loopbackLink(1, "", port + 2, code.c_str(), cfg, nullptr, LD_PIN));
    assert(c->s);
    event(c, LD_READY);
    if (fromList) {
        SendMessageW(home, WM_COMMAND, TabBase + 2, 0);
        until([] { return IsWindowVisible(GetDlgItem(home, TileBase)); }, "visible NetBird row");
        SendMessageW(home, WM_COMMAND, TileBase, 0);
        assert(text(GetDlgItem(home, Peer)) == L"100.90.12.35");
    } else
        SetDlgItemTextW(home, Peer, wide(fixturePeer()).c_str());
    SendDlgItemMessageW(home, Method, CB_SETCURSEL, LD_PIN, 0);
    SendMessageW(home, WM_COMMAND, MAKEWPARAM(Method, CBN_SELCHANGE), LPARAM(GetDlgItem(home, Method)));
    SetDlgItemTextW(home, Pin, wide(code).c_str());
    unsigned count = playbackStarts;
    SendMessageW(home, WM_COMMAND, Connect, 0);
    event(c, LD_APPROVE);
    ld_approve(c->s);
    event(c, LD_LIVE);
    until([&] { return playbackStarts == count + 1 && findOwn(L"LumaView") && !IsWindowVisible(home); },
          "outbound viewer with dashboard in tray");
    SendMessageW(home, WM_COMMAND, tray::Home, 0);
    assert(IsWindowVisible(GetDlgItem(home, ShowViewer)));
    if (fromList)
        checkConnectedCard("100.90.12.35", false, true);
    assert(IsWindowEnabled(GetDlgItem(home, Host)));
    assert(IsWindowEnabled(GetDlgItem(home, Browse)) && IsWindowEnabled(GetDlgItem(home, DeviceSearch)));
    return c;
}
void stoppedViewer() {
    until(
        [] {
            return !findOwn(L"LumaView") && IsWindowEnabled(GetDlgItem(home, Peer)) &&
                   text(GetDlgItem(home, Connect)) == L"直连";
        },
        "stop outbound only");
}

void temporaryWaiting() {
    testDuplex = true;
    SendMessageW(home, WM_COMMAND, Host, 0);
    until([] { return IsWindowEnabled(GetDlgItem(home, CopyPIN)); }, "temporary pairing code waiting");
    for (int id : {WebAccess, Access, Prefs, Method, Request, Pin, Peer, Connect})
        assert(IsWindowEnabled(GetDlgItem(home, id)));
    for (auto method : {LD_PASSWORD, LD_TRUSTED, LD_PIN}) {
        SendDlgItemMessageW(home, Method, CB_SETCURSEL, method, 0);
        SendMessageW(home, WM_COMMAND, MAKEWPARAM(Method, CBN_SELCHANGE), LPARAM(GetDlgItem(home, Method)));
        auto trust = IsWindowEnabled(GetDlgItem(home, Request));
        assert(bool(trust) == (method != LD_TRUSTED));
        assert(bool(IsWindowEnabled(GetDlgItem(home, Pin))) == bool(trust));
        assert(bool(IsDlgButtonChecked(home, Request)) == (method == LD_PASSWORD));
        if (trust) {
            SendDlgItemMessageW(home, Request, BM_CLICK, 0, 0);
            assert(bool(IsDlgButtonChecked(home, Request)) == (method == LD_PIN));
        }
    }
    auto server = outgoingServer(false);
    auto active = findOwn(L"LumaView");
    auto code = mockCode.load();
    assert(code >= 10000000);
    for (int id : {Access, WebAccess, Prefs, Access}) {
        unsigned calls = fixtureCalls;
        assert(IsWindowEnabled(GetDlgItem(home, id)));
        command(home, id);
        auto settings = dialog();
        auto caption = text(settings);
        assert(caption.find(L"已暂停") == wstring::npos);
        assert(IsWindowEnabled(GetDlgItem(home, CopyPIN)) && IsWindowVisible(active));
        closeDialog(settings, id == Access || id == WebAccess ? IDOK : IDCANCEL);
        ready();
        assert(fixtureCalls == calls && !enabled(readVault()) && !accessPushes);
        assert(mockCode == code);
        assert(IsWindowVisible(active) && text(GetDlgItem(home, Connect)) == L"断开连接");
    }
    auto calls = fixtureCalls.load();
    auto previous = starts.load();
    auto addr = "127.0.0.1:" + std::to_string(port);
    SendMessageW(home, WM_CLOSE, 0, 0);
    assert(!IsWindowVisible(home));
    auto client =
        std::make_shared<Link>(loopbackLink(0, addr.c_str(), port + 1, std::to_string(code).c_str(),
                                            config(LD_MAC, 0, 5, LD_AVC, LD_MAP), viewer.get(), LD_PIN));
    assert(client->s);
    auto approval = dialog();
    assert(GetDlgItem(approval, CONSENT_TEXT) && IsWindowVisible(approval));
    assert(!GetWindow(approval, GW_OWNER) && !IsWindowVisible(home));
    command(approval, IDOK);
    joined(client, previous + 1);
    assert(IsWindowVisible(active) && !enabled(readVault()));
    client.reset();
    ready();
    assert(fixtureCalls == calls + 1 && !enabled(readVault()) && IsWindowVisible(active));
    assert(!IsWindowVisible(home));
    SendMessageW(home, WM_COMMAND, tray::Home, 0);
    puts("PASS manual sharing accepts its original code after editing and re-arms after disconnect");
    auto panel = openBrowser();
    previous = starts.load();
    client = std::make_shared<Link>(
        loopbackLink(0, addr.c_str(), port + 1, std::to_string(mockCode.load()).c_str(),
                     config(LD_MAC, 0, 5, LD_AVC, LD_MAP), viewer.get(), LD_PIN));
    assert(client->s);
    until(
        [&] {
            approval = findOwn(L"#32770");
            return approval && approval != panel && GetDlgItem(approval, CONSENT_TEXT);
        },
        "manual approval above browser manager");
    assert(IsWindowVisible(approval) && !GetWindow(approval, GW_OWNER) && !IsWindowEnabled(panel));
    command(approval, IDOK);
    joined(client, previous + 1);
    assert(IsWindowEnabled(panel) && !IsWindowEnabled(home));
    closeDialog(panel);
    client.reset();
    ready();
    until([] { return responding.load(); }, "responder after modal approval");
    assert(IsWindowVisible(active));
    puts("PASS Windows approval remains visible above browser management and with dashboard parked");
    calls = fixtureCalls;
    auto checks = rebindChecks.load();
    busyHandshake = true;
    command(home, Prefs);
    auto prefs = dialog();
    SendDlgItemMessageW(prefs, SYSTEM_AUDIO, BM_CLICK, 0, 0);
    closeDialog(prefs, IDOK);
    until([&] { return rebindChecks >= checks + 2; }, "deferred service settings");
    assert(!responding);
    assert(fixtureCalls == calls && IsWindowEnabled(GetDlgItem(home, CopyPIN)) && IsWindowVisible(active));
    busyHandshake = false;
    until([&] { return fixtureCalls == calls + 1; }, "resume when listener is idle");
    ready();
    assert(IsWindowVisible(active));
    calls = fixtureCalls;
    auto access = edit();
    chooseNetwork(access, "netbird");
    closeDialog(access, IDOK);
    until([&] { return fixtureCalls == calls + 1; }, "apply selected network");
    ready();
    assert(IsWindowVisible(active) && fixtureNetBird > 0);
    access = edit();
    chooseNetwork(access, "");
    closeDialog(access, IDOK);
    until([&] { return fixtureCalls == calls + 2; }, "switch back to all interfaces");
    ready();
    assert(IsWindowVisible(active));
    puts("PASS Windows defers busy rebind and applies settings or network only to the idle listener");
    SendMessageW(home, WM_COMMAND, Host, 0);
    server.reset();
    stoppedViewer();
    assert(IsWindowEnabled(GetDlgItem(home, Request)) && IsWindowEnabled(GetDlgItem(home, Method)));
    testDuplex = false;
    puts("PASS Windows pairing-code wait keeps all management and auth controls available, viewer "
         "uninterrupted");
}
static void sharedFileOffer(const Connection& client) {
    // A test-created empty file beside this executable. Only its display
    // name is announced on loopback. Neither endpoint reads a real clipboard.
    wchar_t exe[MAX_PATH]{}, item[MAX_PATH]{};
    auto size = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    assert(size && size < MAX_PATH && wcsrchr(exe, L'\\'));
    *wcsrchr(exe, L'\\') = 0;
    assert(GetTempFileNameW(exe, L"lui", 0, item));
    auto name = utf8(item);
    auto host = capturedLink.lock();
    assert(host && ld_file_enabled(host->s) && ld_file_enabled(client->s));
    assert(ld_file_offer(client->s, (const uint8_t*)name.c_str(), name.size() + 1));
    until([&] { return ld_file_info(host->s).state == LD_FILES_AVAILABLE; }, "loopback file offer");
    taggedButton(Files);
    auto panel = dialog();
    assert(!IsWindowEnabled(GetDlgItem(panel, FILE_ACCEPT)) &&
           IsWindowEnabled(GetDlgItem(panel, FILE_CANCEL)));
    tagged(panel, WM_COMMAND, FILE_ACCEPT, LPARAM(GetDlgItem(panel, FILE_ACCEPT)));
    tagged(GetDlgItem(panel, FILE_ACCEPT), WM_KEYDOWN, VK_RETURN);
    assert(ld_file_info(host->s).state == LD_FILES_AVAILABLE);
    taggedClick(GetDlgItem(panel, FILE_CANCEL));
    until([&] { return ld_file_info(client->s).state == LD_FILES_CANCELED; }, "cancel loopback offer");
    assert(ld_file_info(host->s).state == LD_FILES_CANCELED);
    taggedClick(GetDlgItem(panel, IDCANCEL));
    assert(!IsWindow(panel) && DeleteFileW(item));
    puts("PASS Windows controlled files panel can cancel a loopback offer but cannot approve receipt");
}
// Pair the UI with two real Rust transports. Media and clipboard callbacks
// count ownership only. No capture, injection or native clipboard access.
void duplex() {
    testDuplex = true;
    constexpr unsigned clipboard = LD_CLIP | LD_FILES;
    using host_fixture::port;
    auto allowClipboard = [&](bool allow) {
        command(home, Prefs);
        auto panel = dialog();
        if (bool(IsDlgButtonChecked(panel, SYNC_CLIP)) != allow)
            SendDlgItemMessageW(panel, SYNC_CLIP, BM_CLICK, 0, 0);
        if (allow && !IsDlgButtonChecked(panel, SYNC_FILES))
            SendDlgItemMessageW(panel, SYNC_FILES, BM_CLICK, 0, 0);
        closeDialog(panel, IDOK);
    };
    auto startInbound = [&] {
        SendMessageW(home, WM_COMMAND, Host, 0);
        ready();
    };
    auto stopInbound = [&](bool emergency = false) {
        if (emergency) {
            assert(simulatedStopShortcut);
            SendMessageW(home, WM_HOTKEY, 901, 0);
        } else
            SendMessageW(home, WM_COMMAND, Host, 0);
        until(
            [] {
                return text(GetDlgItem(home, Host)) == L"开始共享" &&
                       IsWindowEnabled(GetDlgItem(home, Host)) && !IsWindowEnabled(GetDlgItem(home, CopyPIN));
            },
            "stop inbound only");
        assert(!simulatedStopShortcut);
    };
    auto incomingClient = [&] {
        auto address = "127.0.0.1:" + std::to_string(port);
        auto cfg = config(LD_MAC, 0, 5, LD_AVC, LD_MAP | clipboard);
        auto count = starts.load();
        auto bubbles = connectedTips.load();
        auto c = std::make_shared<Link>(loopbackLink(0, address.c_str(), port + 1, phrase.c_str(), cfg,
                                                     host_fixture::viewer.get(), LD_PASSWORD));
        assert(c->s);
        joined(c, count + 1);
        until([&] { return !IsWindowVisible(home) && connectedTips == bubbles + 1; },
              "new incoming connection only parks the home window");
        SendMessageW(home, WM_COMMAND, tray::Home, 0);
        assert(IsWindowVisible(home));
        return c;
    };
    allowClipboard(true);
    if (!IsDlgButtonChecked(home, AutoDiscover))
        SendDlgItemMessageW(home, AutoDiscover, BM_CLICK, 0, 0);
    auto before = fixtureCalls.load();
    for (auto ownIP : {L"127.0.0.1", L"192.168.1.20", L"100.64.0.10:49327"}) {
        SetDlgItemTextW(home, Peer, ownIP);
        SetDlgItemTextW(home, Pin, L"12345678");
        SendMessageW(home, WM_COMMAND, Connect, 0);
        assert(fixtureCalls == before);
    }
    auto peer = outgoingServer(true);
    auto viewerWindow = findOwn(L"LumaView");
    until([] { return clipboardOwners == 1; }, "viewer clipboard ownership");
    assert((lastViewerFlags.load() & clipboard) == clipboard);
    startInbound();
    assert(!(lastHostFlags.load() & clipboard) && IsWindowVisible(viewerWindow));
    taggedTitleClick(false, viewerWindow);
    fixtureAddress = 1;
    auto client = incomingClient();
    SendMessageW(home, WM_COMMAND, NavHome, 0);
    checkConnectedCard("192.168.1.36", true, false);
    checkConnectedCard("100.90.12.35", false, true);
    taggedButton(CopyBase);
    assert(fakeClipboard.empty());
    fixtureAddress = 0;
    taggedTitleClick(true, viewerWindow);
    auto beforeView = fixtureCalls.load();
    auto pushes = accessPushes.load();
    auto checks = rebindChecks.load();
    for (int id : {Access, WebAccess, Prefs}) {
        assert(IsWindowEnabled(GetDlgItem(home, id)));
        command(home, id);
        auto settings = dialog();
        assert(IsWindow(viewerWindow) && !IsWindowEnabled(GetDlgItem(home, CopyPIN)));
        closeDialog(settings);
        assert(fixtureCalls == beforeView && clipboardOwners == 1);
    }
    auto web = openBrowser();
    fixtureOrigin = sharedInputOrigin;
    SendDlgItemMessageW(web, WEB_NAME, WM_CHAR, 'A', 0);
    SendMessageW(web, WM_COMMAND, WEB_CREATE, 0);
    SendMessageW(web, WM_CLOSE, 0, 0);
    fixtureOrigin = 0;
    assert(IsWindow(web) && text(GetDlgItem(web, WEB_NAME)).empty() && webRows(readVault()).empty());
    SetDlgItemTextW(web, WEB_NAME, L"并行访问测试");
    SendDlgItemMessageW(web, WEB_CREATE, BM_CLICK, 0, 0);
    assert(accessPushes == pushes + 1);
    SendDlgItemMessageW(web, WEB_COPY, BM_CLICK, 0, 0);
    assert(IsWindow(web) && fixtureCalls == beforeView && accessPushes == pushes + 1);
    acceptUpdate = false;
    SendDlgItemMessageW(web, WEB_TOGGLE, BM_CLICK, 0, 0);
    acceptUpdate = true;
    assert(text(GetDlgItem(web, WEB_FEEDBACK)).find(L"当前共享尚未更新") != wstring::npos);
    confirmWebAction(web, WEB_REMOVE, true);
    closeDialog(web);
    assert(fixtureCalls == beforeView && accessPushes == pushes + 3);
    assert(IsWindowVisible(viewerWindow) && simulatedStopShortcut && clipboardOwners == 1);
    puts("PASS Windows waiting, hosting and a live viewer allow opening settings without a restart");
    command(home, Prefs);
    auto settings = dialog();
    SendDlgItemMessageW(settings, SYSTEM_AUDIO, BM_CLICK, 0, 0);
    closeDialog(settings, IDOK);
    assert(fixtureCalls == beforeView && rebindChecks == checks && clipboardOwners == 1);
    SendMessageW(home, WM_COMMAND, Files, 0);
    auto transfer = dialog();
    assert(text(transfer).find(L"本机共享") != wstring::npos);
    assert(text(GetDlgItem(transfer, FILE_STATUS)).find(L"另一路") != wstring::npos);
    assert(!IsWindowEnabled(GetDlgItem(transfer, FILE_ACCEPT)));
    closeDialog(transfer);
    SendMessageW(viewerWindow, WM_COMMAND, Transfer, 0);
    transfer = dialog();
    assert(text(transfer).find(L"远程桌面") != wstring::npos);
    assert(text(GetDlgItem(transfer, FILE_CLIPBOARD)).find(L"已发 0  ·  已收 0") != wstring::npos);
    SendMessageW(viewerWindow, WM_CLOSE, 0, 0);
    assert(!IsWindowVisible(viewerWindow) && IsWindow(viewerWindow));
    assert(playedLink.lock()->presentationPaused && !capturedLink.lock()->presentationPaused);
    assert(IsWindow(transfer) && !IsWindowVisible(transfer) && clipboardOwners == 1);
    SendMessageW(home, tray::callback, 0, MAKELPARAM(NIN_SELECT, tray::id));
    assert(IsWindowVisible(viewerWindow) && IsWindowVisible(transfer) && clipboardOwners == 1);
    SendMessageW(home, WM_CLOSE, 0, 0);
    assert(!playedLink.lock()->presentationPaused && !capturedLink.lock()->presentationPaused);
    SendMessageW(viewerWindow, WM_SYSCOMMAND, SC_MINIMIZE, 0);
    assert(!IsWindowVisible(viewerWindow) && !IsWindowVisible(home) && clipboardOwners == 1);
    SendMessageW(home, WM_COMMAND, tray::Home, 0);
    assert(playedLink.lock()->presentationPaused && !capturedLink.lock()->presentationPaused);
    SendMessageW(home, WM_COMMAND, ShowViewer, 0);
    assert(!playedLink.lock()->presentationPaused && !capturedLink.lock()->presentationPaused);
    assert(IsWindowVisible(viewerWindow) && IsWindowVisible(home) && clipboardOwners == 1);
    assert(fixtureCalls == beforeView && simulatedStopShortcut);
    puts("PASS Windows hidden viewer, files and dashboard retain both sessions until explicit stop");
    stopInbound(true);
    assert(IsWindow(transfer) && IsWindowVisible(viewerWindow) && clipboardOwners == 1);
    closeDialog(transfer);
    client.reset();
    peer.reset();
    stoppedViewer();
    until([] { return clipboardOwners == 0; }, "first clipboard drained");
    puts("PASS Windows controls a peer then shares, emergency stop preserves viewer and file routing");
    startInbound();
    assert((lastHostFlags.load() & clipboard) == clipboard);
    fixtureAddress = 1;
    client = incomingClient();
    fixtureAddress = 0;
    until([] { return clipboardOwners == 1; }, "incoming clipboard ownership");
    SendMessageW(home, WM_COMMAND, NavHome, 0);
    checkConnectedCard("192.168.1.36", true, false);
    taggedButton(CopyBase);
    assert(fakeClipboard == L"192.168.1.36");
    fakeClipboard.clear();
    sharedFileOffer(client);
    assert(IsWindowEnabled(GetDlgItem(home, Connect)) && IsWindowVisible(GetDlgItem(home, TileBase + 1)));
    peer = outgoingServer(false);
    assert(!(lastViewerFlags.load() & clipboard));
    viewerWindow = findOwn(L"LumaView");
    SendMessageW(viewerWindow, WM_CLOSE, 0, 0);
    assert(!IsWindowVisible(viewerWindow) && IsWindow(viewerWindow));
    SendMessageW(home, WM_COMMAND, tray::Desktop, 0);
    assert(IsWindowVisible(viewerWindow));
    SendMessageW(viewerWindow, WM_COMMAND, QuitView, 0);
    stoppedViewer();
    assert(text(GetDlgItem(home, Host)) == L"停止共享" && clipboardOwners == 1);
    assert(!IsWindowEnabled(GetDlgItem(home, CopyPIN)));
    peer.reset();
    client.reset();
    ready();
    assert(clipboardOwners == 0);
    puts("PASS Windows explicit viewer disconnect leaves incoming peer live");
    peer = outgoingServer(true);
    viewerWindow = findOwn(L"LumaView");
    until([] { return clipboardOwners == 1; }, "listener does not reserve clipboard");
    fixtureAddress = 2;
    client = incomingClient();
    checkConnectedCard("100.90.12.35", true, true);
    fixtureAddress = 0;
    assert(clipboardOwners == 1 && IsWindowVisible(viewerWindow));
    SendMessageW(home, WM_COMMAND, tray::EndVisitor, 0);
    client.reset();
    ready();
    checkConnectedCard("100.90.12.35", false, true);
    assert(IsWindowVisible(viewerWindow) && clipboardOwners == 1);
    peer.reset();
    stoppedViewer();
    checkConnectedCard("100.90.12.35", false, false);
    puts("PASS Windows connected cards merge both roles, disconnecting a visitor returns to waiting");
    assert(IsWindowEnabled(GetDlgItem(home, CopyPIN)) && clipboardOwners == 0);
    stopInbound();
    allowClipboard(false);
    SendDlgItemMessageW(home, ViewOnly, BM_CLICK, 0, 0);
    startInbound();
    assert(lastHostFlags & LD_VIEW_ONLY);
    client = incomingClient();
    taggedTitleClick(false);
    stopInbound();
    client.reset();
    SendDlgItemMessageW(home, ViewOnly, BM_CLICK, 0, 0);
    puts("PASS only an active control session can click the real home minimize button");
    SendDlgItemMessageW(home, AutoDiscover, BM_CLICK, 0, 0);
    testDuplex = false;
    puts("PASS Windows concurrent handshakes isolate clipboard, inbound retry and viewer failure are "
         "independent");
}
void enrollBothWays() {
    testDuplex = true;
    Vault peerVault(ld_vault_open(nullptr, 0));
    assert(peerVault && ld_vault_configure(peerVault.get(), LD_ACCESS_PERSONAL, phrase.c_str()));
    auto share = [&] {
        auto config = luma::config(LD_MAC, 0, 5, LD_AVC, LD_MAP);
        auto c = std::make_shared<Link>(loopbackLink(1, "", port + 2, std::to_string(ld_pin()).c_str(),
                                                     config, peerVault.get(), LD_PIN));
        assert(c->s);
        event(c, LD_READY);
        return c;
    };
    auto server = share();
    auto count = playbackStarts.load();
    SetDlgItemTextW(home, Peer, wide(fixturePeer()).c_str());
    SendDlgItemMessageW(home, Method, CB_SETCURSEL, LD_PASSWORD, 0);
    SendMessageW(home, WM_COMMAND, MAKEWPARAM(Method, CBN_SELCHANGE), LPARAM(GetDlgItem(home, Method)));
    assert(IsDlgButtonChecked(home, Request));
    SetDlgItemTextW(home, Pin, wide(phrase).c_str());
    SendMessageW(home, WM_COMMAND, Connect, 0);
    auto c = login(LD_PASSWORD | LD_REQUEST);
    accepted(c);
    joined(c, 4);
    event(server, LD_ENROLLED);
    assert(ld_vault_enroll(server->s, peerVault.get()));
    event(server, LD_LIVE);
    until([&] { return playbackStarts == count + 1 && findOwn(L"LumaView"); }, "duplex enrollment");
    auto saved = readVault();
    auto peers = trustedPeers(saved);
    assert(!findOwn(L"#32770") && !deviceLabel(saved, 1).empty() && peers.size() == 1 &&
           peers.front() == fixturePeer());
    server.reset();
    c.reset();
    ready();
    until([] { return !findOwn(L"LumaView") && IsWindowEnabled(GetDlgItem(home, Method)); },
          "duplex saved both grants");
    assert(SendDlgItemMessageW(home, Method, CB_GETCURSEL, 0, 0) == LD_TRUSTED);
    server = share();
    SendMessageW(home, WM_COMMAND, tray::Home, 0);
    SendMessageW(home, WM_COMMAND, TabBase + 3, 0);
    auto tile = GetDlgItem(home, TileBase);
    assert(IsWindowVisible(tile) && text(tile).find(wide(fixturePeer())) != wstring::npos);
    SendMessageW(home, WM_COMMAND, TileBase, 0);
    c = login(LD_TRUSTED);
    joined(c, 5);
    event(server, LD_LIVE);
    until([&] { return playbackStarts == count + 2 && findOwn(L"LumaView"); }, "trusted reconnect");
    assert(!findOwn(L"#32770"));
    server.reset();
    c.reset();
    ready();
    until([] { return !findOwn(L"LumaView") && IsWindowEnabled(GetDlgItem(home, Method)); },
          "duplex trusted disconnect");
    testDuplex = false;
    puts("PASS Windows saved both grants together and reconnected from a trusted tile while sharing");
}
static bool homeOnly = false, redrawOnly = false;
void exercise(bool first) {
    until(
        [] {
            home = findOwn(L"LumaHome");
            return home != nullptr;
        },
        "main window");
    if (redrawOnly) {
        until([] { return IsWindowVisible(GetDlgItem(home, TileBase)); }, "synthetic dashboard cards");
        dispatchFixture([](MSG&) { verifyRedraw(); });
        PostMessageW(home, WM_SYSCOMMAND, tray::Exit, 0);
        return;
    }
    if (homeOnly) {
        ready();
        fixtureAddress = 1;
        auto c = login(LD_PASSWORD);
        joined(c, 1);
        sharedDashboard();
        fixtureAddress = 0;
        c.reset();
        ready();
        PostMessageW(home, WM_SYSCOMMAND, tray::Exit, 0);
        return;
    }
    if (first) {
        trayLifecycle();
        assert(!IsWindowEnabled(GetDlgItem(home, CopyPIN)));
        auto prefer = GetDlgItem(home, RestoreAuto);
        until([&] { return (GetWindowLongPtrW(prefer, GWL_STYLE) & WS_VISIBLE) != 0; }, "TCP only mode");
        auto offline = openBrowser();
        SetDlgItemTextW(offline, WEB_NAME, L"仅 TCP 测试");
        SendDlgItemMessageW(offline, WEB_CREATE, BM_CLICK, 0, 0);
        assert(text(GetDlgItem(offline, WEB_COPY)) == L"复制并开始共享");
        assert(IsWindowVisible(GetDlgItem(offline, WEB_COPY_ONLY)));
        SendDlgItemMessageW(offline, WEB_COPY_ONLY, BM_CLICK, 0, 0);
        assert(IsWindow(offline) && !fixtureCalls && getNumber(L"TCP", 0, 1));
        confirmWebAction(offline, WEB_REMOVE, true);
        until([&] { return !IsWindowEnabled(GetDlgItem(offline, WEB_COPY)); }, "remove TCP-only test link");
        closeDialog(offline);
        assert(!fixtureCalls);
        command(home, RestoreAuto);
        until([&] { return !(GetWindowLongPtrW(prefer, GWL_STYLE) & WS_VISIBLE); }, "automatic routing");
        assert(getNumber(L"TCP", 1, 1) == 0 && getNumber(L"UDPOnly", 1, 1) == 0);
        puts("PASS Windows switched from TCP to automatic UDP-first routing");
        dashboard();
        accessOptions();
        browserAccess();
        temporaryWaiting();
        auto priorCalls = fixtureCalls.load();
        auto priorNetBird = fixtureNetBird.load();
        command(home, FindLan);
        auto lan = dialog();
        until([&] { return SendDlgItemMessageW(lan, LAN_DEVICES, LB_GETCOUNT, 0, 0) == 3; },
              "discovery results");
        auto statusText = [](HWND dlg, unsigned row) {
            const auto len = SendDlgItemMessageW(dlg, LAN_DEVICES, LB_GETTEXTLEN, row, 0);
            assert(len > 0 && len < 512);
            wchar_t value[512]{};
            assert(SendDlgItemMessageW(dlg, LAN_DEVICES, LB_GETTEXT, row, (LPARAM)value) == len);
            return wstring(value);
        };
        assert(statusText(lan, 0).starts_with(L"在线 · 支持 UDP"));
        assert(statusText(lan, 1).starts_with(L"在线 · 仅查看"));
        assert(statusText(lan, 2).starts_with(L"未响应"));
        assert(statusText(lan, 2).find(L"在线") == wstring::npos);
        puts("PASS Windows picker shows service response before device name and keeps silent VPN unlit");
        command(lan, IDOK);
        until([] { return text(GetDlgItem(home, Peer)) == L"192.168.1.36"; }, "LAN auto-fill");
        assert(!IsWindowEnabled(GetDlgItem(home, CopyPIN)));
        puts("PASS Windows LAN picker filled selected IP without connecting");
        command(home, FindLan);
        lan = dialog();
        until([&] { return SendDlgItemMessageW(lan, LAN_DEVICES, LB_GETCOUNT, 0, 0) == 3; }, "VPN list");
        SendDlgItemMessageW(lan, LAN_DEVICES, LB_SETCURSEL, 2, 0);
        command(lan, IDOK);
        until([] { return text(GetDlgItem(home, Peer)) == L"100.90.12.35"; }, "NetBird auto-fill");
        assert(!IsWindowEnabled(GetDlgItem(home, CopyPIN)));
        puts("PASS NetBird inventory row selected without starting a connection");
        auto w = edit();
        SendDlgItemMessageW(w, LOGIN_ITEM, BM_CLICK, 0, 0);
        assert(IsDlgButtonChecked(w, UNATTENDED) && IsDlgButtonChecked(w, PERSONAL_ACCESS));
        // Exercise the stricter opt-in path before testing personal mode.
        SendDlgItemMessageW(w, PERSONAL_ACCESS, BM_CLICK, 0, 0);
        assert(!IsDlgButtonChecked(w, PERSONAL_ACCESS));
        auto password = wide(phrase);
        for (int id : {NEW_PASSWORD, REPEAT_PASSWORD}) {
            assert(IsWindowEnabled(GetDlgItem(w, id)));
            SendDlgItemMessageW(w, id, WM_SETTEXT, 0, (LPARAM)password.c_str());
        }
        chooseNetwork(w, "tailscale");
        command(w, IDOK);
        until([] { return text(GetDlgItem(home, Host)) == L"暂停等待"; }, "waiting for simulated VPN");
        assert(fixtureCalls == priorCalls && !IsWindowEnabled(GetDlgItem(home, CopyPIN)));
        assert(IsWindowEnabled(GetDlgItem(home, Connect)) && IsWindowEnabled(GetDlgItem(home, FindLan)));
        assert(IsWindowEnabled(GetDlgItem(home, Access)) && IsWindowEnabled(GetDlgItem(home, WebAccess)));
        w = edit();
        chooseNetwork(w, "netbird");
        command(w, IDOK);
        ready();
        assert(fixtureCalls == priorCalls + 1 && fixtureNetBird == priorNetBird + 1);
        w = openBrowser();
        assert(SendDlgItemMessageW(w, WEB_SITES, CB_GETCOUNT, 0, 0) == 1);
        assert(text(GetDlgItem(w, WEB_COPY)) == L"复制 HTTPS 链接");
        assert(IsWindowEnabled(GetDlgItem(home, CopyPIN)) && accessPushes == 0);
        SetDlgItemTextW(w, WEB_NAME, L"复制测试");
        SendDlgItemMessageW(w, WEB_CREATE, BM_CLICK, 0, 0);
        assert(IsWindowEnabled(GetDlgItem(w, WEB_COPY)) && accessPushes == 1);
        assert(saveBinding("tailscale")); // The selected address has gone offline.
        SendDlgItemMessageW(w, WEB_COPY, BM_CLICK, 0, 0);
        assert(IsWindow(w) && !IsWindowEnabled(GetDlgItem(w, WEB_COPY)) && fixtureCalls == priorCalls + 1);
        assert(saveBinding("netbird"));
        SendDlgItemMessageW(w, WEB_REFRESH, BM_CLICK, 0, 0);
        SendDlgItemMessageW(w, WEB_COPY, BM_CLICK, 0, 0);
        assert(IsWindow(w) && accessPushes == 1 && IsWindowEnabled(GetDlgItem(home, CopyPIN)));
        closeDialog(w, IDOK);
        ready();
        assert(fixtureCalls == priorCalls + 1 && fixtureNetBird == priorNetBird + 1);
        w = openBrowser();
        confirmWebAction(w, WEB_REMOVE, true);
        until([&] { return !IsWindowEnabled(GetDlgItem(w, WEB_COPY)); }, "remove test link");
        assert(webRows(readVault()).empty());
        closeDialog(w, IDOK);
        ready();
        assert(fixtureCalls == priorCalls + 1 && accessPushes == 2);
        puts("PASS Windows open and copy preserve the active listener, only saved changes refresh access");
        puts("PASS Windows no listen while offline, NetBird address selected before loopback "
             "substitution");
        assert(enabled(readVault()));
        w = edit();
        assert(IsDlgButtonChecked(w, LOGIN_ITEM) && !IsDlgButtonChecked(w, PERSONAL_ACCESS));
        command(w, IDCANCEL);
        ready();
        command(home, Host);
        until(
            [] {
                return IsWindowEnabled(GetDlgItem(home, Connect)) &&
                       !IsWindowEnabled(GetDlgItem(home, CopyPIN));
            },
            "pause");
        puts("PASS Windows host UI enabled password, remained live while editing and stopped locally");
        w = edit();
        assert(IsDlgButtonChecked(w, UNATTENDED) && text(GetDlgItem(w, IDOK)) == L"保存并共享");
        closeDialog(w, IDOK);
        ready();
        auto calls = fixtureCalls.load();
        w = edit();
        assert(text(GetDlgItem(w, IDOK)) == L"保存");
        SendMessageW(home, WM_COMMAND, tray::Stop, 0);
        until([] { return text(GetDlgItem(home, Host)) == L"开始共享"; }, "stop while editing");
        closeDialog(w, IDOK);
        assert(text(GetDlgItem(home, Host)) == L"开始共享" && fixtureCalls == calls);
        puts("PASS Windows re-saving unattended access from idle starts sharing, stop during editing wins");
        duplex();
    } else {
        ready();
        fixtureAddress = 1;
        auto c = login(LD_PASSWORD);
        joined(c, 1);
        assert(!findOwn(L"#32770") && IsWindowEnabled(GetDlgItem(home, Access)));
        assert(IsWindowEnabled(GetDlgItem(home, WebAccess)));
        sharedDashboard();
        fixtureAddress = 0;
        c.reset();
        ready();
        puts("PASS Windows host UI auto-started on app launch, accepted fixed password, resumed after "
             "disconnect");
        c = login(LD_PASSWORD | LD_REQUEST);
        auto w = dialog();
        assert(IsWindowVisible(GetDlgItem(w, TRUST_ALLOW)));
        command(w, TRUST_ALLOW);
        accepted(c);
        joined(c, 2);
        assert(!deviceLabel(readVault(), 0).empty());
        c.reset();
        ready();
        c = login(LD_TRUSTED);
        joined(c, 3);
        assert(!findOwn(L"#32770"));
        c.reset();
        ready();
        puts("PASS Windows host UI granted trust, accepted device with no prompt");
        w = edit();
        assert(IsWindowEnabled(GetDlgItem(w, REMOVE_DEVICE)));
        SendDlgItemMessageW(w, REMOVE_DEVICE, BM_CLICK, 0, 0);
        command(w, IDOK);
        ready();
        assert(deviceLabel(readVault(), 0).empty());
        c = login(LD_TRUSTED);
        event(c, LD_END);
        c.reset();
        assert(starts == 3);
        w = edit();
        assert(IsWindowEnabled(GetDlgItem(w, PERSONAL_ACCESS)) && !IsDlgButtonChecked(w, PERSONAL_ACCESS));
        SendDlgItemMessageW(w, PERSONAL_ACCESS, BM_CLICK, 0, 0);
        assert(!IsWindowEnabled(GetDlgItem(w, REQUIRE_PROMPT)));
        command(w, IDOK);
        ready();
        assert(ld_vault_flags(readVault().get()) == 5);
        enrollBothWays();
        auto previous = starts.load();
        auto calls = fixtureCalls.load();
        Vault visitor(ld_vault_open(nullptr, 0));
        auto address = "127.0.0.1:" + std::to_string(host_fixture::port);
        failGrant = true;
        c = std::make_shared<Link>(loopbackLink(0, address.c_str(), host_fixture::port + 1, phrase.c_str(),
                                                config(LD_MAC, 0, 5, LD_AVC, LD_MAP), visitor.get(),
                                                LD_PASSWORD | LD_REQUEST));
        event(c, LD_ENROLLED);
        joined(c, previous + 1);
        failGrant = false;
        assert(rejectedGrant == 1 && fixtureCalls == calls && simulatedStopShortcut);
        c.reset();
        ready();
        puts("PASS Windows rejected trust persistence preserves the authenticated session and re-arms");
        puts("PASS Windows personal mode saved in test vault and granted explicit trust request with no "
             "dialog");
        SendMessageW(home, WM_COMMAND, tray::Stop, 0);
        if (IsDlgButtonChecked(home, AnnounceLan))
            SendDlgItemMessageW(home, AnnounceLan, BM_CLICK, 0, 0);
        SendMessageW(home, WM_COMMAND, Host, 0);
        ready();
        until([] { return responding.load(); }, "trusted-only presence responder");
        assert(!IsDlgButtonChecked(home, AnnounceLan));
        w = edit();
        assert(IsDlgButtonChecked(w, PERSONAL_ACCESS));
        SendDlgItemMessageW(w, UNATTENDED, BM_CLICK, 0, 0);
        command(w, IDOK);
        until([] { return !findOwn(L"#32770") && !enabled(readVault()); }, "disabling access");
        assert(IsWindowEnabled(GetDlgItem(home, CopyPIN)) && !responding);
        command(home, tray::Stop);
        until([] { return !IsWindowEnabled(GetDlgItem(home, CopyPIN)); }, "stop manual listener");
        puts("PASS Windows host UI removed device, denied stale credential and disabled access");
    }
    if (first) {
        // The tray remains available even when the native modal loop owns
        // dispatch. Exiting must not implicitly save the pending fields.
        auto prefs = edit();
        SendDlgItemMessageW(prefs, UNATTENDED, BM_CLICK, 0, 0);
        assert(!IsDlgButtonChecked(prefs, UNATTENDED));
        PostMessageW(home, WM_COMMAND, tray::Exit, 0);
        until([&] { return !IsWindow(prefs) && !IsWindow(home); }, "exit from active settings");
        assert(enabled(readVault()));
        puts("PASS Windows tray exit closes pending settings without committing them");
    } else
        PostMessageW(home, WM_SYSCOMMAND, tray::Exit, 0);
}
} // namespace
int main(int argc, char** argv) {
    assert(argc == 4);
    setbuf(stdout, nullptr);
    staleViewer();
    firstFrameFailure();
    quitBoth();
    unavailableCredentials();
    bool first = std::string(argv[1]) == "first";
    homeOnly = std::string(argv[1]) == "dashboard";
    redrawOnly = std::string(argv[1]) == "redraw";
    host_fixture::setup(argv[2]);
    host_fixture::phrase = std::string("Loopback ") + argv[3] + " 测试 ";
    threadId = GetCurrentThreadId();
    if (homeOnly) {
        luma::Vault local(ld_vault_open(nullptr, 0));
        assert(ld_vault_configure(local.get(), LD_ACCESS_PASSWORD, host_fixture::phrase.c_str()));
        assert(luma::storeVault(local.get()));
        luma::app.options.network = LD_TCP_ONLY;
        luma::app.options.copy = luma::app.options.audio = false;
    }
    if (first || redrawOnly) {
        luma::Vault empty(ld_vault_open(nullptr, 0));
        assert(luma::storeVault(empty.get()));
        RegDeleteKeyValueW(HKEY_CURRENT_USER, luma::store, L"AutoDiscover");
        luma::setNumber(L"TCP", 1);
        luma::app.options.network = luma::Options{}.network;
        assert(luma::app.options.network == LD_TCP_ONLY);
    }
    luma::app.options.target = luma::wide(host_fixture::target);
    std::thread steps(exercise, first);
    int rc = luma::run(GetModuleHandleW(nullptr));
    steps.join();
    assert(!registeredIcon && removals == 1);
    if (!first)
        RegDeleteKeyW(HKEY_CURRENT_USER, L"Software\\Luma Direct Vault Test");
    return rc;
}
