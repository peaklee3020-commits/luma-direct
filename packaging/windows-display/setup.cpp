#ifndef UNICODE
#define UNICODE
#define _UNICODE
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "device.hpp"
#include <thread>

namespace luma::setup {
namespace {
constexpr wchar_t title[] = L"Luma Direct · 虚拟显示器";
constexpr wchar_t windowClass[] = L"LumaDirectDisplaySetupWindow";
constexpr UINT finished = WM_APP + 1;
constexpr int installButton = 101, removeButton = 102;

const wchar_t* describe(Result result) {
    switch (result) {
    case Result::ready:
        return L"已安装。下次连接请求 2K 或 4K 时，Luma Direct 会按需为主屏启用高分辨率镜像。";
    case Result::installed:
        return L"已安装驱动。Windows 暂时无法让虚拟屏进入待用状态，请在“显示设置”中检查扩展屏布局。";
    case Result::restart:
        return L"Windows 需要重启才能完成安装。请保存工作后自行重启电脑。";
    case Result::removed:
        return L"已移除 Luma Direct 的专用设备。Windows 驱动存储中的安装包已保留。";
    case Result::removeRestart:
        return L"Windows 需要重启才能完成设备移除。请保存工作后自行重启电脑。";
    case Result::alreadyInstalled:
        return L"已安装此专用设备，无需再次安装。";
    case Result::absent:
        return L"没有找到由 Luma Direct 安装的专用设备。";
    case Result::foreign:
        return L"发现已有的虚拟显示驱动或设备，已保留原状。可在“显示设置”中检查主屏支持的模式。";
    case Result::conflict:
        return L"无法核对专用设备的归属。为保护现有设备，操作已停止。";
    case Result::stale:
        return L"原设备已不存在。请点击“移除专用设备”清理旧记录，再重新安装。";
    case Result::cleared:
        return L"原设备已不存在，已清理旧记录。";
    case Result::rollbackFailed:
        return L"安装未完成，专用设备可能仍然存在。请在设备管理器中检查显示适配器。";
    case Result::rollbackRestart:
        return L"安装未完成。Windows 需要重启才能撤销此次设备注册，请保存工作后自行重启。";
    }
    return L"操作未完成。";
}

std::wstring run(HWND parent, Action action) {
    try {
        System os(parent);
        return describe(execute(os, action));
    } catch (const Failure& failure) {
        wchar_t code[32]{};
        std::swprintf(code, std::size(code), L"（0x%08lX）", failure.code);
        wchar_t reason[256]{};
        FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, failure.code, 0,
                       reason, DWORD(std::size(reason)), nullptr);
        return std::wstring(failure.step) + code + L"\n" + reason;
    } catch (...) {
        return L"操作未完成，请检查系统资源和设备管理器。";
    }
}

struct Window {
    HWND root{}, heading{}, status{}, install{}, remove{}, close{};
    HFONT regular{}, bold{};
    std::thread worker;
    std::wstring result;
    int dpi = 96;

    ~Window() {
        if (worker.joinable())
            worker.join();
        DeleteObject(regular);
        DeleteObject(bold);
    }
    int px(int units) const { return MulDiv(units, dpi, 96); }
    HFONT font(int height, int weight) const {
        return CreateFontW(-px(height), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                           OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH,
                           L"Microsoft YaHei UI");
    }
    HWND child(const wchar_t* text, int x, int y, int w, int h, int id = 0) {
        DWORD style = WS_CHILD | WS_VISIBLE | (id ? (WS_TABSTOP | BS_PUSHBUTTON) : SS_NOPREFIX);
        auto window =
            CreateWindowExW(0, id ? L"BUTTON" : L"STATIC", text, style, px(x), px(y), px(w), px(h), root,
                            reinterpret_cast<HMENU>(INT_PTR(id)), GetModuleHandleW(nullptr), nullptr);
        SendMessageW(window, WM_SETFONT, reinterpret_cast<WPARAM>(regular), TRUE);
        return window;
    }
    void layout() {
        regular = font(15, FW_NORMAL);
        bold = font(23, FW_SEMIBOLD);
        heading = child(L"虚拟显示器", 26, 22, 460, 36);
        SendMessageW(heading, WM_SETFONT, reinterpret_cast<WPARAM>(bold), TRUE);
        child(L"为原主屏提供 2K 或 4K 镜像。"
              L"移除时只会删除 Luma Direct 创建的设备，保留 Windows 驱动包。",
              26, 70, 470, 54);
        child(L"Virtual Display Driver    26.12.3.103   ·   Windows x64", 26, 131, 470, 25);
        status = child(L"请先结束远程会话。更改显示设备时，屏幕可能会短暂闪烁。", 26, 170, 470, 80);
        install = child(L"安装虚拟显示器", 26, 262, 150, 38, installButton);
        remove = child(L"移除专用设备", 186, 262, 138, 38, removeButton);
        close = child(L"关闭", 390, 262, 104, 38, IDCANCEL);
        SetFocus(close);
    }
    void enable(bool value) {
        for (auto control : {install, remove, close})
            EnableWindow(control, value);
        EnableMenuItem(GetSystemMenu(root, FALSE), SC_CLOSE, value ? MF_ENABLED : MF_GRAYED);
    }
    void start(Action action) {
        if (worker.joinable())
            return;
        if (action == Action::remove &&
            MessageBoxW(root, L"要移除 Luma Direct 创建的专用虚拟显示器吗？正在使用此屏幕的连接可能会中断。",
                        title, MB_YESNO | MB_DEFBUTTON2 | MB_ICONWARNING) != IDYES)
            return;
        enable(false);
        SetWindowTextW(status, action == Action::install ? L"正在核对设备和驱动文件，请稍候…"
                                                         : L"正在核对设备归属并移除专用设备，请稍候…");
        try {
            worker = std::thread([this, action] {
                result = run(root, action);
                PostMessageW(root, finished, 0, 0);
            });
        } catch (...) {
            enable(true);
            SetWindowTextW(status, L"无法启动安装任务，请重试。");
        }
    }
    LRESULT handle(UINT message, WPARAM w, LPARAM l) {
        switch (message) {
        case WM_CREATE:
            layout();
            return 0;
        case WM_CTLCOLORSTATIC: {
            auto dc = reinterpret_cast<HDC>(w);
            SetTextColor(dc, reinterpret_cast<HWND>(l) == heading ? RGB(20, 25, 37) : RGB(58, 64, 78));
            SetBkColor(dc, RGB(255, 255, 255));
            return reinterpret_cast<LRESULT>(GetStockObject(WHITE_BRUSH));
        }
        case WM_COMMAND:
            if (LOWORD(w) == IDCANCEL)
                SendMessageW(root, WM_CLOSE, 0, 0);
            else if (HIWORD(w) == BN_CLICKED && l != 0) {
                auto source = reinterpret_cast<HWND>(l);
                if (LOWORD(w) == installButton && source == install)
                    start(Action::install);
                else if (LOWORD(w) == removeButton && source == remove)
                    start(Action::remove);
            }
            return 0;
        case finished:
            if (worker.joinable()) {
                worker.join();
                SetWindowTextW(status, result.c_str());
                enable(true);
                SetFocus(close);
            }
            return 0;
        case WM_CLOSE:
            if (!worker.joinable())
                DestroyWindow(root);
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        }
        return DefWindowProcW(root, message, w, l);
    }
    static LRESULT CALLBACK dispatch(HWND hwnd, UINT message, WPARAM w, LPARAM l) {
        auto self = reinterpret_cast<Window*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (message == WM_NCCREATE) {
            self = static_cast<Window*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);
            self->root = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        return self ? self->handle(message, w, l) : DefWindowProcW(hwnd, message, w, l);
    }
};
} // namespace
} // namespace luma::setup

int WINAPI wWinMain(HINSTANCE app, HINSTANCE, PWSTR, int) {
    using namespace luma::setup;
    // No silent mode, elevated child processes, executable payloads or
    // user-controlled working directory in the DLL search path.
    if (!SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32)) {
        MessageBoxW(nullptr, L"无法安全加载 Windows 系统组件。", title, MB_ICONERROR);
        return 1;
    }
    Handle single;
    single.h = CreateMutexW(nullptr, FALSE, L"Global\\LumaDirect.DisplaySetup.3CE989CC");
    if (!single.h || GetLastError() == ERROR_ALREADY_EXISTS) {
        MessageBoxW(nullptr, L"已有虚拟显示器管理窗口，或当前会话无法打开此工具。", title,
                    MB_ICONINFORMATION);
        return 1;
    }
    WNDCLASSW cls{};
    cls.hInstance = app;
    cls.lpfnWndProc = Window::dispatch;
    cls.lpszClassName = windowClass;
    cls.hIcon = LoadIconW(app, MAKEINTRESOURCEW(1));
    if (!cls.hIcon)
        cls.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.hbrBackground = static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH));
    if (!RegisterClassW(&cls))
        return 1;
    Window view;
    auto dc = GetDC(nullptr);
    if (dc) {
        view.dpi = GetDeviceCaps(dc, LOGPIXELSY);
        ReleaseDC(nullptr, dc);
    }
    constexpr DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT bounds{0, 0, view.px(520), view.px(324)};
    AdjustWindowRect(&bounds, style, FALSE);
    auto window =
        CreateWindowExW(WS_EX_CONTROLPARENT, windowClass, title, style, CW_USEDEFAULT, CW_USEDEFAULT,
                        bounds.right - bounds.left, bounds.bottom - bounds.top, nullptr, nullptr, app, &view);
    if (!window) {
        MessageBoxW(nullptr, L"无法打开虚拟显示器管理窗口。", title, MB_ICONERROR);
        return 1;
    }
    ShowWindow(window, SW_SHOWNORMAL);
    SetFocus(view.close);
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(window, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    return 0;
}
