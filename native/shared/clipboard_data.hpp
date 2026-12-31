#pragma once
#include "access.hpp"
#include <string_view>
namespace luma {
inline bool sendFormatted(LDSession* s, std::string_view plain, std::string_view html) {
    if (plain.empty() || plain.size() > LD_MAX_TEXT || plain.find('\0') != std::string_view::npos)
        return false;
    if (!html.empty() && html.size() <= LD_MAX_TEXT) {
        std::string both(plain);
        both += '\0';
        both += html;
        if (ld_copy_send(s, LD_RICH, (const uint8_t*)both.data(), both.size()))
            return true;
    }
    return ld_copy_send(s, LD_TEXT, (const uint8_t*)plain.data(), plain.size());
}
struct ClipText {
    std::string_view plain, html;
    explicit ClipText(const LDCopy& input) {
        if (input.kind != LD_RICH && input.kind != LD_TEXT)
            return;
        auto pair = std::string_view((const char*)input.data, input.len);
        auto separator = pair.find('\0');
        plain = pair.substr(0, separator);
        if (input.kind == LD_RICH && separator != std::string_view::npos)
            html = pair.substr(separator + 1);
    }
};
// These paths are decoded only from ld_file_read. The remote peer never
// supplies a path: the local receiver returns names it created successfully.
template <class Add> bool deliveredPaths(const LDCopy& files, Add add) {
    if (!files.data || !files.len || files.data[files.len - 1] != 0)
        return false;
    std::string_view list((const char*)files.data, files.len);
    unsigned count = 0;
    while (!list.empty()) {
        auto end = list.find('\0');
        if (!end || end == std::string_view::npos || ++count > 4096 || !add(list.substr(0, end)))
            return false;
        list.remove_prefix(end + 1);
    }
    return count > 0;
}
} // namespace luma
