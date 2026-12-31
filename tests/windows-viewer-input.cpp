// Hidden synthetic windows only. No real keyboard, clipboard or connected host.
#include "../native/shared/luma.h"
#include <vector>

static std::vector<LDInput> sent;
static void recordInput(LDSession*, LDInput input) {
    sent.push_back(input);
}
#define ld_input recordInput
#define ld_free(...) ((void)0)
#define ld_stop(...) ((void)0)
#include "../native/windows/platform.hpp"
#undef ld_stop
#undef ld_free
#undef ld_input
#include <imm.h>
#include <shellapi.h>
#include "../native/windows/clipboard.hpp"
#include "windows-displays.hpp"

static LDDisplayList fixtureScreens{};
static unsigned screenRequests = 0;
static LDSession* fixtureSession = reinterpret_cast<LDSession*>(&fixtureScreens);
static LDDisplayList viewerScreens(LDSession* session) {
    assert(session == fixtureSession);
    return fixtureScreens;
}
static int chooseScreen(LDSession* session, uint32_t id) {
    assert(session == fixtureSession && !fixtureScreens.pending && id && id != fixtureScreens.active);
    if (!screenRequests)
        assert(!sent.empty() && sent.back().kind == LD_RESET);
    fixtureScreens.pending = id;
    ++screenRequests;
    return 1;
}

static HWND foreground{}, focus{};
static LPARAM origin = 0;
static POINT syntheticCursor{};
static BOOL fixturePointer(POINT* point) {
    *point = syntheticCursor;
    return TRUE;
}
static BOOL noClipboard(HWND) {
    abort();
}
static BOOL noShell(DWORD, NOTIFYICONDATAW*) {
    return TRUE;
}
#define OpenClipboard noClipboard
#define GetForegroundWindow() (::foreground)
#define GetFocus() (::focus)
#define GetCursorPos fixturePointer
#define GetMessageExtraInfo() (::origin)
#define Shell_NotifyIconW noShell
#define wWinMain fixtureEntry
#define RegisterHotKey(...) FALSE
#define ld_displays viewerScreens
#define ld_select_display chooseScreen
#include "../native/windows/main.cpp"
#undef ld_select_display
#undef ld_displays
#undef Shell_NotifyIconW
#undef RegisterHotKey
#undef wWinMain
#undef GetFocus
#undef GetCursorPos
#undef GetMessageExtraInfo
#undef GetForegroundWindow
#undef OpenClipboard

namespace luma {
void capture(Connection, LDConfig, Error) {
    abort();
}
void inject(Connection) {
    abort();
}
void playback(Connection, LDConfig, HWND, Error) {
    abort();
}
void soundWorker(Connection, bool) {
    abort();
}
void clipboardWorker(Connection, HWND, DWORD) {
    abort();
}
Vault readVault() {
    abort();
}
bool storeVault(const LDVault*) {
    abort();
}
} // namespace luma

static HIMC context(HWND w) {
    auto im = ImmGetContext(w);
    if (im)
        ImmReleaseContext(w, im);
    return im;
}
static void expect(unsigned kind, int x = 0, int y = 0) {
    assert(!sent.empty());
    auto i = sent.front();
    assert(i.kind == kind && i.x == x && i.y == y);
    sent.erase(sent.begin());
}

static void copyPasteKeys(HWND surface) {
    using namespace luma;
    auto before = app.outbound.features;
    for (const auto flags : {0u, unsigned(LD_CLIP), unsigned(LD_CLIP | LD_FILES)}) {
        app.outbound.features = flags;
        for (bool right : {false, true}) {
            for (bool paste : {false, true}) {
                int modifier = right ? 228 : 224;
                int usage = paste ? 25 : 6;
                WPARAM vk = paste ? 'V' : 'C';
                for (unsigned missing : {0u, 1u, 2u, 3u}) {
                    // Win32 virtual-key messages may omit the scan code on
                    // either key. Ctrl can also be released before C/V.
                    auto ctrl = 1u | (right ? 0x01000000 : 0) | (missing & 2 ? 0 : 0x001d0000);
                    auto letter = 1u | (missing & 1 ? 0 : paste ? 0x002f0000 : 0x002e0000);
                    SendMessageW(surface, WM_KEYDOWN, VK_CONTROL, ctrl);
                    SendMessageW(surface, WM_KEYDOWN, vk, letter);
                    SendMessageW(surface, WM_CHAR, paste ? 22 : 3, letter);
                    if (right)
                        SendMessageW(surface, WM_KEYUP, VK_CONTROL, ctrl | 0xc0000000);
                    SendMessageW(surface, WM_KEYUP, vk, letter | 0xc0000000);
                    if (!right)
                        SendMessageW(surface, WM_KEYUP, VK_CONTROL, ctrl | 0xc0000000);
                    expect(LD_KEY, modifier, 1);
                    expect(LD_KEY, usage, 1);
                    expect(LD_KEY, right ? modifier : usage, 0);
                    expect(LD_KEY, right ? usage : modifier, 0);
                    assert(sent.empty());
                }
            }
        }
    }
    app.outbound.features = before;
    // Some virtual keyboards lose the extended bit on VK_CONTROL release.
    // Do not leave Right Command held on the Mac.
    SendMessageW(surface, WM_KEYDOWN, VK_RCONTROL, 1);
    SendMessageW(surface, WM_KEYDOWN, 'C', 1);
    SendMessageW(surface, WM_KEYUP, 'C', 0xc0000001);
    SendMessageW(surface, WM_KEYUP, VK_CONTROL, 0xc0000001);
    expect(LD_KEY, 228, 1);
    expect(LD_KEY, 6, 1);
    expect(LD_KEY, 6, 0);
    expect(LD_KEY, 228, 0);
    // Virtual letters without Ctrl and stale repeat events remain ignored.
    SendMessageW(surface, WM_KEYDOWN, 'V', 1);
    SendMessageW(surface, WM_KEYUP, 'V', 0xc0000001);
    SendMessageW(surface, WM_KEYDOWN, VK_CONTROL, 0x40000001);
    SendMessageW(surface, WM_KEYUP, VK_CONTROL, 0xc0000001);
    assert(sent.empty());
}

static void fullscreenTools(HWND viewer, HWND video) {
    using namespace luma;
    app.instance = GetModuleHandleW(nullptr);
    app.outbound.link->dimensions(1920, 1080, LD_AVC);
    app.reconnect =
        CreateWindowW(L"STATIC", L"正在重连", WS_CHILD, 0, 0, 0, 0, viewer, nullptr, nullptr, nullptr);
    viewerBar::create();
    auto panel = GetDlgItem(viewer, viewerBar::panel);
    assert(panel && GetDlgItem(panel, MinimizeView) && GetDlgItem(panel, Full));
    auto visible = [&] { return bool(GetWindowLongPtrW(panel, GWL_STYLE) & WS_VISIBLE); };
    auto at = [&](HWND target, UINT msg = WM_MOUSEMOVE, WPARAM wp = 0, int y = 1) {
        POINT pt{720, app.vpx(y)};
        MapWindowPoints(viewer, target, &pt, 1);
        SendMessageW(target, msg, wp, MAKELPARAM(pt.x, pt.y));
    };
    foreground = focus = viewer;
    app.fullscreen = true;
    for (auto scale : {96, 144, 192}) {
        app.setViewerScale(scale);
        app.layout();
        assert(!visible());
        RECT before{}, after{}, bar{}, prompt{}, overlap{};
        GetWindowRect(video, &before);
        at(viewer);
        assert(visible() && sent.empty());
        GetWindowRect(panel, &bar);
        GetWindowRect(app.reconnect, &prompt);
        MapWindowPoints(nullptr, viewer, reinterpret_cast<POINT*>(&bar), 2);
        MapWindowPoints(nullptr, viewer, reinterpret_cast<POINT*>(&prompt), 2);
        assert(std::abs(bar.left + bar.right - 1440) <= 1 && bar.bottom - bar.top == app.vpx(44));
        assert(!IntersectRect(&overlap, &bar, &prompt));
        syntheticCursor = {bar.left + app.vpx(20), bar.top + app.vpx(20)};
        ClientToScreen(viewer, &syntheticCursor);
        SendMessageW(panel, WM_TIMER, viewerBar::dismiss, 0);
        assert(visible());
        syntheticCursor = {100, 400};
        SendMessageW(panel, WM_TIMER, viewerBar::dismiss, 0);
        assert(!visible());
        GetWindowRect(video, &after);
        assert(EqualRect(&before, &after));
    }
    app.setViewerScale(96);
    app.viewport.nativePixels = true;
    app.layout();
    origin = sharedInputOrigin;
    at(video);
    assert(!visible());
    origin = 0;
    app.relative = true;
    at(video);
    assert(!visible() && sent.empty());
    app.relative = false;
    app.mouseButtons = 2;
    at(video, WM_MOUSEMOVE, MK_LBUTTON);
    assert(!visible() && sent.size() == 1 && sent.front().kind == LD_MOVE);
    sent.clear();
    app.mouseButtons = 0;
    app.outbound.readonly = true;
    at(video);
    assert(visible() && sent.empty());
    app.outbound.readonly = false;
    at(video, WM_LBUTTONDOWN, MK_LBUTTON, 1);
    at(video, WM_LBUTTONUP, 0, 1);
    assert(visible() && sent.empty() && !app.mouseButtons);
    at(video, WM_LBUTTONDOWN, MK_LBUTTON, 25);
    at(video, WM_LBUTTONUP, 0, 25);
    assert(sent.empty() && !app.mouseButtons);
    origin = sharedInputOrigin;
    SendDlgItemMessageW(panel, MinimizeView, BM_CLICK, 0, 0);
    assert(sent.empty() && !app.viewerParked);
    origin = 0;
    viewerBar::show(false);
    at(video, WM_LBUTTONUP, 0, 25);
    assert(sent.empty() && !app.mouseButtons);
    app.fullscreen = app.viewport.nativePixels = false;
    app.layout();
    puts("PASS local fullscreen controls: 96/144/192 DPI, idle timeout, read-only, 1:1, drag and game "
         "isolation");
}

static void displayTabs(HWND viewer, HWND video) {
    using namespace luma;
    auto old = std::exchange(app.outbound.link, std::make_shared<Link>(fixtureSession));
    auto& link = app.outbound.link;
    link->dimensions(1920, 1080, LD_AVC);
    link->displayedSource = 301;
    foreground = focus = viewer;
    app.outbound.quality = profiles[1];
    auto profile = std::exchange(app.options.profile, 2u);
    HWND bar = GetDlgItem(viewer, viewerBar::panel);
    auto visible = [](HWND w) { return w && (GetWindowLongPtrW(w, GWL_STYLE) & WS_VISIBLE); };
    auto at = [&](HWND owner, int index) { return GetDlgItem(owner, viewerBar::tabBase + index); };
    for (int id : {MinimizeView, QuitView, Full, ViewTools})
        app.make(viewer, L"BUTTON", L"Test", BS_OWNERDRAW, 0, 0, 1, 1, id);
    app.layout();
    const auto textLeft = app.dockText;
    fixtureScreens = {1, 301, 0, {{301, 1920, 1080, LD_DISPLAY_MAIN}}};
    app.refreshDisplays();
    assert(!visible(at(viewer, 0)) && app.dockText == textLeft);
    RECT before{}, after{};
    GetWindowRect(video, &before);
    fixtureScreens.count = 2;
    fixtureScreens.displays[1] = {4921, 1920, 1080, LD_DISPLAY_VIRTUAL};
    app.refreshDisplays();
    GetWindowRect(video, &after);
    assert(EqualRect(&before, &after));
    auto current = at(viewer, 0), other = at(viewer, 1);
    assert(visible(current) && visible(other) && !IsWindowEnabled(current) && IsWindowEnabled(other));
    assert(rawText(current).find(L"当前显示") != std::wstring::npos);
    auto details = app.viewerDetails();
    assert(details.find(L"2K (1440p)") != std::wstring::npos && details.find(L"4K") == std::wstring::npos);
    assert(details.find(L"1440 × 810") != std::wstring::npos && details.find(L"75%") != std::wstring::npos);
    assert(details.find(L"低于上限") != std::wstring::npos);

    // A 1920 x 1080 point macOS desktop at 2x is a 3840 x 2160 source.
    // Receiving the full requested 1440p stream is a successful negotiation.
    const auto prior = fixtureScreens.displays[0];
    fixtureScreens.displays[0] = {301, 3840, 2160, LD_DISPLAY_MAIN};
    link->dimensions(2560, 1440, LD_AVC);
    app.refreshDisplays();
    const auto retina = app.viewerDetails();
    assert(rawText(current).find(L"主屏 · 渲染源 3840 × 2160") != std::wstring::npos);
    assert(retina.find(L"主屏 · 渲染源 3840 × 2160") != std::wstring::npos);
    assert(retina.find(L"实际接收视频    2560 × 1440 像素 · 按档位等比缩小") != std::wstring::npos);
    assert(retina.find(L"2K (1440p)") != std::wstring::npos && retina.find(L"4K") == std::wstring::npos);
    assert(retina.find(L"低于上限") == std::wstring::npos && retina.find(L"无法应用") == std::wstring::npos);
    assert(retina.find(L"虚拟显示驱动") == std::wstring::npos);
    fixtureScreens.displays[0] = prior;
    link->dimensions(1920, 1080, LD_AVC);
    app.refreshDisplays();
    ValidateRect(other, nullptr);
    app.refreshDisplays();
    assert(!GetUpdateRect(other, nullptr, FALSE));
    for (auto scale : {96, 144, 192}) {
        app.setViewerScale(scale);
        for (auto width : {334, 425, 510, 1024, 1440}) {
            auto w = app.vpx(width);
            app.layoutTools(w, app.vpx(300));
            assert(visible(current) && visible(other) && app.dockText <= app.dockX + app.vpx(4));
            RECT first{}, second{};
            GetWindowRect(current, &first);
            GetWindowRect(other, &second);
            MapWindowPoints(nullptr, viewer, reinterpret_cast<POINT*>(&second), 2);
            MapWindowPoints(nullptr, viewer, reinterpret_cast<POINT*>(&first), 2);
            assert(first.left >= 0 && first.right < second.left && second.right <= app.dockX);
            app.fullscreen = true;
            app.layoutTools(w, app.vpx(300));
            assert(!visible(current) && visible(at(bar, 0)) && visible(at(bar, 1)));
            assert(visible(GetDlgItem(bar, ViewTools)));
            RECT bounds{}, menu{};
            GetClientRect(bar, &bounds);
            GetWindowRect(GetDlgItem(bar, ViewTools), &menu);
            MapWindowPoints(nullptr, bar, reinterpret_cast<POINT*>(&menu), 2);
            assert(bounds.right <= w && menu.right < bounds.right);
            app.fullscreen = false;
        }
    }
    app.setViewerScale(96);
    app.layout();
    SendMessageW(viewer, WM_SETFOCUS, 0, 0);
    SendMessageW(viewer, WM_KEYDOWN, 'A', 0x001e0001);
    expect(LD_KEY, 4, 1);
    origin = sharedInputOrigin;
    SendMessageW(other, BM_CLICK, 0, 0);
    origin = 0;
    assert(!screenRequests && sent.empty() && app.pressed[4]);
    SendMessageW(other, BM_CLICK, 0, 0);
    expect(LD_RESET);
    assert(screenRequests == 1 && fixtureScreens.pending == 4921 && app.changingDisplay());
    assert(!app.pressed[4] && !IsWindowEnabled(other) && !IsWindowEnabled(current));
    assert(rawText(other).find(L"切换中") != std::wstring::npos);
    auto menu = CreatePopupMenu();
    appendDisplays(menu, app.displays, app.changingDisplay());
    assert(GetMenuState(menu, viewerBar::menuBase, MF_BYCOMMAND) & MF_CHECKED);
    assert(GetMenuState(menu, viewerBar::menuBase + 1, MF_BYCOMMAND) & MF_GRAYED);
    DestroyMenu(menu);
    SendMessageW(viewer, WM_KEYDOWN, 'B', 0x00300001);
    SendMessageW(video, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(21, 10));
    SendMessageW(video, WM_MOUSEWHEEL, MAKEWPARAM(0, 120), 0);
    app.command(SwitchIME);
    assert(sent.empty() && !app.mouseButtons);
    fixtureScreens.active = std::exchange(fixtureScreens.pending, 0u);
    app.refreshDisplays();
    assert(app.changingDisplay());
    SendMessageW(viewer, WM_KEYDOWN, 'B', 0x00300001);
    assert(sent.empty());
    link->displayedSource = fixtureScreens.active;
    app.refreshDisplays();
    assert(!app.changingDisplay() && IsWindowEnabled(current) && !IsWindowEnabled(other));
    SendMessageW(viewer, WM_KEYDOWN, 'B', 0x00300001);
    SendMessageW(viewer, WM_KEYUP, 'B', 0xc0300001);
    expect(LD_KEY, 5, 1);
    expect(LD_KEY, 5, 0);
    app.fullscreen = app.outbound.readonly = true;
    app.layout();
    viewerBar::show(true);
    SendMessageW(viewer, WM_SETFOCUS, 0, 0);
    SendMessageW(at(bar, 0), BM_CLICK, 0, 0);
    assert(sent.empty());
    assert(screenRequests == 2 && fixtureScreens.pending == 301);
    fixtureScreens.pending = 0;
    fixtureScreens.active = link->displayedSource = 301;
    fixtureScreens.count = 1;
    app.refreshDisplays();
    assert(!visible(at(bar, 0)) && !visible(at(bar, 1)));
    viewerBar::show(false);
    app.fullscreen = app.outbound.readonly = false;
    app.layout();
    assert(app.dockText == textLeft && sent.empty());
    for (int id : {MinimizeView, QuitView, Full, ViewTools})
        DestroyWindow(GetDlgItem(viewer, id));
    app.outbound.link = std::move(old);
    app.displays = fixtureScreens = {};
    app.options.profile = profile;
    app.outbound.quality = {};
    puts("PASS Windows local screen tabs at 96/144/192 DPI, 1:1 input barrier, no extra video margin");
}

int main() {
    using namespace luma;
    auto create = [](const wchar_t* name, WNDPROC proc, HWND parent = nullptr) {
        WNDCLASSW cls{};
        cls.hInstance = GetModuleHandleW(nullptr);
        cls.lpszClassName = name;
        cls.lpfnWndProc = proc;
        assert(RegisterClassW(&cls));
        auto w = CreateWindowW(name, L"", parent ? WS_CHILD : WS_POPUP, 0, 0, 240, 120, parent, nullptr,
                               cls.hInstance, nullptr);
        assert(w);
        return w;
    };
    auto local = CreateWindowW(L"EDIT", L"", WS_POPUP, 0, 0, 120, 40, nullptr, nullptr, nullptr, nullptr);
    auto viewer = app.viewer = create(L"TestView", viewProc);
    auto video = app.video = create(L"TestSurface", imageProc, viewer);
    auto shared = ImmCreateContext();
    assert(shared && local);
    auto previous = ImmAssociateContext(local, shared);
    app.outbound.live = true;
    app.outbound.link = std::make_shared<Link>(nullptr);
    auto homeScale = dpi;
    RECT newBounds{0, 0, 1440, 900};
    SendMessageW(viewer, WM_DPICHANGED, MAKEWPARAM(144, 144), LPARAM(&newBounds));
    assert(dpi == homeScale && app.viewerDpi == 144 && app.vpx(30) == 45);
    SendMessageW(viewer, WM_DPICHANGED, MAKEWPARAM(96, 96), LPARAM(&newBounds));
    assert(dpi == homeScale && app.viewerDpi == 96 && app.vpx(30) == 30);
    MINMAXINFO limits{};
    SendMessageW(viewer, WM_GETMINMAXINFO, 0, LPARAM(&limits));
    assert(limits.ptMinTrackSize.x == 350 && limits.ptMinTrackSize.y == 210);
    puts("PASS viewer DPI changes do not change dashboard scale");
    fullscreenTools(viewer, video);
    displayDetailsTest();
    displayTabs(viewer, video);
    app.videoW = 1920;
    app.videoH = 1080;
    foreground = viewer;
    for (auto surface : {viewer, video}) {
        focus = surface;
        for (auto msg : {WM_KEYDOWN, WM_KEYUP, WM_SYSKEYDOWN, WM_SYSKEYUP}) {
            MSG sample{};
            sample.hwnd = surface;
            sample.message = msg;
            assert(viewerInput::directKey(viewer, video, sample));
            sample.hwnd = local;
            assert(!viewerInput::directKey(viewer, video, sample));
        }
        ImmAssociateContext(surface, shared);
        assert(context(surface) == shared && context(local) == shared);
        SendMessageW(surface, WM_SETFOCUS, 0, 0);
        assert(!context(surface) && context(local) == shared);
        // A synthetic input event originating in our own shared desktop
        // must not chain into a second peer through the viewer.
        origin = 0x4c554d49;
        SendMessageW(surface, WM_KEYDOWN, 'A', 0x001e0001);
        SendMessageW(surface, WM_KEYUP, 'A', 0xc01e0001);
        SendMessageW(surface, WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA), 0);
        SendMessageW(surface, WM_MOUSEMOVE, 0, MAKELPARAM(55, 39));
        assert(origin && sent.empty());
        origin = 0;
        SendMessageW(surface, WM_KEYDOWN, 'A', 0x001e0001);
        SendMessageW(surface, WM_IME_STARTCOMPOSITION, 0, 0);
        SendMessageW(surface, WM_IME_COMPOSITION, 0, GCS_COMPSTR);
        SendMessageW(surface, WM_IME_KEYDOWN, 'A', 0x001e0001);
        SendMessageW(surface, WM_IME_CHAR, L'中', 0x001e0001);
        SendMessageW(surface, WM_IME_KEYUP, 'A', 0xc01e0001);
        SendMessageW(surface, WM_CHAR, L'中', 0x001e0001);
        SendMessageW(surface, WM_IME_ENDCOMPOSITION, 0, 0);
        SendMessageW(surface, WM_KEYUP, 'A', 0xc01e0001);
        expect(LD_KEY, 4, 1);
        expect(LD_KEY, 4, 0);
        copyPasteKeys(surface);
        SendMessageW(surface, WM_KEYDOWN, VK_F7, 0x00410001);
        SendMessageW(surface, WM_KEYDOWN, VK_F7, 0x40410001);
        SendMessageW(surface, WM_KEYUP, VK_F7, 0xc0410001);
        expect(LD_IME);
        SendMessageW(surface, WM_KEYDOWN, VK_PROCESSKEY, 0x00410001);
        SendMessageW(surface, WM_KEYDOWN, VK_PROCESSKEY, 0x40410001);
        SendMessageW(surface, WM_KEYUP, VK_F7, 0xc0410001);
        expect(LD_IME);
        assert(sent.empty());
        app.outbound.readonly = true;
        SendMessageW(surface, WM_KEYDOWN, VK_PROCESSKEY, 0x00410001);
        SendMessageW(surface, WM_KEYUP, VK_PROCESSKEY, 0xc0410001);
        SendMessageW(surface, WM_KEYDOWN, VK_CONTROL, 1);
        SendMessageW(surface, WM_KEYDOWN, 'V', 1);
        SendMessageW(surface, WM_KEYUP, 'V', 0xc0000001);
        SendMessageW(surface, WM_KEYUP, VK_CONTROL, 0xc0000001);
        app.outbound.readonly = false;
        assert(sent.empty());
        SendMessageW(surface, WM_MOUSEWHEEL, MAKEWPARAM(0, 120), 0);
        SendMessageW(surface, WM_MOUSEHWHEEL, MAKEWPARAM(0, -120), 0);
        expect(LD_WHEEL, 0, 120);
        expect(LD_WHEEL, -120, 0);
        SendMessageW(surface, WM_KEYDOWN, VK_CONTROL, 0x001d0001);
        expect(LD_KEY, 224, 1);
        focus = local;
        SendMessageW(surface, WM_KILLFOCUS, WPARAM(local), 0);
        expect(LD_RESET);
        SendMessageW(surface, WM_KEYUP, VK_CONTROL, 0xc01d0001);
        SendMessageW(surface, WM_KEYDOWN, 'A', 0x001e0001);
        SendMessageW(surface, WM_MOUSEWHEEL, MAKEWPARAM(0, 120), 0);
        focus = surface;
        foreground = local;
        SendMessageW(surface, WM_MOUSEHWHEEL, MAKEWPARAM(0, -120), 0);
        SendMessageW(surface, WM_KEYDOWN, 'A', 0x001e0001);
        foreground = viewer;
        assert(sent.empty());
        app.fullscreen = true;
    }
    focus = viewer;
    SendMessageW(viewer, WM_SETFOCUS, 0, 0);
    SendMessageW(viewer, WM_KEYDOWN, 'A', 0x001e0001);
    expect(LD_KEY, 4, 1);
    foreground = focus = local;
    SendMessageW(viewer, WM_ACTIVATE, WA_INACTIVE, LPARAM(local));
    SendMessageW(viewer, WM_KILLFOCUS, WPARAM(local), 0);
    expect(LD_RESET);
    SendMessageW(local, WM_CHAR, L'中', 0);
    wchar_t text[8]{};
    assert(GetWindowTextW(local, text, 8) == 1 && text[0] == L'中' && sent.empty());
    app.trayIcon.owner = local;
    app.trayIcon.registered = true;
    assert(!app.outbound.link->compatibility);
    app.command(CompatibleDisplay);
    assert(app.outbound.link->compatibility && app.outbound.active() && sent.empty());
    app.command(CompatibleDisplay);
    assert(!app.outbound.link->compatibility && app.outbound.active() && sent.empty());
    puts("PASS viewer compatibility display toggled without reconnecting or forwarding keys");
    app.outbound.link->smoothing = true;
    assert(app.outbound.link->allowMotion());
    foreground = viewer;
    focus = video;
    origin = sharedInputOrigin;
    SendMessageW(video, WM_SYSKEYDOWN, VK_F4, 0x203e0001);
    SendMessageW(viewer, WM_SYSCOMMAND, SC_MINIMIZE, 0);
    SendMessageW(viewer, WM_COMMAND, tray::Disconnect, 0);
    SendMessageW(viewer, WM_CLOSE, 0, 0);
    assert(!app.viewerParked && sent.empty() && app.outbound.active());
    assert(!app.outbound.link->presentationPaused);
    origin = 0;
    SendMessageW(video, WM_SYSKEYDOWN, VK_F4, 0x203e0001);
    expect(LD_RESET);
    assert(app.viewerParked && app.fullscreen && sent.empty() && app.outbound.active());
    assert(app.outbound.link->presentationPaused && !app.outbound.link->allowMotion());
    // Input queued before minimization is stale, but transport statistics
    // must remain readable to the accessibility client while parked.
    SendMessageW(video, WM_KEYDOWN, 'A', 0x001e0001);
    SendMessageW(video, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(8, 8));
    assert(sent.empty());
    assert(SetWindowTextW(video, L"已解码"));
    assert(GetWindowTextW(video, text, 8) == 3 && !wcscmp(text, L"已解码"));
    app.trayIcon.owner = nullptr;
    puts("PASS local Alt+F4 releases remote input and parks fullscreen, tagged input cannot close or park");
    DestroyWindow(viewer);
    assert(context(local) == shared);
    ImmAssociateContext(local, previous);
    ImmDestroyContext(shared);
    DestroyWindow(local);
    app.viewer = app.video = nullptr;
    app.outbound.link.reset();
    puts("PASS left/right Ctrl+C/V, physical or virtual keys, clipboard on/off and files on/off");
    puts("PASS focused remote keys and wheel only, F7, IME isolation, local Chinese edit");
    puts("PASS inbound remote input cannot be reflected through the outbound viewer");
}
