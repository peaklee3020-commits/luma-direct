// The clipboard is process-private. Only freshly created fixture paths are
// touched; positive movement checks use real Win32 handles and file IDs.
#include <windows.h>
#include <oleidl.h>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace board {
constexpr UINT preferred = 0xc011;
bool drop{}, failSet{}, failFormat{}, shortData{};
HGLOBAL item{};
UINT format(LPCWSTR name) {
    assert(!wcscmp(name, L"Preferred DropEffect"));
    return failFormat ? 0 : preferred;
}
BOOL has(UINT kind) {
    return kind == CF_HDROP && drop;
}
HANDLE get(UINT kind) {
    assert(kind == preferred);
    return item;
}
SIZE_T size(HGLOBAL data) {
    return shortData ? sizeof(DWORD) - 1 : GlobalSize(data);
}
void clear() {
    if (item)
        assert(!GlobalFree(item));
    item = nullptr;
}
HANDLE set(UINT kind, HANDLE data) {
    assert(kind == preferred && data);
    if (failSet)
        return nullptr;
    clear();
    return item = data;
}
void put(DWORD value) {
    clear();
    item = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(value));
    auto p = GlobalLock(item);
    assert(p);
    std::memcpy(p, &value, sizeof(value));
    GlobalUnlock(item);
}
DWORD read() {
    auto p = GlobalLock(item);
    assert(p);
    DWORD effect{};
    std::memcpy(&effect, p, sizeof(effect));
    GlobalUnlock(item);
    return effect;
}
} // namespace board

namespace fixture {
enum class Fault { None, PendingDelete, WrongId, WrongVolume, Denied, Reparse, LegacyIdOnly, IdUnavailable };
Fault fault{};
unsigned byId{};
DWORD lookupError{};
BOOL info(HANDLE h, FILE_INFO_BY_HANDLE_CLASS type, void* p, DWORD size) {
    if (!GetFileInformationByHandleEx(h, type, p, size))
        return FALSE;
    FILE_STANDARD_INFO status{};
    if (fault == Fault::None || !GetFileInformationByHandleEx(h, FileStandardInfo, &status, sizeof(status)) ||
        status.Directory)
        return TRUE;
    if (type == FileStandardInfo && fault == Fault::PendingDelete)
        static_cast<FILE_STANDARD_INFO*>(p)->DeletePending = TRUE;
    if (unsigned(type) == 18 && (fault == Fault::WrongId || fault == Fault::WrongVolume)) {
        assert(size == 24);
        static_cast<BYTE*>(p)[fault == Fault::WrongId ? 8 : 0] ^= 1;
    }
    return TRUE;
}
DWORD attributes(LPCWSTR path) {
    if (fault == Fault::Denied) {
        SetLastError(ERROR_ACCESS_DENIED);
        return INVALID_FILE_ATTRIBUTES;
    }
    auto value = GetFileAttributesW(path);
    if (fault == Fault::Reparse && value != INVALID_FILE_ATTRIBUTES)
        value |= FILE_ATTRIBUTE_REPARSE_POINT;
    return value;
}
HANDLE byFileId(HANDLE hint, LPFILE_ID_DESCRIPTOR id, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES attr,
                DWORD flags) {
    ++byId;
    assert(access == FILE_READ_ATTRIBUTES && (share & FILE_SHARE_DELETE));
    if (fault == Fault::IdUnavailable || (fault == Fault::LegacyIdOnly && id->Type == ExtendedFileIdType)) {
        SetLastError(fault == Fault::IdUnavailable ? ERROR_ACCESS_DENIED : ERROR_NOT_SUPPORTED);
        return INVALID_HANDLE_VALUE;
    }
    HANDLE result = OpenFileById(hint, id, access, share, attr, flags);
    lookupError = result == INVALID_HANDLE_VALUE ? GetLastError() : ERROR_SUCCESS;
    return result;
}
} // namespace fixture

#define RegisterClipboardFormatW board::format
#define IsClipboardFormatAvailable board::has
#define GetClipboardData board::get
#define SetClipboardData board::set
#define GlobalSize board::size
#define GetFileInformationByHandleEx fixture::info
#define GetFileAttributesW fixture::attributes
#define OpenFileById fixture::byFileId
#include "../native/windows/clipboard-move.hpp"
#undef OpenFileById
#undef GetFileAttributesW
#undef GetFileInformationByHandleEx
#undef SetClipboardData
#undef GlobalSize
#undef GetClipboardData
#undef IsClipboardFormatAvailable
#undef RegisterClipboardFormatW

using namespace luma::filemove;
static void clipboard() {
    assert(!cutSelection() && !setDropEffect(true));
    board::drop = true;
    assert(!cutSelection());
    constexpr DWORD effects[]{DROPEFFECT_NONE, DROPEFFECT_COPY, DROPEFFECT_LINK,
                              DROPEFFECT_COPY | DROPEFFECT_MOVE, DROPEFFECT_SCROLL | DROPEFFECT_MOVE};
    for (DWORD effect : effects) {
        board::put(effect);
        assert(!cutSelection());
    }
    assert(setDropEffect(true) && board::read() == DROPEFFECT_MOVE && cutSelection());
    board::shortData = true;
    assert(!cutSelection());
    board::shortData = false;
    board::drop = false;
    assert(!cutSelection());
    board::drop = true;
    board::failFormat = true;
    assert(!cutSelection() && !setDropEffect(false));
    board::failFormat = false;
    board::failSet = true;
    assert(!setDropEffect(false) && cutSelection());
    board::failSet = false;
    assert(setDropEffect(false) && board::read() == DROPEFFECT_COPY && !cutSelection());
    board::clear();
    puts("PASS process-private Preferred DropEffect, exact MOVE only, format and write failures");
}

using Path = std::wstring;
static Path folder(const Path& parent, const Path& child) {
    auto path = parent + L"\\" + child;
    assert(CreateDirectoryW(path.c_str(), nullptr));
    return path;
}
static Path file(const Path& parent, const Path& name) {
    auto path = parent + L"\\" + name;
    auto h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    assert(h != INVALID_HANDLE_VALUE);
    DWORD n{};
    assert(WriteFile(h, "test", 4, &n, nullptr) && n == 4);
    assert(CloseHandle(h));
    return path;
}
static std::string utf8(const Path& path) {
    auto n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, path.c_str(), int(path.size()), nullptr, 0,
                                 nullptr, nullptr);
    assert(n > 0);
    std::string result(n, 0);
    assert(WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, path.c_str(), int(path.size()), result.data(),
                               n, nullptr, nullptr) == n);
    return result;
}

static void siblingDestination(const Path& root) {
    auto inbox = folder(root, L"inbox");
    auto batch = folder(folder(inbox, L"Luma Direct"), L"Luma-ffff0000ffff0000ffff0000");
    auto stage = folder(batch, L"Files");
    auto dir = folder(stage, L"报告");
    folder(dir, L"空目录");
    file(dir, L"data.bin");
    auto sibling = folder(root, L"粘贴位置");
    auto inside = folder(inbox, L"粘贴位置");
    const Path names[]{L"报告", L"name.txt", L"name (2).txt"};
    std::vector<std::string> selection;
    std::vector<detail::Identity> original;
    for (const auto& name : names) {
        auto path = name == names[0] ? dir : file(stage, name);
        detail::Entry entry;
        assert(entry.capture(path));
        original.push_back(entry.identity);
        selection.push_back(utf8(path));
    }
    MoveWitness witness;
    assert(witness.begin(selection) && !witness.completed());
    fixture::lookupError = ERROR_SUCCESS;
    for (const auto& name : names)
        assert(MoveFileExW((stage + L"\\" + name).c_str(), (sibling + L"\\" + name).c_str(), 0));
    bool confirmed = witness.completed();
    DWORD error = fixture::lookupError;
    assert(confirmed || error == ERROR_FILE_NOT_FOUND);

    // This Wine build can resolve an ID only beneath its hint directory.
    // The common root is known *only* inside this generated test directory.
    // Production must never widen its lookup when the witness is ambiguous.
    auto hint = detail::openPath(root);
    for (size_t i = 0; i < std::size(names); ++i) {
        auto path = sibling + L"\\" + names[i];
        detail::Entry entry;
        assert(entry.capture(path) && entry.identity == original[i]);
        if (!confirmed) {
            FILE_ID_DESCRIPTOR key{};
            key.dwSize = sizeof(key);
            key.Type = ExtendedFileIdType;
            std::memcpy(&key.ObjectId, original[i].id.data(), original[i].id.size());
            auto actual = detail::opened(
                OpenFileById(hint.get(), &key, FILE_READ_ATTRIBUTES, detail::share, nullptr, detail::flags));
            detail::Identity resolved;
            assert(detail::identify(actual.get(), resolved) && resolved == original[i]);
            assert(detail::same(detail::finalPath(actual.get()), path));
        }
        assert(MoveFileExW(path.c_str(), (inside + L"\\" + names[i]).c_str(), 0));
        if (i + 1 < std::size(names) && !confirmed)
            assert(!witness.completed());
    }
    assert(witness.completed());
    printf("PASS three roots: sibling confirmed=%d, lookup error=%lu, inbox destination confirmed=1\n",
           int(confirmed), error);
}
int wmain(int argc, wchar_t** argv) {
    assert(argc == 2);
    Path root(argv[1]);
    constexpr auto prefix = L"C:\\luma-move-fixture-";
    assert(root.starts_with(prefix) && root.size() == 29);
    assert(root.find_first_not_of(L"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789",
                                  wcslen(prefix)) == Path::npos);
    clipboard();
    siblingDestination(root);
    fixture::byId = 0;
    auto cache = folder(root, L"Luma Direct");
    auto batch = folder(cache, L"Luma-0123456789abcdefff123456");
    auto stage = folder(batch, L"Files");
    auto target = folder(root, L"other");
    auto first = file(stage, L"文档 1.txt");
    auto second = folder(stage, L"Folder");
    file(second, L"nested.txt");
    auto third = file(stage, L"other.txt");
    MoveWitness w;
    assert(!w.completed() && !w.begin({}) && !w.begin({utf8(first), utf8(first)}));
    assert(!w.begin(std::vector<std::string>(4097, utf8(first))));
    assert(!w.begin({utf8(first) + std::string("\0extra", 6)}) && !w.begin({utf8(first) + "\xff"}));
    assert(!w.begin({utf8(stage + L"\\..\\Files\\other.txt")}));
    assert(!w.begin({utf8(stage + L"\\other.txt:stream")}));
    assert(!w.begin({utf8(target)}) && !w.begin({utf8(stage + L"\\absent")}));
    auto other = folder(folder(cache, L"Luma-000000001111111122222222"), L"Files");
    auto fourth = file(other, L"fourth.txt");
    assert(!w.begin({utf8(first), utf8(fourth)}) && !w.completed());
    auto fake = folder(folder(cache, L"Luma-00000000111111112222222X"), L"Files");
    assert(!w.begin({utf8(file(fake, L"bad batch.txt"))}));

    assert(w.begin({utf8(first), utf8(second)}));
    board::put(DROPEFFECT_MOVE);
    board::clear();
    assert(!w.completed());
    assert(CopyFileW(first.c_str(), (target + L"\\copy.txt").c_str(), TRUE));
    assert(!w.completed());
    auto moved = target + L"\\renamed.txt";
    assert(MoveFileW(first.c_str(), moved.c_str()));
    assert(!w.completed());
    assert(MoveFileW(second.c_str(), (target + L"\\folder moved").c_str()));
    assert(w.completed());
    printf("PASS renamed file and directory outside staging, actual file IDs (%u lookups by ID)\n",
           fixture::byId);
    if (fixture::byId) {
        fixture::fault = fixture::Fault::LegacyIdOnly;
        assert(w.completed());
        fixture::fault = fixture::Fault::IdUnavailable;
        assert(!w.completed());
    }
    for (auto failure : {fixture::Fault::PendingDelete, fixture::Fault::WrongId, fixture::Fault::WrongVolume,
                         fixture::Fault::Denied, fixture::Fault::Reparse}) {
        fixture::fault = failure;
        assert(!w.completed());
    }
    fixture::fault = fixture::Fault::None;
    assert(w.completed());
    file(stage, L"文档 1.txt");
    assert(!w.completed());
    w.clear();
    assert(!w.completed());

    assert(w.begin({utf8(third)}));
    auto stillInCache = other + L"\\newName.txt";
    assert(MoveFileW(third.c_str(), stillInCache.c_str()) && !w.completed());
    auto recycled = folder(folder(root, L"$RECYCLE.BIN"), L"S-1-5-21-1234") + L"\\$Rfake.txt";
    assert(MoveFileW(stillInCache.c_str(), recycled.c_str()) && !w.completed());
    assert(MoveFileW(recycled.c_str(), (target + L"\\outside.txt").c_str()) && w.completed());
    assert(!w.begin({utf8(third)}) && !w.completed());
    auto item = file(stage, L"hardlink.txt");
    auto relocated = target + L"\\item.txt";
    assert(w.begin({utf8(item)}) && MoveFileW(item.c_str(), relocated.c_str()) && w.completed());
    assert(CreateHardLinkW(item.c_str(), relocated.c_str(), nullptr));
    assert(!w.completed() && !w.begin({utf8(item)}));
    assert(w.begin({utf8(fourth)}));
    assert(MoveFileW(other.c_str(), (target + L"\\whole cache").c_str()));
    assert(!w.completed());
    assert(folder(Path(detail::parent(other)), L"Files") == other && !w.completed());
    puts("PASS partial moves, copy, clipboard clearing, recycle, hard links, cache relocation and failures");
}
