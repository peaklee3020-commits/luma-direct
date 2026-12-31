#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef UNICODE
#define UNICODE
#define _UNICODE
#endif
#include <windows.h>
#include <windowsx.h>
#include <wrl/client.h>
#include <string>
#include <thread>
#include "../shared/common.hpp"

namespace luma {
using Microsoft::WRL::ComPtr;
// Tag input that this process injects on behalf of the inbound peer. Only
// our own window dispatch inspects it, to avoid replaying it to another peer.
inline constexpr ULONG_PTR sharedInputOrigin = 0x4c554d49;
// RAWMOUSE::ulExtraInformation is a DWORD. The exact marker belongs to
// the current session. Stale events still match the family and get blocked.
inline std::atomic<ULONG_PTR> sharedPointerOrigin{sharedInputOrigin};
inline bool sharedOrigin(ULONG_PTR value) {
    return (value & 0xfff00000u) == (sharedInputOrigin & 0xfff00000u);
}
inline void renewPointerOrigin() {
    const auto nonce = ld_pin();
    auto value = (sharedInputOrigin & 0xfff00000u) | (nonce & 0xfffffu);
    while (value == sharedInputOrigin || value == sharedPointerOrigin.load())
        value = (value & 0xfff00000u) | ((value + 1) & 0xfffffu);
    sharedPointerOrigin.store(nonce ? value : sharedInputOrigin);
}
// Explorer reposts notification-area callbacks without necessarily keeping
// dwExtraInfo. Keep only a timestamp and the current session marker. Never
// retain keys, coordinates, clipboard contents or identifying information.
namespace sharedShell {
inline std::atomic<uint64_t> lastAction{}, leftDown{}, click{};
inline uint64_t stamp(ULONG_PTR marker) {
    return uint64_t(marker) << 32 | GetTickCount();
}
inline bool recent(uint64_t value, DWORD limit = 1500) {
    return value && DWORD(GetTickCount() - DWORD(value)) <= limit;
}
inline void action(ULONG_PTR marker, bool left = false, bool down = false) {
    auto value = stamp(marker);
    lastAction.store(value);
    if (!left)
        return;
    if (down) {
        click.store(0);
        leftDown.store(value);
    } else {
        auto press = leftDown.exchange(0);
        if (recent(press, 3000) && (press >> 32) == marker)
            click.store(value);
    }
}
inline bool takeClick(ULONG_PTR marker) {
    auto value = click.exchange(0);
    return marker != sharedInputOrigin && recent(value) && (value >> 32) == marker;
}
} // namespace sharedShell
inline std::wstring wide(const std::string& v) {
    if (v.empty())
        return {};
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, v.data(), (int)v.size(), nullptr, 0);
    std::wstring s(n, 0);
    if (n)
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, v.data(), (int)v.size(), s.data(), n);
    return s;
}
inline std::string utf8(const std::wstring& v) {
    if (v.empty())
        return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, v.data(), (int)v.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, 0);
    if (n)
        WideCharToMultiByte(CP_UTF8, 0, v.data(), (int)v.size(), s.data(), n, nullptr, nullptr);
    return s;
}
struct Worker {
    std::thread thread;
    template <class F, class... Args> void start(F f, Args... args) {
        if (thread.joinable())
            thread.join();
        thread = std::thread(f, args...);
    }
    void wait() {
        if (thread.joinable())
            thread.join();
    }
    ~Worker() { wait(); }
};
void capture(Connection, LDConfig, Error);
void playback(Connection, LDConfig, HWND, Error);
void inject(Connection);
void soundWorker(Connection, bool host);
} // namespace luma
