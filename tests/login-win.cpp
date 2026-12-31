// Exercise the real Shell Link COM implementation, but never access the
// account startup folder, startup registry settings, or the actual desktop.
#define NOMINMAX
#define UNICODE
#define _UNICODE
#include <windows.h>
#include <shlobj.h>
#include <wrl/client.h>
#include <cassert>
#include <cstdio>
#include <string>

static std::wstring fixture;
static DWORD approval{};
static HRESULT WINAPI mockFolder(REFKNOWNFOLDERID kind, DWORD, HANDLE, PWSTR* out) {
    assert(kind == FOLDERID_Startup && !fixture.empty());
    const auto n = (fixture.size() + 1) * sizeof(wchar_t);
    *out = (PWSTR)CoTaskMemAlloc(n);
    assert(*out);
    memcpy(*out, fixture.c_str(), n);
    return S_OK;
}
static LSTATUS WINAPI mockApproval(HKEY hive, LPCWSTR key, LPCWSTR item, DWORD, LPDWORD, PVOID out,
                                   LPDWORD n) {
    assert(hive == HKEY_CURRENT_USER && wcsstr(key, L"StartupApproved\\StartupFolder"));
    assert(wcscmp(item, L"Luma Direct.lnk") == 0);
    if (!approval)
        return ERROR_FILE_NOT_FOUND;
    if (*n < 12)
        return ERROR_MORE_DATA;
    memset(out, 0, 12);
    memcpy(out, &approval, sizeof approval);
    *n = 12;
    return ERROR_SUCCESS;
}
#define SHGetKnownFolderPath mockFolder
#define RegGetValueW mockApproval
#include "../native/windows/login.hpp"
#undef RegGetValueW
#undef SHGetKnownFolderPath
int main() {
    using namespace luma;
    using Microsoft::WRL::ComPtr;
    wchar_t executable[MAX_PATH]{};
    DWORD n = GetModuleFileNameW(nullptr, executable, MAX_PATH);
    assert(n && n < MAX_PATH && wcsstr(executable, L"login-test-"));
    std::wstring dir = std::wstring(executable).substr(0, std::wstring(executable).find_last_of(L'\\'));
    fixture = dir + L"\\Startup";
    assert(CreateDirectoryW(fixture.c_str(), nullptr));
    auto link = fixture + L"\\Luma Direct.lnk";
    assert(loginState() == LoginState::Off && setLogin(false) == LoginState::Off);
    assert(GetFileAttributesW(link.c_str()) == INVALID_FILE_ATTRIBUTES);
    assert(setLogin(true) == LoginState::On);
    WIN32_FILE_ATTRIBUTE_DATA before{}, after{};
    assert(GetFileAttributesExW(link.c_str(), GetFileExInfoStandard, &before));
    assert(loginState() == LoginState::On && setLogin(true) == LoginState::On);
    assert(GetFileAttributesExW(link.c_str(), GetFileExInfoStandard, &after));
    assert(!CompareFileTime(&before.ftLastWriteTime, &after.ftLastWriteTime));
    for (DWORD state : {2u, 6u, 3u, 7u, 123u}) {
        approval = state;
        auto expected = state == 2 || state == 6 ? LoginState::On : LoginState::Approval;
        assert(loginState() == expected && setLogin(true) == expected);
    }
    assert(setLogin(false) == LoginState::Off);
    assert(GetFileAttributesW(link.c_str()) == INVALID_FILE_ATTRIBUTES);
    approval = 0;
    assert(SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)));
    assert(setLogin(true) == LoginState::On);
    {
        ComPtr<IShellLinkW> shell;
        assert(SUCCEEDED(
            CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&shell))));
        ComPtr<IPersistFile> file;
        assert(SUCCEEDED(shell.As(&file)));
        assert(SUCCEEDED(file->Load(link.c_str(), STGM_READ)));
        wchar_t target[MAX_PATH]{}, args[128]{};
        int show = 0;
        PIDLIST_ABSOLUTE id = nullptr;
        assert(SUCCEEDED(shell->GetIDList(&id)) && id);
        assert(SHGetPathFromIDListW(id, target) && !_wcsicmp(target, executable));
        CoTaskMemFree(id);
        assert(SUCCEEDED(shell->GetArguments(args, 128)) && !*args);
        assert(SUCCEEDED(shell->GetShowCmd(&show)) && show == SW_SHOWNORMAL);
        // Leaving two user-owned links behind lets NSIS test the same protection.
        for (int type : {0, 1}) {
            fixture = dir + (type ? L"\\Foreign" : L"\\Other");
            assert(CreateDirectoryW(fixture.c_str(), nullptr));
            auto other = fixture + L"\\Luma Direct.lnk";
            if (type) {
                assert(SUCCEEDED(shell->SetPath(executable)));
                assert(SUCCEEDED(shell->SetDescription(L"User-created link")));
            } else {
                assert(SUCCEEDED(shell->SetPath((dir + L"\\SomethingElse.exe").c_str())));
            }
            assert(SUCCEEDED(file->Save(other.c_str(), FALSE)));
            assert(loginState() == LoginState::Unavailable);
            assert(setLogin(true) == LoginState::Unavailable && setLogin(false) == LoginState::Unavailable);
            assert(GetFileAttributesW(other.c_str()) != INVALID_FILE_ATTRIBUTES);
        }
    }
    CoUninitialize();
    puts("PASS Windows private Shell Links: visible app, opt-in, no rewrite, system blocks and ownership");
}
