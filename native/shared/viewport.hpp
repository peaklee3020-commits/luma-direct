#pragma once
#include "common.hpp"
namespace luma {
// The video surface and pointer use the same rectangle. AppKit dimensions
// are in points; Win32 supplies device pixels. Round origins in pixels.
class Viewport {
    double u = .5, v = .5;
    static double origin(double view, unsigned extent, double scale, double anchor) {
        double space = std::round(view * scale) - extent;
        return (space >= 0 ? std::floor(space / 2) : std::round(space * anchor)) / scale;
    }
    static void slide(double& anchor, double pos, double span, double excess, double scale) {
        if (excess <= 0 || span < 4)
            return;
        const double band = std::min(36. / scale, span * .1);
        const double end = span - 1. / scale;
        double reach = pos < band ? pos : end - pos;
        if (reach >= band)
            return;
        double progress = std::clamp(1. - reach / band, 0., 1.);
        if (progress >= .997)
            anchor = pos < band ? 0. : 1.;
        else
            anchor = std::clamp(anchor + (pos < band ? -1. : 1.) * progress * progress *
                                             std::min(.085, 54. / excess),
                                0., 1.);
    }

  public:
    bool nativePixels = false;
    void toggle() {
        nativePixels = !nativePixels;
        u = v = .5;
    }
    Rect bounds(double vw, double vh, unsigned w, unsigned h, double scale = 1) const {
        if (!nativePixels || !w || !h || vw <= 0 || vh <= 0 || !(scale > 0.))
            return letterbox(vw, vh, w, h);
        return {origin(vw, w, scale, u), origin(vh, h, scale, v), w / scale, h / scale};
    }
    bool pan(double x, double y, double vw, double vh, unsigned w, unsigned h, double scale = 1) {
        if (!nativePixels || !w || !h || vw <= 0 || vh <= 0 || !(scale > 0.))
            return false;
        auto before = bounds(vw, vh, w, h, scale);
        slide(u, x, vw, w - vw * scale, scale);
        slide(v, y, vh, h - vh * scale, scale);
        auto after = bounds(vw, vh, w, h, scale);
        return before.x != after.x || before.y != after.y;
    }
};
} // namespace luma
