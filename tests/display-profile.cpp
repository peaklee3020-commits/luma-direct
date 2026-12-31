#include "../native/shared/common.hpp"
#include <cstdio>
using namespace luma;
int main() {
    const unsigned edges[] = {1920, 2560, 3840, 1920, 2560, 3840, 1280};
    const unsigned rates[] = {40, 64, 100, 35, 55, 90, 5};
    for (unsigned platform : {LD_WINDOWS, LD_MAC}) {
        for (unsigned i = 0; i < std::size(edges); ++i) {
            auto request = config(platform, i, 0, 0, 0);
            assert(request.max_edge == edges[i] && request.mbps == rates[i]);
            const auto size = virtualCanvas(request.max_edge);
            bool virtualRequest = edges[i] > 1920;
            assert(size.w == (virtualRequest ? edges[i] : 0));
            assert(size.h == (i == 1 || i == 4 ? 1440 : i == 2 || i == 5 ? 2160 : 0));
            if (size.w) {
                auto fit = fitSize(size.w, size.h, request.max_edge);
                assert(fit.w == size.w && fit.h == size.h);
            }
        }
    }
    for (unsigned edge : {640u, 1280u, 1920u, 2047u, 2048u, 2049u, 2559u, 3000u, 3839u, 4096u, ~0u})
        assert(virtualCanvas(edge).w == 0);
    assert(fitSize(1920, 1080, 2560).w == 1920);
    assert(fitSize(3840, 2160, 2560).h == 1440);
    assert(fitSize(2160, 3840, 2560).w == 1440);
    puts("PASS profile indices, 2K (1440p) and 4K true virtual dimensions, physical screens never enlarged");
}
