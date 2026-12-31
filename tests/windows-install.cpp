// Exercise the real NSIS wizard in a disposable Wine profile. All command
// messages target only this test's own child windows.
#define NOMINMAX
#include <windows.h>
#include <shlobj.h>
#include <wrl/client.h>
#include <cstdio>
#include <string>
#include "../native/windows/tray.hpp"

using Microsoft::WRL::ComPtr;
using std::wstring;
constexpr wchar_t key[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\LumaDirect";
constexpr wchar_t name[] = L"\\Luma Direct.lnk";
constexpr wchar_t app[] = L"\\LumaDirect.exe";
constexpr wchar_t removeApp[] = L"\\Uninstall.exe";
constexpr wchar_t automatic[] = L"Luma Direct · 登录时打开";
static HANDLE children;
#define expect(test)                                                                                         \
    do {                                                                                                     \
        if (!(test)) {                                                                                       \
            fprintf(stderr, "FAIL line %d: %s (%lu)\n", __LINE__, #test, GetLastError());                    \
            ExitProcess(3);                                                                                  \
        }                                                                                                    \
    } while (false)

static wstring folder(REFKNOWNFOLDERID id) {
    PWSTR raw = nullptr;
    expect(SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_CREATE, nullptr, &raw)));
    wstring out(raw);
    CoTaskMemFree(raw);
    expect(out.starts_with(L"C:\\users\\"));
    return out;
}
static wstring readInstall() {
    wchar_t value[MAX_PATH]{};
    DWORD size = sizeof value;
    auto status =
        RegGetValueW(HKEY_CURRENT_USER, key, L"InstallLocation", RRF_RT_REG_SZ, nullptr, value, &size);
    expect(status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND || status == ERROR_SUCCESS);
    return value;
}
static bool exists(const wstring& path) {
    return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}
static void writeData(const wstring& path, const void* data, DWORD bytes, DWORD create = CREATE_NEW) {
    auto f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, create, FILE_ATTRIBUTE_NORMAL, nullptr);
    expect(f != INVALID_HANDLE_VALUE);
    DWORD n = 0;
    expect(WriteFile(f, data, bytes, &n, nullptr) && n == bytes);
    CloseHandle(f);
}
static void keep(const wstring& path) {
    DWORD bytes = 0;
    auto f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    expect(f != INVALID_HANDLE_VALUE);
    char data[16]{};
    expect(ReadFile(f, data, sizeof data, &bytes, nullptr) && bytes == 4 && memcmp(data, "keep", 4) == 0);
    CloseHandle(f);
}
static wstring shortcut(const wstring& path, const wstring& target = L"",
                        const wchar_t* description = automatic) {
    ComPtr<IShellLinkW> s;
    ComPtr<IPersistFile> p;
    expect(SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&s))));
    expect(SUCCEEDED(s.As(&p)));
    if (!target.empty()) {
        expect(!exists(path));
        expect(SUCCEEDED(s->SetPath(target.c_str())));
        expect(SUCCEEDED(s->SetDescription(description)));
        expect(SUCCEEDED(s->SetShowCmd(SW_SHOWNORMAL)));
        expect(SUCCEEDED(p->Save(path.c_str(), TRUE)));
    }
    expect(SUCCEEDED(p->Load(path.c_str(), STGM_READ)));
    wchar_t raw[MAX_PATH]{};
    expect(SUCCEEDED(s->GetPath(raw, MAX_PATH, nullptr, SLGP_RAWPATH)));
    // Wine's older LinkInfo stream uses the system ANSI code page.
    // The shell item list retains the actual UTF-16 path.
    if (wcschr(raw, L'?')) {
        PIDLIST_ABSOLUTE id = nullptr;
        expect(SUCCEEDED(s->GetIDList(&id)) && id);
        expect(SHGetPathFromIDListW(id, raw));
        CoTaskMemFree(id);
    }
    return raw;
}
struct Child {
    PROCESS_INFORMATION process{};
    explicit Child(const wstring& exe, const wstring& args = L"") {
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        wstring cmd = L"\"" + exe + L"\" " + args;
        expect(CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_SUSPENDED, nullptr,
                              nullptr, &si, &process));
        expect(AssignProcessToJobObject(children, process.hProcess));
        ResumeThread(process.hThread);
    }
    DWORD finish() {
        expect(WaitForSingleObject(process.hProcess, 30000) == WAIT_OBJECT_0);
        DWORD status = -1;
        expect(GetExitCodeProcess(process.hProcess, &status));
        return status;
    }
    ~Child() {
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
    }
};
static HWND top(DWORD pid, const wchar_t* type) {
    struct Find {
        DWORD pid;
        const wchar_t* type;
        HWND window;
    };
    Find f{pid, type, nullptr};
    for (int n = 0; n < 150 && !f.window; ++n) {
        EnumWindows(
            [](HWND w, LPARAM p) -> BOOL {
                auto& q = *reinterpret_cast<Find*>(p);
                DWORD id = 0;
                GetWindowThreadProcessId(w, &id);
                wchar_t cls[64]{};
                if (id == q.pid && IsWindowVisible(w) && GetClassNameW(w, cls, 64) && !wcscmp(q.type, cls)) {
                    q.window = w;
                    return FALSE;
                }
                return TRUE;
            },
            reinterpret_cast<LPARAM>(&f));
        Sleep(50);
    }
    expect(f.window);
    return f.window;
}
static wstring label(HWND w) {
    wchar_t value[1024]{};
    SendMessageW(w, WM_GETTEXT, 1024, reinterpret_cast<LPARAM>(value));
    return value;
}
static BOOL CALLBACK printChild(HWND w, LPARAM) {
    auto text = label(w);
    if (!text.empty() && IsWindowVisible(w)) {
        char description[2048]{};
        WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, description, sizeof description, nullptr, nullptr);
        fprintf(stderr, "%u %s\n", GetDlgCtrlID(w), description);
    }
    return TRUE;
}
static HWND field(HWND window) {
    HWND result = nullptr;
    EnumChildWindows(
        window,
        [](HWND w, LPARAM p) -> BOOL {
            if (GetDlgCtrlID(w) == 1019 && IsWindowVisible(w)) {
                *reinterpret_cast<HWND*>(p) = w;
                return FALSE;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&result));
    return result;
}
static void installWizard(const wstring& setup, const wstring& initial, const wstring& custom) {
    Child child(setup);
    auto w = top(child.process.dwProcessId, L"#32770");
    auto next = GetDlgItem(w, IDOK);
    expect(next && IsWindowEnabled(next));
    PostMessageW(next, BM_CLICK, 0, 0);
    HWND dir = nullptr;
    for (int n = 0; n < 100 && !dir; ++n) {
        Sleep(40);
        dir = field(w);
    }
    expect(dir && label(dir) == initial);
    expect(IsWindowVisible(GetDlgItem(GetParent(dir), 1001)));
    expect(SendMessageW(dir, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(L"C:\\")));
    Sleep(100);
    expect(!IsWindowEnabled(next));
    expect(SendMessageW(dir, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(custom.c_str())));
    Sleep(250);
    expect(label(dir) == custom && IsWindowEnabled(next));
    PostMessageW(next, BM_CLICK, 0, 0);
    for (int n = 0; n < 320; ++n) {
        Sleep(60);
        if (n == 12 && (field(w) || !IsWindowEnabled(w))) {
            EnumChildWindows(w, printChild, 0);
            EnumWindows(
                [](HWND window, LPARAM p) -> BOOL {
                    DWORD id = 0;
                    GetWindowThreadProcessId(window, &id);
                    if (id == DWORD(p) && IsWindowVisible(window))
                        EnumChildWindows(window, printChild, 0);
                    return TRUE;
                },
                child.process.dwProcessId);
            expect(!field(w) && IsWindowEnabled(w));
        }
        if (!field(w) && IsWindowEnabled(next) && exists(custom + removeApp) &&
            label(next).find(L"完成") != wstring::npos)
            break;
    }
    expect(exists(custom + removeApp) && IsWindowEnabled(next));
    HWND driver = nullptr;
    EnumChildWindows(
        w,
        [](HWND item, LPARAM output) -> BOOL {
            if (IsWindowVisible(item) && label(item).find(L"虚拟显示驱动") != wstring::npos) {
                *reinterpret_cast<HWND*>(output) = item;
                return FALSE;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&driver));
    expect(driver && IsWindowEnabled(driver) && SendMessageW(driver, BM_GETCHECK, 0, 0) == BST_UNCHECKED);
    puts("PASS optional display setup visible and disabled by default, no administrator launch");
    PostMessageW(next, BM_CLICK, 0, 0);
    expect(child.finish() == 0);
    expect(readInstall() == custom);
}
static void uninstall(const wstring& dir) {
    expect(Child(dir + removeApp, L"/S").finish() == 0);
    for (int n = 0; n < 100 && (!readInstall().empty() || exists(dir + removeApp)); ++n)
        Sleep(60);
    expect(readInstall().empty() && !exists(dir + app) && !exists(dir + removeApp));
}
static void runApp(const wstring& dir) {
    Child ui(dir + app);
    auto w = top(ui.process.dwProcessId, L"LumaHome");
    expect(IsWindowEnabled(GetDlgItem(w, 202)));
    PostMessageW(w, WM_COMMAND, luma::tray::Exit, 0);
    expect(ui.finish() == 0);
}

int wmain(int argc, wchar_t** argv) {
    setbuf(stdout, nullptr);
    expect(argc == 2 && GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version"));
    expect(GetEnvironmentVariableW(L"LUMA_INSTALLER_FIXTURE", nullptr, 0) == 2);
    children = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    expect(children &&
           SetInformationJobObject(children, JobObjectExtendedLimitInformation, &limits, sizeof limits));
    expect(SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)));
    const wstring setup = argv[1];
    auto local = folder(FOLDERID_LocalAppData);
    auto initial = local + L"\\Programs\\Luma Direct";
    auto desktop = folder(FOLDERID_Desktop) + name;
    auto programs = folder(FOLDERID_Programs) + name;
    auto login = folder(FOLDERID_Startup) + name;
    expect(readInstall().empty() && !exists(initial) && !exists(desktop) && !exists(programs) &&
           !exists(login));
    auto parent = local + L"\\安装 测试 " + std::to_wstring(GetCurrentProcessId());
    auto src = parent + L"\\首选 目录";
    auto dst = parent + L"\\新版 Luma Direct";
    auto note = src + L"\\我的 文件.txt";
    expect(CreateDirectoryW(parent.c_str(), nullptr) && CreateDirectoryW(src.c_str(), nullptr));
    writeData(note, "keep", 4);
    shortcut(desktop, setup, L"用户自己的快捷方式");
    installWizard(setup, initial, src);
    expect(shortcut(desktop) == setup);
    expect(shortcut(programs) == src + app);
    expect(!exists(login));
    runApp(src);
    puts("PASS real Chinese directory page, custom Unicode installation, owned shortcuts and launch");
    shortcut(login, src + app);
    // Reproduce the previous release's registration and blank link label.
    HKEY registration = nullptr;
    expect(RegOpenKeyExW(HKEY_CURRENT_USER, key, 0, KEY_SET_VALUE, &registration) == ERROR_SUCCESS);
    constexpr wchar_t version[] = L"0.3.1";
    expect(RegSetValueExW(registration, L"DisplayVersion", 0, REG_SZ, reinterpret_cast<const BYTE*>(version),
                          sizeof version) == ERROR_SUCCESS);
    for (auto value : {L"TrackedFiles", L"CreatedDirectory", L"File.LumaDirect.exe", L"File.Uninstall.exe",
                       L"File.THIRD_PARTY.txt"})
        expect(RegDeleteValueW(registration, value) == ERROR_SUCCESS);
    RegCloseKey(registration);
    expect(DeleteFileW(programs.c_str()));
    shortcut(programs, src + app, L"");
    expect(Child(setup, L"/S").finish() == 0 && readInstall() == src && !exists(initial));
    expect(shortcut(login) == src + app);
    keep(note);
    puts("PASS in-place silent upgrade reuses registered custom path and preserves login choice");
    expect(CreateDirectoryW(dst.c_str(), nullptr));
    auto collision = dst + L"\\THIRD_PARTY.txt";
    writeData(collision, "keep", 4);
    expect(Child(setup, L"/S /D=" + dst).finish() != 0 && !exists(dst + app) && readInstall() == src);
    keep(collision);
    expect(DeleteFileW(collision.c_str()));
    expect(Child(setup, L"/S /D=" + dst).finish() == 0 && readInstall() == dst);
    expect(!exists(src + app) && !exists(src + removeApp) && !exists(src + L"\\THIRD_PARTY.txt"));
    keep(note);
    expect(shortcut(desktop) == setup && shortcut(programs) == dst + app && shortcut(login) == dst + app);
    runApp(dst);
    puts("PASS silent relocation, collision rejection, shortcut migration and preserved user files");
    auto file = dst + L"\\文档.txt";
    writeData(file, "keep", 4);
    uninstall(dst);
    keep(file);
    expect(shortcut(desktop) == setup && !exists(programs) && !exists(login) && !exists(collision));
    expect(DeleteFileW(desktop.c_str()) && DeleteFileW(file.c_str()) && DeleteFileW(note.c_str()));
    expect(RemoveDirectoryW(src.c_str()) && RemoveDirectoryW(dst.c_str()) &&
           RemoveDirectoryW(parent.c_str()));
    puts("PASS uninstaller preserves other files and existing folders and unrelated desktop shortcut");
    expect(Child(setup, L"/S").finish() == 0 && readInstall() == initial);
    auto changed = initial + L"\\THIRD_PARTY.txt";
    expect(shortcut(desktop) == initial + app && shortcut(programs) == initial + app && !exists(login));
    expect(Child(setup, L"/S").finish() == 0 && readInstall() == initial);
    auto lock = CreateFileW((initial + app).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0,
                            nullptr);
    expect(lock != INVALID_HANDLE_VALUE);
    expect(Child(setup, L"/S").finish() != 0);
    expect(Child(initial + removeApp, L"/S _?=" + initial).finish() != 0);
    expect(readInstall() == initial && exists(changed) && exists(desktop));
    CloseHandle(lock);
    writeData(changed, "keep", 4, CREATE_ALWAYS);
    expect(Child(setup, L"/S").finish() != 0);
    uninstall(initial);
    expect(!exists(programs) && !exists(desktop));
    keep(changed);
    expect(DeleteFileW(changed.c_str()) && RemoveDirectoryW(initial.c_str()));
    puts("PASS silent default install, registered repair and user-owned replacement preserved");
    expect(CreateDirectoryW(parent.c_str(), nullptr));
    expect(Child(setup, L"/S /D=" + parent).finish() == 0 && readInstall() == parent);
    uninstall(parent);
    expect(RemoveDirectoryW(parent.c_str()));
    puts("PASS locked install protected and pre-existing empty user folder preserved");
    CoUninitialize();
    return 0;
}
