// Media Foundation test without desktop access or input injection.
// The raw test pattern is entirely synthetic. An optional Annex-B fixture
// contains consecutive access units, each prefixed by a little-endian size.
#include "../native/windows/codec.hpp"
#include <cstdio>
#include <fstream>
using namespace luma;
static constexpr luma::Size dims{640, 360};
static constexpr unsigned count = 45;
// Draw to two owned in-memory surfaces and check dark/bright samples.
// No window outside the test participates, even on a real Windows desktop.
static void checkBars(Renderer& player, int w, int h) {
    HDC dc = CreateCompatibleDC(nullptr);
    assert(dc);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    assert(dib && bits);
    auto previous = SelectObject(dc, dib);
    assert(player.paintTo(dc, w, h));
    GdiFlush();
    auto pixel = [&](int i) { return ((uint8_t*)bits)[4 * (w * (h / 2) + i * w / 640)]; };
    auto dark = pixel(65), light = pixel(165);
    printf("In-memory GDI %dx%d dark=%u light=%u\n", w, h, dark, light);
    assert(dark > 35 && dark < 85 && light > 195 && light < 250);
    SelectObject(dc, previous);
    DeleteObject(dib);
    DeleteDC(dc);
}
int main(int argc, char** argv) {
    setbuf(stdout, nullptr);
    MediaRuntime media;
    if (!media) {
        printf("MFStartup failed: %lx\n", media.mf);
        return 2;
    }
    Device gpu;
    bool render = std::getenv("LUMA_TEST_RENDERER") != nullptr;
    HWND window = nullptr;
    if (render) {
        window = CreateWindowW(L"STATIC", L"Luma test surface", WS_POPUP, 0, 0, dims.w, dims.h, nullptr,
                               nullptr, GetModuleHandleW(nullptr), nullptr);
        assert(window);
        printf("D3D adapter: %s\n", gpu.init() ? "available" : "GDI fallback");
    }
    Renderer player(gpu, window);
    auto cfg = config(LD_WINDOWS, 0, 5, LD_AVC, 0);
    std::vector<Bytes> data;
    bool fixture = argc > 1;
    if (fixture) {
        std::ifstream input(argv[1], std::ios::binary);
        uint32_t len = 0;
        while (input.read((char*)&len, 4) && len > 0 && len <= 8 * 1024 * 1024) {
            data.emplace_back(len);
            if (!input.read((char*)data.back().data(), len))
                return 3;
        }
        if (data.empty())
            return 4;
    } else {
        Bitstream stream(LD_AVC);
        Transform enc(true, [&](IMFSample* sample, luma::Size) {
            Bytes b;
            bool key = false;
            if (!stream.access(sample, b, key)) {
                puts("Bad encoder output");
                return false;
            }
            if (data.empty() && !key)
                return false;
            data.push_back(std::move(b));
            return true;
        });
        if (!enc.open(gpu, dims, cfg, LD_AVC, false, false)) {
            puts("No usable H.264 encoder");
            return 5;
        }
        stream.updateHeader(enc.header());
        Bytes nv12(dims.w * dims.h * 3 / 2, 128);
        for (unsigned i = 0; i < count; i++) {
            for (unsigned y = 0; y < dims.h; y++)
                for (unsigned x = 0; x < dims.w; x++)
                    nv12[y * dims.w + x] = uint8_t(((x + 4 * i) / 100 % 2) ? 210 : 64);
            auto sample = sampleWithBytes(nv12.data(), nv12.size());
            if (!enc.feed(sample.Get(), !i, 5000)) {
                printf("feed encoder failed: %u\n", i);
                return 6;
            }
        }
        printf("encoded %zu/%u frames\n", data.size(), count);
        if (data.size() < count - 2)
            return 7;
        std::ofstream file("target/win-h264.bin", std::ios::binary);
        for (auto& packet : data) {
            uint32_t len = (uint32_t)packet.size();
            file.write((char*)&len, 4);
            file.write((char*)packet.data(), len);
        }
    }
    unsigned rendered = 0;
    Transform dec(false, [&](IMFSample* frame, luma::Size coded) {
        ComPtr<IMFMediaBuffer> buf;
        if (FAILED(frame->ConvertToContiguousBuffer(&buf)))
            return false;
        BYTE* p = nullptr;
        DWORD n = 0;
        if (FAILED(buf->Lock(&p, nullptr, &n)))
            return false;
        bool ok = n >= dims.w * dims.h * 3 / 2 && coded.w >= dims.w && coded.h >= dims.h;
        if (!rendered)
            printf("Decoded %u x %u NV12, %lu bytes\n", coded.w, coded.h, n);
        if (ok && !rendered)
            ok = abs(64 - int(p[10])) < 15 && abs(210 - int(p[125])) < 15;
        buf->Unlock();
        if (render)
            ok = ok && player.show(frame, coded, dims);
        ++rendered;
        return ok;
    });
    if (!dec.open(gpu, dims, cfg, LD_AVC, false, false)) {
        puts("No usable H.264 decoder");
        return 8;
    }
    for (auto& bytes : data) {
        auto sample = sampleWithBytes(bytes.data(), bytes.size());
        if (!dec.feed(sample.Get(), &bytes == &data.front(), 0)) {
            printf("decode failed, rendered=%u\n", rendered);
            return 9;
        }
    }
    printf("Decoded %u/%zu frames\n", rendered, data.size());
    if (render && !gpu.device) {
        checkBars(player, 640, 360);
        checkBars(player, 854, 480);
    }
    if (rendered != data.size())
        return 10;
    puts("PASS Windows H.264 software codec test");
}
