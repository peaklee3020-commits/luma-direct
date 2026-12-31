#pragma once
#include "resource.h"
#include <windows.h>
#include <shellapi.h>
#include <string>

namespace luma::tray {
// Keep the custom system-menu commands below SC_SIZE, with their low
// nibble clear. The shell callback and duplicate-launch signal never
// carry any session data.
enum Command {
    Home = 0x7100,
    Desktop = 0x7110,
    Stop = 0x7120,
    Disconnect = 0x7130,
    Exit = 0x7140,
    EndVisitor = 0x7150
};
inline constexpr UINT callback = WM_APP + 74, activate = WM_APP + 75, check = 76, id = 1;
inline void describeClose(HWND window, HMENU menu, bool registered) {
    if (menu && menu == GetSystemMenu(window, FALSE))
        ModifyMenuW(menu, SC_CLOSE, MF_BYCOMMAND | MF_STRING, SC_CLOSE,
                    registered ? L"收起到托盘\tAlt+F4" : L"最小化到任务栏\tAlt+F4");
}
struct Icon {
    HWND owner{};
    HICON image{};
    UINT explorer{};
    bool registered = false;
    std::wstring label;

    void attach(HWND window, HINSTANCE instance, HICON fallback) {
        owner = window;
        image = HICON(LoadImageW(instance, MAKEINTRESOURCEW(APP_ICON), IMAGE_ICON,
                                 GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_SHARED));
        if (!image)
            image = fallback ? fallback : LoadIcon(nullptr, IDI_APPLICATION);
        explorer = RegisterWindowMessageW(L"TaskbarCreated");
        SetTimer(owner, check, 3000, nullptr);
    }
    NOTIFYICONDATAW data() const {
        NOTIFYICONDATAW item{};
        item.cbSize = sizeof(item);
        item.hWnd = owner;
        item.uID = id;
        return item;
    }
    bool update(const std::wstring& status, bool verify = false) {
        if (!owner)
            return false;
        if (registered && !verify && label == status)
            return true;
        auto item = data();
        item.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP | NIF_STATE;
        // Clear only this application's hidden flag. Explorer decides
        // whether to put the visible icon in its overflow area.
        item.dwStateMask = NIS_HIDDEN;
        item.dwState = 0;
        item.uCallbackMessage = callback;
        item.hIcon = image;
        lstrcpynW(item.szTip, status.c_str(), int(sizeof(item.szTip) / sizeof(wchar_t)));
        label = status;
        // Explorer may have discarded an icon without broadcasting a
        // restart. Conversely a transient failure can leave the old icon.
        if (registered && Shell_NotifyIconW(NIM_MODIFY, &item))
            return true;
        registered = Shell_NotifyIconW(NIM_ADD, &item) || Shell_NotifyIconW(NIM_MODIFY, &item);
        if (registered) {
            item.uVersion = NOTIFYICON_VERSION_4;
            Shell_NotifyIconW(NIM_SETVERSION, &item);
        }
        SetTimer(owner, check, registered ? 15000 : 3000, nullptr);
        return registered;
    }
    void connected(bool hosting, bool viewing) const {
        if (!owner || !registered)
            return;
        auto item = data();
        item.uFlags = NIF_INFO;
        item.dwInfoFlags = NIIF_INFO | NIIF_NOSOUND | NIIF_RESPECT_QUIET_TIME;
        const auto title = hosting && viewing ? L"Luma Direct · 两路已连接"
                           : hosting          ? L"Luma Direct · 正在共享本机"
                                              : L"Luma Direct · 远程桌面已连接";
        lstrcpynW(item.szInfoTitle, title, ARRAYSIZE(item.szInfoTitle));
        lstrcpynW(item.szInfo, L"主页已收起。单击任务栏通知区域的图标可恢复，也可从隐藏图标中找到。",
                  ARRAYSIZE(item.szInfo));
        Shell_NotifyIconW(NIM_MODIFY, &item);
    }
    void detach() {
        if (!owner)
            return;
        KillTimer(owner, check);
        auto item = data();
        Shell_NotifyIconW(NIM_DELETE, &item);
        owner = nullptr;
        registered = false;
    }
};
} // namespace luma::tray
