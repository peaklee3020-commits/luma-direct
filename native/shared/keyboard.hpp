#pragma once
#include "luma.h"
#include <array>
#include <cstdint>
namespace luma {
// USB HID usage, macOS virtual key, Windows scan code set 1 (0x100 = E0).
// Layout-dependent characters stay physical to preserve game bindings.
struct KeyCode {
    unsigned hid;
    int mac;
    unsigned scan;
};
inline constexpr KeyCode codes[] = {
    {4, 0, 0x1e},     {5, 11, 0x30},    {6, 8, 0x2e},     {7, 2, 0x20},     {8, 14, 0x12},
    {9, 3, 0x21},     {10, 5, 0x22},    {11, 4, 0x23},    {12, 34, 0x17},   {13, 38, 0x24},
    {14, 40, 0x25},   {15, 37, 0x26},   {16, 46, 0x32},   {17, 45, 0x31},   {18, 31, 0x18},
    {19, 35, 0x19},   {20, 12, 0x10},   {21, 15, 0x13},   {22, 1, 0x1f},    {23, 17, 0x14},
    {24, 32, 0x16},   {25, 9, 0x2f},    {26, 13, 0x11},   {27, 7, 0x2d},    {28, 16, 0x15},
    {29, 6, 0x2c},    {30, 18, 2},      {31, 19, 3},      {32, 20, 4},      {33, 21, 5},
    {34, 23, 6},      {35, 22, 7},      {36, 26, 8},      {37, 28, 9},      {38, 25, 10},
    {39, 29, 11},     {40, 36, 0x1c},   {41, 53, 1},      {42, 51, 14},     {43, 48, 15},
    {44, 49, 57},     {45, 27, 12},     {46, 24, 13},     {47, 33, 26},     {48, 30, 27},
    {49, 42, 43},     {51, 41, 39},     {52, 39, 40},     {53, 50, 41},     {54, 43, 51},
    {55, 47, 52},     {56, 44, 53},     {57, 57, 58},     {58, 122, 59},    {59, 120, 60},
    {60, 99, 61},     {61, 118, 62},    {62, 96, 63},     {63, 97, 64},     {64, 98, 65},
    {65, 100, 66},    {66, 101, 67},    {67, 109, 68},    {68, 103, 87},    {69, 111, 88},
    {70, -1, 0x137},  {71, -1, 70},     {73, 114, 0x152}, {74, 115, 0x147}, {75, 116, 0x149},
    {76, 117, 0x153}, {77, 119, 0x14f}, {78, 121, 0x151}, {79, 124, 0x14d}, {80, 123, 0x14b},
    {81, 125, 0x150}, {82, 126, 0x148}, {83, 71, 69},     {84, 75, 0x135},  {85, 67, 55},
    {86, 78, 74},     {87, 69, 78},     {88, 76, 0x11c},  {89, 83, 79},     {90, 84, 80},
    {91, 85, 81},     {92, 86, 75},     {93, 87, 76},     {94, 88, 77},     {95, 89, 71},
    {96, 91, 72},     {97, 92, 73},     {98, 82, 82},     {99, 65, 83},     {100, 10, 86},
    {101, -1, 0x15d}, {104, 105, 100},  {105, 107, 101},  {106, 113, 102},  {107, 106, 103},
    {108, 64, 104},   {109, 79, 105},   {110, 80, 106},   {111, 90, 107},   {135, 94, 0x73},
    {137, 93, 0x7d},  {144, 104, 0x70}, {145, 102, 0x7b}, {224, 59, 29},    {225, 56, 42},
    {226, 58, 56},    {227, 55, 0x15b}, {228, 62, 0x11d}, {229, 60, 54},    {230, 61, 0x138},
    {231, 54, 0x15c}};
inline int fromMac(int v) {
    for (auto k : codes)
        if (k.mac == v && v >= 0)
            return int(k.hid);
    return 0;
}
inline int toMac(unsigned h) {
    for (auto k : codes)
        if (k.hid == h)
            return k.mac;
    return -1;
}
inline int fromScan(unsigned s) {
    for (auto k : codes)
        if (s && k.scan == s)
            return int(k.hid);
    return 0;
}
inline unsigned toScan(unsigned h) {
    for (auto k : codes)
        if (k.hid == h)
            return k.scan;
    return 0;
}
// Traverse the host's enabled list in order and skip any source that
// has disappeared or can no longer be selected.
template <class Select> inline bool cycleInputSource(size_t count, size_t current, Select select) {
    if (!count)
        return false;
    const auto start = current < count ? current + 1 : 0;
    for (size_t i = 0; i < count; ++i) {
        size_t next = (start + i) % count;
        if (next != current && select(next))
            return true;
    }
    return false;
}
inline constexpr std::array<LDInput, 4> inputSourceKeys(int platform) {
    const int mod = platform == LD_MAC ? 224 : 227;
    return {{{LD_KEY, mod, 1}, {LD_KEY, 44, 1}, {LD_KEY, 44, 0}, {LD_KEY, mod, 0}}};
}
// Only called for events for the active viewer window. The F7 action
// survives layouts for which the OS processes Ctrl+Space / Win+Space.
template <class Client>
inline void routeViewerKey(const Client& link, bool (&pressed)[232], uint32_t vk, uint32_t flags, bool down) {
    const unsigned scan = (flags >> 16) & 0x1ff;
    // VK_PROCESSKEY can mask VK_F7 on key-down only. Match the original
    // non-extended scan in that case, leaving remapped virtual keys alone.
    if (vk == 0x76 || (vk == 0xe5 && scan == 0x41)) {
        if (down && !pressed[64] && !(flags & (1u << 30)))
            link->input(LD_IME);
        pressed[64] = down;
        return;
    }
    int usage = fromScan(scan);
    // A Win32 virtual-key event can omit the physical scan code. Keep real
    // scans authoritative and recover copy/paste only in the focused viewer.
    if (!(scan & 0xff)) {
        if (vk == 0x11 || vk == 0xa2 || vk == 0xa3) { // VK_CONTROL, VK_LCONTROL, VK_RCONTROL
            const bool onlyRight = !down && pressed[228] && !pressed[224];
            usage = vk == 0xa3 || (vk == 0x11 && ((scan & 0x100) || onlyRight)) ? 228 : 224;
        } else if ((vk == 'C' || vk == 'V') && (!down || pressed[224] || pressed[228]))
            usage = vk == 'C' ? 6 : 25;
    }
    // A repeat after releasing all keys on a tab switch is not a new press.
    if (usage && down && (flags & (1u << 30)) && !pressed[usage])
        return;
    if (usage && (down || pressed[usage])) {
        pressed[usage] = down;
        link->input(LD_KEY, usage, down);
    }
}
} // namespace luma
