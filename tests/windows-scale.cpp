// Synthetic CoreText page, a hidden test surface and GPU readback only.
#include "../native/windows/gpu.hpp"
#include <cassert>
#include <cstdio>
#include <fstream>
#include <vector>
using namespace luma;
namespace {
struct Axis {
    int left;
    double delta;
    std::vector<std::pair<unsigned, double>> taps;
};
// Independent scalar Lanczos-3 reference and a bilinear control at the
// same sample centres. The CPU does not pair taps or use a half-float buffer.
std::vector<Axis> positions(unsigned src, unsigned dst) {
    std::vector<Axis> result(dst);
    const auto step = double(src) / dst;
    auto sinc = [](double x) { return std::abs(x) < 1e-10 ? 1. : std::sin(x) / x; };
    for (unsigned i = 0; i < dst; ++i) {
        auto& a = result[i];
        double mid = (i + .5) * step - .5;
        a.left = int(mid);
        a.delta = mid - a.left;
        double sum = 0.;
        for (int p = int(std::ceil(mid - 3 * step)); p <= std::floor(mid + 3 * step); ++p) {
            double d = 3.141592653589793 * (p - mid) / step;
            double k = sinc(d) * sinc(d / 3.);
            a.taps.emplace_back(unsigned(std::clamp(p, 0, int(src) - 1)), k);
            sum += k;
        }
        for (auto& w : a.taps)
            w.second /= sum;
    }
    return result;
}
void checkPixels(Device& gpu, Renderer& renderer, Size src, Size out, const std::vector<uint32_t>& raw) {
    auto surface = gpu.texture(out, DXGI_FORMAT_B8G8R8A8_UNORM, D3D11_BIND_RENDER_TARGET);
    auto data = gpu.texture(out, DXGI_FORMAT_B8G8R8A8_UNORM, 0, true);
    assert(surface && data && renderer.scale.source());
    auto read = [&] {
        assert(renderer.scale.draw(gpu.device.Get(), gpu.context.Get(), surface.Get()));
        gpu.context->CopyResource(data.Get(), surface.Get());
        D3D11_MAPPED_SUBRESOURCE m{};
        assert(SUCCEEDED(gpu.context->Map(data.Get(), 0, D3D11_MAP_READ, 0, &m)));
        assert(m.RowPitch >= out.w * 4);
        return m;
    };
    auto xs = positions(src.w, out.w);
    auto ys = positions(src.h, out.h);
    auto m = read();
    double oldErr = 0, newErr = 0;
    unsigned count = 0;
    for (unsigned y = 1; y + 1 < out.h; y += 3) {
        const auto& b = ys[y];
        auto row = static_cast<const uint8_t*>(m.pData) + y * m.RowPitch;
        for (unsigned x = 1; x + 1 < out.w; x += 3) {
            const auto& a = xs[x];
            assert(row[4 * x + 3] == 255);
            for (int k = 0; k < 3; ++k) {
                auto ch = [&](int px, int py) {
                    return double((raw[size_t(py) * src.w + px] >> (8 * k)) & 255u);
                };
                double ref = 0;
                for (auto [py, wy] : b.taps)
                    for (auto [px, wx] : a.taps)
                        ref += ch(px, py) * wx * wy;
                ref = std::clamp(ref, 0., 255.);
                auto lerp = [&](int py) {
                    return ch(a.left, py) * (1 - a.delta) + ch(a.left + 1, py) * a.delta;
                };
                auto bilinear = lerp(b.left) * (1 - b.delta) + lerp(b.left + 1) * b.delta;
                double actual = row[4 * x + k];
                if (std::abs(ref - 22) < .5 && std::abs(bilinear - 22) < .5)
                    continue;
                oldErr += std::abs(ref - bilinear);
                newErr += std::abs(ref - actual);
                ++count;
            }
        }
    }
    gpu.context->Unmap(data.Get(), 0);
    printf("channels %u bilinear_mae %.3f filter_mae %.3f\n", count, oldErr / count, newErr / count);
    assert(count > 20000 && newErr < oldErr && newErr < .7 * count);
}

// Read both the retained input and the output before a new draw can cover
// stale pixels. The reference draw has no dirty rectangle.
void checkUpdates(Device& gpu, Renderer& renderer, LDMedia frame, Size out, std::vector<uint32_t>& pixels) {
    const Size src{frame.width, frame.height};
    auto original = pixels;
    auto full = gpu.texture(out, DXGI_FORMAT_B8G8R8A8_UNORM, D3D11_BIND_RENDER_TARGET);
    auto read = [&](ID3D11Texture2D* texture, Size size) {
        auto dst = gpu.texture(size, DXGI_FORMAT_B8G8R8A8_UNORM, 0, true);
        assert(texture && dst);
        gpu.context->CopyResource(dst.Get(), texture);
        D3D11_MAPPED_SUBRESOURCE m{};
        assert(SUCCEEDED(gpu.context->Map(dst.Get(), 0, D3D11_MAP_READ, 0, &m)));
        std::vector<uint32_t> result(size_t(size.w) * size.h);
        for (unsigned y = 0; y < size.h; ++y)
            memcpy(result.data() + size_t(y) * size.w, static_cast<const uint8_t*>(m.pData) + y * m.RowPitch,
                   size.w * 4);
        gpu.context->Unmap(dst.Get(), 0);
        return result;
    };
    auto check = [&](LDUpload upload, unsigned expected) {
        frame.upload = upload;
        frame.data = reinterpret_cast<const uint8_t*>(pixels.data());
        assert(renderer.showStill(frame) && renderer.uploadBytes == expected);
        auto& scale = renderer.scale;
        assert(read(scale.source(), src) == pixels);
        auto scaled = read(scale.result.Get(), out);
        assert(scale.draw(gpu.device.Get(), gpu.context.Get(), full.Get()));
        assert(read(full.Get(), out) == scaled);
    };
    const unsigned bytes = src.w * src.h * 4;
    check({0, 71, 0, 0, 0, 0}, bytes);
    pixels[src.w * 9 + 15] ^= 0xffffff;
    check({71, 71, 15, 9, 16, 10}, 4);
    // The next transient update must also erase the previous one.
    pixels = original;
    pixels[src.w * 20 + 99] ^= 0xffffff;
    check({71, 71, 99, 20, 100, 21}, (100 - 15) * (21 - 9) * 4);
    pixels = original;
    check({71, 71, 0, 0, 0, 0}, 4);
    check({71, 71, 0, 0, 0, 0}, 0);
    pixels.back() ^= 0xffffff;
    check({71, 72, src.w - 1, src.h - 1, src.w, src.h}, 4);
    // A display switch, skipped advance or malformed region must not
    // reuse the previous surface.
    pixels = original;
    check({74, 75, 8, 8, 9, 9}, bytes);
    check({75, 75, 0, 0, src.w + 1, 3}, bytes);
    frame.codec = LD_PREDICTED;
    check({75, 75, 0, 0, 1, 1}, bytes);
    frame.codec = LD_RGB;
    check({75, 76, 0, 0, 1, 1}, bytes);
    // A held backbuffer makes ResizeBuffers fail on DXGI. Returning to
    // the old canvas must not reuse the token from the destroyed texture.
    Tex held;
    assert(SUCCEEDED(renderer.chain->GetBuffer(0, IID_PPV_ARGS(&held))));
    assert(renderer.setCompatibility(true));
    bool resized = renderer.repaint();
    assert(!renderer.scale.source() && !renderer.resident.current);
    held.Reset();
    assert(renderer.setCompatibility(false));
    check({76, 77, 0, 0, 1, 1}, bytes);
    printf("resize_held=%s\n", resized ? "allowed" : "rejected");
}
void verify(Device& gpu, Size src, Size out) {
    std::vector<uint32_t> raw(size_t(src.w) * src.h);
    auto path = "target/quality-" + std::to_string(src.w) + "/target/quality-page.bgra";
    std::ifstream file(path, std::ios::binary);
    assert(file.read((char*)raw.data(), raw.size() * 4));
    auto wnd = CreateWindowW(L"STATIC", L"test", WS_POPUP, 0, 0, out.w, out.h, nullptr, nullptr,
                             GetModuleHandleW(nullptr), nullptr);
    assert(wnd);
    {
        Renderer renderer(gpu, wnd);
        LDMedia f{};
        f.codec = LD_RGB;
        f.width = src.w;
        f.height = src.h;
        f.len = raw.size() * 4;
        f.data = (const uint8_t*)raw.data();
        assert(renderer.showStill(f));
        auto* chain = renderer.chain.Get();
        auto check = [&](Size expected) {
            DXGI_SWAP_CHAIN_DESC1 desc{};
            assert(chain && renderer.chain.Get() == chain && SUCCEEDED(chain->GetDesc1(&desc)));
            assert(desc.Width == expected.w && desc.Height == expected.h);
        };
        printf("src %ux%u dst %ux%u FL=%04x ", src.w, src.h, out.w, out.h,
               unsigned(gpu.device->GetFeatureLevel()));
        if (gpu.device->GetFeatureLevel() < D3D_FEATURE_LEVEL_10_0) {
            check(src);
            assert(!renderer.scale.source());
            puts("legacy fallback verified");
        } else {
            check(out);
            checkPixels(gpu, renderer, src, out, raw);
            if (src.w == 3840 && (out.w == 1234 || out.w == 1920))
                checkUpdates(gpu, renderer, f, out, raw);
            f.data = reinterpret_cast<const uint8_t*>(raw.data());
            auto frame = renderer.scale.source();
            assert(renderer.showStill(f) && frame == renderer.scale.source());
            assert(renderer.setCompatibility(true) && renderer.showStill(f) && !renderer.scale.source());
            check(src);
            assert(renderer.setCompatibility(false) && renderer.showStill(f));
            check(out);
            auto resize = [&](Size dst) {
                assert(SetWindowPos(wnd, nullptr, 0, 0, dst.w, dst.h, SWP_NOZORDER | SWP_NOACTIVATE));
                assert(renderer.repaint());
                check(dst);
            };
            resize({out.w - 16, out.h - 9});
            assert(renderer.scale.source());
            resize(src);
            assert(!renderer.scale.source());
            // No new media is available when a static desktop goes from
            // fit to 1:1 and back or toggles compatibility display.
            resize(out);
            assert(renderer.scale.source());
            checkPixels(gpu, renderer, src, out, raw);
            assert(renderer.setCompatibility(true) && renderer.repaint() && !renderer.scale.source());
            check(src);
            assert(renderer.setCompatibility(false) && renderer.repaint() && renderer.scale.source());
            check(out);
            checkPixels(gpu, renderer, src, out, raw);
            resize(src);
            // A newer 1:1 frame supersedes any retained static snapshot.
            raw.front() ^= 0x00ffffff;
            assert(renderer.showStill(f));
            check(src);
            assert(renderer.repaint() && !renderer.requestRefresh());
            assert(SetWindowPos(wnd, nullptr, 0, 0, out.w, out.h, SWP_NOZORDER | SWP_NOACTIVATE));
            assert(renderer.repaint() && renderer.filtered() && !renderer.requestRefresh());
            checkPixels(gpu, renderer, src, out, raw);
            assert(renderer.showStill(f) && renderer.filtered() && !renderer.requestRefresh());
            check(out);
            checkPixels(gpu, renderer, src, out, raw);
        }
    }
    assert(DestroyWindow(wnd));
}
} // namespace
int main() {
    setbuf(stdout, nullptr);
    Device gpu;
    assert(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                       D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
                                       &gpu.device, nullptr, &gpu.context)));
    if (std::getenv("LUMA_REQUIRE_SCALER"))
        assert(gpu.device->GetFeatureLevel() >= D3D_FEATURE_LEVEL_10_0);
    // A 4K desktop fitted to a real client window can be just below 1/3.
    // The high quality path must survive a resize across that boundary.
    verify(gpu, {3840, 2160}, {1234, 694});
    verify(gpu, {3840, 2160}, {1280, 720});
    verify(gpu, {3840, 2160}, {960, 540});
    verify(gpu, {3840, 2160}, {1716, 966});
    verify(gpu, {3840, 2160}, {1920, 1080});
    verify(gpu, {2560, 1440}, {1716, 966});
    verify(gpu, {2560, 1440}, {1920, 1080});
}
