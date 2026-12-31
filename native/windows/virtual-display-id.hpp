#pragma once
#include <algorithm>
#include <cwctype>
#include <string_view>

// The elevated installer and ordinary app must agree on the exact
// PnP namespace. A different root-enumerated adapter is never editable.
namespace luma::vdd {
inline constexpr wchar_t deviceName[] = L"LumaDirectDisplay";
inline constexpr wchar_t hardwareId[] = L"Root\\MttVDD";
inline constexpr wchar_t registryKey[] = L"SOFTWARE\\Luma Direct\\VirtualDisplay";
inline bool same(std::wstring_view a, std::wstring_view b) {
    return std::equal(a.begin(), a.end(), b.begin(), b.end(),
                      [](wchar_t x, wchar_t y) { return std::towupper(x) == std::towupper(y); });
}
inline bool rootInstance(std::wstring_view id) {
    constexpr std::wstring_view prefix = L"ROOT\\LumaDirectDisplay\\";
    return id.size() == prefix.size() + 4 && same(id.substr(0, prefix.size()), prefix) &&
           std::all_of(id.begin() + prefix.size(), id.end(), [](wchar_t c) {
               return (c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f') || (c >= L'A' && c <= L'F');
           });
}
} // namespace luma::vdd
