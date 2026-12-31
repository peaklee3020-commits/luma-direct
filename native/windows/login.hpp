#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>
#include <wrl/client.h>
#include <string>

namespace luma {
enum class LoginState { Off, On, Approval, Unavailable };

#if defined(LUMA_VAULT_TEST) || defined(LUMA_UI_TEST)
// Host UI fixtures never use the account's real Startup folder.
inline LoginState fixtureLogin = LoginState::Off;
inline LoginState loginState() {
    return fixtureLogin;
}
inline LoginState setLogin(bool enabled) {
    return fixtureLogin = enabled ? LoginState::On : LoginState::Off;
}
#else
namespace login_detail {
using Microsoft::WRL::ComPtr;
enum class Action { Read, Enable, Disable };
// Also verified by packaging/login.nsh before the uninstaller removes the item.
inline constexpr wchar_t filename[] = L"Luma Direct.lnk";
inline constexpr wchar_t description[] = L"Luma Direct · 登录时打开";

struct ComScope {
    HRESULT result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    ~ComScope() {
        if (SUCCEEDED(result))
            CoUninitialize();
    }
};

// Advisory only. Explorer owns the decision. Never modify StartupApproved,
// change the shortcut name, or try another launch mechanism on a denial.
inline LoginState approval() {
    constexpr wchar_t key[] =
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\StartupFolder";
    DWORD state[3]{}, size = sizeof(state);
    LSTATUS status = RegGetValueW(HKEY_CURRENT_USER, key, filename, RRF_RT_REG_BINARY, nullptr, state, &size);
    if (status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND)
        return LoginState::On;
    if (status == ERROR_SUCCESS && size == sizeof(state) && (state[0] == 2 || state[0] == 6))
        return LoginState::On;
    return LoginState::Approval;
}

inline bool matchesTarget(IShellLinkW* link, const wchar_t* exe) {
    wchar_t target[MAX_PATH]{};
    if (FAILED(link->GetPath(target, MAX_PATH, nullptr, SLGP_RAWPATH)))
        return false;
    // A legacy ANSI LinkInfo record may have substituted '?' for characters
    // outside the active code page. The shell item list retains the path.
    if (wcschr(target, L'?')) {
        PIDLIST_ABSOLUTE id = nullptr;
        if (FAILED(link->GetIDList(&id)) || !id)
            return false;
        bool ok = SHGetPathFromIDListW(id, target);
        CoTaskMemFree(id);
        if (!ok)
            return false;
    }
    return !_wcsicmp(target, exe);
}

inline bool ours(IShellLinkW* link, const wchar_t* item, const wchar_t* exe) {
    ComPtr<IPersistFile> file;
    wchar_t label[128]{}, args[128]{};
    int show = 0;
    return SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&file))) && SUCCEEDED(file->Load(item, STGM_READ)) &&
           matchesTarget(link, exe) && SUCCEEDED(link->GetDescription(label, 128)) &&
           !wcscmp(label, description) && SUCCEEDED(link->GetArguments(args, 128)) && !*args &&
           SUCCEEDED(link->GetShowCmd(&show)) && show == SW_SHOWNORMAL;
}

// Let the shell serialize the shortcut. CREATE_NEW means a preexisting user
// shortcut can never be overwritten, even if created during this operation.
inline bool createLink(IShellLinkW* link, const wchar_t* item, const wchar_t* exe) {
    std::wstring dir = exe;
    dir.resize(dir.find_last_of(L'\\'));
    ComPtr<IPersistStream> persist;
    ComPtr<IStream> stream;
    HGLOBAL blob = nullptr;
    STATSTG stat{};
    if (FAILED(link->SetPath(exe)) || FAILED(link->SetWorkingDirectory(dir.c_str())) ||
        FAILED(link->SetDescription(description)) || FAILED(link->SetShowCmd(SW_SHOWNORMAL)) ||
        FAILED(link->QueryInterface(IID_PPV_ARGS(&persist))) ||
        FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream)) || FAILED(persist->Save(stream.Get(), TRUE)) ||
        FAILED(stream->Stat(&stat, STATFLAG_NONAME)) || !stat.cbSize.QuadPart ||
        stat.cbSize.QuadPart > 1024 * 1024 || FAILED(GetHGlobalFromStream(stream.Get(), &blob)))
        return false;
    auto bytes = GlobalLock(blob);
    if (!bytes)
        return false;
    auto file = CreateFileW(item, GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    DWORD count = 0;
    bool ok = file != INVALID_HANDLE_VALUE && WriteFile(file, bytes, stat.cbSize.LowPart, &count, nullptr) &&
              count == stat.cbSize.LowPart;
    GlobalUnlock(blob);
    if (file != INVALID_HANDLE_VALUE) {
        CloseHandle(file);
        if (!ok)
            DeleteFileW(item);
    }
    return ok;
}

inline LoginState apply(Action action) {
    ComScope com;
    if (FAILED(com.result) && com.result != RPC_E_CHANGED_MODE)
        return LoginState::Unavailable;
    wchar_t exe[MAX_PATH]{};
    const DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (!n || n >= MAX_PATH || !wcschr(exe, L'\\'))
        return LoginState::Unavailable;
    PWSTR folder = nullptr;
    const auto flags = action == Action::Enable ? KF_FLAG_CREATE : KF_FLAG_DONT_VERIFY;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_Startup, flags, nullptr, &folder)) || !folder) {
        CoTaskMemFree(folder);
        return LoginState::Unavailable;
    }
    auto path = std::wstring(folder) + L"\\" + filename;
    CoTaskMemFree(folder);
    if (path.size() >= MAX_PATH)
        return LoginState::Unavailable;
    auto item = path.c_str();
    const DWORD attr = GetFileAttributesW(item);
    if (attr == INVALID_FILE_ATTRIBUTES) {
        DWORD error = GetLastError();
        if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND)
            return LoginState::Unavailable;
        if (action != Action::Enable)
            return LoginState::Off;
    } else if (attr & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) {
        return LoginState::Unavailable;
    }
    ComPtr<IShellLinkW> link;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))))
        return LoginState::Unavailable;
    if (attr == INVALID_FILE_ATTRIBUTES) {
        if (!createLink(link.Get(), item, exe))
            return LoginState::Unavailable;
    } else if (!ours(link.Get(), item, exe)) {
        return LoginState::Unavailable;
    }
    if (action == Action::Disable)
        return DeleteFileW(item) ? LoginState::Off : LoginState::Unavailable;
    return approval();
}
} // namespace login_detail
inline LoginState loginState() {
    return login_detail::apply(login_detail::Action::Read);
}
inline LoginState setLogin(bool enabled) {
    return login_detail::apply(enabled ? login_detail::Action::Enable : login_detail::Action::Disable);
}
#endif
} // namespace luma
