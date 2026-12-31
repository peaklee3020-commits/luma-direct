// Mac VideoToolbox -> Windows OpenH264 -> the production presentation and
// interpolation paths. The stream contains only manufactured test patterns.
#include <cstdio>
#include <fstream>
#ifdef __APPLE__
#include "../native/mac/codec.hpp"
#else
#include "../native/windows/codec.hpp"
#include "../native/windows/decode-order.hpp"
#include "../native/windows/yuv.hpp"
#include "../native/shared/motion.hpp"
#endif

#include "stripe-pattern.hpp"
using namespace luma;
using namespace stripeFixture;
static constexpr auto path = "target/stripe-replay.h264";
#ifdef __APPLE__
int main(int argc, char** argv) {
    @autoreleasepool {
        bool hevc = argc == 2 && !strcmp(argv[1], "--hevc");
        unsigned format = hevc ? LD_HEVC : LD_AVC;
        std::ofstream file(hevc ? "target/stripe-replay.hevc" : path, std::ios::binary);
        for (const auto size : sizes) {
            auto cfg = config(LD_WINDOWS, 0, size.w > 2000 ? 80 : 32, format, 0);
            unsigned written = 0;
            Encoder encoder([&](const Bytes& data, unsigned codec, bool key) {
                assert(codec == format && (written || key));
                uint32_t unit[2] = {uint32_t(data.size()), uint32_t(key)};
                assert(file.write(reinterpret_cast<char*>(unit), sizeof(unit)));
                assert(file.write(reinterpret_cast<const char*>(data.data()), data.size()));
                ++written;
            });
            assert(encoder.prepare(size, cfg));
            for (unsigned i = 0; i < frames; ++i) {
                CVPixelBufferRef frame = nullptr;
                auto attrs = @{
                    (__bridge NSString*)kCVPixelBufferIOSurfacePropertiesKey : @{},
                    (__bridge NSString*)kCVPixelBufferBytesPerRowAlignmentKey : @256
                };
                assert(!CVPixelBufferCreate(nullptr, size.w, size.h,
                                            kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,
                                            (__bridge CFDictionaryRef)attrs, &frame));
                assert(!CVPixelBufferLockBaseAddress(frame, 0));
                for (unsigned plane = 0; plane < 2; ++plane) {
                    auto ptr = static_cast<uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(frame, plane));
                    auto stride = CVPixelBufferGetBytesPerRowOfPlane(frame, plane);
                    assert(ptr && stride >= size.w);
                    for (unsigned y = 0; y < (size.h >> plane); ++y) {
                        auto row = ptr + stride * y;
                        memset(row + size.w, (i & 1) ? 250 : 4, stride - size.w);
                        if (plane)
                            memset(row, 128, size.w);
                        else
                            for (unsigned x = 0; x < size.w; ++x)
                                row[x] = uint8_t(grey(x, y, i));
                    }
                }
                assert(!CVPixelBufferUnlockBaseAddress(frame, 0));
                assert(encoder.submit(frame, CMTimeMake(i, 60), i % 11 == 0, cfg.mbps * 1000));
                CVPixelBufferRelease(frame);
            }
            encoder.flush();
            assert(written == frames && encoder.idle());
            printf("PASS Mac %ux%u, %u %s frames, hardware=%d\n", size.w, size.h, written,
                   hevc ? "HEVC" : "H.264", encoder.hardware());
        }
    }
}
#else
int main() {
    setbuf(stdout, nullptr);
    MediaRuntime runtime;
    assert(runtime);
    std::ifstream file(path, std::ios::binary);
    Device cpu;
    HWND window = CreateWindowW(L"STATIC", L"Stripe replay", WS_POPUP, 0, 0, 640, 360, nullptr, nullptr,
                                GetModuleHandleW(nullptr), nullptr);
    assert(window);
    Renderer renderer(cpu, window);
    for (const auto size : sizes) {
        auto cfg = config(LD_WINDOWS, 0, size.w > 2000 ? 80 : 32, LD_AVC, 0);
        NVPicture older, newer, mid;
        unsigned count = 0, generated = 0;
        const size_t area = size_t(size.w) * size.h;
        DecoderQueue waiting;
        auto check = [&](const NVPicture& image, bool predicted) {
            assert(image.data.size() == area * 3 / 2 && renderer.rgb.size() == area);
            for (size_t i = area; i < image.data.size(); ++i)
                assert(std::abs(int(image.data[i]) - 128) <= 2);
            // Look just inside each moving tile, so that compression at a
            // high-contrast edge cannot conceal or simulate a shifted row.
            for (unsigned y = 0; y < size.h; ++y) {
                if (y % 48 < 4 || y % 48 >= 44)
                    continue;
                for (unsigned x = 5; x < size.w; x += 17) {
                    auto column = (x + count * 8) % 64;
                    if (column < 6 || column > 57)
                        continue;
                    auto i = y * size.w + x;
                    auto actual = image.data[i];
                    if (!predicted)
                        assert(std::abs(int(actual) - int(grey(x, y, count))) <= 22);
                    const auto uv = image.data.data() + area + (y / 2) * size.w + (x & ~1u);
                    assert(renderer.rgb[i] == color::pixel(actual, uv));
                }
            }
        };
        Transform decoder(false, [&](IMFSample* frame, Size coded) {
            auto submission = waiting.take(frame);
            assert(submission && !submission->skipped && (count || submission->key));
            renderer.setCompatibility((count / 4) % 2 != 0);
            assert(renderer.readNV12(frame, coded, size, newer));
            if (count && motion::halfway(older, newer, mid)) {
                assert(renderer.showGenerated(mid, size));
                check(mid, true);
                ++generated;
            }
            assert(renderer.show(frame, coded, size));
            check(newer, false);
            std::swap(older, newer);
            ++count;
            return true;
        });
        assert(decoder.open(cpu, size, cfg, LD_AVC, false, false));
        assert(decoder.path(false) == VideoPath::OpenH264);
        for (unsigned i = 0; i < frames; ++i) {
            uint32_t unit[2]{};
            assert(file.read(reinterpret_cast<char*>(unit), sizeof(unit)));
            assert(unit[0] && unit[0] <= 8 * 1024 * 1024 && unit[1] <= 1);
            Bytes bytes(unit[0]);
            assert(file.read(reinterpret_cast<char*>(bytes.data()), unit[0]));
            auto sample = sampleWithBytes(bytes.data(), bytes.size());
            assert(waiting.push(Clock::now(), unit[1] != 0, decoder.nextTimestamp()));
            assert(sample && decoder.feed(sample.Get(), unit[1] != 0, 0));
        }
        assert(waiting.empty() && count == frames);
        assert(generated);
        printf("PASS Windows %ux%u, %u OpenH264 frames + %u interpolated, no chroma or row mismatch\n",
               size.w, size.h, count, generated);
    }
    assert(file.peek() == std::ifstream::traits_type::eof());
    assert(DestroyWindow(window));
}
#endif
