#pragma once
#include "gpu.hpp"
#include <wels/codec_api.h>
namespace luma {
struct DecodeSpare;
// Bounded-latency fallback for adapters without a usable hardware H.264
// transform. The rest of the pipeline always deals in NV12 and Annex B.
class SoftwareAVC {
    ISVCEncoder* encoder = nullptr;
    ISVCDecoder* decoder = nullptr;
    unsigned w = 0, h = 0, kbps = 0, fps = 0;
    int64_t frame = 0;
    Bytes planar;
    std::shared_ptr<DecodeSpare> spare;
    Sample encode(const uint8_t*, DWORD, bool, unsigned);
    Sample decode(const uint8_t*, DWORD);

  public:
    bool setup(bool compress, Size, LDConfig);
    Sample process(IMFSample*, bool key, unsigned targetKbps);
    ~SoftwareAVC();
};
} // namespace luma
