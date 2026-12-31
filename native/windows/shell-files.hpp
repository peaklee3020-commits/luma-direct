#pragma once
#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// Decode only documented clipboard layouts. Never bind a PIDL to a Shell
// namespace provider. The owner, permissions, drive type and filesystem
// checks are separate from this purely lexical validation.
namespace luma::shellfiles {
namespace detail {
using Bytes = std::vector<unsigned char>;
using View = std::wstring_view;
inline constexpr size_t maxUnits = 32766; // UTF-16, with room for the terminating NUL.

inline uint16_t word(const Bytes& data, size_t offset) {
    return uint16_t(data[offset] | (unsigned(data[offset + 1]) << 8));
}
inline uint32_t dword(const Bytes& data, size_t offset) {
    return word(data, offset) | (uint32_t(word(data, offset + 2)) << 16);
}
inline bool zeros(const Bytes& data, size_t first, size_t end) {
    for (; first < end; ++first)
        if (data[first])
            return false;
    return true;
}
inline bool pidl(const Bytes& raw, size_t pos, size_t end, bool parent) {
    // Packed SHITEMIDs may be unaligned. Each cb includes the size field.
    // Only the desktop parent may be an empty list.
    bool any = false;
    while (end - pos >= 2) {
        const auto cb = word(raw, pos);
        if (!cb)
            return (parent || any) && zeros(raw, pos + 2, end);
        if (cb < 3 || cb > end - pos)
            return false;
        any = true;
        pos += cb;
    }
    return false;
}
inline wchar_t upper(wchar_t c) {
    return c >= L'a' && c <= L'z' ? wchar_t(c - L'a' + L'A') : c;
}
inline bool equal(View value, View asciiUpper) {
    return value.size() == asciiUpper.size() &&
           std::equal(value.begin(), value.end(), asciiUpper.begin(),
                      [](wchar_t a, wchar_t b) { return upper(a) == b; });
}
inline bool reserved(View part) {
    auto stem = part.substr(0, part.find(L'.'));
    while (!stem.empty() && stem.back() == L' ')
        stem.remove_suffix(1);
    if (equal(stem, L"CON") || equal(stem, L"PRN") || equal(stem, L"AUX") || equal(stem, L"NUL") ||
        equal(stem, L"CONIN$") || equal(stem, L"CONOUT$") || equal(stem, L"CLOCK$"))
        return true;
    return stem.size() == 4 && (equal(stem.substr(0, 3), L"COM") || equal(stem.substr(0, 3), L"LPT")) &&
           View(L"0123456789\u00b9\u00b2\u00b3").find(stem[3]) != View::npos;
}
inline bool component(View part) {
    if (part.empty() || part.size() > 255 || part.back() == L' ' || part.back() == L'.' ||
        part.find_first_of(L":\"<>|?*") != View::npos || reserved(part))
        return false;
    for (size_t i = 0; i < part.size(); ++i) {
        const auto c = uint32_t(part[i]);
        if (c < 32 || (c >= 0x7f && c <= 0x9f) || c == 0x200e || c == 0x200f ||
            (c >= 0x202a && c <= 0x202e) || (c >= 0x2066 && c <= 0x2069))
            return false;
        if (c >= 0xd800 && c <= 0xdfff) {
            if (c >= 0xdc00 || ++i == part.size() || part[i] < 0xdc00 || part[i] > 0xdfff)
                return false;
        }
    }
    return true;
}
} // namespace detail

// When a Shell IDList Array is present, never silently downgrade multiple
// selections to the first FileNameW item. PIDL payloads stay opaque.
inline bool singleItem(const std::vector<unsigned char>& cida) {
    constexpr size_t header = 12; // cidl, parent offset, one child offset
    if (cida.size() < header || cida.size() > 1024 * 1024 || detail::dword(cida, 0) != 1)
        return false;
    const size_t parent = detail::dword(cida, 4), child = detail::dword(cida, 8);
    if (parent < header || child < header || parent >= cida.size() || child >= cida.size() || parent == child)
        return false;
    const auto first = (std::min)(parent, child), second = (std::max)(parent, child);
    return detail::zeros(cida, header, first) && detail::pidl(cida, first, second, first == parent) &&
           detail::pidl(cida, second, cida.size(), second == parent);
}

// Return ordinary drive-letter syntax for Rust. Removing the extended prefix
// is safe only when no component requires verbatim Win32 path semantics.
inline bool normalize(std::wstring& path) {
    std::wstring_view value(path);
    if (value.size() > detail::maxUnits)
        return false;
    const bool extended = value.starts_with(L"\\\\?\\");
    if (extended) {
        value.remove_prefix(4);
        if (value.find(L'/') != value.npos)
            return false;
    }
    if (value.size() < 4 || detail::upper(value[0]) < L'A' || detail::upper(value[0]) > L'Z' ||
        value[1] != L':' || (value[2] != L'\\' && value[2] != L'/'))
        return false;
    if (value.back() == L'\\' || value.back() == L'/')
        value.remove_suffix(1);
    for (size_t first = 3;;) {
        auto end = value.find_first_of(L"\\/", first);
        auto part = value.substr(first, end - first);
        if (!detail::component(part))
            return false;
        if (end == value.npos)
            break;
        first = end + 1;
    }
    const auto length = value.size();
    if (extended)
        path.erase(0, 4);
    path.resize(length);
    std::replace(path.begin(), path.end(), L'/', L'\\');
    return true;
}

// FileNameW contains exactly one terminated UTF-16LE path. GlobalSize may
// include alignment padding, but no second name or other payload is valid.
inline std::vector<std::wstring> paths(const std::vector<unsigned char>& raw) {
    if (raw.size() < 10 || raw.size() > 65536 || (raw.size() & 1))
        return {};
    std::wstring path;
    path.reserve(raw.size() / 2);
    for (size_t i = 0; i < raw.size(); i += 2) {
        auto c = detail::word(raw, i);
        if (!c) {
            if (!detail::zeros(raw, i + 2, raw.size()) || !normalize(path))
                return {};
            return {path};
        }
        path.push_back(wchar_t(c));
    }
    return {};
}
} // namespace luma::shellfiles
