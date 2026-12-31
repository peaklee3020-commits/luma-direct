#pragma once
#include "plan.hpp"
#include <windows.h>
#include <aclapi.h>
#include <bcrypt.h>
#include <sddl.h>
#include <setupapi.h>
#include <vector>

#ifdef __MINGW32__
// The bundled MinGW import library has these APIs but its setupapi.h lacks
// their declarations. Use the Unicode signatures from the Windows SDK.
extern "C" WINSETUPAPI BOOL WINAPI SetupGetInfDriverStoreLocationW(PCWSTR, PSP_ALTPLATFORM_INFO, PCWSTR,
                                                                   PWSTR, DWORD, PDWORD);
extern "C" WINSETUPAPI BOOL WINAPI SetupDiSetDevicePropertyW(HDEVINFO, PSP_DEVINFO_DATA, const DEVPROPKEY*,
                                                             DEVPROPTYPE, const BYTE*, DWORD, DWORD);
#endif

namespace luma::setup {
struct Failure {
    const wchar_t* step;
    DWORD code;
};
[[noreturn]] inline void fail(const wchar_t* step, DWORD code = GetLastError()) {
    throw Failure{step, code};
}
struct Handle {
    HANDLE h = INVALID_HANDLE_VALUE;
    Handle() = default;
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle() { close(); }
    void close() {
        if (h && h != INVALID_HANDLE_VALUE)
            CloseHandle(h);
        h = INVALID_HANDLE_VALUE;
    }
};
inline Token randomToken() {
    Token token{};
    if (BCryptGenRandom(nullptr, token.data(), DWORD(token.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0 ||
        token == Token{})
        fail(L"无法生成设备标识", ERROR_GEN_FAILURE);
    return token;
}
template <class Bytes> std::wstring hex(const Bytes& data) {
    constexpr wchar_t digits[] = L"0123456789abcdef";
    std::wstring text;
    for (auto b : data) {
        text += digits[b >> 4];
        text += digits[b & 15];
    }
    return text;
}

// Original, unmodified x64 files from Virtual Display Driver 26.12.3.103.
// The hash pins the embedded build. Windows must independently accept the
// package's signed catalog when staging it in the driver store.
struct File {
    WORD resource;
    const wchar_t* name;
    DWORD size;
    const wchar_t* sha256;
};
inline constexpr File files[] = {
    {201, L"MttVDD.inf", 4132, L"2cb2bbf71a3174bc37e5e12be245eb8b767b6b3aac0ab2b36da55ccc61f943b9"},
    {202, L"MttVDD.dll", 388440, L"b0e39e6ea01171f1dca7b047d09100400f40883ce6a4fe1b37eb80ac095d7828"},
    {203, L"MttVDD.cat", 13289, L"ee3501e3120210e16cf198b57cac55b23f4ad41a58f597199d99c47d6a5f5ac8"},
};
inline bool verified(const File& file, BYTE* data, DWORD size) {
    if (!data || size != file.size)
        return false;
    BCRYPT_ALG_HANDLE algorithm{};
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0)
        fail(L"无法初始化 Windows 文件校验", ERROR_GEN_FAILURE);
    std::array<BYTE, 32> digest{};
    auto status = BCryptHash(algorithm, nullptr, 0, data, size, digest.data(), DWORD(digest.size()));
    BCryptCloseAlgorithmProvider(algorithm, 0);
    return status >= 0 && hex(digest) == file.sha256;
}
inline bool verifiedFile(const File& file, const std::wstring& path) {
    Handle input;
    input.h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                          FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    LARGE_INTEGER size{};
    if (input.h == INVALID_HANDLE_VALUE || !GetFileSizeEx(input.h, &size) || size.QuadPart != file.size)
        return false;
    std::vector<BYTE> data(file.size);
    DWORD n = 0;
    return ReadFile(input.h, data.data(), file.size, &n, nullptr) && verified(file, data.data(), n);
}
inline std::wstring storePath(const wchar_t* name) {
    wchar_t path[MAX_PATH]{};
    if (!SetupGetInfDriverStoreLocationW(name, nullptr, nullptr, path, MAX_PATH, nullptr))
        fail(L"无法确认 Windows 驱动存储中的安装文件");
    return path;
}
inline void pinDirectory(Handle& handle, const std::wstring& path, bool created = false) {
    handle.h = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES | (created ? READ_CONTROL : 0),
                           FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    BY_HANDLE_FILE_INFORMATION info{};
    if (handle.h == INVALID_HANDLE_VALUE || !GetFileInformationByHandle(handle.h, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) !=
            FILE_ATTRIBUTE_DIRECTORY)
        fail(L"临时目录不可用或已被重定向", ERROR_ACCESS_DENIED);
    if (created) {
        PSID owner{};
        PSECURITY_DESCRIPTOR descriptor{};
        auto rc = GetSecurityInfo(handle.h, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION, &owner, nullptr,
                                  nullptr, nullptr, &descriptor);
        bool expected = !rc && owner && IsWellKnownSid(owner, WinBuiltinAdministratorsSid);
        LocalFree(descriptor);
        if (!expected)
            fail(L"无法确认临时目录的所有者", ERROR_ACCESS_DENIED);
    }
}
class Payload {
    Handle parent, directory;
    std::wstring folder;
    std::array<std::wstring, std::size(files)> paths;
    unsigned created = 0;

    void prepare() {
        // Do not trust an elevated process's inherited TEMP / TMP variables.
        wchar_t windows[MAX_PATH]{};
        auto n = GetSystemWindowsDirectoryW(windows, MAX_PATH);
        if (!n || n >= MAX_PATH)
            fail(L"无法定位 Windows 系统目录");
        auto temp = std::wstring(windows) + L"\\Temp";
        pinDirectory(parent, temp);
        auto path = temp + L"\\LumaDisplay-" + hex(randomToken());
        PSECURITY_DESCRIPTOR descriptor = nullptr;
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
                L"O:BAG:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)", SDDL_REVISION_1, &descriptor, nullptr))
            fail(L"无法设置临时目录权限");
        SECURITY_ATTRIBUTES attributes{sizeof(attributes), descriptor, FALSE};
        const bool made = CreateDirectoryW(path.c_str(), &attributes);
        const auto error = GetLastError();
        LocalFree(descriptor);
        if (!made)
            fail(L"无法创建受保护的临时目录", error);
        folder.swap(path);
        pinDirectory(directory, folder, true);
    }
    void extract(const File& file) {
        auto resource = FindResourceW(nullptr, MAKEINTRESOURCEW(file.resource), RT_RCDATA);
        if (!resource)
            fail(L"安装包缺少驱动文件");
        auto loaded = LoadResource(nullptr, resource);
        auto data = loaded ? static_cast<BYTE*>(LockResource(loaded)) : nullptr;
        if (!verified(file, data, SizeofResource(nullptr, resource)))
            fail(L"内置驱动文件校验失败", ERROR_CRC);
        auto& path = paths[created];
        path = folder + L"\\" + file.name;
        Handle out;
        out.h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (out.h == INVALID_HANDLE_VALUE)
            fail(L"无法创建驱动临时文件");
        ++created;
        DWORD written = 0;
        if (!WriteFile(out.h, data, file.size, &written, nullptr) || written != file.size)
            fail(L"无法写入驱动临时文件");
        out.close();
        if (!verifiedFile(file, path))
            fail(L"临时文件校验失败", ERROR_CRC);
    }

  public:
    ~Payload() {
        if (folder.empty())
            return;
        // Never recursively delete or follow links, even on a failed install.
        while (created) {
            const auto& file = paths[--created];
            for (unsigned i = 0; i < 5; ++i) {
                if (DeleteFileW(file.c_str()) || GetLastError() != ERROR_SHARING_VIOLATION)
                    break;
                Sleep(40);
            }
        }
        directory.close();
        RemoveDirectoryW(folder.c_str());
    }
    std::wstring stage() {
        prepare();
        for (auto& file : files)
            extract(file);
        wchar_t published[MAX_PATH]{};
        // Stage only. In particular, never use an update-by-hardware-ID API.
        if (!SetupCopyOEMInfW(paths[0].c_str(), nullptr, SPOST_PATH, 0, published, MAX_PATH, nullptr,
                              nullptr))
            fail(L"Windows 未能验证或暂存签名驱动");
        auto stored = storePath(published);
        auto pos = stored.find_last_of(L'\\');
        if (pos == stored.npos || !same(stored.substr(pos + 1), files[0].name))
            fail(L"Windows 驱动包名称与内置文件不符", ERROR_INVALID_DATA);
        for (auto& file : files)
            if (!verifiedFile(file, stored.substr(0, pos + 1) + file.name))
                fail(L"Windows 驱动存储内容与内置版本不符", ERROR_CRC);
        return stored;
    }
};
} // namespace luma::setup
