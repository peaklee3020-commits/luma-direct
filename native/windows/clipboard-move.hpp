#pragma once
#include <windows.h>
#include <oleidl.h>
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace luma::filemove {
// CFSTR_PREFERREDDROPEFFECT is an intent, not a completed move. The caller
// owns the open clipboard and has already validated the CF_HDROP selection.
inline bool cutSelection() {
    if (!IsClipboardFormatAvailable(CF_HDROP))
        return false;
    auto format = RegisterClipboardFormatW(L"Preferred DropEffect");
    auto memory = format ? GetClipboardData(format) : nullptr;
    if (!memory || GlobalSize(memory) < sizeof(DWORD))
        return false;
    auto p = GlobalLock(memory);
    if (!p)
        return false;
    DWORD effect{};
    std::memcpy(&effect, p, sizeof(effect));
    GlobalUnlock(memory);
    return effect == DROPEFFECT_MOVE;
}
inline bool setDropEffect(bool cut) {
    auto format = RegisterClipboardFormatW(L"Preferred DropEffect");
    if (!format || !IsClipboardFormatAvailable(CF_HDROP))
        return false;
    auto memory = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(DWORD));
    if (!memory)
        return false;
    if (auto p = GlobalLock(memory)) {
        const DWORD effect = cut ? DROPEFFECT_MOVE : DROPEFFECT_COPY;
        std::memcpy(p, &effect, sizeof(effect));
        GlobalUnlock(memory);
        if (SetClipboardData(format, memory))
            return true;
    }
    GlobalFree(memory);
    return false;
}

namespace detail {
using Path = std::wstring_view;
inline bool same(Path a, Path b) {
    return a.size() == b.size() &&
           CompareStringOrdinal(a.data(), int(a.size()), b.data(), int(b.size()), TRUE) == CSTR_EQUAL;
}
inline Path parent(Path path) {
    auto slash = path.rfind(L'\\');
    return slash == Path::npos ? Path{} : path.substr(0, slash == 2 ? 3 : slash);
}
inline Path leaf(Path path) {
    return path.substr(path.rfind(L'\\') + 1);
}
inline bool local(Path path) {
    if (path.size() < 3 || path.size() > 32760 || path[1] != L':' || path[2] != L'\\' ||
        !((path[0] >= L'A' && path[0] <= L'Z') || (path[0] >= L'a' && path[0] <= L'z')) ||
        path.find_first_of(L":/\"<>|?*", 2) != Path::npos || path.find(L'\0') != Path::npos)
        return false;
    for (size_t start = 3; start < path.size();) {
        auto end = path.find(L'\\', start);
        auto part = path.substr(start, end - start);
        if (part.empty() || part.back() == L'.' || part.back() == L' ' || same(part, L"$Recycle.Bin") ||
            same(part, L"RECYCLER") || same(part, L"RECYCLED") || same(part, L"$Extend") ||
            same(part, L"$Deleted") || same(part, L"System Volume Information"))
            return false;
        if (end == Path::npos)
            break;
        start = end + 1;
    }
    return path.size() == 3 || path.back() != L'\\';
}
inline bool batch(Path name) {
    return name.size() == 29 && name.starts_with(L"Luma-") &&
           name.find_first_not_of(L"0123456789abcdefABCDEF", 5) == Path::npos;
}
inline std::wstring pathFromUtf8(const std::string& text) {
    if (text.empty() || text.size() > 32760 || text.find('\0') != std::string::npos)
        return {};
    std::wstring path(text.size(), 0);
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), int(text.size()), path.data(),
                                int(path.size()));
    path.resize(n);
    std::replace(path.begin(), path.end(), L'/', L'\\');
    return path;
}
inline bool plainDirectories(Path path) {
    // Inspect each parent before descending, so a junction cannot redirect
    // checks on any of the following components.
    for (size_t next = 3; next < path.size();) {
        const auto end = path.find(L'\\', next);
        auto attributes = GetFileAttributesW(std::wstring(path.substr(0, end)).c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY) ||
            (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
            return false;
        if (end == Path::npos)
            break;
        next = end + 1;
    }
    return path.size() >= 3;
}

struct Close {
    void operator()(HANDLE handle) const { CloseHandle(handle); }
};
using File = std::unique_ptr<void, Close>;
inline constexpr DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
inline constexpr DWORD flags = FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT;
inline File opened(HANDLE handle) {
    return File(handle == INVALID_HANDLE_VALUE ? nullptr : handle);
}
inline File openPath(const std::wstring& path) {
    return opened(
        CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, share, nullptr, OPEN_EXISTING, flags, nullptr));
}
inline std::wstring finalPath(HANDLE handle) {
    std::wstring value(512, 0);
    auto read = [&] {
        return GetFinalPathNameByHandleW(handle, value.data(), DWORD(value.size()),
                                         FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    };
    auto n = read();
    if (n >= value.size() && n < 32768) {
        value.resize(n + 1);
        n = read();
    }
    if (n < 7 || n >= value.size() || !value.starts_with(L"\\\\?\\"))
        return {};
    value.resize(n);
    return value.substr(4);
}
struct Identity {
    std::array<BYTE, 16> id{};
    ULONGLONG volume{};
    bool directory{};
    bool operator==(const Identity&) const = default;
};
// The MinGW default SDK target predates FileIdInfo. The application runs on
// Windows 10+, where the kernel returns a 64-bit serial and a 128-bit ID.
#if _WIN32_WINNT >= 0x0602
using IdInfo = FILE_ID_INFO;
inline constexpr auto idClass = FileIdInfo;
static_assert(offsetof(FILE_ID_DESCRIPTOR, ExtendedFileId) == offsetof(FILE_ID_DESCRIPTOR, ObjectId));
#else
struct IdInfo {
    ULONGLONG VolumeSerialNumber;
    struct {
        BYTE Identifier[16];
    } FileId;
};
inline constexpr auto idClass = static_cast<FILE_INFO_BY_HANDLE_CLASS>(18);
#endif
static_assert(idClass == 18 && sizeof(IdInfo) == 24 && offsetof(IdInfo, FileId) == 8);
static_assert(sizeof(FILE_ID_DESCRIPTOR) == 24 && offsetof(FILE_ID_DESCRIPTOR, ObjectId) == 8);
inline bool identify(HANDLE handle, Identity& result) {
    IdInfo info{};
    FILE_STANDARD_INFO state{};
    BY_HANDLE_FILE_INFORMATION attrs{};
    if (!handle || GetFileType(handle) != FILE_TYPE_DISK ||
        !GetFileInformationByHandleEx(handle, FileStandardInfo, &state, sizeof(state)) ||
        state.DeletePending || !state.NumberOfLinks || (!state.Directory && state.NumberOfLinks != 1) ||
        !GetFileInformationByHandle(handle, &attrs) ||
        (attrs.dwFileAttributes & (FILE_ATTRIBUTE_DEVICE | FILE_ATTRIBUTE_REPARSE_POINT)) ||
        !GetFileInformationByHandleEx(handle, idClass, &info, sizeof(info)))
        return false;
    result.volume = info.VolumeSerialNumber;
    result.directory = state.Directory;
    std::memcpy(result.id.data(), info.FileId.Identifier, result.id.size());
    return std::any_of(result.id.begin(), result.id.end(), [](BYTE b) { return b != 0; });
}
struct Entry {
    std::wstring path;
    File file;
    Identity identity;
    bool capture(Path name) {
        path = name;
        file = openPath(path);
        return identify(file.get(), identity) && same(finalPath(file.get()), path);
    }
    bool present() const {
        Entry current;
        return current.capture(path) && current.identity == identity;
    }
    bool absent() const {
        return GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES &&
               GetLastError() == ERROR_FILE_NOT_FOUND;
    }
    bool moved(HANDLE volume, Path cache) const {
        Identity held;
        if (!identify(file.get(), held) || held.id != identity.id || held.directory != identity.directory)
            return false;
        auto target = finalPath(file.get());
        if (target.empty() || same(target, path)) {
            // A handle may retain its opening name after rename. Keep it live
            // to pin the object and resolve its complete ID on the original
            // volume. Never search by file name or accept a truncated ID.
            FILE_ID_DESCRIPTOR key{};
            key.dwSize = sizeof(key);
            key.Type = ExtendedFileIdType;
            // The descriptor union's 16-byte storage is present in older SDKs.
            std::memcpy(&key.ObjectId, identity.id.data(), identity.id.size());
            auto current = opened(OpenFileById(volume, &key, FILE_READ_ATTRIBUTES, share, nullptr, flags));
            if (!current) {
                auto error = GetLastError();
                if ((error != ERROR_NOT_SUPPORTED && error != ERROR_INVALID_PARAMETER) ||
                    !std::all_of(identity.id.begin() + 8, identity.id.end(), [](BYTE b) { return b == 0; }))
                    return false;
                // Some volumes accept only 64-bit IDs. Require lossless
                // conversion and re-check the full ID on the new handle.
                key.Type = FileIdType;
                current = opened(OpenFileById(volume, &key, FILE_READ_ATTRIBUTES, share, nullptr, flags));
            }
            Identity found;
            if (!identify(current.get(), found) || found != identity)
                return false;
            target = finalPath(current.get());
        } else if (held.volume != identity.volume) {
            return false;
        }
        if (!local(target) || !same(Path(target).substr(0, 3), Path(path).substr(0, 3)) ||
            (same(Path(target).substr(0, cache.size()), cache) &&
             (target.size() == cache.size() || target[cache.size()] == L'\\')) ||
            !plainDirectories(parent(target)))
            return false;
        Entry destination;
        return destination.capture(target) && destination.identity == identity && absent();
    }
};
} // namespace detail

// Called only with the committed, local roots of a single incoming transfer.
// No access to the sender's paths and no write or delete rights on any handle.
class MoveWitness {
    detail::Entry volume, staging;
    std::wstring cache;
    std::vector<detail::Entry> entries;
    size_t pending = 0;

    bool capture(const std::vector<std::string>& paths) {
        using namespace detail;
        if (paths.empty() || paths.size() > 4096)
            return false;
        std::set<std::array<BYTE, 16>> seen;
        for (const auto& name : paths) {
            auto path = pathFromUtf8(name);
            if (!local(path) || path.size() == 3)
                return false;
            auto files = parent(path);
            if (entries.empty()) {
                auto job = parent(files);
                cache = parent(job);
                if (!same(leaf(files), L"Files") || !batch(leaf(job)) || !same(leaf(cache), L"Luma Direct"))
                    return false;
                auto drive = GetDriveTypeW(path.substr(0, 3).c_str());
                if ((drive != DRIVE_FIXED && drive != DRIVE_REMOVABLE) || !plainDirectories(files) ||
                    !volume.capture(parent(cache)) || !staging.capture(files) || !volume.identity.directory ||
                    !staging.identity.directory || staging.identity.volume != volume.identity.volume)
                    return false;
            } else if (!same(files, staging.path)) {
                return false;
            }
            auto& item = entries.emplace_back();
            if (!item.capture(path) || item.identity.volume != volume.identity.volume ||
                !seen.insert(item.identity.id).second)
                return false;
        }
        return true;
    }

  public:
    bool begin(const std::vector<std::string>& utf8Paths) {
        clear();
        MoveWitness next;
        if (!next.capture(utf8Paths))
            return false;
        *this = std::move(next);
        return true;
    }
    bool completed() {
        // Poll the next pending root cheaply during long multi-file pastes.
        // Each original path is checked again alongside the positive proof.
        while (pending < entries.size() && entries[pending].absent())
            ++pending;
        if (entries.empty() || pending != entries.size())
            return false;
        if (!volume.present() || !staging.present() || !detail::plainDirectories(staging.path))
            return false;
        for (const auto& entry : entries)
            if (!entry.moved(volume.file.get(), cache))
                return false;
        return std::all_of(entries.begin(), entries.end(), [](const auto& entry) { return entry.absent(); });
    }
    void clear() { *this = MoveWitness{}; }
};
} // namespace luma::filemove
