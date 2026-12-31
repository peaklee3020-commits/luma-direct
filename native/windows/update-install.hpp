#pragma once
#include "platform.hpp"
#include "../shared/update.hpp"
#include <shlobj.h>

namespace luma::updates {
inline bool registeredInstallation() {
    // Never silently install a second copy for a portable or relocated executable.
    wchar_t exe[MAX_PATH + 1]{}, location[MAX_PATH + 1]{};
    DWORD len = GetModuleFileNameW(nullptr, exe, MAX_PATH), size = sizeof(location);
    constexpr wchar_t key[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\LumaDirect";
    if (!len || len >= MAX_PATH ||
        RegGetValueW(HKEY_CURRENT_USER, key, L"InstallLocation", RRF_RT_REG_SZ, nullptr, location, &size) !=
            ERROR_SUCCESS ||
        _wcsicmp((std::wstring(location) + L"\\LumaDirect.exe").c_str(), exe) != 0)
        return false;
    auto attrs = GetFileAttributesW(location);
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) &&
           !(attrs & FILE_ATTRIBUTE_REPARSE_POINT);
}

inline std::wstring installerPath(bool create) {
    PWSTR appData = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &appData)))
        return {};
    std::wstring dir(appData);
    CoTaskMemFree(appData);
    dir += L"\\Luma Direct Updates";
    if (create && !CreateDirectoryW(dir.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS)
        return {};
    auto attrs = GetFileAttributesW(dir.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY) ||
        (attrs & FILE_ATTRIBUTE_REPARSE_POINT))
        return {};
    return dir + L"\\LumaDirect.pending.exe";
}
inline void cleanInstaller() {
    auto path = installerPath(false);
    if (path.empty())
        return;
    auto attrs = GetFileAttributesW(path.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES &&
        !(attrs & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)))
        DeleteFileW(path.c_str());
    RemoveDirectoryW(path.substr(0, path.find_last_of(L'\\')).c_str());
}

struct WinPrepared final : Prepared {
    std::wstring path;
    HANDLE file = INVALID_HANDLE_VALUE;
    bool launched = false;
    ~WinPrepared() override {
        if (file != INVALID_HANDLE_VALUE)
            CloseHandle(file);
        if (!launched && !path.empty())
            DeleteFileW(path.c_str());
    }

    bool launch() {
        if (!registeredInstallation() || file == INVALID_HANDLE_VALUE || launched)
            return false;
        // The verified installer waits for this process (and the singleton) to exit.
        std::wstring command = L"\"" + path + L"\" /S /LUMAUPDATE=" + std::to_wstring(GetCurrentProcessId());
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION child{};
        if (!CreateProcessW(path.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr,
                            path.substr(0, path.find_last_of(L'\\')).c_str(), &startup, &child))
            return false;
        CloseHandle(child.hThread);
        CloseHandle(child.hProcess);
        launched = true;
        return true;
    }
};

inline Staged stageWindows(const LDUpdateInfo& info, const Bytes& bytes, const Hash& digest,
                           const Cancel& stop) {
    if (stop || !registeredInstallation() || bytes.size() != info.size)
        return {nullptr, Failure::Location};
    cleanInstaller();
    auto name = installerPath(true);
    if (name.empty())
        return {nullptr, Failure::Location};
    auto item = std::make_shared<WinPrepared>();
    auto out =
        CreateFileW(name.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (out == INVALID_HANDLE_VALUE)
        return {nullptr, Failure::Location};
    item->path = name;
    DWORD count = 0;
    bool written = WriteFile(out, bytes.data(), DWORD(bytes.size()), &count, nullptr) &&
                   count == bytes.size() && FlushFileBuffers(out);
    CloseHandle(out);
    if (!written || stop)
        return {nullptr, Failure::Location};

    // Re-read the on-disk file and keep a read-only sharing lock through CreateProcess.
    auto f = CreateFileW(name.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                         FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    item->file = f;
    BY_HANDLE_FILE_INFORMATION stat{};
    if (f == INVALID_HANDLE_VALUE || !GetFileInformationByHandle(f, &stat) ||
        (stat.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) || stat.nFileSizeHigh ||
        stat.nFileSizeLow != info.size || stat.nNumberOfLinks != 1)
        return {nullptr, Failure::Location};
    auto mapping = CreateFileMappingW(f, nullptr, PAGE_READONLY, 0, 0, nullptr);
    if (!mapping)
        return {nullptr, Failure::Location};
    auto data = static_cast<const uint8_t*>(MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, bytes.size()));
    bool ok = data && ld_update_digest(data, bytes.size(), digest.data());
    if (data)
        UnmapViewOfFile(data);
    CloseHandle(mapping);
    if (!ok)
        return {nullptr, Failure::Integrity};
    return {item};
}
} // namespace luma::updates
