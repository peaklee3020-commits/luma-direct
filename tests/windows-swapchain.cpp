// Some test adapters support DXGI but not hardware video. Supply an actual
// flip chain to Renderer so that the BGRA update and its NV12 fallback can
// be exercised in isolation. No display capture or system input.
#include "../native/windows/gpu.hpp"
#include "windows-video.hpp"
#include "../native/windows/yuv.hpp"
#include <cassert>
#include <cstdio>
#include <cstring>
using namespace luma;
#define SUCCESS(expr)                                                                                        \
    do {                                                                                                     \
        HRESULT hr_ = (expr);                                                                                \
        if (FAILED(hr_)) {                                                                                   \
            printf("%s => %08lx\n", #expr, hr_);                                                             \
            return 3;                                                                                        \
        }                                                                                                    \
    } while (0)
// Deliberately vary luma by x and y, and chroma by pair and row.
// A monochrome screen would hide incorrect UV offsets in padded surfaces.
static void checkPattern(Size visible, unsigned pitch, unsigned rows) {
    assert(visible.w + 16 <= pitch && visible.h < rows);
    const Size coded{visible.w, rows};
    HWND w = CreateWindowW(L"STATIC", L"NV12 rows", WS_POPUP, 0, 0, visible.w, visible.h, nullptr, nullptr,
                           GetModuleHandleW(nullptr), nullptr);
    assert(w);
    Device cpu;
    Renderer r(cpu, w);
    Bytes nv(size_t(pitch) * rows * 3 / 2, 0xf0);
    auto y = nv.data(), uv = y + size_t(pitch) * rows;
    for (unsigned i = 0; i < visible.h; ++i)
        for (unsigned j = 0; j < visible.w; ++j)
            y[i * pitch + j] = uint8_t(16 + (i * 7 + j * 11) % 220);
    for (unsigned i = 0; i < visible.h / 2; ++i)
        for (unsigned j = 0; j < visible.w; ++j)
            uv[i * pitch + j] = uint8_t(48 + (i * 9 + j * 13) % 160);
    auto sample = sampleWithBytes(nv.data(), nv.size());
    assert(sample && SUCCEEDED(sample->SetUINT32(MF_MT_DEFAULT_STRIDE, pitch)));
    NVPicture view;
    assert(r.show(sample.Get(), coded, visible) && r.readNV12(sample.Get(), coded, visible, view));
    const auto valid = r.rgb;
    const auto pixels = size_t(visible.w) * visible.h;
    assert(valid.size() == pixels);
    for (unsigned i = 0; i < visible.h; ++i) {
        assert(!memcmp(view.data.data() + i * visible.w, y + i * pitch, visible.w));
        if (!(i & 1))
            assert(!memcmp(view.data.data() + pixels + i / 2 * visible.w, uv + i / 2 * pitch, visible.w));
        for (unsigned j = 0; j < visible.w; ++j)
            assert(valid[i * visible.w + j] ==
                   color::pixel(y[i * pitch + j], uv + i / 2 * pitch + (j & ~1u)));
    }
    assert(!r.show(sample.Get(), visible, visible));
    assert(!r.readNV12(sample.Get(), visible, visible, view));
    assert(SUCCEEDED(sample->SetUINT32(MF_MT_DEFAULT_STRIDE, pitch - 16)));
    assert(!r.show(sample.Get(), coded, visible) && !r.readNV12(sample.Get(), coded, visible, view));
    assert(r.rgb == valid);
    assert(r.showGenerated(view, visible) && r.rgb == valid);
    assert(DestroyWindow(w));
    printf("PASS %ux%u all %zu pixels, pitch %u coded rows %u, invalid pitch/rows blocked\n", visible.w,
           visible.h, pixels, pitch, rows);
}
// Native Windows adapters can expose DXGI NV12 decoder arrays even when
// the display-only adapter in CI cannot. Use a different luma and chroma
// per slice so a wrong subresource or a visible-height UV offset is caught.
static int checkArray(Device& device, HWND window) {
    UINT support = 0;
    if (FAILED(device.device->CheckFormatSupport(DXGI_FORMAT_NV12, &support)) ||
        !(support & D3D11_FORMAT_SUPPORT_TEXTURE2D)) {
        puts("SKIP DXGI NV12 array: the test adapter supports no NV12 textures");
        return 0;
    }
    constexpr Size visible{638, 358}, coded{640, 368};
    constexpr unsigned width = 768, rows = 384;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = rows;
    desc.ArraySize = 3;
    desc.MipLevels = 1;
    desc.Format = DXGI_FORMAT_NV12;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    Tex array;
    SUCCESS(device.device->CreateTexture2D(&desc, nullptr, &array));
    Bytes payload(width * rows * 3 / 2);
    for (unsigned index = 0; index < desc.ArraySize; ++index) {
        std::fill(payload.begin(), payload.end(), 237);
        for (unsigned y = 0; y < visible.h; ++y) {
            auto line = payload.data() + y * width;
            std::fill_n(line, visible.w, uint8_t(32 + index * 60 + y % 31));
        }
        for (unsigned y = 0; y < visible.h / 2; ++y) {
            auto line = payload.data() + (rows + y) * width;
            std::fill_n(line, visible.w, uint8_t(106 + index * 16 + y % 5));
        }
        device.context->UpdateSubresource(array.Get(), index, nullptr, payload.data(), width,
                                          static_cast<UINT>(payload.size()));
    }
    Renderer r(device, window);
    NVPicture view;
    for (unsigned index : {2u, 0u, 1u, 0u, 2u}) {
        ComPtr<IMFMediaBuffer> buffer;
        SUCCESS(MFCreateDXGISurfaceBuffer(__uuidof(ID3D11Texture2D), array.Get(), index, FALSE, &buffer));
        auto s = sampleWithBuffer(buffer.Get());
        assert(s && r.readNV12(s.Get(), coded, visible, view));
        r.setCompatibility(true);
        assert(r.show(s.Get(), coded, visible));
        assert(r.rgb.size() == size_t(visible.w) * visible.h);
        for (unsigned y = 0; y < visible.h; ++y) {
            const uint8_t luma = 32 + index * 60 + y % 31, uv = 106 + index * 16 + (y / 2) % 5;
            const uint8_t pair[] = {uv, uv};
            auto expected = color::pixel(luma, pair);
            for (unsigned x = 0; x < visible.w; ++x) {
                assert(view.data[y * visible.w + x] == luma);
                assert(view.data[(visible.h + y / 2) * visible.w + x] == uv);
                assert(r.rgb[y * visible.w + x] == expected);
            }
        }
        r.setCompatibility(false);
        assert(r.show(s.Get(), coded, visible));
    }
    puts("PASS DXGI NV12 actual array slices, mapped row pitch and coded height, both display modes");
    return 0;
}
// Read only the synthetic input snapshot. A flip-discard buffer cannot be
// consulted after Present. Each byte must survive reuse of the wire buffer,
// a hidden window, transient patches and a switch to/from padded video.
static unsigned verifyNative(Device& d, Renderer& r, Size v, IMFSample* s, unsigned rows, unsigned round) {
    unsigned checks = 0;
    auto copy = d.texture(v, DXGI_FORMAT_B8G8R8A8_UNORM, 0, true);
    assert(copy);
    auto check = [&](const std::vector<uint32_t>& expected) {
        assert(r.retained && !r.scale.source() && r.chain);
        d.context->CopyResource(copy.Get(), r.retained.Get());
        D3D11_MAPPED_SUBRESOURCE m{};
        assert(SUCCEEDED(d.context->Map(copy.Get(), 0, D3D11_MAP_READ, 0, &m)));
        assert(m.RowPitch >= v.w * 4);
        for (unsigned y = 0; y < v.h; ++y)
            assert(!memcmp(static_cast<const uint8_t*>(m.pData) + size_t(y) * m.RowPitch,
                           expected.data() + size_t(y) * v.w, v.w * 4));
        d.context->Unmap(copy.Get(), 0);
        ++checks;
    };
    LDMedia f{};
    f.width = v.w;
    f.height = v.h;
    f.codec = LD_RGB;
    f.len = size_t(v.w) * v.h * 4;
    std::vector<uint32_t> base(v.w * v.h);
    for (unsigned y = 0; y < v.h; ++y)
        for (unsigned x = 0; x < v.w; ++x)
            base[y * v.w + x] =
                0xff000000 | (((y + round) & 255) << 16) | ((x & 255) << 8) | ((x + y + round * 11) & 255);
    auto send = [&](LDUpload u, unsigned cost, const std::vector<uint32_t>& pixels) {
        f.upload = u;
        auto tmp = pixels;
        f.data = reinterpret_cast<const uint8_t*>(tmp.data());
        assert(r.showStill(f));
        std::fill(tmp.begin(), tmp.end(), 0xff00ff00);
        assert(r.repaint() && r.textureBytes() == cost);
        check(pixels);
    };
    send({0, 51, 0, 0, 0, 0}, f.len, base);
    auto transient = base;
    transient[4 * v.w + 3] ^= 0xffffff;
    send({51, 51, 3, 4, 4, 5}, 4, transient);
    send({51, 51, 0, 0, 0, 0}, 4, base);
    for (unsigned i = 0; i < 12; ++i) {
        const unsigned x = v.w - 1 - ((i + round * 37) % v.w), y = v.h - 1 - ((round * 17) % v.h);
        base[y * v.w + x] ^= 0xff88ff;
        send({51 + i, 52 + i, x, y, x + 1, y + 1}, 4, base);
    }
    assert(r.show(s, {v.w, rows}, v) && r.repaint());
    check(r.rgb);
    send({63, 64, 3, 4, 4, 5}, f.len, base);
    f.codec = LD_PREDICTED;
    send({64, 64, 3, 4, 4, 5}, f.len, transient);
    f.codec = LD_RGB;
    send({64, 65, 0, 0, 0, 0}, f.len, base);
    return checks;
}
static int verify(const Size v, unsigned stride, unsigned rows, bool soak = false) {
    HWND w = CreateWindowW(L"STATIC", L"Luma fixture", WS_POPUP, 0, 0, v.w, v.h, nullptr, nullptr,
                           GetModuleHandleW(nullptr), nullptr);
    assert(w);
    assert(stride > v.w && rows >= v.h && !(rows & 1));
    Device d;
    D3D_FEATURE_LEVEL level{};
    SUCCESS(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                              nullptr, 0, D3D11_SDK_VERSION, &d.device, &level, &d.context));
    printf("D3D11 BGRA device %x (no video decoder)\n", level);
    ComPtr<IDXGIDevice> dev;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> factory;
    SUCCESS(d.device.As(&dev));
    SUCCESS(dev->GetAdapter(&adapter));
    SUCCESS(adapter->GetParent(IID_PPV_ARGS(&factory)));
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = v.w;
    desc.Height = v.h;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    Renderer r(d, w);
    r.current = v;
    r.tried = true;
    SUCCESS(factory->CreateSwapChainForHwnd(d.device.Get(), w, &desc, nullptr, nullptr, &r.chain));
    auto original = r.chain.Get();
    Bytes nv(stride * rows * 3 / 2, 0x80), rgba(v.w * v.h * 4, 0xff);
    for (unsigned i = 0; i < v.h; ++i) {
        memset(nv.data() + stride * i, 32 + i % 180, v.w);
        for (unsigned j = 0; j < v.w; ++j)
            rgba[(v.w * i + j) * 4 + 2] = j % 256;
    }
    auto s = sampleWithBytes(nv.data(), nv.size());
    assert(s);
    SUCCESS(s->SetUINT32(MF_MT_DEFAULT_STRIDE, stride));
    LDMedia f{};
    f.width = v.w;
    f.height = v.h;
    f.data = rgba.data();
    f.len = rgba.size();
    UINT presented = 0;
    for (unsigned i = 0; i < 120; ++i) {
        if (i % 2 == 0) {
            assert(r.showStill(f));
        } else {
            assert(r.show(s.Get(), {v.w, rows}, v));
        }
        assert(r.chain.Get() == original);
        assert(!r.cached.w && !r.cached.h);
        if (i == 57)
            assert(SetWindowPos(w, nullptr, 0, 0, 854, 480, SWP_NOZORDER | SWP_NOACTIVATE));
        if (i == 65) {
            SUCCESS(s->SetUINT32(MFSampleExtension_FrameCorruption, 1));
            assert(!r.show(s.Get(), {v.w, rows}, v));
            SUCCESS(s->SetUINT32(MFSampleExtension_FrameCorruption, 0));
        }
        if (i % 15 == 14) {
            MSG msg{};
            while (PeekMessage(&msg, w, 0, 0, PM_REMOVE))
                DispatchMessage(&msg);
        }
    }
    SUCCESS(r.chain->GetLastPresentCount(&presented));
    assert(presented == 120);
    printf("PASS %ux%u alternating BGRA and padded NV12 on one DXGI flip chain, %u presents, damaged frame "
           "skipped\n",
           v.w, v.h, presented);
    // Reject an inconsistent tag without losing the last good backbuffer.
    SUCCESS(s->SetUINT32(MF_MT_DEFAULT_STRIDE, stride - 16));
    assert(!r.show(s.Get(), {v.w, rows}, v));
    SUCCESS(s->SetUINT32(MF_MT_DEFAULT_STRIDE, stride));
    assert(!r.show(s.Get(), {v.w, v.h}, v));
    SUCCESS(r.chain->GetLastPresentCount(&presented));
    assert(presented == 120);
    // Changing capture resolution must keep the same flip-model HWND chain.
    // The fixture does not expose a video processor, so only BGRA is needed.
    for (auto size : {Size{v.w / 2, v.h / 2}, v, Size{638, 358}, v}) {
        f.width = size.w;
        f.height = size.h;
        f.len = size_t(size.w) * size.h * 4;
        assert(r.showStill(f));
        assert(r.chain.Get() == original);
        DXGI_SWAP_CHAIN_DESC1 now{};
        SUCCESS(r.chain->GetDesc1(&now));
        assert(now.Width == size.w && now.Height == size.h);
    }
    assert(r.show(s.Get(), {v.w, rows}, v));
    assert(r.chain.Get() == original);
    puts("PASS malformed rows skipped, four capture resizes on the same swap chain");
    const auto started = GetTickCount64();
    UINT first = 0;
    SUCCESS(r.chain->GetLastPresentCount(&first));
    unsigned checks = 0, rounds = 0;
    do {
        const auto next = GetTickCount64() + 500;
        checks += verifyNative(d, r, v, s.Get(), rows, rounds++);
        assert(r.chain.Get() == original);
        if (!soak)
            break;
        if (rounds % 60 == 0)
            printf("DXGI soak %u rounds, %u full-frame comparisons\n", rounds, checks);
        auto now = GetTickCount64();
        if (now < next)
            Sleep(DWORD(next - now));
    } while (GetTickCount64() - started < 300000);
    SUCCESS(r.chain->GetLastPresentCount(&presented));
    assert(checks == rounds * 19 && presented - first == checks * 2);
    printf("PASS %ux%u native RGB retained across repaint, 1-pixel updates, prediction and padded NV12"
           " (%u comparisons, %u presents in %llu ms)\n",
           v.w, v.h, checks, presented - first, GetTickCount64() - started);
    r.chain.Reset();
    d.context->Flush();
    if (v.w == 640) {
        if (auto error = checkArray(d, w))
            return error;
    }
    assert(DestroyWindow(w));
    return 0;
}

int main(int argc, char** argv) {
    if (argc > 2 || (argc == 2 && strcmp(argv[1], "--soak"))) {
        fputs("Usage: windows-swapchain.exe [--soak]\n", stderr);
        return 2;
    }
    setbuf(stdout, nullptr);
    MediaRuntime media;
    assert(media);
    videoPlanes();
    checkPattern({1716, 966}, 1792, 976);
    checkPattern({1920, 1080}, 2048, 1088);
    checkPattern({3840, 2160}, 4096, 2176);
    if (auto code = verify({640, 360}, 768, 368))
        return code;
    return verify({1920, 1080}, 2048, 1088, argc == 2);
}
