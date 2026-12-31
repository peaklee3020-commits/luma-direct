// A standalone offline Windows probe. Inputs are synthetic RGB patterns
// and embedded VideoToolbox fixtures. No desktop duplication, user input or
// transport is linked. The standard decoder and renderer compile unmodified.
#include "../native/windows/codec.hpp"
#include "../native/windows/decode-order.hpp"
#include "../native/shared/motion.hpp"
#include "stripe-inspection.hpp"
#include <array>
#include <cstdio>
#include <thread>

// The capture-only functions in gpu.cpp have references to the transport.
// Explicit traps satisfy object-level symbol resolution without linking it.
// Section GC removes both unused capture code and these traps.
extern "C" int ld_rgb(LDSession*, const uint8_t*, size_t, uint32_t, uint32_t) {
    std::abort();
}
extern "C" void ld_still(LDSession*, const uint8_t*, size_t, uint32_t, uint32_t) {
    std::abort();
}

namespace {
using namespace luma;
using namespace stripeFixture;
constexpr unsigned rgbRow = 7, rowCount = rgbRow + 1, colCount = std::size(sizes);
constexpr unsigned total = rowCount * colCount;
constexpr const wchar_t* names[] = {L"H.264    软件解码", L"H.264    D3D11 解码", L"H.264    显卡转色",
                                    L"H.264    兼容显示", L"HEVC     D3D11 解码", L"HEVC     显卡转色",
                                    L"HEVC     兼容显示", L"RGB       原色重绘"};
enum class State { Pending, Checking, Passed, Unavailable, Partial, Mismatch };
struct Cell {
    State state = State::Pending;
    unsigned valid = 0, tested = 0;
    bool cpuRGB = false;
    void record(bool correct) {
        ++tested;
        if (correct)
            ++valid;
    }
    void finish(bool supported) {
        state = valid < tested          ? State::Mismatch
                : !supported && !tested ? State::Unavailable
                : valid == frames       ? State::Passed
                                        : State::Partial;
    }
};
using Results = std::array<std::array<Cell, colCount>, rowCount>;
struct Packet {
    const uint8_t* bytes{};
    unsigned len{};
    bool key{};
};
using Clip = std::array<Packet, frames>;
bool fixtures(unsigned codec, std::array<Clip, colCount>& clips) {
    auto module = GetModuleHandleW(nullptr);
    auto resource = FindResourceW(module, MAKEINTRESOURCEW(codec == LD_AVC ? 201 : 202), RT_RCDATA);
    if (!resource)
        return false;
    auto content = LoadResource(module, resource);
    if (!content)
        return false;
    auto data = static_cast<const uint8_t*>(LockResource(content));
    size_t remaining = SizeofResource(module, resource);
    if (!data)
        return false;
    for (auto& clip : clips) {
        for (auto& packet : clip) {
            uint32_t header[2]{};
            if (remaining < sizeof(header))
                return false;
            memcpy(header, data, sizeof(header));
            data += sizeof(header);
            remaining -= sizeof(header);
            if (!header[0] || header[0] > remaining || header[1] > 1)
                return false;
            packet = {data, header[0], bool(header[1])};
            data += header[0];
            remaining -= header[0];
        }
        if (!clip.front().key)
            return false;
    }
    return remaining == 0;
}
// Inspect an independent offscreen target using the same video processor
// and single-slice input as the normal Present path. The monitor is never read.
struct GpuCheck {
    Tex output, staging;
    bool inspect(Renderer& renderer, IMFSample* frame, Size size, unsigned index, Cell& result) {
        auto& gpu = renderer.gpu;
        // A decoder can alternate GPU and flat output. Use the same test as
        // Renderer::process, even if both caches exist from previous frames.
        ComPtr<IMFMediaBuffer> buffer;
        ComPtr<IMFDXGIBuffer> dx;
        if (FAILED(frame->GetBufferByIndex(0, &buffer)))
            return false;
        const auto& src = SUCCEEDED(buffer.As(&dx)) ? renderer.decoderCopy : renderer.uploaded;
        if (!renderer.converter || !src || !gpu.context)
            return false;
        if (!output)
            output = gpu.texture(size, DXGI_FORMAT_B8G8R8A8_UNORM, D3D11_BIND_RENDER_TARGET);
        if (!staging)
            staging = gpu.texture(size, DXGI_FORMAT_B8G8R8A8_UNORM, 0, true);
        if (!output || !staging || !renderer.converter.blit(src.Get(), 0, size, output.Get(), size))
            return false;
        gpu.context->CopyResource(staging.Get(), output.Get());
        D3D11_MAPPED_SUBRESOURCE m{};
        if (FAILED(gpu.context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m)))
            return false;
        const bool matches = cleanBGRA(m.pData, m.RowPitch, size, index);
        gpu.context->Unmap(staging.Get(), 0);
        result.record(matches);
        return true;
    }
};
std::atomic<bool> cancelling{false};
struct Window {
    HWND value;
    explicit Window(Size s)
        : value(CreateWindowW(L"STATIC", L"", WS_POPUP, 0, 0, s.w, s.h, nullptr, nullptr,
                              GetModuleHandleW(nullptr), nullptr)) {}
    ~Window() {
        if (value)
            DestroyWindow(value);
    }
};
void runClip(Device& device, const Clip& packets, unsigned codec, unsigned row, unsigned col,
             Results& results) {
    const Size size = sizes[col];
    const bool useGPU = row != 0;
    auto& decoded = results[row][col];
    auto& gpuResult = results[row + 1][col];
    auto& compatible = results[row + 2][col];
    const auto cfg = config(LD_WINDOWS, 0, size.w > 2000 ? 80 : 32, codec, 0);
    Window test(size);
    Renderer player(device, test.value);
    DecoderQueue submitted;
    unsigned outputs = 0;
    NVPicture view;
    GpuCheck check;
    bool attemptVP = true, usedVP = false;
    Transform decoder(false, [&](IMFSample* frame, Size coded) {
        const auto item = submitted.take(frame);
        if (!item || item->skipped || outputs >= frames || cancelling)
            return false;
        const unsigned index = outputs++;
        if (!player.readNV12(frame, coded, size, view))
            return false;
        const bool good = cleanNV12(view.data, size, index);
        if (useGPU) {
            decoded.record(good);
            player.setCompatibility(false);
            const auto number = player.converter.frameIndex;
            if (!player.show(frame, coded, size))
                return false;
            if (attemptVP && player.converter.frameIndex != number) {
                usedVP = true;
                attemptVP = check.inspect(player, frame, size, index, gpuResult);
            }
        }
        player.setCompatibility(true);
        if (!player.show(frame, coded, size) || player.rgb.size() != size_t(size.w) * size.h)
            return false;
        const bool rendered = cleanBGRA(player.rgb.data(), size_t(size.w) * 4, size, index);
        if (useGPU)
            compatible.record(rendered);
        else
            decoded.record(good && rendered);
        return true;
    });
    bool available = test.value && (!useGPU || device.manager) &&
                     (decoder.open(device, size, cfg, codec, false, useGPU) ||
                      (useGPU && decoder.open(device, size, cfg, codec, true, true)));
    if (available && !useGPU && decoder.path(false) != VideoPath::OpenH264)
        available = false;
    if (available) {
        const auto limit = Clock::now() + std::chrono::seconds(12);
        bool ok = true;
        for (const auto& p : packets) {
            while (ok && !decoder.ready() && !cancelling && Clock::now() < limit) {
                ok = decoder.pump();
                if (!decoder.ready())
                    Sleep(1);
            }
            if (!ok || !decoder.ready() || cancelling || Clock::now() >= limit)
                break;
            auto sample = sampleWithBytes(p.bytes, p.len);
            ok = sample && submitted.push(Clock::now(), p.key, decoder.nextTimestamp()) &&
                 decoder.feed(sample.Get(), p.key, 0);
            if (!ok)
                break;
        }
        const auto flushTo = std::min(limit, Clock::now() + std::chrono::milliseconds(700));
        while (ok && outputs < frames && !cancelling && Clock::now() < flushTo) {
            ok = decoder.pump();
            if (outputs < frames)
                Sleep(2);
        }
        decoder.close();
    }
    decoded.finish(available);
    if (useGPU) {
        gpuResult.finish(available && (usedVP || !outputs));
        compatible.finish(available);
    }
}
// The desktop reconstruction has already produced BGRA when it reaches
// showStill. Verify the full picture after moving a small transient patch,
// replacing the baseline, interleaving NV12 and requesting a repaint.
void runRGB(Device& gpu, Size size, Cell& result) {
    Window window(size);
    Renderer renderer(gpu, window.value);
    const auto count = size_t(size.w) * size.h;
    std::vector<uint32_t> pixels(count);
    NVPicture video{size, Bytes(count * 3 / 2, 128)};
    LDMedia frame{};
    frame.codec = LD_RGB;
    frame.width = size.w;
    frame.height = size.h;
    frame.len = count * 4;
    frame.data = reinterpret_cast<const uint8_t*>(pixels.data());
    Tex readback;
    auto paint = [&](unsigned x, unsigned y, unsigned step) {
        return 0xff000000u | ((x + step * 11) & 255) << 16 | ((y + step * 13) & 255) << 8 |
               ((x ^ y ^ step) & 255);
    };
    for (unsigned i = 0; i < frames && !cancelling && window.value; ++i) {
        const auto id = i / 8 + 1;
        const bool reference = i % 8 == 0;
        if (reference) {
            for (unsigned y = 0; y < size.h; ++y)
                for (unsigned x = 0; x < size.w; ++x)
                    pixels[size_t(y) * size.w + x] = paint(x, y, id);
        }
        if (i % 8 == 4 && !renderer.showGenerated(video, size))
            break;
        const unsigned left = i * (size.w - 23) / (frames - 1);
        const unsigned top = i * (size.h - 17) / (frames - 1);
        auto mark = [&] {
            for (unsigned y = top; y < top + 17; ++y)
                for (unsigned x = left; x < left + 23; ++x)
                    pixels[size_t(y) * size.w + x] ^= 0x00ffffff;
        };
        // The full update defines the immutable reference. Only the
        // following frames have transient differences from that reference.
        if (reference) {
            frame.upload = {0, id, 0, 0, 0, 0};
        } else {
            mark();
            frame.upload = {id, id, left, top, left + 23, top + 17};
        }
        if (!renderer.showStill(frame) || !renderer.repaint())
            break;
        if (auto picture = renderer.picture()) {
            if (!readback)
                readback = gpu.texture(size, DXGI_FORMAT_B8G8R8A8_UNORM, 0, true);
            if (!readback)
                break;
            gpu.context->CopyResource(readback.Get(), picture);
            D3D11_MAPPED_SUBRESOURCE view{};
            if (FAILED(gpu.context->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &view)))
                break;
            bool same = view.pData && view.RowPitch >= size.w * 4;
            for (unsigned y = 0; y < size.h && same; ++y) {
                auto row = static_cast<const uint8_t*>(view.pData) + size_t(y) * view.RowPitch;
                same = !memcmp(row, pixels.data() + size_t(y) * size.w, size.w * 4);
            }
            gpu.context->Unmap(readback.Get(), 0);
            result.record(same);
        } else {
            result.cpuRGB = true;
            result.record(renderer.cached.w == size.w && renderer.cached.h == size.h &&
                          renderer.rgb == pixels);
        }
        if (!reference)
            mark();
    }
    result.finish(window.value != nullptr);
}
using Publish = std::function<void(const Results&, bool)>;
bool run(Publish publish) {
    MediaRuntime media;
    Results results{};
    std::array<Clip, colCount> avc{}, hevc{};
    if (!media || !fixtures(LD_AVC, avc) || !fixtures(LD_HEVC, hevc)) {
        for (auto& row : results)
            for (auto& cell : row)
                cell.finish(true);
        publish(results, true);
        return false;
    }
    Device cpu, device;
    device.init();
    bool passed = true;
    for (unsigned row : {0u, 1u, 4u, rgbRow}) {
        unsigned codec = row >= 4 ? LD_HEVC : LD_AVC;
        for (unsigned col = 0; col < colCount && !cancelling; ++col) {
            const auto end = row + (row == 1 || row == 4 ? 3 : 1);
            for (auto r = row; r < end; ++r)
                results[r][col].state = State::Checking;
            publish(results, false);
            if (row == rgbRow)
                runRGB(device, sizes[col], results[row][col]);
            else
                runClip(row ? device : cpu, codec == LD_AVC ? avc[col] : hevc[col], codec, row, col, results);
            if (device.context)
                device.context->Flush();
            for (auto r = row; r < end; ++r) {
                const auto cell = results[r][col];
                if (cell.state == State::Mismatch || cell.state == State::Partial ||
                    ((r == 0 || r == rgbRow) && cell.state != State::Passed))
                    passed = false;
                printf("row=%u col=%u matched=%u/%u status=%d\n", r, col, cell.valid, cell.tested,
                       int(cell.state));
            }
            publish(results, false);
        }
    }
    publish(results, true);
    return passed && !cancelling;
}
constexpr UINT refreshMsg = WM_APP + 4;
constexpr int designW = 720, designH = 560;
constexpr COLORREF ink = RGB(29, 32, 40), muted = RGB(93, 100, 115), blue = RGB(20, 73, 210),
                   line = RGB(224, 228, 235), green = RGB(12, 111, 77), warn = RGB(174, 63, 22),
                   white = RGB(255, 255, 255);
constexpr const wchar_t* columns[] = {L"1716 × 966", L"1920 × 1080", L"3840 × 2160"};
static_assert(std::size(names) == rowCount && std::size(columns) == colCount);
const wchar_t* chineseFont() {
    static const auto found = []() -> const wchar_t* {
        HDC dc = CreateCompatibleDC(nullptr);
        if (!dc)
            return nullptr;
        const wchar_t* selected = nullptr;
        for (auto face :
             {L"Microsoft YaHei UI", L"Microsoft YaHei", L"SimHei", L"SimSun", L"Noto Sans CJK SC",
              L"PingFang SC", L"Microsoft JhengHei UI", L"Arial Unicode MS"}) {
            auto f = CreateFontW(-14, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                 CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, face);
            if (!f)
                continue;
            auto old = SelectObject(dc, f);
            WORD symbols[6]{};
            bool suitable =
                GetGlyphIndicesW(dc, L"离线显示检测", 6, symbols, GGI_MARK_NONEXISTING_GLYPHS) == 6 &&
                std::none_of(std::begin(symbols), std::end(symbols),
                             [](WORD n) { return n == 0xffff || n == 0; });
            SelectObject(dc, old);
            DeleteObject(f);
            if (suitable) {
                selected = face;
                break;
            }
        }
        DeleteDC(dc);
        return selected;
    }();
    return found;
}
const wchar_t* ui(const wchar_t* zh, const wchar_t* en) {
    return chineseFont() ? zh : en;
}
constexpr const wchar_t* englishRows[] = {
    L"H.264    Software",     L"H.264    D3D11 decode", L"H.264    GPU color", L"H.264    CPU color",
    L"HEVC     D3D11 decode", L"HEVC     GPU color",    L"HEVC     CPU color", L"RGB       Repaint"};
static_assert(std::size(englishRows) == rowCount);
struct Report {
    std::mutex lock;
    Results cells;
    bool done = false;
    bool retryable = false;
    std::thread worker;
    HWND again{}, close{};
    int scale = 96;
    int px(int n) const { return MulDiv(n, scale, 96); }
    void begin(HWND parent) {
        if (worker.joinable())
            worker.join();
        cancelling = false;
        cells = {};
        done = false;
        retryable = false;
        EnableWindow(again, FALSE);
        InvalidateRect(parent, nullptr, FALSE);
        worker = std::thread([this, parent] {
            run([&](const Results& next, bool last) {
                {
                    std::lock_guard guard(lock);
                    cells = next;
                    done = last;
                }
                PostMessageW(parent, refreshMsg, last, 0);
            });
        });
    }
    void closeWindow(HWND parent) {
        cancelling = true;
        ShowWindow(parent, SW_HIDE);
        if (worker.joinable())
            worker.join();
        DestroyWindow(parent);
    }
    void text(HDC dc, const std::wstring& s, int x, int y, int w, int h, int font, COLORREF color,
              bool bold = false, UINT align = DT_LEFT) const {
        RECT r{px(x), px(y), px(x + w), px(y + h)};
        auto face = CreateFontW(-px(font), 0, 0, 0, bold ? FW_SEMIBOLD : FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                                OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH,
                                chineseFont() ? chineseFont() : L"Segoe UI");
        auto old = SelectObject(dc, face);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, color);
        DrawTextW(dc, s.c_str(), -1, &r, align | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        SelectObject(dc, old);
        DeleteObject(face);
    }
    void box(HDC dc, int x, int y, int w, int h, COLORREF color, int radius = 0) const {
        auto brush = CreateSolidBrush(color);
        RECT r{px(x), px(y), px(x + w), px(y + h)};
        if (radius) {
            auto old = SelectObject(dc, brush);
            auto pen = SelectObject(dc, GetStockObject(NULL_PEN));
            RoundRect(dc, r.left, r.top, r.right, r.bottom, px(radius * 2), px(radius * 2));
            SelectObject(dc, pen);
            SelectObject(dc, old);
        } else
            FillRect(dc, &r, brush);
        DeleteObject(brush);
    }
    void draw(HDC dc) {
        Results current;
        bool finished;
        {
            std::lock_guard guard(lock);
            current = cells;
            finished = done;
        }
        unsigned completed = 0, tested = 0;
        bool issue = false, conversion = false, decode = false, rgb = false, partial = false;
        for (unsigned i = 0; i < rowCount; ++i)
            for (auto& c : current[i]) {
                if (c.state == State::Pending || c.state == State::Checking)
                    continue;
                ++completed;
                if (c.state == State::Passed)
                    ++tested;
                if (c.state == State::Partial)
                    partial = true;
                if (c.state == State::Mismatch) {
                    issue = true;
                    conversion |= i == 2 || i == 5;
                    decode |= i == 1 || i == 4;
                    rgb |= i == rgbRow;
                }
            }
        box(dc, 0, 0, designW, designH, RGB(248, 249, 251));
        box(dc, 26, 24, 5, 27, blue, 2);
        text(dc, ui(L"离线显示检测", L"Offline display check"), 43, 16, 360, 42, 22, ink, true);
        text(dc,
             ui(L"灰阶与原色图案  ·  每组 32 帧  ·  无需联网或共享屏幕",
                L"32 test frames per path  ·  No network or desktop capture"),
             26, 57, 655, 24, 13, muted);
        text(dc,
             finished ? ui(L"检测完成", L"Complete")
                      : ui(L"正在检测  ", L"Testing  ") + std::to_wstring(completed) + L" / " +
                            std::to_wstring(total),
             445, 21, 247, 32, 14, issue ? warn : blue, true, DT_RIGHT);
        box(dc, 26, 93, 668, 3, line);
        if (completed)
            box(dc, 26, 93, int(668 * completed / total), 3, issue ? warn : blue);
        box(dc, 26, 111, 668, 305, line, 12);
        box(dc, 27, 112, 666, 303, white, 11);
        text(dc, ui(L"处理环节", L"Video path"), 45, 112, 190, 37, 13, muted, true);
        for (unsigned i = 0; i < colCount; ++i)
            text(dc, columns[i], 242 + int(i) * 146, 112, 146, 37, 13, muted, true, DT_CENTER);
        for (unsigned i = 0; i < rowCount; ++i) {
            const int y = 149 + int(i) * 33;
            box(dc, 40, y, 641, 1, i == 4 || i == 1 || i == rgbRow ? line : RGB(240, 242, 245));
            text(dc, ui(names[i], englishRows[i]), 45, y, 200, 33, 14, ink, i == 0 || i == rgbRow);
            for (unsigned j = 0; j < colCount; ++j) {
                auto c = current[i][j];
                COLORREF bg = white, fg = muted;
                std::wstring label = ui(L"等待", L"Pending");
                switch (c.state) {
                case State::Passed:
                    label = ui(L"通过  32/32", L"Pass  32/32");
                    bg = RGB(232, 247, 240);
                    fg = green;
                    break;
                case State::Checking:
                    label = ui(L"检测中", L"Testing");
                    bg = RGB(235, 241, 255);
                    fg = blue;
                    break;
                case State::Mismatch:
                    label =
                        ui(L"异常  ", L"Errors  ") + std::to_wstring(c.tested - c.valid) + ui(L" 帧", L"");
                    bg = RGB(255, 236, 229);
                    fg = warn;
                    break;
                case State::Partial:
                    label = ui(L"未完成  ", L"Partial  ") + std::to_wstring(c.tested) + L"/32";
                    break;
                case State::Unavailable:
                    label = ui(L"不可用", L"Unavailable");
                    break;
                default:
                    break;
                }
                int x = 242 + int(j) * 146;
                if (bg != white)
                    box(dc, x + 17, y + 5, 112, 24, bg, 6);
                if (i == rgbRow && c.state == State::Passed)
                    label = std::wstring(c.cpuRGB ? L"GDI  " : L"DXGI  ") + std::to_wstring(c.valid) + L"/32";
                text(dc, label, x, y, 146, 33, 13, fg, fg != muted, DT_CENTER);
            }
        }
        std::wstring title, detail;
        if (!finished) {
            title = ui(L"正在比对像素位置和颜色", L"Checking pixel position and color");
            detail = ui(L"只读取程序内置的测试图，可随时关闭。",
                        L"Only built-in test images are used. You can close the window at any time.");
        } else if (issue) {
            title = ui(L"检测到画面偏移或颜色异常", L"Pixel or color errors detected");
            detail = rgb ? ui(L"请记下 RGB 原色重绘异常的分辨率和帧数，转色开关不影响此项。",
                              L"Note the RGB resolution and error count. Color conversion does not affect "
                              L"this test.")
                     : conversion && !decode
                         ? ui(L"可在 Luma 远程窗口的「更多」中打开「兼容显示」复测。",
                              L"Try compatibility display from the More menu in the remote window.")
                         : ui(L"请记下异常的编码格式和分辨率，便于核对实际解码方式。",
                              L"Check which codec and resolution show errors in the table.");
        } else if (!tested || partial) {
            title = ui(L"部分测试未能完成", L"Some tests could not finish");
            detail = ui(L"未完成的项目无法判断画质。可以关闭其他视频应用后重试。",
                        L"Try closing other video apps and running the test again.");
        } else {
            title = ui(L"已检测的 ", L"No errors in ") + std::to_wstring(tested) +
                    ui(L" 项未发现异常", L" completed tests");
            detail = tested < total ? ui(L"「不可用」表示该路径未能启用，结果不包含这些项目。",
                                         L"Unavailable paths could not be enabled and were excluded.")
                                    : ui(L"如远控时仍出现条纹，可切换「兼容显示」并单独对比 F9 补帧。",
                                         L"If stripes persist, compare compatibility display and F9 "
                                         L"interpolation separately.");
        }
        text(dc, title, 27, 428, 664, 26, 15, issue ? warn : ink, true);
        text(dc, detail, 27, 455, 664, 22, 13, muted);
        text(dc, L"Luma Direct    /    0.4.17", 27, 499, 310, 36, 12, muted);
    }
    void button(HDC dc, bool primary, bool enabled, bool pressed, bool focus) const {
        const auto background = !enabled  ? line
                                : primary ? (pressed ? RGB(11, 52, 164) : blue)
                                          : (pressed ? line : white);
        box(dc, 0, 0, 112, 36, primary ? background : line, 7);
        box(dc, 1, 1, 110, 34, background, 6);
        text(dc, primary ? ui(L"关闭", L"Close") : ui(L"重新检测", L"Retry"), 0, 0, 112, 36, 14,
             primary   ? white
             : enabled ? ink
                       : muted,
             true, DT_CENTER);
        if (focus) {
            RECT border{px(5), px(4), px(107), px(32)};
            DrawFocusRect(dc, &border);
        }
    }
    void layout(HWND h, int dpi, int cx, int cy, bool centered) {
        MONITORINFO info{sizeof(MONITORINFO), {}, {}, 0};
        if (!GetMonitorInfoW(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST), &info))
            SystemParametersInfoW(SPI_GETWORKAREA, 0, &info.rcWork, 0);
        auto area = info.rcWork;
        int w = area.right - area.left, hgt = area.bottom - area.top;
        scale = std::max(64, std::min({dpi, (w - 32) * 96 / designW, (hgt - 72) * 96 / designH}));
        RECT bounds{0, 0, px(designW), px(designH)};
        AdjustWindowRectExForDpi(&bounds, GetWindowLongW(h, GWL_STYLE), FALSE, 0, dpi);
        int width = bounds.right - bounds.left, height = bounds.bottom - bounds.top;
        SetWindowPos(h, nullptr, centered ? area.left + (w - width) / 2 : cx,
                     centered ? area.top + (hgt - height) / 2 : cy, width, height,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        MoveWindow(again, px(458), px(499), px(112), px(36), TRUE);
        MoveWindow(close, px(582), px(499), px(112), px(36), TRUE);
        InvalidateRect(h, nullptr, TRUE);
    }
} report;
constexpr int Retry = 120;
LRESULT CALLBACK proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto& r = report;
    switch (msg) {
    case WM_CREATE:
        r.again = CreateWindowW(L"BUTTON", ui(L"重新检测", L"Retry"),
                                BS_OWNERDRAW | WS_CHILD | WS_TABSTOP | WS_VISIBLE, 0, 0, 1, 1, hwnd,
                                HMENU(UINT_PTR(Retry)), GetModuleHandleW(nullptr), nullptr);
        r.close =
            CreateWindowW(L"BUTTON", ui(L"关闭", L"Close"), BS_OWNERDRAW | WS_CHILD | WS_TABSTOP | WS_VISIBLE,
                          0, 0, 1, 1, hwnd, HMENU(UINT_PTR(IDCANCEL)), GetModuleHandleW(nullptr), nullptr);
        return r.again && r.close ? 0 : -1;
    case WM_DPICHANGED: {
        auto rect = reinterpret_cast<RECT*>(lp);
        r.layout(hwnd, LOWORD(wp), rect->left, rect->top, false);
        return 0;
    }
    case WM_ERASEBKGND:
        return TRUE;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps), mem = CreateCompatibleDC(dc);
        auto bmp = CreateCompatibleBitmap(dc, r.px(designW), r.px(designH));
        if (mem && bmp) {
            auto old = SelectObject(mem, bmp);
            r.draw(mem);
            BitBlt(dc, 0, 0, r.px(designW), r.px(designH), mem, 0, 0, SRCCOPY);
            SelectObject(mem, old);
        } else
            r.draw(dc);
        if (bmp)
            DeleteObject(bmp);
        if (mem)
            DeleteDC(mem);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_DRAWITEM: {
        auto b = reinterpret_cast<DRAWITEMSTRUCT*>(lp);
        r.button(b->hDC, b->CtlID == IDCANCEL, !(b->itemState & ODS_DISABLED), b->itemState & ODS_SELECTED,
                 b->itemState & ODS_FOCUS);
        return TRUE;
    }
    case WM_COMMAND:
        if (LOWORD(wp) == IDCANCEL || LOWORD(wp) == IDOK)
            r.closeWindow(hwnd);
        else if (LOWORD(wp) == Retry && r.retryable)
            r.begin(hwnd);
        return 0;
    case refreshMsg:
        if (wp) {
            r.retryable = true;
            EnableWindow(r.again, TRUE);
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_CLOSE:
        r.closeWindow(hwnd);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}
} // namespace
int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR args, int show) {
    if (args && !wcscmp(args, L"--verify"))
        return run([](const Results&, bool) {}) ? 0 : 1;
    WNDCLASSW wc{};
    wc.hInstance = instance;
    wc.lpszClassName = L"LumaOfflineCheck";
    wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(101));
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpfnWndProc = proc;
    if (!RegisterClassW(&wc))
        return 2;
    auto window = CreateWindowW(
        wc.lpszClassName, ui(L"Luma Direct  ·  离线显示检测", L"Luma Direct  ·  Offline display check"),
        WS_OVERLAPPED | WS_SYSMENU | WS_CAPTION | WS_MINIMIZEBOX | WS_CLIPCHILDREN, CW_USEDEFAULT,
        CW_USEDEFAULT, designW, designH, nullptr, nullptr, instance, nullptr);
    if (!window)
        return 3;
    report.layout(window, GetDpiForWindow(window), 0, 0, true);
    report.begin(window);
    ShowWindow(window, show);
    MSG m{};
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(window, &m)) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
    }
    if (report.worker.joinable())
        report.worker.join();
    return 0;
}
