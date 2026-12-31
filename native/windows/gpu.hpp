#pragma once
#include "platform.hpp"
#include "display-layout.hpp"
#include "window-scale.hpp"
#include <d3d11.h>
#include <d3d10.h>
#include <dxgi1_2.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
#include <mferror.h>
#include <mmsystem.h>

namespace luma {
using Tex = ComPtr<ID3D11Texture2D>;
using Sample = ComPtr<IMFSample>;
struct MediaRuntime {
    HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    HRESULT mf = MFStartup(MF_VERSION, MFSTARTUP_LITE);
    MediaRuntime() { timeBeginPeriod(1); }
    ~MediaRuntime() {
        timeEndPeriod(1);
        if (SUCCEEDED(mf))
            MFShutdown();
        if (SUCCEEDED(co))
            CoUninitialize();
    }
    explicit operator bool() const { return SUCCEEDED(co) && SUCCEEDED(mf); }
};
struct Device {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGIOutput1> output;
    ComPtr<IMFDXGIDeviceManager> manager;
    bool init(const displays::Monitor* target = nullptr);
    Tex texture(Size, DXGI_FORMAT, UINT bind, bool staging = false);
};
class Processor {
    ComPtr<ID3D11VideoDevice> video;
    ComPtr<ID3D11VideoContext> context;
    ComPtr<ID3D11VideoProcessorEnumerator> enumerator;
    ComPtr<ID3D11VideoProcessor> processor;
    UINT frameIndex = 0;

  public:
    explicit operator bool() const { return processor.Get() != nullptr; }
    bool setup(Device&, Size input, Size output, bool convertToNV12);
    bool blit(ID3D11Texture2D* source, unsigned slice, Size input, ID3D11Texture2D* dest, Size output);
};
Sample sampleWithBuffer(IMFMediaBuffer*);
Sample sampleWithTexture(ID3D11Texture2D*);
Sample systemSample(size_t len, size_t align = 0);
Sample sampleWithBytes(const uint8_t* data, size_t len);
class Screen {
    Device& gpu;
    displays::Monitor monitor;
    ComPtr<IDXGIOutputDuplication> dup;
    Size source{}, size{};
    Tex bgra, stage, nv12Surface, nv12Readback;
    bool tryFastReadback = true;
    Processor converter;
    bool haveSurface = false;
    bool gdi = false;
    std::vector<uint8_t> bitmap;
    HDC captureDC{};
    HBITMAP captureDib{};
    HGDIOBJ previous{};
    void* captureBits{};
    Sample convertedReadback();
    void drawCursor();
    ComPtr<IMFVideoSampleAllocatorEx> pool;
    int copyDesktop(bool cursor);

  public:
    explicit Screen(Device& d) : gpu(d) {}
    Screen(const Screen&) = delete;
    ~Screen();
    bool usesGdi() const { return gdi; }
    bool init(unsigned edge, const displays::Monitor& target, bool forceGdi = false);
    Size dimensions() const { return size; }
    // 1 new frame, 0 idle, -1 desktop mode changed
    int acquire(unsigned waitMs, bool cursor);
    Sample makeSample(bool hardware);
    bool sendStill(LDSession*, bool update = false);
    bool available() const { return haveSurface || !bitmap.empty(); }
};
// A decoder may successfully return a damaged sample. Ignore it and
// dependent P pictures until the next valid independent frame. Keep the
// decoder open and bound requests while the host refreshes its reference.
class VideoReference {
    bool valid = true;
    Clock::time_point requested{};

  public:
    template <class Request>
    bool accepts(IMFSample* frame, bool key, Request refresh, Clock::time_point now = Clock::now()) {
        if (!frame || MFGetAttributeUINT32(frame, MFSampleExtension_FrameCorruption, 0)) {
            valid = false;
        } else if (key) {
            valid = true;
            requested = {};
        }
        if (!valid &&
            (requested == Clock::time_point{} || now - requested >= std::chrono::milliseconds(500))) {
            requested = now;
            refresh();
        }
        return valid;
    }
};
// GetSubresourceIndex can only be used as ArraySlice when there is one mip.
// Never infer either plane's position from the visible viewport alone.
inline bool validNV12Texture(const D3D11_TEXTURE2D_DESC& d, unsigned slice, Size visible) {
    return visible.w && visible.h && visible.w <= 4096 && visible.h <= 4096 &&
           !((visible.w | visible.h | d.Width | d.Height) & 1) && d.Format == DXGI_FORMAT_NV12 &&
           d.Width >= visible.w && d.Height >= visible.h && d.MipLevels == 1 && d.SampleDesc.Count == 1 &&
           slice < d.ArraySize;
}
struct NVPicture;
class Renderer {
    Device& gpu;
    HWND window;
    ComPtr<IDXGISwapChain1> chain;
    Processor converter;
    Size current{};
    Size canvas{};
    DesktopScale scale;
    Tex retained;
    ID3D11Texture2D* picture() const { return scale.source() ? scale.source() : retained.Get(); }
    bool refreshPending = false;
    LDUpload resident{};
    unsigned uploadBytes = 0;
    Size fitted(Size) const;
    bool configureSurface(Size);
    bool submit(Tex&, const D3D11_BOX* = nullptr);
    bool tried = false;
    bool compatibility = false;
    Tex uploaded, staging, decoderCopy;
    bool process(IMFSample*, Size, Size, NVPicture*);
    bool readSurface(ID3D11Texture2D*, UINT, const D3D11_TEXTURE2D_DESC&, Size, NVPicture*);
    bool blitNV12(ID3D11Texture2D*, Size);
    std::vector<uint32_t> rgb;
    Size cached{};
    bool setup(Size);
    bool presentBGRA(const void*, Size, LDUpload = {});
    bool software(const uint8_t*, int stride, unsigned rows, Size);

  public:
    Renderer(Device& d, HWND w) : gpu(d), window(w) {}
    bool filtered() const { return chain && scale.source() && !cached.w; }
    unsigned textureBytes() const { return uploadBytes; }
    bool setCompatibility(bool on) { return std::exchange(compatibility, on) != on; }
    bool show(IMFSample*, Size coded, Size visible);
    bool showGenerated(const NVPicture&, Size);
    bool readNV12(IMFSample*, Size coded, Size visible, NVPicture&);
    bool showStill(const LDMedia&);
    bool repaint();
    bool requestRefresh();
    bool paintTo(HDC dc, int width, int height);
};
} // namespace luma
