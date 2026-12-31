#pragma once
// Shared by the generated text page and the two loopback video endpoints.
#ifndef LUMA_TEST_EDGE
#define LUMA_TEST_EDGE 1920
#endif
namespace test_canvas {
constexpr int width = LUMA_TEST_EDGE, height = width * 9 / 16;
static_assert(width == 1920 || width == 2560 || width == 3840);
constexpr int profile = width == 1920 ? 0 : width == 2560 ? 1 : 2;
constexpr int mbps = width == 1920 ? 40 : width == 2560 ? 64 : 100;
} // namespace test_canvas
