#pragma once
// Run the shipping Windows worker on a process-private clipboard. In particular,
// a Wine test must never read or replace the clipboard of the logged-in user.
// WIC, COM, global memory ownership and the network protocol are the real ones.
#include "../native/windows/clipboard.hpp"
#include "../native/shared/access.hpp"
#include "../native/windows/clipboard-owner.hpp"
#include <functional>
#include <map>
#include <mutex>
namespace local_board {
inline std::mutex guard;
inline std::atomic<DWORD> change{0};
inline std::atomic<unsigned> closed{0};
inline std::atomic<unsigned> busy{0};
// A data object may advertise CF_HDROP before its list can be materialized.
// It need not change the sequence number between two reads.
inline std::atomic<unsigned> delayedDrops{0};
inline std::atomic<unsigned> dropReads{0};
inline UINT renderOnRead = 0;
inline std::map<UINT, HGLOBAL> items;
inline std::function<void()> onMarker;
inline std::atomic<unsigned> mirrored{0};
// Exercise the worker's real known-folder selection without resolving any
// folders from the signed-in profile. An empty path simulates an unavailable root.
inline thread_local std::wstring inboxPath, downloadsPath;
inline HRESULT knownFolder(REFKNOWNFOLDERID id, DWORD flags, HANDLE user, PWSTR* out) {
    assert(flags == KF_FLAG_DONT_VERIFY && !user && out);
    assert(id == FOLDERID_LocalAppData || id == FOLDERID_Downloads);
    const auto& path = id == FOLDERID_LocalAppData ? inboxPath : downloadsPath;
    *out = nullptr;
    if (path.empty())
        return E_FAIL;
    const auto bytes = (path.size() + 1) * sizeof(wchar_t);
    *out = static_cast<PWSTR>(CoTaskMemAlloc(bytes));
    if (!*out)
        return E_OUTOFMEMORY;
    std::memcpy(*out, path.c_str(), bytes);
    return S_OK;
}
inline UINT format(LPCWSTR s) {
    constexpr LPCWSTR formats[]{L"PNG",
                                L"direct.luma.desktop.clipboard.v2",
                                L"ExcludeClipboardContentFromMonitorProcessing",
                                L"CanIncludeInClipboardHistory",
                                L"CanUploadToCloudClipboard",
                                L"HTML Format",
                                L"Preferred DropEffect",
                                L"FileNameW",
                                L"Shell IDList Array"};
    for (UINT i = 0; i < std::size(formats); ++i)
        if (!wcscmp(formats[i], s))
            return 0xc001 + i;
    abort();
}
inline BOOL open(HWND) {
    if (busy.load()) {
        --busy;
        return FALSE;
    }
    return guard.try_lock();
}
inline BOOL close() {
    ++closed;
    guard.unlock();
    return TRUE;
}
inline BOOL empty() {
    for (auto& p : items)
        assert(!GlobalFree(p.second));
    items.clear();
    ++change;
    return TRUE;
}
inline BOOL has(UINT kind) {
    return items.contains(kind);
}
inline HANDLE get(UINT kind) {
    if (kind == CF_HDROP) {
        ++dropReads;
        if (delayedDrops.load()) {
            --delayedDrops;
            return nullptr;
        }
    }
    if (kind == renderOnRead && has(kind)) {
        ++change;
        renderOnRead = 0;
    }
    return has(kind) ? items.at(kind) : nullptr;
}
inline HANDLE set(UINT kind, HANDLE value) {
    assert(kind && value);
    if (has(kind))
        assert(!GlobalFree(items.at(kind)));
    items[kind] = value;
    ++change;
    // Simulate a viewer keystroke while the clipboard worker still owns
    // the lock. One more format is written before CloseClipboard.
    if (onMarker && kind == format(L"direct.luma.desktop.clipboard.v2"))
        onMarker();
    return value;
}
} // namespace local_board
namespace luma::filemove {
inline bool syntheticExplorerSelection() {
    return true;
}
} // namespace luma::filemove
#define explorerSelection syntheticExplorerSelection
#define GetClipboardSequenceNumber() local_board::change.load()
#define OpenClipboard local_board::open
#define CloseClipboard local_board::close
#define IsClipboardFormatAvailable local_board::has
#define EmptyClipboard local_board::empty
#define SetClipboardData local_board::set
#define GetClipboardData local_board::get
#define RegisterClipboardFormatW local_board::format
#define SHGetKnownFolderPath local_board::knownFolder
#define ld_copy_mirrored(s, before, after) (ld_copy_mirrored(s, before, after), ++local_board::mirrored)
#include "../native/windows/clipboard.cpp"
#undef explorerSelection
#undef SHGetKnownFolderPath
#undef ld_copy_mirrored
#undef GetClipboardSequenceNumber
#undef OpenClipboard
#undef CloseClipboard
#undef IsClipboardFormatAvailable
#undef EmptyClipboard
#undef SetClipboardData
#undef GetClipboardData
#undef RegisterClipboardFormatW

namespace local_board {
inline bool fileRoots(LDSession* session, const std::wstring& inbox, const std::wstring& downloads) {
    inboxPath = inbox;
    downloadsPath = downloads;
    bool result = luma::registerFileRoots(session);
    inboxPath.clear();
    downloadsPath.clear();
    return result;
}
} // namespace local_board
