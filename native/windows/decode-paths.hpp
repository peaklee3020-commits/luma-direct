#pragma once
#include "../shared/common.hpp"
#include <array>

namespace luma {
struct DecodePath {
    bool hardware, d3d, monitor;
    bool probingCopy() const { return hardware && !d3d && monitor; }
    std::chrono::milliseconds deadline() const {
        // Only the additional high-resolution copy path is a short probe.
        return std::chrono::milliseconds(probingCopy() ? 650 : 2000);
    }
    bool stalled(bool pending, bool ready, Clock::duration sinceOutput) const {
        // A probe can deliver one frame and then never grant another input
        // credit. An empty queue alone does not prove that it is healthy.
        return (pending || (probingCopy() && !ready)) && sinceOutput > deadline();
    }
};

inline auto decoderPaths(Size size, unsigned codec) {
    // A hardware MFT may accept system memory even if attaching a D3D
    // manager fails. Try it before the CPU decoder for 2K and 4K H.264.
    // Preserve the old order for HD and HEVC, including the final fallback.
    const bool probe = codec == LD_AVC && std::max(size.w, size.h) >= 2560;
    return std::array<DecodePath, 4>{
        {{false, true, true}, {true, true, true}, {probe, false, probe}, {!probe, false, false}}};
}
} // namespace luma
