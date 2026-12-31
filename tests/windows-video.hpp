// This exercises the playback renderer with system-memory MF samples. Padding is
// deliberately bright so a misplaced UV plane or a wrong row stride is visible.
#include "../native/windows/decode-order.hpp"
#include "../native/shared/motion.hpp"
using namespace luma;
// A low-latency decoder can consume a picture without producing output.
// Its successor must never inherit the skipped picture's key flag or age.
static void decoderOrder() {
    DecoderQueue q;
    VideoReference ref;
    auto t = Clock::now();
    auto specimen = systemSample(64);
    auto post = [&](int n, bool key) {
        assert(q.push(t + std::chrono::milliseconds(n), key, LONGLONG(n) * 100000));
    };
    unsigned requests = 0;
    auto output = [&](int n, bool corrupt, bool skipped, bool key, bool stale) {
        assert(SUCCEEDED(specimen->SetSampleTime(LONGLONG(n) * 100000)));
        assert(SUCCEEDED(specimen->SetUINT32(MFSampleExtension_FrameCorruption, corrupt)));
        auto item = q.take(specimen.Get());
        assert(item && item->key == key && item->skipped == skipped && item->superseded == stale);
        assert(item->received == t + std::chrono::milliseconds(n));
        return ref.accepts(
            item->skipped && !item->key ? nullptr : specimen.Get(), item->key, [&] { ++requests; },
            t + std::chrono::milliseconds(n));
    };
    post(0, true);
    assert(output(0, false, false, true, false));
    post(1, false);
    assert(!output(1, true, false, false, false));
    post(2, true);
    q.supersede();
    post(3, false);
    assert(!output(3, false, true, false, false)); // IDR 2 produced no sample
    post(4, false);
    assert(!output(4, false, false, false, false));
    assert(requests == 1);
    post(5, true);
    assert(output(5, false, false, true, false));
    post(6, false);
    post(7, false);
    assert(!output(7, false, true, false, false));
    post(8, false);
    post(9, true);
    q.supersede();
    assert(output(9, false, true, true, true));
    assert(q.empty());
    post(10, false);
    assert(!q.take(specimen.Get())); // stale output, no matching timestamp
    assert(!q.empty());
    q.clear();
    auto unstamped = systemSample(64);
    post(11, true);
    assert(q.take(unstamped.Get())->key); // one-in/one-out software decoder
    post(12, true);
    post(13, false);
    assert(!q.take(unstamped.Get())); // ambiguous, never guess which was the key
    q.clear();
    // No change on one slow frame, sparse input, or an already superseded picture.
    for (int i = 0; i < 10; ++i)
        post(i * 20, i == 0);
    for (int i = 0; i < 5; ++i) {
        assert(output(i * 20, false, false, !i, false));
        assert(!q.backlogged());
    }
    q.supersede();
    assert(output(100, false, false, false, true) && !q.backlogged());
    q.clear();
    post(0, true);
    post(750, false);
    assert(output(0, false, false, true, false) && !q.backlogged());
    q.clear();
    // Continuous 50 Hz delivery with 12 stale pictures is an extra 240 ms.
    for (int i = 0; i < 12; ++i)
        post(i * 20, !i);
    for (int i = 0; i < 8; ++i) {
        post((i + 12) * 20, false);
        assert(output(i * 20, false, false, !i, false));
        assert(q.backlogged() == (i == 7));
    }
    q.clear();
    assert(!q.backlogged());
    for (int i = 0; i < 14; ++i)
        post(i * 5, !i);
    for (int i = 0; i < 12; ++i) {
        post((i + 14) * 5, false);
        assert(output(i * 5, false, false, !i, false));
        assert(!q.backlogged());
    }
    q.clear();
    std::vector<VARTYPE> tried;
    auto ui4 = [&](const VARIANT& v) {
        tried.push_back(v.vt);
        return v.vt == VT_UI4 && v.ulVal == 1;
    };
    assert(setInteractiveLatency(false, LD_AVC, ui4));
    assert((tried == std::vector<VARTYPE>{VT_UI4}));
    auto boolean = [&](const VARIANT& v) {
        tried.push_back(v.vt);
        return v.vt == VT_BOOL && v.boolVal == VARIANT_TRUE;
    };
    tried.clear();
    assert(setInteractiveLatency(false, LD_AVC, boolean));
    assert((tried == std::vector<VARTYPE>{VT_UI4, VT_BOOL}));
    tried.clear();
    assert(setInteractiveLatency(false, LD_HEVC, boolean));
    assert(setInteractiveLatency(true, LD_AVC, boolean));
    assert((tried == std::vector<VARTYPE>{VT_BOOL, VT_BOOL}));
    puts("PASS low latency parameter types, fallback and sustained old-only video detection");
    for (int i = 0; i < 24; ++i)
        post(i, i == 0);
    assert(!q.push(t, false, 2400000));
    puts("PASS decoder timestamps: missing IDR, missing P, stale RGB baseline and fresh key recovery");
}

static void videoPlanes() {
    decoderOrder();
    // A coded surface may have extra rows, but a DXGI subresource is
    // an array slice only on a single-mip, single-sample NV12 texture.
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = 2048;
    desc.Height = 1088;
    desc.ArraySize = 8;
    desc.MipLevels = 1;
    desc.Format = DXGI_FORMAT_NV12;
    desc.SampleDesc.Count = 1;
    assert(validNV12Texture(desc, 7, {1920, 1080}));
    assert(!validNV12Texture(desc, 8, {1920, 1080}));
    assert(!validNV12Texture(desc, 0, {2050, 1080}));
    assert(!validNV12Texture(desc, 0, {1919, 1080}));
    desc.MipLevels = 2;
    assert(!validNV12Texture(desc, 1, {1920, 1080}));
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 2;
    assert(!validNV12Texture(desc, 0, {1920, 1080}));
    desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_P010;
    assert(!validNV12Texture(desc, 0, {1920, 1080}));

    Device cpu;
    constexpr Size coded{194, 104}, visible{192, 98};
    constexpr unsigned pitch = 256;
    HWND window = CreateWindowW(L"STATIC", L"Private NV12 test", WS_POPUP, 0, 0, visible.w, visible.h,
                                nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    assert(window);
    Renderer renderer(cpu, window);
    auto sample = [&](unsigned stride) {
        Bytes payload(size_t(stride) * coded.h * 3 / 2, 245);
        for (unsigned y = 0; y < coded.h; ++y)
            for (unsigned x = 0; x < coded.w; ++x)
                payload[y * stride + x] = uint8_t(24 + y + x / 3);
        for (unsigned y = 0; y < coded.h / 2; ++y)
            for (unsigned x = 0; x < coded.w; ++x)
                payload[(coded.h + y) * stride + x] = uint8_t(x % 2 ? 167 - y : 84 + y);
        auto s = sampleWithBytes(payload.data(), payload.size());
        assert(s && SUCCEEDED(s->SetUINT32(MF_MT_DEFAULT_STRIDE, stride)));
        return s;
    };
    auto a = sample(coded.w), b = sample(pitch);
    NVPicture packed, aligned;
    assert(renderer.readNV12(a.Get(), coded, visible, packed));
    assert(renderer.readNV12(b.Get(), coded, visible, aligned));
    assert(aligned.data == packed.data);
    assert(aligned.data.at(visible.w * visible.h) == 84);
    HDC dc = CreateCompatibleDC(nullptr);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = visible.w;
    bi.bmiHeader.biHeight = -(LONG)visible.h;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biPlanes = 1;
    void* data = nullptr;
    auto dib = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &data, nullptr, 0);
    assert(dc && dib && data);
    auto previous = SelectObject(dc, dib);
    auto show = [&](IMFSample* s) {
        assert(renderer.show(s, coded, visible));
        assert(renderer.paintTo(dc, visible.w, visible.h));
        GdiFlush();
        auto p = static_cast<const uint8_t*>(data);
        return Bytes(p, p + visible.w * visible.h * 4);
    };
    auto expected = show(a.Get());
    assert(expected == show(b.Get()));
    assert(renderer.showGenerated(packed, visible));
    assert(renderer.paintTo(dc, visible.w, visible.h));
    GdiFlush();
    assert(!memcmp(data, expected.data(), expected.size()));
    assert(!renderer.showGenerated(packed, {visible.w - 2, visible.h}));
    auto truncated = packed;
    truncated.data.pop_back();
    assert(!renderer.showGenerated(truncated, visible));
    assert(renderer.paintTo(dc, visible.w, visible.h));
    GdiFlush();
    assert(!memcmp(data, expected.data(), expected.size()));
    renderer.setCompatibility(true);
    assert(expected == show(b.Get()));
    renderer.setCompatibility(false);
    // A stale (but otherwise valid) pitch used to pass the minimum-length
    // check. This shifted the start of every row and read luma as chroma.
    const auto correct = aligned.data;
    auto rejected = [&](Size spec, unsigned declared) {
        assert(SUCCEEDED(b->SetUINT32(MF_MT_DEFAULT_STRIDE, declared)));
        assert(!renderer.readNV12(b.Get(), spec, visible, aligned));
        assert(aligned.data == correct);
        assert(!renderer.show(b.Get(), spec, visible));
        assert(renderer.paintTo(dc, visible.w, visible.h));
        GdiFlush();
        assert(memcmp(data, expected.data(), expected.size()) == 0);
    };
    rejected(coded, pitch - 16);
    rejected({coded.w, visible.h}, pitch);
    rejected({coded.w, coded.h + 2}, pitch);
    assert(SUCCEEDED(b->SetUINT32(MF_MT_DEFAULT_STRIDE, pitch)));
    assert(expected == show(b.Get()));
    assert(SUCCEEDED(b->SetUINT32(MF_MT_DEFAULT_STRIDE, pitch * 2)));
    assert(!renderer.readNV12(b.Get(), coded, visible, aligned));
    assert(!renderer.show(b.Get(), coded, visible));
    assert(SUCCEEDED(b->SetUINT32(MF_MT_DEFAULT_STRIDE, (UINT32)-pitch)));
    assert(!renderer.readNV12(b.Get(), coded, visible, aligned));
    assert(!renderer.show(b.Get(), coded, visible));
    assert(SUCCEEDED(a->SetUINT32(MFSampleExtension_FrameCorruption, TRUE)));
    VideoReference reference;
    auto t = Clock::now();
    unsigned requests = 0;
    auto accepts = [&](IMFSample* frame, bool key, int ms) {
        return reference.accepts(frame, key, [&] { ++requests; }, t + std::chrono::milliseconds(ms));
    };
    auto clean = sample(coded.w);
    assert(accepts(clean.Get(), true, 0));
    assert(!accepts(a.Get(), false, 16));
    assert(!accepts(clean.Get(), false, 32));
    assert(!accepts(a.Get(), true, 64));
    assert(requests == 1);
    assert(!accepts(clean.Get(), false, 610) && requests == 2);
    assert(accepts(clean.Get(), true, 650));
    assert(accepts(clean.Get(), false, 675));
    assert(!renderer.readNV12(a.Get(), coded, visible, aligned));
    assert(!renderer.show(a.Get(), coded, visible));
    assert(renderer.paintTo(dc, visible.w, visible.h));
    GdiFlush();
    assert(!memcmp(data, expected.data(), expected.size()));
    SelectObject(dc, previous);
    DeleteObject(dib);
    DeleteDC(dc);
    DestroyWindow(window);
    puts("PASS packed/padded NV12 match across software drawing and interpolation; unsafe samples keep last "
         "real frame");
}
