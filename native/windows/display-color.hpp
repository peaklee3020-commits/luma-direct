#pragma once
#include "platform.hpp"
#include "yuv.hpp"

namespace luma::color {
// Only the compatibility renderer and generated frames need CPU conversion.
// As in convert(), the caller holds both NV12 planes for the entire call.
inline void convertDisplay(const uint8_t* y, const uint8_t* uv, size_t stride, uint32_t* dst, Size size) {
    struct Bands {
        const uint8_t *y, *uv;
        size_t stride;
        uint32_t* dst;
        Size size;
        std::atomic<unsigned> next{0};

        void run() {
            // Split on pairs of luma rows. The chroma origin already
            // accounts for the coded height, including any hidden rows.
            constexpr unsigned rows = 64;
            for (;;) {
                const auto top = next.fetch_add(rows, std::memory_order_relaxed);
                if (top >= size.h)
                    return;
                convert(y + top * stride, uv + top / 2 * stride, stride, dst + top * size.w, size.w,
                        std::min(rows, size.h - top));
            }
        }
        static void CALLBACK work(PTP_CALLBACK_INSTANCE, void* context, PTP_WORK) {
            static_cast<Bands*>(context)->run();
        }
    } bands{y, uv, stride, dst, size};
    static const auto cores = std::thread::hardware_concurrency();
    if (cores >= 4 && size.w * size.h >= 2560u * 1440u) {
        if (auto work = CreateThreadpoolWork(Bands::work, &bands, nullptr)) {
            SubmitThreadpoolWork(work);
            if (cores >= 6)
                SubmitThreadpoolWork(work);
            // The caller can finish alone if the pool is busy. Cancel
            // unstarted jobs and join active ones before unlocking NV12.
            bands.run();
            WaitForThreadpoolWorkCallbacks(work, TRUE);
            CloseThreadpoolWork(work);
            return;
        }
    }
    convert(y, uv, stride, dst, size.w, size.h);
}
} // namespace luma::color
