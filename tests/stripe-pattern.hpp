#pragma once
#include "../native/shared/common.hpp"
namespace stripeFixture {
static constexpr luma::Size sizes[] = {{1716, 966},
                                       {1920, 1080},
#ifdef LUMA_TEST_STRIPE_QHD
                                       {2560, 1440},
#endif
                                       {3840, 2160}};
static constexpr unsigned frames = 32;
static unsigned grey(unsigned col, unsigned row, unsigned index) {
    unsigned x = (col + 8 * index) / 64, y = row / 48;
    return 32 + ((x * 7 + y * 3 + (x ^ y) * 5) % 9) * 20;
}
} // namespace stripeFixture
