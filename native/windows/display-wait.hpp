#pragma once
#include "codec.hpp"
#include "desktop-active.hpp"

namespace luma::screen {
// Both calls run on the capture worker, only for the authenticated session.
class DisplayPower {
    EXECUTION_STATE previous =
        SetThreadExecutionState(ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED);

  public:
    DisplayPower() = default;
    DisplayPower(const DisplayPower&) = delete;
    DisplayPower& operator=(const DisplayPower&) = delete;
    ~DisplayPower() {
        if (previous)
            SetThreadExecutionState(previous | ES_CONTINUOUS);
    }
};

class DisplayWait {
    static constexpr Size size{960, 540};
    Bytes key;
    bool delivered = false;
    unsigned retries = 0;
    // Build a synthetic, non-interactive picture. Keep only the compressed
    // keyframe during the wait, including when connecting to a locked host.
    static Bytes slate() {
        constexpr auto count = size.w * size.h;
        Bytes nv(count * 3 / 2, 128);
        std::fill_n(nv.data(), count, 33);
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = size.w;
        info.bmiHeader.biHeight = -int(size.h);
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        HDC dc = CreateCompatibleDC(nullptr);
        void* bits = nullptr;
        auto bitmap = dc ? CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0) : nullptr;
        if (bitmap && bits) {
            auto old = SelectObject(dc, bitmap);
            if (old && old != HGDI_ERROR) {
                memset(bits, 20, count * 4);
                SetBkMode(dc, TRANSPARENT);
                auto line = [&](const wchar_t* text, int y, int pixels, BYTE shade) {
                    auto font = CreateFontW(-pixels, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                                            DEFAULT_PITCH, L"Microsoft YaHei UI");
                    auto previous = font ? SelectObject(dc, font) : nullptr;
                    SetTextColor(dc, RGB(shade, shade, shade));
                    RECT rect{0, y, LONG(size.w), y + 56};
                    DrawTextW(dc, text, -1, &rect, DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX);
                    if (previous && previous != HGDI_ERROR)
                        SelectObject(dc, previous);
                    if (font)
                        DeleteObject(font);
                };
                line(L"Luma Direct", 175, 20, 170);
                line(L"正在等待 Windows 桌面恢复", 230, 32, 255);
                line(L"连接已保留，桌面可用后即可继续操作", 284, 19, 195);
                GdiFlush();
                for (unsigned i = 0; i < count; ++i)
                    nv[i] = BYTE(16 + static_cast<const BYTE*>(bits)[4 * i] * 219 / 255);
                SelectObject(dc, old);
            }
        }
        if (bitmap)
            DeleteObject(bitmap);
        if (dc)
            DeleteDC(dc);
        auto raw = sampleWithBytes(nv.data(), nv.size());
        SoftwareAVC encoder;
        if (!raw || !encoder.setup(true, size, {LD_WINDOWS, 1920, 30, 4, LD_AVC, 0}))
            return {};
        auto sample = encoder.process(raw.Get(), true, 4000);
        Bytes result;
        bool sync = false;
        if (!sample || !Bitstream(LD_AVC).access(sample.Get(), result, sync) || !sync)
            return {};
        return result;
    }

  public:
    void reset() {
        retries = 0;
        delivered = false;
    }
    void pause(const Connection& link) {
        if (link->stop)
            return;
        // Give a topology change a short grace period. Keep probing at a
        // bounded rate without sleeping through a user-initiated disconnect.
        if (retries >= 3) {
            const auto demand = ld_wants_frame(link->s);
            if (demand && (!delivered || demand == 2)) {
                if (key.empty())
                    key = slate();
                delivered = !key.empty() && !link->stop &&
                            ld_video(link->s, key.data(), key.size(), size.w, size.h, LD_AVC, 1);
                if (delivered) {
                    link->dimensions(size.w, size.h, LD_AVC);
                    link->path = VideoPath::OpenH264;
                    link->exact = false;
                }
            }
        }
        retries = std::min(retries + 1, 8u);
        const auto ticks = retries <= 3 ? 2u : retries < 8 ? 5u : 10u;
        for (unsigned i = 0; i < ticks && !link->stop; ++i)
            Sleep(100);
    }
};
} // namespace luma::screen
