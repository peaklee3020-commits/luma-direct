#include "platform.hpp"
#include "viewer-input.hpp"
#include "display-ui.hpp"
#include "clipboard.hpp"
#include "login.hpp"
#include "../shared/binding.hpp"
#include "../shared/access-ui.hpp"
#include "../shared/web-ui.hpp"
#include "../shared/dashboard.hpp"
#include "../shared/viewport.hpp"
#include "../shared/access.hpp"
#include "../shared/keyboard.hpp"
#include "resource.h"
#include "tray.hpp"
#include "../shared/update-ui.hpp"
#include "update-install.hpp"
#include "update-fetch.hpp"
#include <commctrl.h>
#include <shellapi.h>
#include <windowsx.h>
#include <cmath>
#include <array>
#include <optional>
#include <cwctype>
#include <ctime>
#include <sstream>
#include <iomanip>

namespace luma {
namespace {
using namespace std::chrono_literals;
using std::to_wstring;
using std::wstring;
constexpr wchar_t homeClass[] = L"LumaHome", viewClass[] = L"LumaView", imageClass[] = L"LumaVideo";
#ifdef LUMA_VAULT_TEST
constexpr wchar_t store[] = L"Software\\Luma Direct Vault Test";
#else
constexpr wchar_t store[] = L"Software\\Luma Direct";
#endif
} // namespace
#if !defined(LUMA_UI_TEST) && !defined(LUMA_VAULT_TEST)
std::string bindingKey() {
    wchar_t value[1024]{};
    DWORD size = sizeof(value);
    auto rc = RegGetValueW(HKEY_CURRENT_USER, store, L"ShareNetwork", RRF_RT_REG_SZ, nullptr, value, &size);
    if (rc == ERROR_FILE_NOT_FOUND || rc == ERROR_PATH_NOT_FOUND)
        return "auto";
    if (rc != ERROR_SUCCESS)
        return "invalid";
    auto key = utf8(value);
    return value[0] && key.empty() ? "invalid" : key;
}
bool saveBinding(const std::string& key) {
    auto value = wide(key);
    if (key.size() > 1000 || (value.empty() && !key.empty()))
        return false;
    return RegSetKeyValueW(HKEY_CURRENT_USER, store, L"ShareNetwork", REG_SZ, value.c_str(),
                           DWORD((value.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
}
#endif
namespace {
constexpr UINT tickId = 12, retryId = 13, addressId = 83;
constexpr UINT updateId = 84;
enum {
    Peer = 200,
    Pin,
    Connect,
    Host,
    Addresses,
    Refresh,
    CopyIP,
    CopyPIN,
    ViewOnly,
    Prefs,
    Relative,
    Full,
    QuitView,
    Access,
    Method,
    Request,
    Mute,
    FindLan,
    AnnounceLan,
    RestoreAuto,
    NavHome,
    Files,
    ViewTools,
    NativePixels,
    SwitchIME,
    SwitchApplication,
    Smoothing,
    Details,
    Transfer,
    AutoDiscover,
    Browse,
    DeviceSearch,
    PrevPage,
    NextPage,
    DiscoverNow,
    WebAccess,
    HostDetails,
    ShowViewer,
    ManageSessions,
    ParkHome,
    SoftwareUpdates = UPDATE_ENTRY,
    MinimizeView = 248,
    CompatibleDisplay = VIEW_COMPATIBLE_DISPLAY,
    TabBase = 250,
    CopyBase = 265,
    TileBase = 280
};
constexpr COLORREF background = RGB(250, 250, 250), ink = RGB(24, 24, 27), muted = RGB(82, 82, 91),
                   red = RGB(185, 28, 28), paper = RGB(255, 255, 255);
wstring trim(wstring s) {
    auto first = s.find_first_not_of(L" \t\r\n");
    if (first == wstring::npos)
        return {};
    return s.substr(first, s.find_last_not_of(L" \t\r\n") - first + 1);
}
wstring rawText(HWND w) {
    auto len = GetWindowTextLengthW(w);
    if (len <= 0 || len > 1024)
        return {};
    wstring out(len + 1, 0);
    GetWindowTextW(w, out.data(), len + 1);
    out.resize(len);
    return out;
}
wstring text(HWND w) {
    return trim(rawText(w));
}
// Options are constructed before wWinMain. Keep the installer's isolated
// preflight out of the user's settings even during static initialization.
bool installCheckOnly() {
    static const bool check = [] {
        int count = 0;
        auto args = CommandLineToArgvW(GetCommandLineW(), &count);
        const bool result = args && count == 2 && !wcscmp(args[1], L"--check-install");
        if (args)
            LocalFree(args);
        return result;
    }();
    return check;
}
wstring getTarget() {
    if (installCheckOnly())
        return {};
    wchar_t value[256]{};
    DWORD size = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, store, L"PeerFilter", RRF_RT_REG_SZ, nullptr, value, &size) !=
        ERROR_SUCCESS)
        return {};
    return value;
}
unsigned getNumber(const wchar_t* name, unsigned def, unsigned maximum) {
    if (installCheckOnly())
        return def;
    DWORD n = 0, size = sizeof(n);
    if (RegGetValueW(HKEY_CURRENT_USER, store, name, RRF_RT_REG_DWORD, nullptr, &n, &size) != ERROR_SUCCESS ||
        n > maximum)
        return def;
    return n;
}
void setNumber(const wchar_t* name, DWORD n) {
    RegSetKeyValueW(HKEY_CURRENT_USER, store, name, REG_DWORD, &n, sizeof(n));
}
bool clipboard(HWND w, const wstring& s) {
    if (s.empty() || !OpenClipboard(w))
        return false;
    bool copied = false;
    SIZE_T bytes = (s.size() + 1) * sizeof(wchar_t);
    auto block = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (block) {
        auto p = GlobalLock(block);
        if (p) {
            memcpy(p, s.c_str(), bytes);
            GlobalUnlock(block);
            EmptyClipboard();
            copied = SetClipboardData(CF_UNICODETEXT, block) != nullptr;
            if (!copied)
                GlobalFree(block);
        } else
            GlobalFree(block);
    }
    CloseClipboard();
    return copied;
}
struct Options {
    unsigned profile = getNumber(L"Profile", 0, std::size(profiles) - 1), codec = getNumber(L"Codec", 0, 2),
             rate = getNumber(L"Rate", 0, 150);
    bool sharp = getNumber(L"DesktopColor", 1, 1), smoothing = getNumber(L"Motion", 1, 1);
    bool adaptive = getNumber(L"Adaptive", 1, 1), map = getNumber(L"Map", 1, 1);
    uint32_t network = networkPreference(getNumber(L"TCP", 0, 1), getNumber(L"UDPOnly", 0, 1));
    bool audio = getNumber(L"Sound", 1, 1), copy = getNumber(L"Clipboard", 0, 1);
    bool files = copy && getNumber(L"Files", 0, 1);
    wstring target = getTarget();
    bool operator==(const Options&) const = default;
    bool tcpOnly() const { return network == LD_TCP_ONLY; }
    void saveNetwork() const {
        setNumber(L"TCP", tcpOnly());
        setNumber(L"UDPOnly", network == LD_UDP_ONLY);
    }
    void savePerformance() const {
        setNumber(L"Profile", profile);
        setNumber(L"Codec", codec);
        setNumber(L"Rate", rate);
        setNumber(L"DesktopColor", sharp);
        setNumber(L"Motion", smoothing);
        setNumber(L"Adaptive", adaptive);
        setNumber(L"Map", map);
    }
    void save() const {
        savePerformance();
        saveNetwork();
        setNumber(L"Sound", audio);
        setNumber(L"Clipboard", copy);
        setNumber(L"Files", copy && files);
        RegSetKeyValueW(HKEY_CURRENT_USER, store, L"PeerFilter", REG_SZ, target.c_str(),
                        DWORD((target.size() + 1) * 2));
    }
    LDConfig request(bool host, bool view) const {
        unsigned flags = (host ? 0u : network) | (map ? LD_MAP : 0) | (adaptive ? LD_ADAPTIVE : 0) |
                         (sharp ? LD_SHARP : 0) | (audio ? LD_AUDIO : 0) | (copy ? LD_CLIP : 0) |
                         (copy && files ? LD_FILES : 0);
        if (host)
            return {LD_WINDOWS, 3840, 120, 150, LD_AUTO, flags | (view ? unsigned(LD_VIEW_ONLY) : 0u)};
        return config(LD_WINDOWS, profile, rate, codec, flags);
    }
};
struct Jobs {
    Connection link;
    std::atomic<unsigned> count{0};
    std::mutex lock;
    std::string problem;
};
// Only the UI thread owns the two slots. A worker holds its own Jobs so
// cancellation and draining are always confined to the original session.
struct SessionSlot {
    explicit SessionSlot(bool host) : hosting(host) {}
    const bool hosting;
    Connection link;
    std::shared_ptr<Jobs> jobs;
    bool live = false, closing = false, readonly = false, enrolled = false, recovering = false;
    bool busyClipboard = false, failed = false, enrollFailed = false;
    bool watchingClipboard = false;
    unsigned features = 0;
    Profile quality{};
    Clock::time_point started{}, lastStats{}, rejoined{};
    wstring peer, notice, stats, summary;
    std::string destination, origin;
    bool updateRoute(const LDStats& stats) {
        auto label = wide(routeCaption(stats, origin));
        if (peer == label)
            return false;
        peer = std::move(label);
        return true;
    }
    wstring viewerTitle() const { return L"Luma Direct   ·   " + peer + (readonly ? L"   ·   仅查看" : L""); }
    bool active() const { return link && live && !closing; }
    bool showing(const LanItem& device) const { return active() && destination == endpointKey(device.ip); }
    bool ownsClipboard() const { return link && (features & LD_CLIP); }
    ui::FilePanel files() const {
        auto flags = active() ? features : 0u;
        LDFileInfo info{};
        if (flags & LD_FILES)
            info = ld_file_info(link->s);
        return {info, flags, hosting};
    }
};
int dpi = 96;
int px(int value) {
    return MulDiv(value, dpi, 96);
}
RECT rect(int x, int y, int w, int h) {
    return {px(x), px(y), px(x + w), px(y + h)};
}
void colorBox(HDC dc, RECT r, COLORREF fill, int radius = 0, COLORREF stroke = 0) {
    HBRUSH brush = CreateSolidBrush(fill);
    if (radius) {
        auto pen = CreatePen(PS_SOLID, 1, stroke ? stroke : fill);
        auto oldPen = SelectObject(dc, pen), oldBrush = SelectObject(dc, brush);
        RoundRect(dc, r.left, r.top, r.right, r.bottom, px(radius * 2), px(radius * 2));
        SelectObject(dc, oldPen);
        SelectObject(dc, oldBrush);
        DeleteObject(pen);
    } else
        FillRect(dc, &r, brush);
    DeleteObject(brush);
}
void draw(HDC dc, const wstring& s, HFONT font, RECT r, COLORREF color, UINT format = DT_LEFT) {
    auto old = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, color);
    DrawTextW(dc, s.c_str(), (int)s.length(), &r,
              format | DT_NOPREFIX | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
    SelectObject(dc, old);
}
HFONT font(int height, int weight = FW_NORMAL, const wchar_t* face = L"Microsoft YaHei UI") {
    return CreateFontW(-px(height), 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                       CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, face);
}

#include "paint.hpp"
static LRESULT CALLBACK hoverButton(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
struct App {
    HINSTANCE instance{};
    HWND home{}, viewer{}, video{}, approval{}, reconnect{}, filesWindow{};
    tray::Icon trayIcon;
    HWND parkedPanel{}, activeSettings{}, sharedPanel{};
    bool homeParked = false, viewerParked = false, preferViewer = false, movingToTaskbar = false;
    bool homeAutoParkedForViewer = false;
    Viewport viewport;
    bool capturedF5 = false, capturedF6 = false, surfaceFocused = false;
    bool passwordTrustShown = false;
    int dockX = 0, dockText = 0;
    LDDisplayList displays{};
    bool displayBusy = false;
    SessionSlot inbound{true}, outbound{false};
    SessionSlot* fileOwner = nullptr;
    HICON icon{};
    HFONT title{}, heading{}, regular{}, small{}, mono{}, digits{}, action{}, sub{}, badge{};
    HFONT viewerFont{};
    UINT viewerDpi = 96;
    ui::Layout metrics;
    ui::Directory directory;
    std::shared_ptr<LanPicker> finder;
    bool browsing = false;
    void setScale(unsigned dpi);
    void setViewerScale(unsigned scale);
    int vpx(int n) const { return MulDiv(n, int(viewerDpi), 96); }
    void syncHome(bool layout = true);
    void layoutHome();
    // Up to eight visible cards. Network discovery must not move the form
    // fields or invalidate the dashboard if a heartbeat changes nothing.
    struct VisibleDevices {
        std::array<std::optional<ui::Device>, ui::maxTiles> cards{};
        unsigned page = 0, pages = 1;
        bool empty = true, filtered = false, online = false, finding = false;
        std::string selected;
    } shown;
    void reloadDevices(bool layout = false);
    void layoutDevices(bool resize = false);
    void paintHome(HDC dc, RECT client);
    void dirty(RECT area) const {
        if (home)
            InvalidateRect(home, &area, FALSE);
    }
    void dirtyMode() const {
        dirty(rect(metrics.x, 71 + (metrics.header() - 108) / 2, metrics.mainWidth, 21));
    }
    void dirtyStatus() const { dirty(rect(metrics.x, metrics.height - 32, metrics.mainWidth, 24)); }
    void displayHostStats(bool visible) {
        if (showHostStats != visible) {
            showHostStats = visible;
            dirtyMode();
            dirtyStatus();
        }
    }
    void dirtyRemote() const {
        dirty(rect(metrics.x + 12, metrics.header() + 9, metrics.mainWidth - 145, 46));
    }
    void filterDevices(ui::Filter filter);
    void chooseDevice(const LanItem& target, bool direct);
    bool deviceCommand(int id);
    Options options;
    LanSignal beacon;
    std::string bindKey, listenIP, listenTarget;
    unsigned listenFlags = 0;
    bool pendingRebind = false;
    Clock::time_point checkBind{};
    struct HomeGesture {
        Clock::time_point started{};
        HWND target{};
        ULONG_PTR origin{};
        int hit = 0;
        POINT screen{}, corner{};
        std::string device;
    } homePress;
    std::string previewDevice;
    bool showHostStats = false, searchSelected = false, pendingTrayTip = false;
    unsigned pendingAutoPark = 0;
    int pageDelta = 0;
    Vault vault, draft;
    bool ready = false, locked = false, canTrust = false, retrying = false;
    bool editing = false;
    std::unique_ptr<updates::Client> updater;
    bool updateRequested = false;
    bool updateBusy() const;
    void checkRelease();
    void pollUpgrade(HWND dialog = nullptr);
    void showUpdates();
    unsigned retryDelay = 0, enrollment = 0, draftEnrollment = 0;
    std::vector<wstring> history;
    std::vector<ShareChoice> shareChoices;
    wstring pin, status = L"绿点表示共享服务已响应。未响应的设备也可选择地址直连。", mode, consent;
    bool exitAfter = false, bad = false;
    bool relative = false, fullscreen = false, escapeKey = false;
    WINDOWPLACEMENT placement{};
    unsigned videoW = 0, videoH = 0, mouseButtons = 0;
    bool pressed[232]{};
    HWND control(int id) { return GetDlgItem(home, id); }
    HWND make(HWND parent, const wchar_t* cls, const wchar_t* s, DWORD style, int x, int y, int w, int h,
              int id, HFONT face = nullptr, DWORD ex = 0) {
        HWND item = CreateWindowExW(ex, cls, s, WS_CHILD | WS_VISIBLE | WS_TABSTOP | style, px(x), px(y),
                                    px(w), px(h), parent, (HMENU)(INT_PTR)id, instance, nullptr);
        if (parent == viewer && viewerFont)
            face = viewerFont;
        SendMessageW(item, WM_SETFONT, (WPARAM)(face ? face : regular), TRUE);
        if (style == BS_OWNERDRAW)
            SetWindowSubclass(item, hoverButton, 1, 0);
        return item;
    }
    void create();
    void readHistory() {
        wchar_t buffer[2048]{};
        DWORD size = sizeof(buffer);
        if (RegGetValueW(HKEY_CURRENT_USER, store, L"Recent", RRF_RT_REG_SZ, nullptr, buffer, &size) !=
            ERROR_SUCCESS)
            return;
        std::wistringstream stream(buffer);
        wstring item;
        while (history.size() < 8 && std::getline(stream, item) && item.size() <= 128) {
            history.push_back(item);
            SendMessageW(control(Peer), CB_ADDSTRING, 0, (LPARAM)item.c_str());
        }
    }
    void remember(wstring peer) {
        auto combo = control(Peer);
        SendMessageW(combo, CB_RESETCONTENT, 0, 0);
        std::erase(history, peer);
        if (peer.empty())
            history.clear();
        else
            history.insert(history.begin(), peer);
        if (history.size() > 8)
            history.resize(8);
        wstring joined;
        for (auto& i : history) {
            joined += i + L"\n";
            SendMessageW(combo, CB_ADDSTRING, 0, (LPARAM)i.c_str());
        }
        SetWindowTextW(combo, peer.c_str());
        RegSetKeyValueW(HKEY_CURRENT_USER, store, L"Recent", REG_SZ, joined.c_str(),
                        DWORD((joined.size() + 1) * sizeof(wchar_t)));
    }
    void refresh() {
        auto w = control(Addresses);
        if (!w || SendMessageW(w, CB_GETDROPPEDSTATE, 0, 0))
            return;
        auto saved = bindingKey();
        auto rows = shareMenu();
        bool changed = rows != shareChoices;
        if (changed) {
            shareChoices = std::move(rows);
            SendMessageW(w, CB_RESETCONTENT, 0, 0);
        }
        int index = 0;
        for (size_t i = 0; i < shareChoices.size(); ++i) {
            const auto& item = shareChoices[i];
            if (changed)
                SendMessageW(w, CB_ADDSTRING, 0, (LPARAM)wide(item.label).c_str());
            if (item.key == saved)
                index = int(i);
        }
        if (SendMessageW(w, CB_GETCURSEL, 0, 0) != index)
            SendMessageW(w, CB_SETCURSEL, index, 0);
    }
    void selectNetwork() {
        auto i = SendMessageW(control(Addresses), CB_GETCURSEL, 0, 0);
        if (!sharing() && i >= 0 && size_t(i) < shareChoices.size()) {
            if (saveBinding(shareChoices[i].key))
                message(L"已保存共享和网页入口。连接方式由控制端选择。");
            else
                message(L"未能保存网卡选择，仍使用之前的设置。", true);
        }
        refresh();
    }
    void updateMode() {
        ShowWindow(control(RestoreAuto),
                   (options.network && !outbound.link) ? SW_SHOWNOACTIVATE : SW_HIDE);
        auto p = profiles[options.profile];
        mode = L"控制端 · " + wide(networkMode(options.network).title) + L"   /   " +
               displayUI::profileName(p.maxEdge) + L"  ·  " + to_wstring(p.fps) + L" FPS   /   " +
               (options.codec == 1   ? L"H.264"
                : options.codec == 2 ? L"HEVC"
                                     : L"自动编码");
        if (options.audio)
            mode += L"   /   声音";
        if (options.copy && !Button_GetCheck(control(ViewOnly)))
            mode += options.files ? L"   /   剪贴板与文件" : L"   /   剪贴板";
        if (desktopColorRequested(p, options.sharp, options.tcpOnly()))
            mode += L"   /   原色增强";
        chrome::label(control(Access),
                      enabled(vault) ? (ld_vault_flags(vault.get()) == LD_ACCESS_PERSONAL ? L"个人电脑 · 开"
                                                                                          : L"无人值守 · 开")
                                     : L"访问管理");
        dirtyMode();
    }
    void message(wstring value, bool error = false) {
        status = std::move(value);
        bad = error;
        dirtyStatus();
    }
    void notice(SessionSlot& slot, wstring value, bool error = false) {
        slot.notice = std::move(value);
        slot.failed = error;
        if (!slot.hosting || (!sharing() && !outbound.link))
            message(slot.notice, error);
        if (slot.hosting) {
            dirtyMode();
            if (showHostStats)
                dirtyStatus();
        } else if (outbound.link)
            dirtyRemote();
    }
    bool sharing() const { return inbound.link || retrying; }
    bool editingAllowed() const { return !approval && !exitAfter; }
    bool refreshAccess() {
        if (!enabled(vault) && !Button_GetCheck(control(AnnounceLan)))
            beacon.reset();
        if (!inbound.link)
            return true;
        return !inbound.closing && ld_refresh_access(inbound.link->s, vault.get()) != 0;
    }
    void paint(HDC destination = nullptr);
    void drawButton(DRAWITEMSTRUCT* b);
    unsigned method() { return unsigned(SendMessageW(control(Method), CB_GETCURSEL, 0, 0)); }
    void changeMethod() {
        auto m = method();
        bool trust = m == LD_TRUSTED;
        auto before = text(control(Peer));
        auto choices = history;
        if (trust) {
            choices.clear();
            for (auto& peer : trustedPeers(vault))
                choices.push_back(wide(peer));
            if (before.empty() && choices.size() == 1)
                before = choices[0];
        }
        SendMessageW(control(Peer), CB_RESETCONTENT, 0, 0);
        for (auto& peer : choices)
            SendMessageW(control(Peer), CB_ADDSTRING, 0, (LPARAM)peer.c_str());
        SetWindowTextW(control(Peer), before.c_str());
        EnableWindow(control(Pin), !trust);
        EnableWindow(control(Request), !trust && bool(vault));
        SetWindowTextW(control(Pin), L"");
        bool saveDevice = m == LD_PASSWORD && bool(vault);
        chrome::label(control(Request),
                      !vault       ? L"凭据不可用，无法保存"
                      : trust      ? (choices.empty() ? L"请先用密码申请信任" : L"已有授权，无需再请求")
                      : saveDevice ? L"记住这台设备"
                                   : L"请求对方信任本机");
        // Preserve a deliberate opt-out when refreshing the same password form.
        if (!saveDevice || !passwordTrustShown)
            Button_SetCheck(control(Request), saveDevice ? BST_CHECKED : BST_UNCHECKED);
        passwordTrustShown = saveDevice;
        SendMessageW(control(Pin), EM_SETCUEBANNER, TRUE,
                     (LPARAM)(trust
                                  ? (choices.empty() ? L"尚未授权，请先请求信任" : L"使用本机保存的设备凭据")
                              : m == LD_PASSWORD ? L"6 至 128 个字符"
                                                 : L"8 位数字"));
    }
    void switchControls();
    void begin(bool host, bool resuming = false);
    void settingsChanged();
    bool tryRebind();
    void transferWindow(SessionSlot& owner);
    void viewerTools();
    wstring viewerDetails() const;
    void refreshDisplays();
    void selectDisplay(unsigned id);
    void releaseDisplayInput();
    bool changingDisplay() const {
        return displayBusy ||
               (displays.active && outbound.link && outbound.link->displayedSource != displays.active);
    }
    void command(int id);
    void tick();
    void pollSession(SessionSlot& slot);
    void connected(SessionSlot& slot, const LDEvent& e);
    void finish(SessionSlot& slot, wstring reason, bool error = false);
    void ended(SessionSlot& slot, wstring reason, bool error) {
        if (slot.hosting && (ready || slot.live))
            retryDelay = locked ? 60000 : (error && slot.live) ? 6000 : 1000;
        // LD_LIVE can precede the first picture. Keep a failed connection visible
        // even if the host simply closed while starting its display capture.
        const bool viewing = !slot.hosting && slot.active();
        if (viewing && !slot.link->width) {
            if (!error || reason.empty() || reason == L"已断开")
                reason = L"远端在首帧画面到达前结束了会话，请检查共享端的显示器和录屏权限后重试。";
            error = true;
        }
        const bool showIssue = viewing && error && homeAutoParkedForViewer && !viewerParked && !exitAfter &&
                               !approval && viewer && IsWindowVisible(viewer);
        finish(slot, std::move(reason), error);
        if (showIssue && IsWindow(home)) {
            showHostStats = false;
            reveal(home);
        }
    }
    void closed(SessionSlot& slot);
    void quit();
    void closeApproval();
    wstring trayStatus() const;
    bool refreshTray(bool verify = false);
    void park(HWND window);
    void autoPark();
    void resetHomePress();
    void sharedAction(int id, const std::string& device);
    void openSharedPanel(int id);
    void sharedPanelAction(int id);
    void closeSharedPanel() {
        if (sharedPanel)
            DestroyWindow(sharedPanel);
    }
    bool filterSharedInput(HWND window, UINT msg, WPARAM wp, LPARAM lp);
    void reveal(HWND window);
    void activate();
    HMENU trayMenu() const;
    void trayEvent(WPARAM wp, LPARAM lp);
    void openViewer(wstring title);
    void layout();
    void layoutTools(int width, int height);
    void mouseMode(bool enabled);
    void release();
    void toggleFullscreen();
    LRESULT viewMessage(HWND hwnd, UINT msg, WPARAM w, LPARAM l);
    LRESULT imageMessage(HWND hwnd, UINT msg, WPARAM w, LPARAM l);
    ~App() {
        for (auto f : {title, heading, regular, small, mono, digits, action, sub, badge, viewerFont})
            if (f)
                DeleteObject(f);
    }
};
App app;
#include "dashboard.hpp"
#include "viewer-bar.hpp"
#include "viewer-displays.hpp"
#include "tray-ui.hpp"
#include "home-input.hpp"

struct LocalList {
    std::shared_ptr<LanPicker> picker;
    bool first = true;
    LanItem selected;
    bool pickAgain = false;
    static bool sameDevice(const LanItem& a, const LanItem& b) {
        return !a.ip.empty() && endpointKey(a.ip) == endpointKey(b.ip) && a.provider == b.provider &&
               a.label == b.label;
    }
    Clock::time_point start = Clock::now();
};
INT_PTR CALLBACK lanProc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    if (viewerInput::fromSharedDesktop(msg) || viewerInput::sharedCommand(msg))
        return TRUE;
    if (msg == WM_INITDIALOG) {
        EnumChildWindows(w, guardDashboardChild, 0);
        SetWindowLongPtrW(w, DWLP_USER, lp);
        EnableWindow(GetDlgItem(w, IDOK), FALSE);
        SetTimer(w, 1, 350, nullptr);
    }
    auto ui = reinterpret_cast<LocalList*>(GetWindowLongPtrW(w, DWLP_USER));
    if (!ui)
        return FALSE;
    auto list = GetDlgItem(w, LAN_DEVICES);
    auto& items = ui->picker->rows;
    auto index = [&] { return size_t(SendMessageW(list, LB_GETCURSEL, 0, 0)); };
    if (msg == WM_COMMAND && LOWORD(wp) == LAN_DEVICES && HIWORD(wp) == LBN_SELCHANGE) {
        if (index() < items.size()) {
            ui->pickAgain = false;
            EnableWindow(GetDlgItem(w, IDOK), TRUE);
            SetDlgItemTextW(w, LAN_HINT, L"选择后填入地址，连接仍需验证。");
        }
        return TRUE;
    }
    if (msg == WM_TIMER || msg == WM_INITDIALOG) {
        if (!ui->picker->valid()) {
            SetDlgItemTextW(w, LAN_HINT, L"无法打开 UDP 49328 端口，仍可通过 IP 连接。");
            return TRUE;
        }
        auto i = index();
        const auto last = i < items.size() ? items[i] : LanItem{};
        if (ui->picker->refresh() || ui->first) {
            ui->first = false;
            SendMessageW(list, LB_RESETCONTENT, 0, 0);
            size_t selected = (ui->pickAgain || !last.ip.empty()) ? items.size() : 0;
            for (size_t n = 0; n < items.size(); ++n) {
                const auto& item = items[n];
                auto label = wide(availability(item, item.requiresAuthentication) + "    " + item.ip +
                                  "    " + item.label + " · " + item.provider);
                SendMessageW(list, LB_ADDSTRING, 0, (LPARAM)label.c_str());
                if (LocalList::sameDevice(last, items[n]))
                    selected = n;
            }
            if (selected < items.size())
                SendMessageW(list, LB_SETCURSEL, selected, 0);
            else if (!last.ip.empty())
                ui->pickAgain = true;
            EnableWindow(GetDlgItem(w, IDOK), selected < items.size());
            SetDlgItemTextW(w, LAN_HINT,
                            ui->pickAgain   ? L"之前选择的设备已变更，请重新选择。"
                            : items.empty() ? L"正在查找局域网和组网设备…"
                                            : L"选择后填入地址，连接仍需验证。");
        }
        if (items.empty() && Clock::now() - ui->start > 4s)
            SetDlgItemTextW(w, LAN_HINT, L"暂未发现。请检查本地网络权限、防火墙和无线网络隔离。");
        return TRUE;
    }
    if (msg == WM_COMMAND &&
        (LOWORD(wp) == IDOK || (LOWORD(wp) == LAN_DEVICES && HIWORD(wp) == LBN_DBLCLK))) {
        size_t i = index();
        if (i >= items.size())
            return TRUE;
        // A presence reply can update the label or online state on this
        // very click. Re-resolve the same endpoint, never just its row.
        const auto selected = items[i];
        ui->picker->refresh();
        auto row = std::find_if(items.begin(), items.end(),
                                [&](const LanItem& item) { return LocalList::sameDevice(selected, item); });
        if (row != items.end())
            ui->selected = *row;
        EndDialog(w, row != items.end() ? IDOK : IDRETRY);
        return TRUE;
    }
    if (msg == WM_CLOSE || (msg == WM_COMMAND && LOWORD(wp) == IDCANCEL)) {
        EndDialog(w, IDCANCEL);
        return TRUE;
    }
    return FALSE;
}

#include "panel-ui.hpp"
// These are the only settings editable in the shared desktop panel. Network
// filters, credentials and session permissions stay in the local dialog.
static bool readPerformance(HWND w, Options& o) {
    unsigned value = GetDlgItemInt(w, RATE, nullptr, FALSE);
    if (!text(GetDlgItem(w, RATE)).empty() && (value < 2 || value > 150))
        return false;
    o.rate = value;
    o.profile = std::min(unsigned(std::size(profiles) - 1),
                         unsigned(SendDlgItemMessageW(w, PROFILE, CB_GETCURSEL, 0, 0)));
    o.codec = std::min(2u, unsigned(SendDlgItemMessageW(w, CODEC, CB_GETCURSEL, 0, 0)));
    o.sharp = IsDlgButtonChecked(w, SHARP);
    o.smoothing = IsDlgButtonChecked(w, SMOOTHING);
    o.adaptive = IsDlgButtonChecked(w, ADAPT);
    o.map = IsDlgButtonChecked(w, MAPPING);
    return true;
}
static void showNetworkMode(HWND w, const NetworkMode& mode) {
    if (w != app.sharedPanel)
        SetDlgItemTextW(w, ACCESS_FOOTER, (L"2K / 4K 断开后恢复主屏。" + wide(mode.hint)).c_str());
}
INT_PTR CALLBACK settingsProc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    if (auto result = panel::message(w, msg, wp, lp))
        return result;
    auto& o = app.options;
    if (msg == WM_INITDIALOG) {
        if (lp)
            SetWindowTextW(w, L"性能与键鼠 · 新设置在下次连接时生效");
        for (auto p : profiles) {
            auto label = displayUI::profileName(p.maxEdge) + L" · " + to_wstring(p.fps) + L" FPS · " +
                         to_wstring(p.mbps) + L" Mbps";
            SendDlgItemMessageW(w, PROFILE, CB_ADDSTRING, 0, (LPARAM)label.c_str());
        }
        for (auto label : {L"自动选择", L"H.264  ·  兼容优先", L"HEVC  ·  需两端支持"})
            SendDlgItemMessageW(w, CODEC, CB_ADDSTRING, 0, (LPARAM)label);
        SendDlgItemMessageW(w, PROFILE, CB_SETCURSEL, o.profile, 0);
        SendDlgItemMessageW(w, CODEC, CB_SETCURSEL, o.codec, 0);
        if (o.rate)
            SetDlgItemInt(w, RATE, o.rate, FALSE);
        SendDlgItemMessageW(w, RATE, EM_SETCUEBANNER, TRUE, (LPARAM)L"默认");
        SendDlgItemMessageW(w, PUNCH, EM_SETCUEBANNER, TRUE, (LPARAM)L"留空自动，可填对方 IP:端口");
        CheckDlgButton(w, SYSTEM_AUDIO, o.audio);
        CheckDlgButton(w, SYNC_CLIP, o.copy);
        CheckDlgButton(w, SYNC_FILES, o.copy && o.files);
        EnableWindow(GetDlgItem(w, SYNC_FILES), o.copy);
        CheckDlgButton(w, SHARP, o.sharp);
        CheckDlgButton(w, SMOOTHING, o.smoothing);
        CheckDlgButton(w, ADAPT, o.adaptive);
        CheckDlgButton(w, MAPPING, o.map);
        if (w == app.sharedPanel) {
            SetDlgItemTextW(w, LINK_TITLE, L"本机共享 · 支持 UDP 和 TCP");
            SendDlgItemMessageW(w, LINK_MODE, CB_ADDSTRING, 0, (LPARAM)L"由控制端选择");
            SendDlgItemMessageW(w, LINK_MODE, CB_SETCURSEL, 0, 0);
        } else {
            for (const auto& mode : networkModes)
                SendDlgItemMessageW(w, LINK_MODE, CB_ADDSTRING, 0, (LPARAM)wide(mode.title).c_str());
            SendDlgItemMessageW(w, LINK_MODE, CB_SETCURSEL, networkIndex(o.network), 0);
            showNetworkMode(w, networkMode(o.network));
            SetDlgItemTextW(w, PUNCH, o.target.c_str());
        }
        SendDlgItemMessageW(w, PUNCH, EM_SETLIMITTEXT, 128, 0);
        return TRUE;
    }
    if (msg != WM_COMMAND)
        return FALSE;
    if (LOWORD(wp) == LINK_MODE && HIWORD(wp) == CBN_SELCHANGE) {
        auto index = unsigned(SendDlgItemMessageW(w, LINK_MODE, CB_GETCURSEL, 0, 0));
        if (index < std::size(networkModes))
            showNetworkMode(w, networkModes[index]);
        return TRUE;
    }
    if (LOWORD(wp) == SYNC_CLIP) {
        BOOL enabled = IsDlgButtonChecked(w, SYNC_CLIP);
        EnableWindow(GetDlgItem(w, SYNC_FILES), enabled);
        if (!enabled)
            CheckDlgButton(w, SYNC_FILES, FALSE);
        return TRUE;
    }
    if (LOWORD(wp) == IDOK) {
        auto previous = o;
        auto index = unsigned(SendDlgItemMessageW(w, LINK_MODE, CB_GETCURSEL, 0, 0));
        if (index >= std::size(networkModes))
            return TRUE;
        if (!readPerformance(w, o)) {
            MessageBoxW(w, L"码率应为 2 至 150 的整数。", L"设置", MB_OK | MB_ICONWARNING);
            return TRUE;
        }
        o.audio = IsDlgButtonChecked(w, SYSTEM_AUDIO);
        o.copy = IsDlgButtonChecked(w, SYNC_CLIP);
        o.files = o.copy && IsDlgButtonChecked(w, SYNC_FILES);
        o.network = networkModes[index].flags;
        o.target = text(GetDlgItem(w, PUNCH));
        if (o != previous)
            o.save();
        app.updateMode();
        if (IsDlgButtonChecked(w, FORGET)) {
            app.remember(L"");
            app.changeMethod();
            app.reloadDevices();
        }
        app.message(L"下次控制其他设备 · " + wide(networkMode(o.network).title) +
                    (o.target.empty() ? L"" : L"。手动打洞地址会限制共享来源 IP。"));
        // Profile, bitrate, codec and interpolation are viewer-side
        // preferences. Rebind only if the listener's own request changed.
        if (previous.target != o.target ||
            previous.request(true, false).flags != o.request(true, false).flags)
            app.settingsChanged();
        EndDialog(w, IDOK);
        return TRUE;
    }
    if (LOWORD(wp) == IDCANCEL) {
        EndDialog(w, IDCANCEL);
        return TRUE;
    }
    return FALSE;
}
static unsigned chosenNetwork(HWND w) {
    auto picked = SendDlgItemMessageW(w, SHARE_NETWORK, CB_GETCURSEL, 0, 0);
    return picked < 0 ? unsigned(-1)
                      : unsigned(SendDlgItemMessageW(w, SHARE_NETWORK, CB_GETITEMDATA, picked, 0));
}
struct AccessDialog : ui::AccessForm {
    const bool idleAtOpen;
    explicit AccessDialog(bool idle) : ui::AccessForm(app.vault, bindingKey()), idleAtOpen(idle) {}
};
static void updateAccess(HWND w, AccessDialog& form, bool refreshTrust = true) {
    chrome::label(w, IDOK, form.idleAtOpen && form.waiting ? L"保存并共享" : L"保存");
    chrome::check(w, UNATTENDED, form.waiting);
    chrome::check(w, PERSONAL_ACCESS, form.personal);
    chrome::check(w, REQUIRE_PROMPT, form.confirm && !form.personal);
    chrome::check(w, LOGIN_ITEM, form.startup);
    chrome::enable(GetDlgItem(w, LOGIN_ITEM), form.login != LoginState::Unavailable);
    chrome::enable(GetDlgItem(w, REQUIRE_PROMPT), form.waiting && !form.personal);
    for (int id : {NEW_PASSWORD, REPEAT_PASSWORD, PERSONAL_ACCESS, PERSONAL_HINT, ENROLL_HINT})
        chrome::enable(GetDlgItem(w, id), form.waiting);
    chrome::label(w, ACCESS_HINT,
                  !form.waiting   ? L"关闭时每次使用临时配对码都需本机确认。"
                  : form.personal ? L"免确认访问只适合自己的电脑。"
                  : form.confirm  ? L"仅已信任设备免确认，新信任请求需本机同意。"
                                  : L"临时码和新信任请求仍需本机确认。");
    chrome::label(w, LOGIN_HINT,
                  form.login == LoginState::Unavailable ? L"登录项不可用，请检查启动应用设置。"
                  : form.startup && form.login == LoginState::Approval
                      ? L"请在 Windows 启动应用设置中允许自动启动。"
                      : L"首次使用请先在本机完成权限设置。");
    if (!refreshTrust)
        return;
    SendDlgItemMessageW(w, TRUST_LIST, CB_RESETCONTENT, 0, 0);
    int n = 0;
    while (n < 32) {
        auto text = wide(deviceLabel(app.draft, n));
        if (text.empty())
            break;
        SendDlgItemMessageW(w, TRUST_LIST, CB_ADDSTRING, 0, (LPARAM)text.c_str());
        n++;
    }
    if (!n)
        SendDlgItemMessageW(w, TRUST_LIST, CB_ADDSTRING, 0, (LPARAM)L"暂无信任设备");
    SendDlgItemMessageW(w, TRUST_LIST, CB_SETCURSEL, 0, 0);
    chrome::enable(GetDlgItem(w, TRUST_LIST), n > 0);
    chrome::enable(GetDlgItem(w, REMOVE_DEVICE), n > 0);
}
INT_PTR CALLBACK accessProc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    using ui::AccessChange;
    using ui::AccessResult;
    if (auto result = panel::message(w, msg, wp, lp))
        return result;
    if (msg == WM_INITDIALOG) {
        if (lp)
            SetWindowTextW(w, L"访问管理 · 当前连接保持运行");
        app.draft = copyVault(app.vault);
        app.draftEnrollment = app.enrollment;
        auto form = new AccessDialog(!lp);
        SetWindowLongPtrW(w, DWLP_USER, (LONG_PTR)form);
        for (unsigned i = 0; i < form->options.size(); ++i) {
            auto entry = wide(form->options[i].title);
            auto row = SendDlgItemMessageW(w, SHARE_NETWORK, CB_ADDSTRING, 0, (LPARAM)entry.c_str());
            if (row >= 0) {
                SendDlgItemMessageW(w, SHARE_NETWORK, CB_SETITEMDATA, row, i);
                if (i == form->current)
                    SendDlgItemMessageW(w, SHARE_NETWORK, CB_SETCURSEL, row, 0);
            }
        }
        chrome::label(w, SHARE_HINT, wide(form->hint(chosenNetwork(w))));
        for (int id : {NEW_PASSWORD, REPEAT_PASSWORD})
            SendDlgItemMessageW(w, id, EM_SETLIMITTEXT, 270, 0);
        SendDlgItemMessageW(w, NEW_PASSWORD, EM_SETCUEBANNER, TRUE,
                            (LPARAM)(form->waiting ? L"留空保留原密码" : L"6 至 128 个字符"));
        SendDlgItemMessageW(w, REPEAT_PASSWORD, EM_SETCUEBANNER, TRUE, (LPARAM)L"再次输入新密码");
        updateAccess(w, *form);
        return TRUE;
    }
    auto form = reinterpret_cast<AccessDialog*>(GetWindowLongPtrW(w, DWLP_USER));
    if (msg == WM_NCDESTROY) {
        SetWindowLongPtrW(w, DWLP_USER, 0);
        delete form;
        return FALSE;
    }
    if (msg != WM_COMMAND || !form)
        return FALSE;
    auto id = LOWORD(wp);
    switch (id) {
    case SHARE_NETWORK:
        if (HIWORD(wp) == CBN_SELCHANGE || HIWORD(wp) == CBN_CLOSEUP)
            chrome::label(w, SHARE_HINT, wide(form->hint(chosenNetwork(w))));
        return TRUE;
    case UNATTENDED:
    case LOGIN_ITEM:
    case PERSONAL_ACCESS:
    case REQUIRE_PROMPT:
        form->toggle(id == UNATTENDED        ? AccessChange::Waiting
                     : id == LOGIN_ITEM      ? AccessChange::Startup
                     : id == PERSONAL_ACCESS ? AccessChange::Personal
                                             : AccessChange::Confirm,
                     IsDlgButtonChecked(w, id) != BST_UNCHECKED);
        updateAccess(w, *form, false);
        return TRUE;
    case REMOVE_DEVICE: {
        auto index = SendDlgItemMessageW(w, TRUST_LIST, CB_GETCURSEL, 0, 0);
        if (index >= 0 && IsWindowEnabled(GetDlgItem(w, TRUST_LIST))) {
            ld_vault_remove(app.draft.get(), unsigned(index));
            form->removedDevice = true;
        }
        updateAccess(w, *form);
        return TRUE;
    }
    case IDOK: {
        if (app.draftEnrollment != app.enrollment) {
            MessageBoxW(w, L"另一会话刚保存了设备授权。请重新打开访问管理后再保存，以保留最新授权。",
                        L"信任设备已更新", MB_OK | MB_ICONINFORMATION);
            EndDialog(w, IDCANCEL);
            return TRUE;
        }
        auto first = rawText(GetDlgItem(w, NEW_PASSWORD)), second = rawText(GetDlgItem(w, REPEAT_PASSWORD));
        bool match = first == second;
        auto secret = utf8(first);
        SecureZeroMemory(first.data(), first.size() * sizeof(wchar_t));
        SecureZeroMemory(second.data(), second.size() * sizeof(wchar_t));
        unsigned selection = chosenNetwork(w);
        bool accessChanged = form->removedDevice || form->flags() != ld_vault_flags(app.vault.get()) ||
                             (form->waiting && !secret.empty());
        auto result = form->waiting && !match
                          ? AccessResult::InvalidPassword
                          : form->apply(app.vault, app.draft, secret.c_str(), selection, saveBinding);
        SecureZeroMemory(secret.data(), secret.size());
        const wchar_t* error = nullptr;
        if (result == AccessResult::InvalidPassword)
            error = match ? L"请设置 6 至 128 个字符的固定密码，不能全部为空白或包含控制字符。"
                          : L"两次输入的密码不同，请核对。";
        else if (result == AccessResult::VaultFailed)
            error = L"无法加密保存，原访问设置仍然有效。";
        else if (result == AccessResult::NetworkFailed)
            error = L"共享网卡无法保存，访问设置未变更。请重新选择网卡。";
        else if (result == AccessResult::RestoreFailed)
            error = L"访问设置保存失败，原网卡无法恢复。请核对共享网卡后再启动共享。";
        if (error) {
            MessageBoxW(w, error, L"访问管理", MB_OK | MB_ICONWARNING);
            if (result == AccessResult::RestoreFailed)
                EndDialog(w, IDABORT);
            return TRUE;
        }
        bool updated = !accessChanged || app.refreshAccess();
        if (selection < form->options.size() && form->options[selection].key != form->saved)
            app.settingsChanged();
        if (!updated)
            app.message(L"权限已保存，当前共享尚未更新。请停止并重新开始共享。", true);
        if (result == AccessResult::LoginPending)
            MessageBoxW(w, L"共享设置已保存。请在「设置 → 应用 → 启动」允许 Luma Direct 自动启动。",
                        L"请允许自动启动", MB_OK | MB_ICONINFORMATION);
        else if (result == AccessResult::LoginFailed)
            MessageBoxW(w, L"共享设置已保存，但自动启动设置未生效。请检查 Windows 启动应用设置。",
                        L"自动启动设置未生效", MB_OK | MB_ICONWARNING);
        EndDialog(w, IDOK);
        return TRUE;
    }
    case IDCANCEL:
        EndDialog(w, IDCANCEL);
        return TRUE;
    }
    return FALSE;
}
INT_PTR CALLBACK consentProc(HWND w, UINT msg, WPARAM wp, LPARAM) {
    if (viewerInput::fromSharedDesktop(msg) || viewerInput::sharedCommand(msg))
        return TRUE;
    if (msg == WM_INITDIALOG) {
        EnumChildWindows(w, guardDashboardChild, 0);
        SetDlgItemTextW(w, CONSENT_TEXT, app.consent.c_str());
        ShowWindow(GetDlgItem(w, TRUST_ALLOW), app.canTrust ? SW_SHOW : SW_HIDE);
        return TRUE;
    }
    if (msg == WM_CLOSE ||
        (msg == WM_COMMAND && (LOWORD(wp) == IDOK || LOWORD(wp) == IDCANCEL || LOWORD(wp) == TRUST_ALLOW))) {
        bool accept = msg == WM_COMMAND && LOWORD(wp) == IDOK;
        app.closeApproval();
        if (app.inbound.link && !app.inbound.closing) {
            if (accept)
                ld_approve(app.inbound.link->s);
            else if (msg == WM_COMMAND && LOWORD(wp) == TRUST_ALLOW && app.canTrust)
                ld_grant(app.inbound.link->s);
            else
                app.ended(app.inbound, L"已拒绝连接", false);
        }
        return TRUE;
    }
    return FALSE;
}
#include "transfer-ui.hpp"
#include "web-ui.hpp"
#include "shared-panel.hpp"
#include "update-ui.hpp"
void App::command(int id) {
    if (exitAfter || deviceCommand(id))
        return;
    auto& link = outbound.link;
    switch (id) {
    case SoftwareUpdates:
        showUpdates();
        break;
    case tray::Exit:
        quit();
        break;
    case tray::Stop:
        // A menu can outlive the session it described. Never start
        // sharing as a side effect of choosing "stop".
        if (sharing() && !inbound.closing)
            begin(true);
        break;
    case tray::EndVisitor:
        if (inbound.active())
            ended(inbound, L"已断开来访连接", false);
        break;
    case tray::Disconnect:
        finish(outbound, L"已断开远程桌面");
        break;
    case RestoreAuto:
        if (!link) {
            options.network = 0;
            options.saveNetwork();
            updateMode();
            message(L"已恢复自动选路。优先使用延迟最低的 UDP，必要时使用 TCP 或已有组网中继。");
        }
        break;
    case AnnounceLan:
        if (!sharing()) {
            auto on = Button_GetCheck(control(AnnounceLan));
            setNumber(L"LAN", on);
            message(on ? L"等待时显示本机临时编号。指定对方 IP 时不发布，连接仍需身份验证。"
                       : L"已关闭局域网可见，对方仍可填写 IP 连接");
        }
        break;
    case FindLan: {
        if (link)
            break;
        LocalList pane{};
        pane.picker = finder ? finder : std::make_shared<LanPicker>();
        pane.picker->watchKnown(vault.get());
        pane.picker->watchRecent(recentAddresses(history));
        auto res = DialogBoxParamW(instance, MAKEINTRESOURCEW(LAN_DIALOG), home, lanProc, (LPARAM)&pane);
        if (finder)
            reloadDevices();
        if (res == IDRETRY)
            message(L"设备信息已变更，请重新选择。", true);
        if (res != IDOK)
            break;
        chooseDevice(pane.selected, false);
        break;
    }
    case Connect:
        begin(false);
        break;
    case Host:
        begin(true);
        break;
    case Refresh:
        refresh();
        break;
    case Mute:
        if (outbound.active() && (outbound.features & LD_AUDIO)) {
            link->muted = !link->muted;
            SetWindowTextW(GetDlgItem(viewer, Mute), link->muted ? L"F10  恢复" : L"F10  静音");
            SetFocus(viewer);
        }
        break;
    case ViewOnly:
        if (!sharing()) {
            setNumber(L"ViewOnly", Button_GetCheck(control(ViewOnly)));
            updateMode();
        }
        break;
    case WebAccess:
    case Access:
    case Prefs: {
        if (!editingAllowed() || editing)
            break;
        closeSharedPanel();
        if (id != Prefs && !vault)
            vault = readVault();
        if (id != Prefs && !vault) {
            message(L"无法解密凭据，请检查 Windows 登录账户。", true);
            break;
        }
        const bool unattended = enabled(vault);
        const bool running = sharing();
        // Modal dialog dispatch still pumps session timers. Do not tear
        // down either connection merely to inspect or copy a setting.
        editing = true;
        auto rc = id == Prefs
                      ? DialogBoxParamW(instance, MAKEINTRESOURCEW(SETTINGS), home, settingsProc, running)
                  : id == WebAccess
                      ? DialogBoxParamW(instance, MAKEINTRESOURCEW(WEB_DIALOG), home, webProc, running)
                      : DialogBoxParamW(instance, MAKEINTRESOURCEW(ACCESS_DIALOG), home, accessProc, running);
        editing = false;
        draft.reset();
        if (exitAfter)
            break;
        if (approval) {
            EnableWindow(home, FALSE);
            SetForegroundWindow(approval);
        }
        if (rc == -1)
            message(L"无法打开设置。", true);
        if (id == WebAccess && rc == webDialog::startSharing && !running && !sharing())
            begin(true);
        if (id == Access && rc == IDOK) {
            refresh();
            updateMode();
            if (!outbound.link && method() == LD_TRUSTED)
                changeMethod();
            syncHome();
            // A stop from the tray while this dialog was open takes priority.
            if (!running && !sharing() && enabled(vault))
                begin(true);
            else if (unattended && !enabled(vault) && sharing())
                message(L"无人值守已关闭，本次共享继续运行。点击「停止共享」可结束。");
        }
        break;
    }
    case CopyIP: {
        refresh();
        auto i = SendMessageW(control(Addresses), CB_GETCURSEL, 0, 0);
        auto ip = i >= 0 && size_t(i) < shareChoices.size() ? shareChoices[i].ip : std::string{};
        if (inbound.link && !listenIP.empty())
            ip = listenIP;
        if (ip.empty()) {
            message(L"所选网卡未就绪，请检查连接。", true);
            break;
        }
        clipboard(home, wide(ip));
        message(L"本机 IP 已复制");
        break;
    }
    case CopyPIN:
        if (!pin.empty()) {
            auto temporary = utf8(pin);
            bool ok = webDialog::copy(home, temporary);
            SecureZeroMemory(temporary.data(), temporary.size());
            message(ok ? L"配对码已复制，请通过可信渠道传给对方" : L"配对码未复制，请重试", !ok);
        }
        break;
    case NativePixels:
        if (viewer && outbound.active()) {
            viewport.toggle();
            if (viewport.nativePixels && !fullscreen)
                toggleFullscreen();
            else
                layout();
            SetFocus(viewer);
        }
        break;
    case SwitchIME:
    case SwitchApplication:
        if (viewer && outbound.active() && !outbound.readonly && !changingDisplay()) {
            SetFocus(viewer);
            link->input(id == SwitchIME ? LD_IME : LD_SWITCH_APP);
        }
        break;
    case Files:
        transferWindow(inbound.active() || !outbound.active() ? inbound : outbound);
        break;
    case Transfer:
        transferWindow(outbound);
        break;
    case ViewTools:
        viewerTools();
        break;
    case CompatibleDisplay:
        if (outbound.active())
            link->compatibility = !link->compatibility;
        break;
    case Smoothing:
        if (link)
            link->smoothing = !link->smoothing;
        break;
    case Details:
        if (viewer && outbound.active())
            MessageBoxW(viewer, viewerDetails().c_str(), L"远程桌面 · 连接性能", MB_OK | MB_ICONINFORMATION);
        break;
    case ParkHome:
        park(home);
        break;
    case HostDetails: {
        auto description = inbound.notice;
        if (ready && !inbound.live)
            description += L"\r\n\r\n查看设置或复制链接不会暂停共享。";
        if (!inbound.summary.empty())
            description += L"\r\n" + inbound.summary;
        if (inbound.busyClipboard)
            description += L"\r\n\r\n建立本次共享时剪贴板已被占用，本次未启用同步。";
        if (escapeKey && description.find(L"Ctrl + Shift + F9") == wstring::npos)
            description += L"\r\n\r\nCtrl + Shift + F9 可立即停止本机共享。";
        MessageBoxW(home, description.c_str(), L"本机共享 · 连接详情", MB_OK | MB_ICONINFORMATION);
        break;
    }
    case tray::Desktop:
    case ShowViewer:
        reveal(viewer);
        break;
    case tray::Home:
    case ManageSessions:
        reveal(home);
        break;
    case QuitView:
        finish(outbound, L"已断开远程桌面");
        break;
    case Relative:
        mouseMode(!relative);
        SetFocus(viewer);
        break;
    case Full:
        toggleFullscreen();
        SetFocus(viewer);
        break;
    }
}
#include "sessions.hpp"
// The viewer may be on a different monitor from the still-visible dashboard.
// Never rescale the home form's controls when only the viewer changes DPI.
void App::setViewerScale(unsigned scale) {
    if (viewerFont && viewerDpi == scale)
        return;
    viewerDpi = scale;
    auto next = CreateFontW(-vpx(13), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                            CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
    if (!next)
        return;
    auto previous = std::exchange(viewerFont, next);
    if (viewer)
        for (auto item = GetWindow(viewer, GW_CHILD); item; item = GetWindow(item, GW_HWNDNEXT))
            if (item != video)
                SendMessageW(item, WM_SETFONT, WPARAM(viewerFont), TRUE);
    if (previous)
        DeleteObject(previous);
}
void App::openViewer(wstring titleText) {
    viewerParked = false;
    preferViewer = true;
    setViewerScale(windowDpi(home));
    RECT desktop{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &desktop, 0);
    int w = std::min(vpx(1250), int((desktop.right - desktop.left) * .9));
    int h = std::min(w * 9 / 16 + vpx(80), int((desktop.bottom - desktop.top) * .9));
    viewer = CreateWindowW(viewClass, titleText.c_str(), WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                           desktop.left + (desktop.right - desktop.left - w) / 2,
                           desktop.top + (desktop.bottom - desktop.top - h) / 2, w, h, nullptr, nullptr,
                           instance, nullptr);
    if (!viewer)
        return;
    if (auto menu = GetSystemMenu(viewer, FALSE)) {
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, tray::Disconnect, L"断开远程桌面");
        AppendMenuW(menu, MF_STRING, tray::Home, L"显示主页");
    }
    setViewerScale(windowDpi(viewer));
    video = CreateWindowW(imageClass, L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS, 0, 0, 1, 1, viewer,
                          nullptr, instance, nullptr);
    if (!video)
        return;
    outbound.rejoined = {};
    reconnect = CreateWindowExW(WS_EX_TRANSPARENT, L"STATIC", L"", WS_CHILD | SS_CENTER | SS_CENTERIMAGE, 0,
                                0, 1, 1, viewer, nullptr, instance, nullptr);
    if (reconnect)
        SendMessageW(reconnect, WM_SETFONT, WPARAM(viewerFont ? viewerFont : regular), FALSE);
    make(viewer, L"BUTTON", L"更多", BS_OWNERDRAW, 0, 0, 59, 30, ViewTools);
    make(viewer, L"BUTTON", L"F6  1:1", BS_OWNERDRAW, 0, 0, 67, 30, NativePixels);
    if (!outbound.readonly) {
        make(viewer, L"BUTTON", L"F7  输入法", BS_OWNERDRAW, 0, 0, 88, 30, SwitchIME);
        make(viewer, L"BUTTON", L"文件", BS_OWNERDRAW, 0, 0, 59, 30, Transfer);
    }
    if (outbound.features & LD_AUDIO)
        make(viewer, L"BUTTON", L"F10  静音", BS_OWNERDRAW, 0, 0, 95, 30, Mute);
    make(viewer, L"BUTTON", L"F8  游戏鼠标", BS_OWNERDRAW, 0, 0, 115, 30, Relative);
    make(viewer, L"BUTTON", L"F11  全屏", BS_OWNERDRAW, 0, 0, 95, 30, Full);
    make(viewer, L"BUTTON", L"最小化", BS_OWNERDRAW, 0, 0, 78, 30, MinimizeView);
    make(viewer, L"BUTTON", L"断开", BS_OWNERDRAW, 0, 0, 84, 30, QuitView);
    viewerBar::create();
    layout();
    ShowWindow(viewer, approval ? SW_SHOWNOACTIVATE : SW_SHOW);
    if (approval)
        SetForegroundWindow(approval);
    else
        SetFocus(viewer);
}
void App::layout() {
    if (!viewer || !video || !outbound.link)
        return;
    RECT r{};
    GetClientRect(viewer, &r);
    if (r.right < 1 || r.bottom < 1)
        return;
    videoW = outbound.link->width;
    videoH = outbound.link->height;
    int h = r.bottom - (fullscreen ? 0 : vpx(44));
    if (reconnect) {
        int width = std::clamp(int(r.right) - vpx(12), 1, vpx(465));
        SetWindowPos(reconnect, HWND_TOP, (r.right - width) / 2, vpx(fullscreen ? 62 : 20), width, vpx(34),
                     SWP_NOACTIVATE);
    }
    auto bounds = viewport.bounds(r.right, h, videoW ? videoW : 16, videoH ? videoH : 9);
    MoveWindow(video, int(bounds.x), int(bounds.y), std::max(1, int(bounds.w)), std::max(1, int(bounds.h)),
               TRUE);
    layoutTools(r.right, h);
    if (relative) {
        RECT clip{};
        GetWindowRect(video, &clip);
        ClipCursor(&clip);
    }
    InvalidateRect(viewer, nullptr, FALSE);
}
void App::layoutTools(int width, int h) {
    int x = width - vpx(12);
    struct Slot {
        int id, width, minWidth;
    };
    for (auto item : {Slot{QuitView, 68, 0}, Slot{MinimizeView, 76, 0}, Slot{Full, 87, 0},
                      Slot{ViewTools, 60, 0}, Slot{Mute, 83, 860}, Slot{Relative, 112, 1010},
                      Slot{SwitchIME, 87, 1110}, Slot{NativePixels, 69, 1180}, Slot{Transfer, 61, 1240}}) {
        HWND b = GetDlgItem(viewer, item.id);
        if (!b)
            continue;
        bool compact = displays.count > 1 && ((item.id == Full && width < vpx(510)) ||
                                              (item.id == MinimizeView && width < vpx(426)));
        if (fullscreen || compact || width < vpx(item.minWidth) ||
            (item.id == Relative && outbound.readonly)) {
            if (GetWindowLongPtrW(b, GWL_STYLE) & WS_VISIBLE)
                ShowWindow(b, SW_HIDE);
            continue;
        }
        x -= vpx(item.width);
        viewerBar::place(b, x, h + vpx(7), vpx(item.width), vpx(30));
        x -= vpx(6);
    }
    dockX = x;
    dockText = vpx(14) + viewerBar::layoutTabs(viewer, vpx(10), h + vpx(7), fullscreen ? 0 : x - vpx(10));
    viewerBar::layout(width);
}
void App::toggleFullscreen() {
    if (!viewer)
        return;
    if (!fullscreen) {
        placement.length = sizeof(placement);
        GetWindowPlacement(viewer, &placement);
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        GetMonitorInfoW(MonitorFromWindow(viewer, MONITOR_DEFAULTTONEAREST), &mi);
        fullscreen = true;
        SetWindowLongPtrW(viewer, GWL_STYLE, WS_POPUP | WS_VISIBLE | WS_CLIPCHILDREN);
        auto r = mi.rcMonitor;
        SetWindowPos(viewer, HWND_TOP, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_FRAMECHANGED);
    } else {
        fullscreen = false;
        viewport.nativePixels = false;
        SetWindowLongPtrW(viewer, GWL_STYLE, WS_OVERLAPPEDWINDOW | WS_VISIBLE | WS_CLIPCHILDREN);
        SetWindowPlacement(viewer, &placement);
        SetWindowPos(viewer, nullptr, 0, 0, 0, 0, SWP_NOZORDER | SWP_NOMOVE | SWP_NOSIZE | SWP_FRAMECHANGED);
    }
    layout();
    viewerBar::show(fullscreen);
}
void App::mouseMode(bool enable) {
    if (relative == enable || !viewer || outbound.readonly || (enable && changingDisplay()))
        return;
    if (enable && GetForegroundWindow() != viewer)
        return;
    RAWINPUTDEVICE mouse{1, 2, enable ? 0u : DWORD(RIDEV_REMOVE), enable ? viewer : nullptr};
    if (!RegisterRawInputDevices(&mouse, 1, sizeof(mouse)) && enable)
        return;
    relative = enable;
    if (enable)
        viewerBar::show(false);
    if (outbound.link)
        outbound.link->setGameMode(enable);
    if (enable) {
        RECT bounds{};
        GetWindowRect(video, &bounds);
        SetCursorPos((bounds.left + bounds.right) / 2, (bounds.top + bounds.bottom) / 2);
        ClipCursor(&bounds);
        SetCursor(nullptr);
    } else {
        ClipCursor(nullptr);
        SetCursor(LoadCursorW(nullptr, IDC_ARROW));
    }
    SetWindowTextW(GetDlgItem(viewer, Relative), enable ? L"F8  释放鼠标" : L"F8  游戏鼠标");
}
void App::release() {
    mouseMode(false);
    if (GetCapture() == video && video)
        ReleaseCapture();
    if (outbound.link)
        outbound.link->input(LD_RESET);
    mouseButtons = 0;
    capturedF5 = capturedF6 = false;
    memset(pressed, 0, sizeof pressed);
}
LRESULT App::imageMessage(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    if (viewerInput::fromSharedDesktop(msg))
        return 0;
    if (viewerParked && msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST)
        return 0;
    if (viewerInput::key(msg) || msg == WM_SETFOCUS || msg == WM_KILLFOCUS || msg == WM_MOUSEWHEEL ||
        msg == WM_MOUSEHWHEEL)
        return viewMessage(w, msg, wp, lp);
    if (auto handled = viewerInput::localComposition(w, msg, wp, lp))
        return *handled;
    if (msg == WM_ERASEBKGND)
        return TRUE;
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps{};
        BeginPaint(w, &ps);
        EndPaint(w, &ps);
        if (outbound.link && !outbound.closing)
            outbound.link->redraw = true;
        return 0;
    }
    if (msg == WM_SETCURSOR && relative) {
        SetCursor(nullptr);
        return TRUE;
    }
    if (fullscreen && viewerBar::localPointer(w, msg, wp, lp))
        return TRUE;
    if (!outbound.link || outbound.closing || !videoW)
        return DefWindowProcW(w, msg, wp, lp);
    if (msg == WM_MOUSEMOVE && !relative && viewport.nativePixels) {
        POINT location{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        RECT area{};
        if (ClientToScreen(w, &location) && ScreenToClient(viewer, &location) &&
            GetClientRect(viewer, &area) &&
            viewport.pan(location.x, location.y, area.right, area.bottom, videoW, videoH)) {
            layout();
            MapWindowPoints(viewer, w, &location, 1);
            lp = MAKELPARAM(location.x, location.y);
        }
    }
    if (changingDisplay())
        return 0;
    if (outbound.readonly)
        return DefWindowProcW(w, msg, wp, lp);
    int button = 0;
    switch (msg) {
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
        button = 1;
        break;
    case WM_RBUTTONDOWN:
    case WM_RBUTTONUP:
        button = 2;
        break;
    case WM_MBUTTONDOWN:
    case WM_MBUTTONUP:
        button = 3;
        break;
    case WM_XBUTTONDOWN:
    case WM_XBUTTONUP:
        button = GET_XBUTTON_WPARAM(wp) == XBUTTON1 ? 4 : 5;
        break;
    case WM_MOUSEMOVE:
        break;
    default:
        return DefWindowProcW(w, msg, wp, lp);
    }
    if (GetForegroundWindow() != viewer)
        return 0;
    bool down =
        msg == WM_LBUTTONDOWN || msg == WM_RBUTTONDOWN || msg == WM_MBUTTONDOWN || msg == WM_XBUTTONDOWN;
    if (button && !down && !(mouseButtons & (1u << button)))
        return TRUE;
    if (!relative) {
        RECT r{};
        GetClientRect(w, &r);
        int x = 0, y = 0;
        if (translate({0, 0, double(r.right), double(r.bottom)}, GET_X_LPARAM(lp), GET_Y_LPARAM(lp), true, x,
                      y))
            outbound.link->input(LD_MOVE, x, y);
    }
    if (button) {
        if (down) {
            if (fullscreen)
                viewerBar::show(false);
            SetFocus(viewer);
            SetCapture(w);
            mouseButtons |= 1u << button;
        } else {
            mouseButtons &= ~(1u << button);
            if (!mouseButtons)
                ReleaseCapture();
        }
        outbound.link->input(LD_BUTTON, button, down);
    }
    return TRUE;
}
LRESULT App::viewMessage(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    if (viewerInput::fromSharedDesktop(msg) || viewerInput::sharedCommand(msg))
        return 0;
    if (viewerParked && (viewerInput::key(msg) || (msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST)))
        return 0;
    if (auto handled = viewerInput::localComposition(w, msg, wp, lp))
        return *handled;
    if (fullscreen && viewerBar::localPointer(w, msg, wp, lp))
        return TRUE;
    switch (msg) {
    case WM_DPICHANGED: {
        setViewerScale(HIWORD(wp));
        auto r = reinterpret_cast<RECT*>(lp);
        SetWindowPos(w, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
                     SWP_NOACTIVATE | SWP_NOZORDER);
        layout();
        return 0;
    }
    case WM_SYSCOMMAND:
        switch (wp & 0xfff0) {
        case tray::Home:
        case tray::Disconnect:
            command(int(wp & 0xfff0));
            return 0;
        case SC_MINIMIZE:
        case SC_CLOSE:
            park(viewer);
            return 0;
        }
        break;
    case WM_CLOSE:
        park(viewer);
        return 0;
    case WM_INITMENU:
        tray::describeClose(w, (HMENU)wp, trayIcon.registered);
        break;
    case WM_SIZE:
        if (wp == SIZE_MINIMIZED) {
            if (!viewerParked)
                park(viewer);
            return 0;
        }
        if (viewerParked && IsWindowVisible(w) && !movingToTaskbar)
            reveal(viewer);
        layout();
        return 0;
    case WM_GETMINMAXINFO:
        ((MINMAXINFO*)lp)->ptMinTrackSize = {vpx(350), vpx(210)};
        return 0;
    case WM_ERASEBKGND:
        return TRUE;
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        auto dc = BeginPaint(w, &ps);
        RECT rect{};
        GetClientRect(w, &rect);
        colorBox(dc, rect, RGB(0, 0, 0));
        if (!fullscreen) {
            rect.top = rect.bottom - vpx(44);
            colorBox(dc, rect, dock);
            rect.left = dockText;
            rect.right = dockX - vpx(4);
            if (rect.right - rect.left >= vpx(36))
                draw(dc, outbound.stats, viewerFont ? viewerFont : small, rect, RGB(228, 228, 231));
        }
        EndPaint(w, &ps);
        return 0;
    }
    case WM_COMMAND:
        if (viewerBar::clickTab(w, wp, lp))
            return 0;
        if (HIWORD(wp) == BN_CLICKED && LOWORD(wp) == MinimizeView)
            park(viewer);
        else if (HIWORD(wp) == BN_CLICKED)
            command(LOWORD(wp));
        return 0;
    case WM_DRAWITEM:
        if (viewerBar::isTab(unsigned(wp))) {
            viewerBar::paintTab(*reinterpret_cast<const DRAWITEMSTRUCT*>(lp));
            return TRUE;
        }
        drawButton((DRAWITEMSTRUCT*)lp);
        return TRUE;
    case WM_SETFOCUS:
        surfaceFocused = true;
        break;
    case WM_KILLFOCUS:
        if (!viewerInput::surface(viewer, video, HWND(wp)) && std::exchange(surfaceFocused, false)) {
            if (IsChild(viewer, HWND(wp)) && viewerBar::isTab(GetDlgCtrlID(HWND(wp))))
                releaseDisplayInput();
            else
                release();
        }
        break;
    case WM_ACTIVATE:
        if (LOWORD(wp) == WA_INACTIVE || HIWORD(wp)) {
            if (std::exchange(surfaceFocused, false))
                release();
        } else {
            SetFocus(w);
        }
        return 0;
    case WM_SYSKEYDOWN:
    case WM_KEYDOWN:
    case WM_SYSKEYUP:
    case WM_KEYUP: {
        if (!viewerInput::focused(viewer, video))
            return 0;
        bool down = msg == WM_SYSKEYDOWN || msg == WM_KEYDOWN;
        if (wp == VK_F4 && (lp & (1ll << 29))) {
            if (down && !(lp & (1ll << 30)))
                park(viewer);
            return 0;
        }
        if (wp == VK_F9) {
            if (outbound.link && down && !(lp & (1ll << 30)))
                outbound.link->smoothing = !outbound.link->smoothing;
            return 0;
        }
        if (wp == VK_F10 && (outbound.features & LD_AUDIO)) {
            if (down && !(lp & (1ll << 30)))
                command(Mute);
            return 0;
        }
        if (wp == VK_F8 || wp == VK_F11) {
            if (down && !(lp & (1ll << 30))) {
                if (wp == VK_F8)
                    mouseMode(!relative);
                else
                    toggleFullscreen();
            }
            return 0;
        }
        if (wp == VK_F5 && outbound.active() && !outbound.readonly && outbound.busyClipboard &&
            options.files) {
            if (down && !(lp & (1ll << 30)))
                transferWindow(outbound);
            return 0;
        }
        if (wp == VK_F5 && outbound.link && !outbound.readonly && !outbound.closing &&
            (outbound.features & LD_FILES)) {
            if (down && !(lp & (1ll << 30))) {
                auto files = outbound.files();
                bool cancel = GetKeyState(VK_SHIFT) < 0;
                capturedF5 = cancel ? files.canCancel() : files.canAct();
                if (capturedF5)
                    files.run(outbound.link->s, cancel);
            }
            if (capturedF5) {
                if (!down)
                    capturedF5 = false;
                return 0;
            }
        }
        if (wp == VK_F6) {
            if (down && !(lp & (1ll << 30))) {
                capturedF6 = GetKeyState(VK_SHIFT) >= 0 && GetKeyState(VK_MENU) >= 0 &&
                             GetKeyState(VK_CONTROL) >= 0 && GetKeyState(VK_LWIN) >= 0 &&
                             GetKeyState(VK_RWIN) >= 0;
                if (capturedF6)
                    command(NativePixels);
            }
            if (capturedF6) {
                if (!down)
                    capturedF6 = false;
                return 0;
            }
        }
        if (outbound.link && !outbound.readonly && !outbound.closing && !changingDisplay())
            routeViewerKey(outbound.link, pressed, uint32_t(wp), uint32_t(lp), down);
        return 0;
    }
    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL: {
        int delta = GET_WHEEL_DELTA_WPARAM(wp);
        if (!outbound.readonly && !outbound.closing && outbound.link && !changingDisplay() &&
            viewerInput::focused(viewer, video))
            outbound.link->input(LD_WHEEL, msg == WM_MOUSEHWHEEL ? delta : 0,
                                 msg == WM_MOUSEWHEEL ? delta : 0);
        return 0;
    }
    case WM_INPUT: {
        if (relative && outbound.link && !changingDisplay() && viewerInput::focused(viewer, video) &&
            GET_RAWINPUT_CODE_WPARAM(wp) == RIM_INPUT) {
            RAWINPUT data{};
            UINT n = sizeof(data);
            if (GetRawInputData((HRAWINPUT)lp, RID_INPUT, &data, &n, sizeof(RAWINPUTHEADER)) != UINT(-1) &&
                data.header.dwType == RIM_TYPEMOUSE && !(data.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE)) {
                auto& m = data.data.mouse;
                if (!sharedOrigin(m.ulExtraInformation) && (m.lLastX || m.lLastY))
                    outbound.link->input(LD_DELTA, m.lLastX, m.lLastY);
            }
        }
        break;
    }
    }
    return DefWindowProcW(w, msg, wp, lp);
}

LRESULT CALLBACK homeProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == tray::callback && hwnd == app.home) {
        app.trayEvent(wp, lp);
        return 0;
    }
    if (app.filterSharedInput(hwnd, msg, wp, lp) || viewerInput::sharedCommand(msg))
        return 0;
    if (app.trayIcon.explorer && msg == app.trayIcon.explorer) {
        app.trayIcon.registered = false;
        app.refreshTray(true);
        return 0;
    }
    if (choice::ownerDraw(msg, lp))
        return TRUE;
    switch (msg) {
    case WM_CLIPBOARDUPDATE:
        for (auto* slot : {&app.inbound, &app.outbound})
            if (slot->watchingClipboard && slot->ownsClipboard() && slot->active())
                slot->link->clipboardRefresh = true;
        return 0;
    case WM_CREATE:
        app.home = hwnd;
        app.create();
#if !defined(LUMA_UI_TEST) && !defined(LUMA_VAULT_TEST)
        resumeClipboardCache();
        if (!getenv("LUMA_TEST_OFFLINE")) {
            updates::cleanInstaller();
            app.updater = std::make_unique<updates::Client>(LD_WINDOWS, updates::fetchWindows,
                                                            updates::stageWindows);
            SetTimer(hwnd, updateId, 15000, nullptr);
        }
#endif
        EnumChildWindows(hwnd, guardDashboardChild, 0);
        app.trayIcon.attach(hwnd, app.instance, app.icon);
        app.refreshTray(true);
        if (auto menu = GetSystemMenu(hwnd, FALSE)) {
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(menu, MF_STRING, tray::Exit, L"退出 Luma Direct\tCtrl+Q");
        }
        return 0;
    case WM_CAPTURECHANGED:
    case WM_CANCELMODE:
        app.resetHomePress();
        break;
    case tray::activate:
        app.activate();
        return 0;
    case WM_SYSCOMMAND:
        switch (wp & 0xfff0) {
        case tray::Exit:
            app.quit();
            return 0;
        case SC_CLOSE:
        case SC_MINIMIZE:
            app.park(hwnd);
            return 0;
        }
        break;
    case WM_QUERYENDSESSION:
        return TRUE;
    case WM_ENDSESSION:
        if (wp) {
            app.trayIcon.detach();
            app.quit();
        }
        return 0;
    case WM_INITMENU:
        tray::describeClose(hwnd, (HMENU)wp, app.trayIcon.registered);
        break;
    case WM_SIZE:
        if (wp == SIZE_MINIMIZED) {
            if (!app.homeParked)
                app.park(hwnd);
            return 0;
        }
        if (app.homeParked && IsWindowVisible(hwnd) && !app.movingToTaskbar)
            app.reveal(hwnd);
        else if (app.browsing && !app.finder)
            app.syncHome();
        else
            app.layoutHome();
        return 0;
    case WM_GETMINMAXINFO: {
        RECT r = rect(0, 0, minWidth, minHeight);
        adjustFrame(&r, homeStyle, windowDpi(hwnd));
        ((MINMAXINFO*)lp)->ptMinTrackSize = {r.right - r.left, r.bottom - r.top};
        return 0;
    }
    case WM_DPICHANGED: {
        app.setScale(homeDpi(hwnd, HIWORD(wp)));
        auto r = reinterpret_cast<RECT*>(lp);
        SetWindowPos(hwnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
                     SWP_NOACTIVATE | SWP_NOZORDER);
        app.layoutHome();
        RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
        return 0;
    }
    case WM_ERASEBKGND:
        return TRUE;
    case WM_PAINT:
        app.paint();
        return 0;
    case WM_PRINTCLIENT:
        app.paint((HDC)wp);
        return 0;
    case WM_COMMAND:
        choice::notify(HIWORD(wp), (HWND)lp);
        if (LOWORD(wp) == Method && HIWORD(wp) == CBN_SELCHANGE && !app.outbound.link)
            app.changeMethod();
        else if (LOWORD(wp) == Addresses &&
                 (HIWORD(wp) == CBN_SELENDOK ||
                  (HIWORD(wp) == CBN_SELCHANGE && !SendMessageW((HWND)lp, CB_GETDROPPEDSTATE, 0, 0))))
            app.selectNetwork();
        else if (LOWORD(wp) == DeviceSearch && HIWORD(wp) == EN_CHANGE)
            app.filterDevices(app.directory.selected());
        else if (LOWORD(wp) == Peer && (HIWORD(wp) == CBN_SELCHANGE || HIWORD(wp) == CBN_EDITCHANGE))
            app.layoutDevices();
        else if (HIWORD(wp) == BN_CLICKED)
            app.command(LOWORD(wp));
        return 0;
    case WM_DRAWITEM:
        app.drawButton((DRAWITEMSTRUCT*)lp);
        return TRUE;
    case WM_CTLCOLORBTN:
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC:
        if (GetDlgCtrlID((HWND)lp) == AutoDiscover) {
            SetDCBrushColor((HDC)wp, background);
            SetBkColor((HDC)wp, background);
            SetTextColor((HDC)wp, ink);
            return (LRESULT)GetStockObject(DC_BRUSH);
        }
        SetBkColor((HDC)wp, paper);
        SetTextColor((HDC)wp, ink);
        return (LRESULT)GetStockObject(WHITE_BRUSH);
    case WM_HOTKEY:
        if (wp == 901 && app.escapeKey)
            app.finish(app.inbound, L"共享已停止");
        return 0;
    case WM_TIMER:
#if !defined(LUMA_UI_TEST) && !defined(LUMA_VAULT_TEST)
        if (wp == updateId) {
            app.pollUpgrade();
            return 0;
        }
        if (wp == addressId && ld_file_cache_watching())
            ld_file_cache_idle(GetClipboardSequenceNumber());
#endif
        if (wp == tickId)
            app.tick();
        else if (wp == tray::check)
            app.refreshTray(true);
        else if (wp == addressId && !app.homeParked && !app.inbound.link && !IsIconic(hwnd) &&
                 IsWindowEnabled(hwnd))
            app.refresh();
        else if (wp == browseId && app.finder && IsWindowEnabled(hwnd) && !GetCapture() &&
                 !(GetKeyState(VK_SPACE) & 0x8000) && app.finder->refresh())
            app.reloadDevices();
        else if (wp == retryId && app.retrying) {
            KillTimer(hwnd, retryId);
            app.retrying = false;
            app.switchControls();
            if (!app.inbound.link && !app.exitAfter)
                app.begin(true, true);
        }
        return 0;
    case WM_CLOSE:
        app.park(hwnd);
        return 0;
    case WM_DESTROY:
        app.updater.reset();
        app.trayIcon.detach();
        app.finder.reset();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}
LRESULT CALLBACK viewProc(HWND w, UINT m, WPARAM p, LPARAM l) {
    return app.viewMessage(w, m, p, l);
}
LRESULT CALLBACK imageProc(HWND w, UINT m, WPARAM p, LPARAM l) {
    return app.imageMessage(w, m, p, l);
}
int run(HINSTANCE instance, bool updateFailed = false) {
    app.instance = instance;
    INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_STANDARD_CLASSES | ICC_PROGRESS_CLASS};
    InitCommonControlsEx(&controls);
    HDC dc = GetDC(nullptr);
    dpi = GetDeviceCaps(dc, LOGPIXELSX);
    ReleaseDC(nullptr, dc);
    app.icon = (HICON)LoadImageW(instance, MAKEINTRESOURCEW(APP_ICON), IMAGE_ICON, px(64), px(64), LR_SHARED);
    auto reg = [&](const wchar_t* name, WNDPROC proc) {
        WNDCLASSEXW cls{};
        cls.cbSize = sizeof(cls);
        cls.hInstance = instance;
        cls.lpfnWndProc = proc;
        cls.lpszClassName = name;
        cls.hIcon = app.icon;
        cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        return RegisterClassExW(&cls) != 0;
    };
    if (!reg(homeClass, homeProc) || !reg(viewClass, viewProc) || !reg(imageClass, imageProc))
        return 1;
    auto style = homeStyle;
    UINT monitorDpi = UINT(dpi);
    dpi = int(homeDpi(nullptr, monitorDpi));
    RECT rc = rect(0, 0, 1120, 724);
    adjustFrame(&rc, style, monitorDpi);
    RECT desk{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &desk, 0);
    int w = std::min(rc.right - rc.left, desk.right - desk.left);
    int h = std::min(rc.bottom - rc.top, desk.bottom - desk.top);
    HWND window = CreateWindowW(
        homeClass, L"Luma Direct", style, std::max(desk.left, (desk.right + desk.left - w) / 2),
        std::max(desk.top, (desk.bottom + desk.top - h) / 2), w, h, nullptr, nullptr, instance, nullptr);
    if (!window)
        return 2;
    if (updateFailed)
        chrome::label(app.control(SoftwareUpdates), L"升级失败");
    ShowWindow(window, SW_SHOWNORMAL);
    UpdateWindow(window);
    if (enabled(app.vault))
        app.begin(true);
    // A rollback can happen with nobody at the keyboard. Do not block startup
    // or the sharing event loop waiting for a local acknowledgement.
    if (updateFailed && !app.bad)
        app.message(L"升级未完成，已重新打开原版本。请检查安装位置和磁盘空间，或稍后再试。", true);
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (app.filterSharedInput(msg.hwnd, msg.message, msg.wParam, msg.lParam))
            continue;
        if (viewerInput::directKey(app.viewer, app.video, msg)) {
            DispatchMessageW(&msg);
            continue;
        }
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_F5 && !(GetKeyState(VK_CONTROL) & 0x8000) &&
            !app.approval) {
            auto root = GetAncestor(msg.hwnd, GA_ROOT);
            auto owner = root == window ? &app.inbound : root == app.filesWindow ? app.fileOwner : nullptr;
            if (owner && owner->active()) {
                auto panel = owner->files();
                bool cancel = GetKeyState(VK_SHIFT) & 0x8000;
                if (cancel ? panel.canCancel() : panel.canAct()) {
                    if (!(msg.lParam & (1 << 30)))
                        panel.run(owner->link->s, cancel);
                    continue;
                }
            }
        }
        if (app.sharedPanel && IsDialogMessageW(app.sharedPanel, &msg))
            continue;
        if (app.filesWindow && IsDialogMessageW(app.filesWindow, &msg))
            continue;
        if (app.approval && IsDialogMessageW(app.approval, &msg))
            continue;
        if (IsWindowEnabled(window) && GetAncestor(msg.hwnd, GA_ROOT) == window) {
            if (msg.message == WM_KEYDOWN && msg.wParam == 'Q' && GetKeyState(VK_CONTROL) < 0 &&
                GetKeyState(VK_MENU) >= 0 && GetKeyState(VK_SHIFT) >= 0) {
                app.quit();
                continue;
            }
            if (msg.message == WM_KEYDOWN && msg.wParam == VK_RETURN && !app.outbound.link &&
                (GetFocus() == app.control(Pin) || GetFocus() == app.control(Connect))) {
                app.begin(false);
                continue;
            }
            if (IsDialogMessageW(window, &msg))
                continue;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return int(msg.wParam);
}
} // namespace
} // namespace luma
int WINAPI wWinMain(HINSTANCE h, HINSTANCE, LPWSTR arguments, int) {
    if (luma::installCheckOnly()) {
        // An in-memory vault and the embedded UI resources only. No user
        // registry, DPAPI, driver, singleton, capture, or network activity.
        luma::Vault empty(ld_vault_open(nullptr, 0));
        return empty && FindResourceW(h, MAKEINTRESOURCEW(UPDATE_DIALOG), RT_DIALOG) ? 0 : 1;
    }
    HANDLE singleton = CreateMutexW(nullptr, FALSE, L"Local\\LumaDirect.Desktop.Access.v2");
    if (!singleton) {
        MessageBoxW(nullptr, L"无法独占访问配置。请退出其他 Luma Direct 窗口后重试。", L"Luma Direct",
                    MB_ICONERROR | MB_OK);
        return 1;
    }
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND window = FindWindowW(luma::homeClass, L"Luma Direct");
        if (window) {
            DWORD pid = 0;
            GetWindowThreadProcessId(window, &pid);
            if (pid)
                AllowSetForegroundWindow(pid);
            PostMessageW(window, luma::tray::activate, 0, 0);
        }
        CloseHandle(singleton);
        return 0;
    }
    int rc = luma::run(h, arguments && !wcscmp(arguments, L"--update-failed"));
    CloseHandle(singleton);
    return rc;
}
