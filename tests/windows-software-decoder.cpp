// Synthetic, off-screen VideoToolbox -> OpenH264 replay with changing chroma,
// padded strides and outstanding leases. No window, capture or connection.
#include <cassert>
#include <cstdio>
#include <fstream>
#ifdef __APPLE__
#include "../native/mac/codec.hpp"
#else
#include "../native/windows/codec.hpp"
#include "../native/windows/decode-order.hpp"
#include "../native/windows/decode-paths.hpp"
#include "../native/windows/decode-spare.hpp"
#include "../native/windows/display-color.hpp"
#endif
using namespace luma;
constexpr luma::Size dims[] = {{1716, 966}, {2560, 1440}, {3840, 2160}};
constexpr unsigned frames = 56;
#ifdef __APPLE__
int main(int argc, char** argv) {
    @autoreleasepool {
        const bool desktop = argc == 2 && !strcmp(argv[1], "desktop");
        std::ofstream file("software-fixture.h264", std::ios::binary);
        for (auto size : dims) {
            const int rate = desktop ? (size.w > 3000 ? 12 : 8) : (size.w > 3000 ? 100 : 60);
            auto cfg = config(LD_WINDOWS, 0, rate, LD_AVC, 0);
            unsigned written = 0;
            Encoder encoder([&](const Bytes& data, unsigned codec, bool key) {
                assert(codec == LD_AVC && (written || key));
                uint32_t unit[2] = {uint32_t(data.size()), uint32_t(key)};
                assert(file.write(reinterpret_cast<char*>(unit), sizeof(unit)));
                assert(file.write(reinterpret_cast<const char*>(data.data()), data.size()));
                ++written;
            });
            assert(encoder.prepare(size, cfg));
            for (unsigned i = 0; i < frames; ++i) {
                CVPixelBufferRef buffer = nullptr;
                auto attrs = @{(__bridge NSString*)kCVPixelBufferIOSurfacePropertiesKey : @{}};
                assert(!CVPixelBufferCreate(nullptr, size.w, size.h,
                                            kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,
                                            (__bridge CFDictionaryRef)attrs, &buffer));
                assert(!CVPixelBufferLockBaseAddress(buffer, 0));
                for (unsigned plane = 0; plane < 2; ++plane) {
                    auto ptr = static_cast<uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(buffer, plane));
                    auto stride = CVPixelBufferGetBytesPerRowOfPlane(buffer, plane);
                    for (unsigned y = 0; y < (size.h >> plane); ++y) {
                        auto row = ptr + stride * y;
                        for (unsigned x = 0; x < size.w; ++x) {
                            unsigned tick =
                                !desktop || (x > size.w * .3 && x < size.w * .7 &&
                                             y > (size.h >> plane) * .25 && y < (size.h >> plane) * .55)
                                    ? i
                                    : 0;
                            unsigned cell = ((x + tick * 3) / 42 + (y + tick * 6) / 34) % 7;
                            row[x] = plane ? uint8_t((x & 1) ? 220 - cell * 25 : 44 + cell * 22)
                                           : uint8_t(40 + 30 * cell);
                        }
                    }
                }
                assert(!CVPixelBufferUnlockBaseAddress(buffer, 0));
                assert(encoder.submit(buffer, CMTimeMake(i, 60), !i || i == 29, cfg.mbps * 1000));
                CVPixelBufferRelease(buffer);
            }
            encoder.flush();
            assert(written == frames && encoder.idle());
        }
    }
}
#else
static void verifyDisplayColor() {
    uint32_t random = 42701;
    for (auto size : {luma::Size{1920, 1080}, {2560, 1440}, {1442, 2566}, {3840, 2160}, {2162, 3842}}) {
        // Bright padding between the visible planes, uneven final job,
        // unaligned output, and pitches independent of either dimension.
        const size_t pitch = size.w + 46, rows = size.h + 12;
        Bytes input(3 + pitch * rows * 3 / 2);
        for (auto& value : input) {
            random = random * 1664525u + 1013904223u;
            value = uint8_t(random >> 24);
        }
        const auto y = input.data() + 3, uv = y + pitch * rows;
        memset(y + size.h * pitch, 249, (rows - size.h) * pitch);
        std::vector<uint32_t> expected(size.w * size.h + 2, 0xfeedfeed), actual = expected;
        color::convert(y, uv, pitch, expected.data() + 1, size.w, size.h);
        color::convertDisplay(y, uv, pitch, actual.data() + 1, size);
        assert(actual == expected);
    }
    puts("PASS display conversion matches serial BT.709 for padded landscape and portrait NV12");
}

static void verifyPlan() {
    using namespace std::chrono_literals;
    for (auto codec : {LD_AVC, LD_HEVC})
        for (luma::Size size : {luma::Size{1920, 1080}, {2560, 1440}, {2160, 3840}}) {
            auto paths = decoderPaths(size, codec);
            assert(!paths[0].hardware && paths[0].d3d);
            assert(paths[1].hardware && paths[1].d3d);
            bool probe = codec == LD_AVC && std::max(size.w, size.h) >= 2560;
            // Same 30 Hz output cadence. A slow source leaves time for a
            // midpoint, a saturated decoder needs to show its real frame.
            assert(canDeferPicture(size, codec, 4ms, 34ms));
            assert(canDeferPicture(size, codec, 16ms, 34ms));
            assert(canDeferPicture(size, codec, 17ms, 34ms) == !probe);
            assert(canDeferPicture(size, codec, 32ms, 34ms) == !probe);
            assert(canDeferPicture(size, codec, 45ms, 34ms) == !probe);
            assert(canDeferPicture(size, codec, 17ms, 46ms));
            assert(paths[2].hardware == probe && !paths[2].d3d);
            assert(paths[3].hardware != probe && !paths[3].d3d);
            assert(paths[2].monitor == probe && !paths[3].monitor);
            assert(!paths[2].stalled(false, true, 4s)); // idle, can still accept input
            assert(!paths[2].stalled(true, false, 200ms));
            assert(paths[2].stalled(false, false, 800ms) == probe); // lost driver credit
            assert(paths[2].stalled(true, true, 800ms) == probe);
            assert(paths[2].stalled(true, true, 2200ms));
        }
    // A driver can retain 19 pictures, while accepting more inputs.
    auto routes = decoderPaths({3840, 2160}, LD_AVC);
    DecoderQueue queue;
    auto start = Clock::now();
    for (int i = 0; i < 19; ++i)
        assert(queue.push(start + i * 17ms, !i, i));
    assert(routes[2].stalled(!queue.empty(), true, 750ms));
    for (int i = 0; i < 8; ++i) {
        assert(queue.push(start + (19 + i) * 17ms, false, 19 + i));
        auto s = systemSample(64);
        assert(s && SUCCEEDED(s->SetSampleTime(i)) && queue.take(s.Get()));
        assert((routes[2].monitor && queue.backlogged()) == (i == 7));
        assert(!(routes[3].monitor && queue.backlogged()));
    }
}

static void verifySpare() {
    auto slot = std::make_shared<DecodeSpare>();
    auto a = DecodeLease::acquire(slot, 1000);
    ComPtr<IMFMediaBuffer> pin;
    assert(a && SUCCEEDED(a->GetBufferByIndex(0, &pin)));
    a.Reset();
    assert(!slot->free);
    auto b = DecodeLease::acquire(slot, 1000);
    assert(b && !slot->free);
    b.Reset();
    assert(slot->free);
    auto c = DecodeLease::acquire(slot, 1000);
    assert(c && !slot->free);
    pin.Reset();
    assert(slot->free);
    auto before = slot->free.Get();
    c.Reset();
    assert(before == slot->free.Get()); // cache is bounded to one free buffer
}

static void check(IMFMediaBuffer* buf, const Bytes& reference) {
    BYTE* data = nullptr;
    DWORD n = 0;
    assert(SUCCEEDED(buf->Lock(&data, nullptr, &n)));
    assert(data && n == reference.size() && !memcmp(data, reference.data(), n));
    assert(SUCCEEDED(buf->Unlock()));
}
static Bytes planar(ISVCDecoder& dec, const Bytes& bytes, luma::Size size) {
    unsigned char* yuv[3]{};
    SBufferInfo info{};
    assert(dec.DecodeFrameNoDelay(bytes.data(), int(bytes.size()), yuv, &info) == dsErrorFree);
    if (!info.iBufferStatus)
        assert(dec.FlushFrame(yuv, &info) == dsErrorFree);
    const auto& mem = info.UsrData.sSystemBuffer;
    auto w = size.w, h = size.h;
    assert(info.iBufferStatus == 1 && mem.iWidth == int(w) && mem.iHeight == int(h));
    Bytes out(w * h * 3 / 2);
    for (unsigned y = 0; y < h; y++)
        memcpy(out.data() + y * w, yuv[0] + y * mem.iStride[0], w);
    for (unsigned y = 0; y < h / 2; y++)
        for (unsigned x = 0; x < w; x++)
            out[(y + h) * w + x] = yuv[1 + (x & 1)][y * mem.iStride[1] + x / 2];
    return out;
}
int main() {
    setbuf(stdout, nullptr);
    MediaRuntime media;
    assert(media);
    verifyPlan();
    verifyDisplayColor();
    verifySpare();
    Device cpu;
    std::ifstream file("software-fixture.h264", std::ios::binary);
    for (auto size : dims) {
        auto cfg = config(LD_WINDOWS, 0, size.w > 3000 ? 100 : 60, LD_AVC, 0);
        ISVCDecoder* ref = nullptr;
        assert(!WelsCreateDecoder(&ref) && ref);
        SDecodingParam params{};
        params.sVideoProperty.size = sizeof(params.sVideoProperty);
        params.sVideoProperty.eVideoBsType = VIDEO_BITSTREAM_AVC;
        params.eEcActiveIdc = ERROR_CON_DISABLE;
        assert(!ref->Initialize(&params));
        ComPtr<IMFMediaBuffer> pin;
        Bytes first;
        DecoderQueue queue;
        Sample held[2];
        Bytes previous;
        unsigned index = 0;
        std::vector<double> dt;
        Transform decoder(false, [&](IMFSample* sample, luma::Size coded) {
            assert(coded.w == size.w && coded.h == size.h);
            auto entry = queue.take(sample);
            assert(entry && !entry->skipped);
            held[index % 2] = sample;
            return true;
        });
        // Exercise the actual order on the test adapter. A hardware-capable
        // machine can stop earlier, but the reference comparison below
        // always exercises the software decoder as well.
        bool opened = false;
        for (auto path : decoderPaths(size, LD_AVC)) {
            if (!decoder.open(cpu, size, cfg, LD_AVC, path.hardware, path.d3d))
                continue;
            assert(!path.d3d); // deliberately supplied no device manager
            printf("Probe %ux%u used %s\n", size.w, size.h, path.hardware ? "hardware" : "software");
            opened = true;
            break;
        }
        assert(opened);
        assert(decoder.open(cpu, size, cfg, LD_AVC, false, false));
        assert(decoder.path(false) == VideoPath::OpenH264);
        for (; index < frames; ++index) {
            uint32_t unit[2]{};
            assert(file.read((char*)unit, sizeof(unit)) && unit[0] && unit[0] <= 8 * 1024 * 1024);
            Bytes bytes(unit[0]);
            assert(file.read((char*)bytes.data(), unit[0]));
            auto start = Clock::now();
            auto packet = sampleWithBytes(bytes.data(), bytes.size());
            assert(queue.push(start, unit[1], decoder.nextTimestamp()));
            assert(decoder.feed(packet.Get(), unit[1], 0));
            if (index >= 4)
                dt.push_back(std::chrono::duration<double, std::milli>(Clock::now() - start).count());
            assert(queue.empty());
            auto expected = planar(*ref, bytes, size);
            ComPtr<IMFMediaBuffer> out;
            assert(SUCCEEDED(held[index % 2]->GetBufferByIndex(0, &out)));
            check(out.Get(), expected);
            if (index) {
                ComPtr<IMFMediaBuffer> earlier;
                assert(SUCCEEDED(held[(index - 1) % 2]->GetBufferByIndex(0, &earlier)));
                check(earlier.Get(), previous);
            }
            if (!index) {
                pin = out;
                first = expected;
            }
            previous = std::move(expected);
        }
        decoder.close();
        assert(!ref->Uninitialize());
        WelsDestroyDecoder(ref);
        check(pin.Get(), first);
        std::sort(dt.begin(), dt.end());
        printf("PASS OpenH264 %ux%u, %u exact NV12, feed median %.3f ms p95 %.3f ms\n", size.w, size.h,
               frames, dt[dt.size() / 2], dt[dt.size() * 95 / 100]);
    }
}
#endif
