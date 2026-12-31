// Generate or consume the fixture used by tests/windows-video.cpp.
#include "../native/mac/codec.hpp"
#include <fstream>
using namespace luma;
int main(int argc, char** argv) {
    @autoreleasepool {
        if (argc > 1) {
            std::ifstream input(argv[1], std::ios::binary);
            uint32_t len = 0;
            unsigned total = 0, rendered = 0;
            Decoder dec([&](CVPixelBufferRef image) {
                assert(CVPixelBufferGetWidth(image) >= 640);
                if (!rendered) {
                    CVPixelBufferLockBaseAddress(image, kCVPixelBufferLock_ReadOnly);
                    auto p = (uint8_t*)CVPixelBufferGetBaseAddressOfPlane(image, 0);
                    assert(abs(64 - int(p[10])) < 15 && abs(210 - int(p[125])) < 15);
                    CVPixelBufferUnlockBaseAddress(image, kCVPixelBufferLock_ReadOnly);
                }
                ++rendered;
            });
            while (input.read((char*)&len, 4) && len > 0 && len <= 8 * 1024 * 1024) {
                Bytes bytes(len);
                if (!input.read((char*)bytes.data(), len))
                    return 3;
                LDMedia frame{};
                frame.data = bytes.data();
                frame.len = bytes.size();
                frame.width = 640;
                frame.height = 360;
                frame.key = !total;
                frame.codec = LD_AVC;
                assert(dec.feed(frame));
                ++total;
            }
            printf("Windows -> macOS decoded %u/%u frames\n", rendered, total);
            assert(total >= 43 && total == rendered);
            return 0;
        }
        std::ofstream file("target/mac-h264.bin", std::ios::binary);
        unsigned encoded = 0;
        Encoder enc([&](const Bytes& data, unsigned codec, bool key) {
            assert(codec == LD_AVC && (key || encoded));
            uint32_t len = (uint32_t)data.size();
            file.write((char*)&len, 4);
            file.write((char*)data.data(), len);
            ++encoded;
        });
        auto cfg = config(LD_WINDOWS, 0, 5, LD_AVC, LD_MAP);
        assert(enc.prepare({640, 360}, cfg));
        for (int i = 0; i < 45; ++i) {
            CVPixelBufferRef pixel = nullptr;
            auto attrs = @{(__bridge NSString*)kCVPixelBufferIOSurfacePropertiesKey : @{}};
            assert(!CVPixelBufferCreate(nullptr, 640, 360, kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,
                                        (__bridge CFDictionaryRef)attrs, &pixel));
            CVPixelBufferLockBaseAddress(pixel, 0);
            auto p = (uint8_t*)CVPixelBufferGetBaseAddressOfPlane(pixel, 0);
            auto stride = CVPixelBufferGetBytesPerRowOfPlane(pixel, 0);
            for (unsigned y = 0; y < 360; y++)
                for (unsigned x = 0; x < 640; x++)
                    p[y * stride + x] = uint8_t(((x + 4 * i) / 100 % 2) ? 210 : 64);
            memset(CVPixelBufferGetBaseAddressOfPlane(pixel, 1), 128,
                   CVPixelBufferGetBytesPerRowOfPlane(pixel, 1) * 180);
            CVPixelBufferUnlockBaseAddress(pixel, 0);
            assert(enc.submit(pixel, CMTimeMake(i, 60), !i, 5000));
            CVPixelBufferRelease(pixel);
        }
        enc.flush();
        printf("macOS H264 frames encoded %u\n", encoded);
        assert(encoded == 45);
    }
}
