// VideoToolbox input is generated directly in memory, no desktop capture.
#include "../native/mac/codec.hpp"
#include "../native/mac/display-wait.hpp"
#include "display-bridge.hpp"

using namespace bridge;
static CVPixelBufferRef picture(luma::Size size, unsigned step, bool bright) {
    CVPixelBufferRef pixel = nullptr;
    auto attrs = @{(__bridge NSString*)kCVPixelBufferIOSurfacePropertiesKey : @{}};
    assert(!CVPixelBufferCreate(nullptr, size.w, size.h, kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,
                                (__bridge CFDictionaryRef)attrs, &pixel));
    assert(!CVPixelBufferLockBaseAddress(pixel, 0));
    auto y = static_cast<uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(pixel, 0));
    auto uv = static_cast<uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(pixel, 1));
    auto sy = CVPixelBufferGetBytesPerRowOfPlane(pixel, 0);
    auto suv = CVPixelBufferGetBytesPerRowOfPlane(pixel, 1);
    for (unsigned j = 0; j < size.h; j += 2) {
        for (unsigned start : {0u, size.w / 2}) {
            auto color = tile(step, start > 0, j >= size.h / 2);
            memset(y + start, color.y, size.w / 2);
            memset(y + sy + start, color.y, size.w / 2);
            for (unsigned i = start; i < start + size.w / 2; i += 2) {
                uv[i] = color.u;
                uv[i + 1] = color.v;
            }
        }
        // Alternate a small greyscale marker. Repainting one cached
        // picture cannot satisfy the moving-frame assertion on the viewer.
        if (j < 96) {
            memset(y, bright ? 208 : 48, 96);
            memset(y + sy, bright ? 208 : 48, 96);
            memset(uv, 128, 96);
        }
        y += sy * 2;
        uv += suv;
    }
    assert(!CVPixelBufferUnlockBaseAddress(pixel, 0));
    return pixel;
}
static void sendScreen(Pair& pair, unsigned step) {
    auto s = pair.link->s;
    const auto size = dimensions(pair.edge, step);
    const auto screens = directory(pair.edge, step);
    const bool last = step + 1 == route.size();
    auto frames = std::array{picture(size, step, false), picture(size, step, true)};
    std::atomic<unsigned> sent = 0, keys = 0;
    Encoder encoder([&](const Bytes& bytes, unsigned codec, bool key) {
        assert(codec == LD_AVC && (sent || key));
        bool accepted = ld_video(s, bytes.data(), bytes.size(), size.w, size.h, codec, key);
        if (accepted) {
            ++sent;
            if (key)
                ++keys;
        }
        return accepted;
    });
    assert(encoder.prepare(size, pair.cfg));
    assert(ld_publish_displays(s, &screens));
    assert(ld_display_revision(s) == step + 1 && ld_displays(s).active == route[step]);
    constexpr LDInput expected[] = {{LD_KEY, 227, 1}, {LD_KEY, 44, 1}, {LD_KEY, 44, 0}, {LD_KEY, 227, 0}};
    unsigned submitted = 0, received = 0;
    auto next = Clock::now();
    const auto deadline = next + 15s;
    for (;;) {
        if (Clock::now() > deadline) {
            fprintf(stderr, "Host timeout on screen %u, submitted %u sent %u keys %u inputs %u\n", step,
                    submitted, sent.load(), keys.load(), received);
            abort();
        }
        Media input;
        while (ld_receive(s, &input, 0) == 1) {
            if (input.input.kind == LD_RESET)
                continue;
            assert(last && received < std::size(expected) && input.input_revision == step + 1);
            auto key = expected[received++];
            assert(key.kind == input.input.kind && key.x == input.input.x && key.y == input.input.y);
        }
        if (last && received == std::size(expected))
            break;
        if (auto request = ld_take_display(s)) {
            assert(!last && request == route[step + 1]);
            break;
        }
        if (Clock::now() >= next && encoder.ready()) {
            if (auto demand = ld_wants_frame(s)) {
                assert(encoder.submit(frames[submitted % 2], CMTimeMake(submitted, 60),
                                      !submitted || demand == 2, pair.cfg.mbps * 1000));
                ++submitted;
                next = Clock::now() + 17ms;
            }
        }
        std::this_thread::sleep_for(1ms);
    }
    encoder.flush();
    for (auto frame : frames)
        CVPixelBufferRelease(frame);
    assert(sent >= 4 && keys);
    printf("VideoToolbox hw=%d revision=%u id=%u %ux%u sent=%u IDR=%u\n", int(encoder.hardware()), step + 1,
           route[step], size.w, size.h, sent.load(), keys.load());
}
int main(int argc, char** argv) {
    @autoreleasepool {
        Pair pair(argc, argv);
        if (pair.edge == 3840 && std::string(argv[2]) == "quic") {
            luma::screen::DisplayWait wait;
            const std::atomic<bool> closing{false};
            for (int i = 0; i < 21; ++i) {
                wait.send(pair.link, pair.cfg, false, closing);
                std::this_thread::sleep_for(1s);
            }
            assert(pair.link->width == 960 && pair.link->height == 540);
        }
        for (unsigned step = 0; step < route.size(); ++step)
            sendScreen(pair, step);
        puts("PASS Mac received synthetic Command+Space on last screen, no IME or stale input");
        pair.link->cancel();
    }
}
