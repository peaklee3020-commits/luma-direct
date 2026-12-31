#pragma once
#include "codec.hpp"
#include "../shared/access.hpp"
#include <opus.h>

namespace luma {
// Deliberately runs before opening the app, its settings or a live session.
// This exercises the executable inside the distribution even on a Mac that
// already has another copy of the app running.
inline int checkInstall() {
    Vault empty(ld_vault_open(nullptr, 0));
    if (!empty || ![NSBundle.mainBundle pathForResource:@"Luma" ofType:@"icns"] || !opus_get_version_string())
        return 1;
    Bytes data;
    Encoder encoder([&](const Bytes& b, unsigned codec, bool key) {
        if (key && codec == LD_AVC)
            data = b;
    });
    constexpr unsigned w = 320, h = 180;
    if (!encoder.prepare({w, h}, config(LD_MAC, 0, 5, LD_AVC, LD_MAP)))
        return 1;
    CVPixelBufferRef buffer = nullptr;
    if (CVPixelBufferCreate(nullptr, w, h, kCVPixelFormatType_32BGRA, nullptr, &buffer) != kCVReturnSuccess)
        return 1;
    if (CVPixelBufferLockBaseAddress(buffer, 0) != kCVReturnSuccess) {
        CVPixelBufferRelease(buffer);
        return 1;
    }
    memset(CVPixelBufferGetBaseAddress(buffer), 0x88, CVPixelBufferGetBytesPerRow(buffer) * h);
    CVPixelBufferUnlockBaseAddress(buffer, 0);
    bool submitted = encoder.submit(buffer, CMTimeMake(0, 60), true, 5000);
    CVPixelBufferRelease(buffer);
    encoder.flush();
    if (!submitted || data.empty())
        return 1;
    LDMedia f{};
    f.data = data.data();
    f.len = data.size();
    f.key = 1;
    f.width = w;
    f.height = h;
    f.codec = LD_AVC;
    bool shown = false;
    Decoder decoder(
        [&](CVPixelBufferRef p) { shown = CVPixelBufferGetWidth(p) == w && CVPixelBufferGetHeight(p) == h; });
    if (!decoder.feed(f) || !shown)
        return 1;
    printf("PASS offline install check, H.264 %ux%u, %s, memory-only vault\n", w, h,
           opus_get_version_string());
    return 0;
}
} // namespace luma
