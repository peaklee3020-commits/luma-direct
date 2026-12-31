#include "gpu.hpp"
#include "display-win.hpp"
#include "display-color.hpp"
#include "../shared/motion.hpp"

namespace luma {
bool Device::init(const displays::Monitor* target) {
    // Desktop Duplication requires a device on the adapter that owns the
    // selected output. Playback keeps using the primary adapter.
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
        return false;
    ComPtr<IDXGIAdapter1> adapter;
    for (UINT a = 0; !output; ++a) {
        if (FAILED(factory->EnumAdapters1(a, adapter.ReleaseAndGetAddressOf())))
            break;
        ComPtr<IDXGIOutput> candidate;
        for (UINT i = 0; SUCCEEDED(adapter->EnumOutputs(i, candidate.ReleaseAndGetAddressOf())); ++i) {
            DXGI_OUTPUT_DESC desc{};
            if (FAILED(candidate->GetDesc(&desc)) || !desc.AttachedToDesktop)
                continue;
            bool match = target ? displays::sameDevice(target->name, desc.DeviceName) &&
                                      target->handle == reinterpret_cast<uintptr_t>(desc.Monitor) &&
                                      target->area == displays::bounds(desc.DesktopCoordinates)
                                : !desc.DesktopCoordinates.left && !desc.DesktopCoordinates.top;
            if (match && SUCCEEDED(candidate.As(&output)))
                break;
        }
    }
    if (!output)
        adapter.Reset();
    auto driver = adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE;
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
    if (FAILED(D3D11CreateDevice(adapter.Get(), driver, nullptr, flags, nullptr, 0, D3D11_SDK_VERSION,
                                 &device, nullptr, &context))) {
        // An indirect adapter can expose a desktop without a video device.
        // Its pixels must still come from the selected GDI rectangle. The
        // default GPU can then perform conversion and encoding.
        if (!target || !adapter)
            return false;
        output.Reset();
        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, nullptr, 0,
                                     D3D11_SDK_VERSION, device.ReleaseAndGetAddressOf(), nullptr,
                                     context.ReleaseAndGetAddressOf())))
            return false;
    }
    ComPtr<ID3D10Multithread> multithread;
    if (SUCCEEDED(device.As(&multithread)))
        multithread->SetMultithreadProtected(TRUE);
    UINT token = 0;
    if (SUCCEEDED(MFCreateDXGIDeviceManager(&token, &manager)) &&
        FAILED(manager->ResetDevice(device.Get(), token)))
        manager.Reset();
    return true;
}
Tex Device::texture(Size size, DXGI_FORMAT format, UINT bind, bool cpu) {
    Tex tex;
    if (!device)
        return tex;
    D3D11_TEXTURE2D_DESC d{};
    d.Width = size.w;
    d.Height = size.h;
    d.Format = format;
    d.MipLevels = 1;
    d.ArraySize = 1;
    d.SampleDesc.Count = 1;
    d.Usage = cpu ? D3D11_USAGE_STAGING : D3D11_USAGE_DEFAULT;
    d.BindFlags = bind;
    d.CPUAccessFlags = cpu ? D3D11_CPU_ACCESS_READ : 0;
    if (format == DXGI_FORMAT_B8G8R8A8_UNORM && (bind & D3D11_BIND_RENDER_TARGET))
        d.MiscFlags = D3D11_RESOURCE_MISC_GDI_COMPATIBLE;
    if (FAILED(device->CreateTexture2D(&d, nullptr, &tex)) && d.MiscFlags) {
        d.MiscFlags = 0;
        device->CreateTexture2D(&d, nullptr, &tex);
    }
    return tex;
}
bool Processor::setup(Device& d, Size in, Size out, bool nv12) {
    *this = Processor{};
    if (!d.device || FAILED(d.device.As(&video)) || FAILED(d.context.As(&context)))
        return false;
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC desc{};
    desc.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    desc.InputFrameRate = desc.OutputFrameRate = {60, 1};
    desc.InputWidth = in.w;
    desc.InputHeight = in.h;
    desc.OutputWidth = out.w;
    desc.OutputHeight = out.h;
    desc.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
    if (FAILED(video->CreateVideoProcessorEnumerator(&desc, &enumerator)) ||
        FAILED(video->CreateVideoProcessor(enumerator.Get(), 0, &processor)))
        return false;
    context->VideoProcessorSetStreamFrameFormat(processor.Get(), 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
    context->VideoProcessorSetStreamAutoProcessingMode(processor.Get(), 0, FALSE);
    D3D11_VIDEO_PROCESSOR_COLOR_SPACE rgb{}, yuv{};
    yuv.YCbCr_Matrix = 1; // BT.709, studio range
    yuv.Nominal_Range = 1;
    rgb.Nominal_Range = 2;
    context->VideoProcessorSetStreamColorSpace(processor.Get(), 0, nv12 ? &rgb : &yuv);
    context->VideoProcessorSetOutputColorSpace(processor.Get(), nv12 ? &yuv : &rgb);
    return true;
}
bool Processor::blit(ID3D11Texture2D* src, unsigned slice, Size in, ID3D11Texture2D* dst, Size out) {
    if (!processor || !src || !dst)
        return false;
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC iv{};
    iv.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    iv.Texture2D.ArraySlice = slice;
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ov{};
    ov.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    ComPtr<ID3D11VideoProcessorInputView> input;
    ComPtr<ID3D11VideoProcessorOutputView> output;
    if (FAILED(video->CreateVideoProcessorInputView(src, enumerator.Get(), &iv, &input)) ||
        FAILED(video->CreateVideoProcessorOutputView(dst, enumerator.Get(), &ov, &output)))
        return false;
    RECT from{0, 0, (LONG)in.w, (LONG)in.h}, to{0, 0, (LONG)out.w, (LONG)out.h};
    context->VideoProcessorSetStreamSourceRect(processor.Get(), 0, TRUE, &from);
    context->VideoProcessorSetStreamDestRect(processor.Get(), 0, TRUE, &to);
    context->VideoProcessorSetOutputTargetRect(processor.Get(), TRUE, &to);
    D3D11_VIDEO_PROCESSOR_STREAM stream{};
    stream.Enable = TRUE;
    stream.pInputSurface = input.Get();
    // Progressive one-in/one-out. OutputIndex selects the first output for
    // this input, while the input and absolute output frame numbers advance.
    stream.InputFrameOrField = frameIndex;
    if (FAILED(context->VideoProcessorBlt(processor.Get(), output.Get(), frameIndex, 1, &stream)))
        return false;
    ++frameIndex;
    return true;
}

Sample sampleWithBuffer(IMFMediaBuffer* b) {
    Sample sample;
    if (!b || FAILED(MFCreateSample(&sample)) || FAILED(sample->AddBuffer(b)))
        return {};
    return sample;
}
Sample sampleWithTexture(ID3D11Texture2D* tex) {
    ComPtr<IMFMediaBuffer> b;
    if (!tex || FAILED(MFCreateDXGISurfaceBuffer(__uuidof(ID3D11Texture2D), tex, 0, FALSE, &b)))
        return {};
    return sampleWithBuffer(b.Get());
}
Sample systemSample(size_t len, size_t align) {
    ComPtr<IMFMediaBuffer> b;
    if (!len || len > 64 * 1024 * 1024)
        return {};
    HRESULT hr = align > 1 ? MFCreateAlignedMemoryBuffer((DWORD)len, (DWORD)align - 1, &b)
                           : MFCreateMemoryBuffer((DWORD)len, &b);
    if (FAILED(hr))
        return {};
    return sampleWithBuffer(b.Get());
}
Sample sampleWithBytes(const uint8_t* data, size_t len) {
    auto s = systemSample(len);
    ComPtr<IMFMediaBuffer> b;
    BYTE* dst = nullptr;
    if (!s || FAILED(s->GetBufferByIndex(0, &b)) || FAILED(b->Lock(&dst, nullptr, nullptr)))
        return {};
    memcpy(dst, data, len);
    b->Unlock();
    b->SetCurrentLength((DWORD)len);
    return s;
}
static Tex surface(IMFMediaBuffer* b, UINT* slice) {
    ComPtr<IMFDXGIBuffer> dx;
    Tex tex;
    if (b && SUCCEEDED(b->QueryInterface(IID_PPV_ARGS(&dx))) &&
        SUCCEEDED(dx->GetResource(IID_PPV_ARGS(&tex))) && FAILED(dx->GetSubresourceIndex(slice)))
        *slice = UINT_MAX;
    return tex;
}
bool Screen::init(unsigned edge, const displays::Monitor& target, bool forceGdi) {
    monitor = target;
    if (!displays::attached(monitor))
        return false;
    source = {unsigned(monitor.area.width()), unsigned(monitor.area.height())};
    if (source.w < 16 || source.h < 16 || source.w > 16384 || source.h > 16384)
        return false;
    size = fitSize(source.w, source.h, edge);
    if (!forceGdi && gpu.output && gpu.device &&
        SUCCEEDED(gpu.output->DuplicateOutput(gpu.device.Get(), &dup))) {
        DXGI_OUTDUPL_DESC desc{};
        dup->GetDesc(&desc);
        if (desc.Rotation == DXGI_MODE_ROTATION_IDENTITY && desc.ModeDesc.Width == source.w &&
            desc.ModeDesc.Height == source.h) {
            bgra = gpu.texture(source, DXGI_FORMAT_B8G8R8A8_UNORM, D3D11_BIND_RENDER_TARGET);
            if (bgra) {
                converter.setup(gpu, source, size, true);
                if (gpu.manager) {
                    ComPtr<IMFAttributes> attrs;
                    ComPtr<IMFMediaType> type;
                    if (SUCCEEDED(MFCreateVideoSampleAllocatorEx(IID_PPV_ARGS(&pool))) &&
                        SUCCEEDED(pool->SetDirectXManager(gpu.manager.Get())) &&
                        SUCCEEDED(MFCreateAttributes(&attrs, 1)) && SUCCEEDED(MFCreateMediaType(&type))) {
                        attrs->SetUINT32(MF_SA_D3D11_BINDFLAGS, D3D11_BIND_RENDER_TARGET);
                        type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
                        type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
                        MFSetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, size.w, size.h);
                        type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
                        if (FAILED(pool->InitializeSampleAllocatorEx(2, 8, attrs.Get(), type.Get())))
                            pool.Reset();
                    } else
                        pool.Reset();
                }
                return true;
            }
        }
    }
    // Rotated DXGI surfaces contain unrotated pixels. GDI supplies the
    // desktop orientation directly and also supports indirect displays.
    dup.Reset();
    gdi = true;
    return true;
}
static void cursorOn(HDC dc, displays::Bounds area) {
    CURSORINFO cursor{};
    cursor.cbSize = sizeof(cursor);
    if (!GetCursorInfo(&cursor) || !(cursor.flags & CURSOR_SHOWING) || !cursor.hCursor ||
        !area.contains(cursor.ptScreenPos.x, cursor.ptScreenPos.y))
        return;
    ICONINFO icon{};
    if (!GetIconInfo(cursor.hCursor, &icon))
        return;
    DrawIconEx(dc, cursor.ptScreenPos.x - area.left - (int)icon.xHotspot,
               cursor.ptScreenPos.y - area.top - (int)icon.yHotspot, cursor.hCursor, 0, 0, 0, nullptr,
               DI_NORMAL);
    if (icon.hbmMask)
        DeleteObject(icon.hbmMask);
    if (icon.hbmColor)
        DeleteObject(icon.hbmColor);
}
void Screen::drawCursor() {
    ComPtr<IDXGISurface1> surf;
    HDC dc{};
    if (bgra && SUCCEEDED(bgra.As(&surf)) && SUCCEEDED(surf->GetDC(FALSE, &dc))) {
        cursorOn(dc, monitor.area);
        surf->ReleaseDC(nullptr);
    }
}
Screen::~Screen() {
    if (captureDC && previous)
        SelectObject(captureDC, previous);
    if (captureDib)
        DeleteObject(captureDib);
    if (captureDC)
        DeleteDC(captureDC);
}
// Reuse the DIB for the lifetime of this capture. Suppress duplicate GDI
// frames so a static desktop does not keep the software encoder busy.
int Screen::copyDesktop(bool cursor) {
    if (!displays::attached(monitor))
        return -1;
    HDC dc = GetDC(nullptr);
    if (!dc)
        return -1;
    if (!captureDC) {
        captureDC = CreateCompatibleDC(dc);
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = (LONG)source.w;
        info.bmiHeader.biHeight = -(LONG)source.h;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        captureDib = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &captureBits, nullptr, 0);
        if (captureDC && captureDib)
            previous = SelectObject(captureDC, captureDib);
    }
    bool ok = previous && captureBits &&
              BitBlt(captureDC, 0, 0, source.w, source.h, dc, monitor.area.left, monitor.area.top,
                     SRCCOPY | CAPTUREBLT);
    ReleaseDC(nullptr, dc);
    if (!ok)
        return -1;
    if (cursor)
        cursorOn(captureDC, monitor.area);
    GdiFlush();
    // A hotplug can remap the same coordinates to another monitor while
    // BitBlt is in flight. Never submit such a buffer.
    if (!displays::attached(monitor))
        return -1;
    const size_t len = size_t(source.w) * source.h * 4;
    if (bitmap.size() == len && !memcmp(bitmap.data(), captureBits, len))
        return 0;
    const auto bytes = static_cast<const uint8_t*>(captureBits);
    bitmap.assign(bytes, bytes + len);
    return 1;
}
int Screen::acquire(unsigned waitMs, bool cursor) {
    if (gdi)
        return copyDesktop(cursor);
    if (!displays::attached(monitor))
        return -1;
    DXGI_OUTDUPL_FRAME_INFO info{};
    ComPtr<IDXGIResource> resource;
    auto hr = dup->AcquireNextFrame(waitMs, &info, &resource);
    if (hr == DXGI_ERROR_WAIT_TIMEOUT)
        return 0;
    if (FAILED(hr))
        return -1;
    int result = 0;
    if (!haveSurface || info.LastPresentTime.QuadPart || (cursor && info.LastMouseUpdateTime.QuadPart)) {
        Tex frame;
        if (SUCCEEDED(resource.As(&frame))) {
            D3D11_TEXTURE2D_DESC desc{};
            frame->GetDesc(&desc);
            if (desc.Width != source.w || desc.Height != source.h ||
                desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM || !displays::attached(monitor)) {
                dup->ReleaseFrame();
                return -1;
            }
            gpu.context->CopyResource(bgra.Get(), frame.Get());
            if (cursor && info.PointerPosition.Visible)
                drawCursor();
            result = 1;
            haveSurface = true;
        }
    }
    dup->ReleaseFrame();
    return result;
}

// BT.709 studio range. This compatibility path handles old iGPUs, RDP and
// drives without a usable D3D11-aware encoder.
static Sample nv12(const uint8_t* src, unsigned stride, Size in, Size out) {
    unsigned len = out.w * out.h * 3 / 2;
    auto sample = systemSample(len);
    ComPtr<IMFMediaBuffer> buf;
    BYTE* y = nullptr;
    if (!sample || FAILED(sample->GetBufferByIndex(0, &buf)) || FAILED(buf->Lock(&y, nullptr, nullptr)))
        return {};
    BYTE* uv = y + out.w * out.h;
    for (unsigned row = 0; row < out.h; row += 2) {
        unsigned y0 = row * in.h / out.h, y1 = (row + 1) * in.h / out.h;
        for (unsigned col = 0; col < out.w; col += 2) {
            unsigned x0 = in.w == out.w ? col : col * in.w / out.w,
                     x1 = in.w == out.w ? col + 1 : (col + 1) * in.w / out.w;
            int r = 0, g = 0, b = 0;
            auto one = [&](unsigned x, unsigned j, unsigned index) {
                auto p = src + j * stride + x * 4;
                y[index] = BYTE(((47 * p[2] + 157 * p[1] + 16 * p[0] + 128) >> 8) + 16);
                r += p[2];
                g += p[1];
                b += p[0];
            };
            unsigned i = row * out.w + col;
            one(x0, y0, i);
            one(x1, y0, i + 1);
            one(x0, y1, i + out.w);
            one(x1, y1, i + out.w + 1);
            unsigned p = (row / 2) * out.w + col;
            uv[p] = BYTE(((-26 * r - 87 * g + 113 * b + 512) >> 10) + 128);
            uv[p + 1] = BYTE(((112 * r - 102 * g - 10 * b + 512) >> 10) + 128);
        }
    }
    buf->Unlock();
    buf->SetCurrentLength(len);
    return sample;
}
// When only a CPU encoder is available, still do scale and BGRA -> NV12
// on the GPU. Read back 1.5 bytes per output pixel instead of 4 per source.
Sample Screen::convertedReadback() {
    if (!nv12Surface)
        nv12Surface = gpu.texture(size, DXGI_FORMAT_NV12, D3D11_BIND_RENDER_TARGET);
    if (!nv12Readback)
        nv12Readback = gpu.texture(size, DXGI_FORMAT_NV12, 0, true);
    if (!nv12Surface || !nv12Readback || !converter.blit(bgra.Get(), 0, source, nv12Surface.Get(), size))
        return {};
    gpu.context->CopyResource(nv12Readback.Get(), nv12Surface.Get());
    auto len = size.w * size.h * 3 / 2;
    auto sample = systemSample(len);
    ComPtr<IMFMediaBuffer> b;
    if (!sample || FAILED(sample->GetBufferByIndex(0, &b)))
        return {};
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(gpu.context->Map(nv12Readback.Get(), 0, D3D11_MAP_READ, 0, &m)))
        return {};
    BYTE* p = nullptr;
    if (m.RowPitch >= size.w && SUCCEEDED(b->Lock(&p, nullptr, nullptr))) {
        for (unsigned i = 0; i < size.h * 3 / 2; ++i)
            memcpy(p + size.w * i, (BYTE*)m.pData + m.RowPitch * i, size.w);
        b->Unlock();
        b->SetCurrentLength(len);
    }
    gpu.context->Unmap(nv12Readback.Get(), 0);
    return p ? sample : Sample{};
}
Sample Screen::makeSample(bool hardware) {
    if (gdi) {
        if (bitmap.empty())
            return {};
        if (!hardware)
            return nv12(bitmap.data(), source.w * 4, source, size);
        if (!bgra) {
            bgra = gpu.texture(source, DXGI_FORMAT_B8G8R8A8_UNORM, D3D11_BIND_RENDER_TARGET);
            if (!bgra || !converter.setup(gpu, source, size, true))
                return {};
        }
        gpu.context->UpdateSubresource(bgra.Get(), 0, nullptr, bitmap.data(), source.w * 4, 0);
    }
    if (hardware) {
        Sample sample;
        if (pool)
            pool->AllocateSample(&sample);
        if (!sample) {
            auto tex = gpu.texture(size, DXGI_FORMAT_NV12, D3D11_BIND_RENDER_TARGET);
            sample = sampleWithTexture(tex.Get());
        }
        ComPtr<IMFMediaBuffer> b;
        UINT slice = 0;
        if (!sample || FAILED(sample->GetBufferByIndex(0, &b)))
            return {};
        auto tex = surface(b.Get(), &slice);
        if (!tex || slice || !converter.blit(bgra.Get(), 0, source, tex.Get(), size))
            return {};
        b->SetCurrentLength(size.w * size.h * 3 / 2);
        return sample;
    }
    if (tryFastReadback) {
        auto converted = convertedReadback();
        if (converted)
            return converted;
        tryFastReadback = false;
        nv12Surface.Reset();
        nv12Readback.Reset();
    }
    if (!stage)
        stage = gpu.texture(source, DXGI_FORMAT_B8G8R8A8_UNORM, 0, true);
    if (!stage)
        return {};
    gpu.context->CopyResource(stage.Get(), bgra.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(gpu.context->Map(stage.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
        return {};
    auto s = nv12((BYTE*)mapped.pData, mapped.RowPitch, source, size);
    gpu.context->Unmap(stage.Get(), 0);
    return s;
}

bool Renderer::setup(Size size) {
    resident = {};
    retained.Reset();
    refreshPending = false;
    scale.release();
    canvas = size;
    current = size;
    cached = {};
    tried = true;
    uploaded.Reset();
    decoderCopy.Reset();
    staging.Reset();
    if (!gpu.device || !gpu.context)
        return false;
    // BGRA and software-converted samples can use DXGI even on adapters
    // without a video processor. All backbuffer views are scoped to a blit.
    converter.setup(gpu, size, size, false);
    if (chain) {
        if (SUCCEEDED(chain->ResizeBuffers(0, size.w, size.h, DXGI_FORMAT_UNKNOWN, 0)))
            return true;
        // A replacement flip chain cannot coexist with its predecessor on
        // the same HWND. Drain deferred destruction only on this rare path.
        chain.Reset();
        gpu.context->Flush();
    }
    ComPtr<IDXGIDevice> device;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> factory;
    if (FAILED(gpu.device.As(&device)) || FAILED(device->GetAdapter(&adapter)) ||
        FAILED(adapter->GetParent(IID_PPV_ARGS(&factory))))
        return false;
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = size.w;
    desc.Height = size.h;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    if (FAILED(factory->CreateSwapChainForHwnd(gpu.device.Get(), window, &desc, nullptr, nullptr, &chain)))
        return false;
    factory->MakeWindowAssociation(window, DXGI_MWA_NO_ALT_ENTER);
    ComPtr<IDXGIDevice1> dx;
    if (SUCCEEDED(device.As(&dx)))
        dx->SetMaximumFrameLatency(1);
    return true;
}
// Decoder output may describe coded rows larger than the viewport and
// row padding independent of the visible width. Both rendering and motion
// estimation must use exactly the same beginning of the chroma plane.
static bool validPicture(Size coded, Size visible) {
    return visible.w && visible.h && !((visible.w | visible.h | coded.w | coded.h) & 1) &&
           visible.w <= 4096 && visible.h <= 4096 && coded.w >= visible.w && coded.h >= visible.h &&
           coded.w <= 4160 && coded.h <= 4160;
}
static Size flatNV12(IMFSample* sample, Size coded, Size visible, DWORD length) {
    UINT32 pitch = 0;
    if (SUCCEEDED(sample->GetUINT32(MF_MT_DEFAULT_STRIDE, &pitch))) {
        // NV12 is top-down. Reject malformed or negative strides before
        // multiplying them or indexing into an untrusted sample.
        if (pitch < coded.w || pitch > 65536 || (pitch & 1))
            return {};
        coded.w = pitch;
    } else if (length == size_t(visible.w) * visible.h * 3 / 2) {
        // IMF2DBuffer::Lock may expose only the packed visible area.
        coded = visible;
    }
    // A stale stride or row count can fit inside the sample while putting
    // every scanline and the UV plane at the wrong address. Current length
    // (not capacity) must account for exactly one complete NV12 image.
    if (length != size_t(coded.w) * coded.h * 3 / 2)
        return {};
    return coded;
}
// A flip-model HWND must not mix GDI and swap-chain presents. Use one
// backbuffer for converted NV12 and exact BGRA. Only switch to GDI after
// abandoning the failing chain, even if a hardware decoder falls back.
Size Renderer::fitted(Size size) const {
    RECT r{};
    if (!compatibility && std::max(size.w, size.h) >= 2560 && GetClientRect(window, &r) && r.right > 0 &&
        r.bottom > 0) {
        Size view{unsigned(r.right), unsigned(r.bottom)};
        // The child HWND is the fitted video rectangle, excluding the bars.
        // Preserve native pixels for 1:1, upscaling and near-native views.
        if (view.w <= size.w * 92 / 100 && view.h <= size.h * 92 / 100 &&
            std::abs(double(view.w) * size.h / (double(view.h) * size.w) - 1.) < .02)
            return view;
    }
    return size;
}
bool Renderer::configureSurface(Size size) {
    if (!chain || size.w != current.w || size.h != current.h)
        return false;
    if (!canvas.w)
        canvas = size;
    Size desired = fitted(size);
    auto resize = [&](Size next) {
        if (next.w == canvas.w && next.h == canvas.h)
            return true;
        if (FAILED(chain->ResizeBuffers(0, next.w, next.h, DXGI_FORMAT_UNKNOWN, 0)))
            return false;
        resident = {};
        canvas = next;
        return true;
    };
    if (desired.w != size.w && scale.prepare(gpu.device.Get(), size, desired) && resize(desired)) {
        retained.Reset();
        return true;
    }
    // Never upload CPU bytes or run video processing directly against a
    // rotating flip-discard buffer. Keep a single complete BGRA picture
    // for either producer, including native-size and compatibility display.
    if (scale.source() || !retained)
        resident = {};
    scale.release();
    if (!resize(size))
        return false;
    if (!retained) {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = size.w;
        desc.Height = size.h;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET;
        if (FAILED(gpu.device->CreateTexture2D(&desc, nullptr, &retained)))
            return false;
    }
    return true;
}
bool Renderer::submit(Tex& back, const D3D11_BOX* dirty) {
    if (scale.source() && !scale.draw(gpu.device.Get(), gpu.context.Get(), back.Get(), dirty)) {
        // Keep the last complete input while restoring the plain DXGI path.
        retained = scale.source();
        back.Reset();
        scale.disable();
        if (!configureSurface(current) || FAILED(chain->GetBuffer(0, IID_PPV_ARGS(&back))))
            return false;
    }
    if (!scale.source())
        gpu.context->CopyResource(back.Get(), retained.Get());
    if (FAILED(chain->Present(0, 0)))
        return false;
    refreshPending = false;
    cached = {};
    return true;
}
namespace {
bool validUpload(const LDUpload& u, Size size) {
    return u.current && ((!u.left && !u.right && !u.top && !u.bottom) ||
                         (u.left < u.right && u.top < u.bottom && u.right <= size.w && u.bottom <= size.h));
}
D3D11_BOX dirtyRegion(const LDUpload& prior, const LDUpload& next) {
    D3D11_BOX b{next.left, next.top, 0, next.right, next.bottom, 1};
    // A non-advancing update (e.g. caret) describes its full difference
    // from the reference. Restore any transient pixels of the last update.
    if (prior.base == prior.current && prior.right) {
        if (!b.right)
            return {prior.left, prior.top, 0, prior.right, prior.bottom, 1};
        b.left = std::min(b.left, prior.left);
        b.top = std::min(b.top, prior.top);
        b.right = std::max(b.right, prior.right);
        b.bottom = std::max(b.bottom, prior.bottom);
    }
    return b;
}
} // namespace
bool Renderer::presentBGRA(const void* data, Size size, LDUpload next) {
    uploadBytes = 0;
    if (!chain)
        return false;
    Tex back;
    if (configureSurface(size) && SUCCEEDED(chain->GetBuffer(0, IID_PPV_ARGS(&back)))) {
        if (!validUpload(next, size))
            next = {};
        // Only a retained source with exactly the decoder's local snapshot
        // can accept patches. Coalesced advances, video, predictions, GDI,
        // resizes and decoder resets take the complete frame instead.
        bool partial = next.base && resident.current == next.base;
        D3D11_BOX box{};
        if (partial) {
            box = dirtyRegion(resident, next);
            if (box.right) {
                auto bytes = static_cast<const uint8_t*>(data) + 4 * (box.top * size.w + box.left);
                gpu.context->UpdateSubresource(picture(), 0, &box, bytes, size.w * 4, 0);
                uploadBytes = (box.right - box.left) * (box.bottom - box.top) * 4;
            }
        } else {
            uploadBytes = size.w * size.h * 4;
            gpu.context->UpdateSubresource(picture(), 0, nullptr, data, size.w * 4, uploadBytes);
        }
        if (submit(back, partial ? &box : nullptr)) {
            resident = next;
            return true;
        }
    }
    resident = {};
    back.Reset();
    retained.Reset();
    scale.release();
    chain.Reset();
    uploaded.Reset();
    decoderCopy.Reset();
    gpu.context->Flush();
    return false;
}
bool Renderer::software(const uint8_t* p, int stride, unsigned rows, Size size) {
    if (!p || (size.w | size.h) & 1 || !size.w || !size.h || stride < int(size.w) || rows < size.h)
        return false;
    auto uv = p + size_t(rows) * stride;
    rgb.resize(size.w * size.h);
    color::convertDisplay(p, uv, stride, rgb.data(), size);
    if (presentBGRA(rgb.data(), size))
        return true;
    cached = size;
    return repaint();
}
bool Renderer::requestRefresh() {
    // If the last picture was lost during a failed resize, request just
    // one replacement even if no new frames arrive on a static desktop.
    if (!chain || cached.w || retained || scale.source() || refreshPending)
        return false;
    Size view = fitted(current);
    refreshPending = view.w != current.w && scale.supports(gpu.device.Get(), current, view);
    return refreshPending;
}
bool Renderer::repaint() {
    if (chain && (scale.source() || retained) && !cached.w) {
        // Keep the last complete source through a static fit -> 1:1 -> fit
        // round trip. Never pin a swap-chain buffer across ResizeBuffers.
        Tex latest = picture(), back;
        if (!configureSurface(current) || FAILED(chain->GetBuffer(0, IID_PPV_ARGS(&back))))
            return false;
        auto* target = picture();
        if (target != latest.Get()) {
            resident = {};
            gpu.context->CopyResource(target, latest.Get());
        }
        return submit(back);
    }
    if (!cached.w || !cached.h)
        return false;
    RECT rect{};
    GetClientRect(window, &rect);
    HDC dc = GetDC(window);
    if (!dc)
        return false;
    auto ok = paintTo(dc, rect.right, rect.bottom);
    ReleaseDC(window, dc);
    return ok;
}
bool Renderer::paintTo(HDC dc, int width, int height) {
    auto size = cached;
    if (!size.w || !size.h || rgb.size() != size_t(size.w) * size.h)
        return false;
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = size.w;
    bi.bmiHeader.biHeight = -(LONG)size.h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    const int saved = SaveDC(dc);
    if (saved && (unsigned(width) != size.w || unsigned(height) != size.h)) {
        SetStretchBltMode(dc, HALFTONE);
        SetBrushOrgEx(dc, 0, 0, nullptr);
    }
    int n = StretchDIBits(dc, 0, 0, width, height, 0, 0, size.w, size.h, rgb.data(), &bi, DIB_RGB_COLORS,
                          SRCCOPY);
    if (saved)
        RestoreDC(dc, saved);
    return n != int(GDI_ERROR) && n != 0;
}
// Ordinary decoded samples, interpolator reads and the compatibility path
// share one layout check. DXGI surfaces are never interpreted as flat memory.
static bool sizedTexture(Device& gpu, Tex& texture, const D3D11_TEXTURE2D_DESC& d, bool staging) {
    if (texture) {
        D3D11_TEXTURE2D_DESC last{};
        texture->GetDesc(&last);
        if (last.Width != d.Width || last.Height != d.Height)
            texture.Reset();
    }
    if (!texture)
        texture = gpu.texture({d.Width, d.Height}, DXGI_FORMAT_NV12, 0, staging);
    return texture.Get() != nullptr;
}
bool Renderer::blitNV12(ID3D11Texture2D* src, Size size) {
    resident = {};
    Tex back;
    if (!configureSurface(size) || FAILED(chain->GetBuffer(0, IID_PPV_ARGS(&back))) ||
        !converter.blit(src, 0, size, picture(), size))
        return false;
    return submit(back);
}
bool Renderer::readSurface(ID3D11Texture2D* tex, UINT slice, const D3D11_TEXTURE2D_DESC& d, Size visible,
                           NVPicture* image) {
    if (!sizedTexture(gpu, staging, d, true))
        return false;
    gpu.context->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, tex, slice, nullptr);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(gpu.context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
        return false;
    auto y = static_cast<const uint8_t*>(mapped.pData);
    const auto pitch = mapped.RowPitch;
    bool ok = false;
    if (y && pitch >= d.Width && !(pitch & 1) && pitch <= 65536) {
        // UV begins after all allocated luma rows, including invisible rows.
        if (image)
            ok = image->copy(visible, y, pitch, y + size_t(d.Height) * pitch, pitch);
        else
            ok = software(y, pitch, d.Height, visible);
    }
    gpu.context->Unmap(staging.Get(), 0);
    return ok;
}
bool Renderer::process(IMFSample* sample, Size coded, Size visible, NVPicture* image) {
    if (!sample || (!image && !IsWindow(window)) || !validPicture(coded, visible) ||
        MFGetAttributeUINT32(sample, MFSampleExtension_FrameCorruption, 0))
        return false;
    DWORD count = 0;
    ComPtr<IMFMediaBuffer> buffer;
    if (FAILED(sample->GetBufferCount(&count)) || count != 1 || FAILED(sample->GetBufferByIndex(0, &buffer)))
        return false;
    ComPtr<IMFDXGIBuffer> dx;
    if (SUCCEEDED(buffer.As(&dx))) {
        UINT slice = 0;
        Tex tex;
        if (!gpu.context || FAILED(dx->GetResource(IID_PPV_ARGS(&tex))) ||
            FAILED(dx->GetSubresourceIndex(&slice)))
            return false;
        D3D11_TEXTURE2D_DESC d{};
        tex->GetDesc(&d);
        ComPtr<ID3D11Device> owner;
        tex->GetDevice(&owner);
        if (owner.Get() != gpu.device.Get() || !validNV12Texture(d, slice, visible))
            return false;
        if (!image) {
            if (!tried || current.w != visible.w || current.h != visible.h)
                setup(visible);
            // Snapshot the selected decoder array slice while the MFT lease
            // is held. Normal playback stays on the GPU, without Map or a
            // CPU fence, and the processor reads a single owned texture.
            if (chain && converter && !compatibility && sizedTexture(gpu, decoderCopy, d, false)) {
                gpu.context->CopySubresourceRegion(decoderCopy.Get(), 0, 0, 0, 0, tex.Get(), slice, nullptr);
                if (blitNV12(decoderCopy.Get(), visible))
                    return true;
            }
        }
        return readSurface(tex.Get(), slice, d, visible, image);
    }
    BYTE* data = nullptr;
    DWORD length = 0;
    if (FAILED(buffer->Lock(&data, nullptr, &length)))
        return false;
    coded = flatNV12(sample, coded, visible, length);
    bool ok = false;
    if (data && coded.w) {
        if (image) {
            ok = image->copy(visible, data, coded.w, data + size_t(coded.w) * coded.h, coded.w);
        } else {
            if (!tried || current.w != visible.w || current.h != visible.h)
                setup(visible);
            if (chain && converter && !compatibility && coded.w == visible.w && coded.h == visible.h) {
                if (!uploaded)
                    uploaded = gpu.texture(coded, DXGI_FORMAT_NV12, 0);
                if (uploaded) {
                    gpu.context->UpdateSubresource(uploaded.Get(), 0, nullptr, data, coded.w, length);
                    ok = blitNV12(uploaded.Get(), visible);
                }
            }
            if (!ok)
                ok = software(data, coded.w, coded.h, visible);
        }
    }
    buffer->Unlock();
    return ok;
}
bool Renderer::readNV12(IMFSample* sample, Size coded, Size visible, NVPicture& image) {
    return process(sample, coded, visible, &image);
}
bool Renderer::show(IMFSample* sample, Size coded, Size visible) {
    return process(sample, coded, visible, nullptr);
}
bool Renderer::showGenerated(const NVPicture& image, Size visible) {
    // The estimator already owns packed NV12. Avoid a second MF allocation
    // and never feed an interpolated sample into the decoder's surface path.
    if (!IsWindow(window) || !validPicture(visible, visible) || image.dim.w != visible.w ||
        image.dim.h != visible.h || image.data.size() != size_t(visible.w) * visible.h * 3 / 2)
        return false;
    if (!tried || current.w != visible.w || current.h != visible.h)
        setup(visible);
    return software(image.data.data(), visible.w, visible.h, visible);
}
bool Screen::sendStill(LDSession* session, bool update) {
    auto offer = [&](const uint8_t* pixels, unsigned stride) {
        if (!pixels || stride < source.w * 4)
            return false;
        std::vector<uint32_t> scaled;
        if (source.w != size.w || source.h != size.h) {
            scaled.resize(size.w * size.h);
            for (unsigned y = 0; y < size.h; ++y) {
                auto row = (const uint32_t*)(pixels + (y * source.h / size.h) * stride);
                for (unsigned x = 0; x < size.w; ++x)
                    scaled[y * size.w + x] = row[x * source.w / size.w];
            }
            pixels = (const uint8_t*)scaled.data();
            stride = size.w * 4;
        }
        if (update)
            return ld_rgb(session, pixels, stride, size.w, size.h) != 0;
        ld_still(session, pixels, stride, size.w, size.h);
        return true;
    };
    if (!available())
        return false;
    if (gdi)
        return offer(bitmap.data(), source.w * 4);
    if (!haveSurface || !bgra)
        return false;
    // Large animated desktops use the hardware video path. Never block on a
    // CPU readback for the high-refresh-rate game profiles.
    if (!stage)
        stage = gpu.texture(source, DXGI_FORMAT_B8G8R8A8_UNORM, 0, true);
    if (!stage)
        return false;
    gpu.context->CopyResource(stage.Get(), bgra.Get());
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(gpu.context->Map(stage.Get(), 0, D3D11_MAP_READ, 0, &m)))
        return false;
    bool sent = offer((const uint8_t*)m.pData, m.RowPitch);
    gpu.context->Unmap(stage.Get(), 0);
    return sent;
}
bool Renderer::showStill(const LDMedia& frame) {
    if (!frame.data || !frame.width || !frame.height || frame.len != size_t(frame.width) * frame.height * 4 ||
        !IsWindow(window))
        return false;
    if (frame.width > 4096 || frame.height > 4096)
        return false;
    if (!tried || current.w != frame.width || current.h != frame.height)
        setup({frame.width, frame.height});
    if (presentBGRA(frame.data, {frame.width, frame.height},
                    frame.codec == LD_RGB ? frame.upload : LDUpload{}))
        return true;
    cached = {frame.width, frame.height};
    rgb.resize(size_t(frame.width) * frame.height);
    memcpy(rgb.data(), frame.data, frame.len);
    return repaint();
}
} // namespace luma
