#include "../native/mac/codec.hpp"
#include "../native/shared/keyboard.hpp"
#include "mixed.hpp"
#include <atomic>
#include <thread>
#include <cstdio>
using namespace luma;
using namespace std::chrono_literals;

static LDEvent until(const Connection& c, unsigned kind) {
    auto end = Clock::now() + 10s;
    while (Clock::now() < end) {
        LDEvent e{};
        if (ld_poll(c->s, &e)) {
            if (e.kind == kind)
                return e;
            if (e.kind == LD_END) {
                fprintf(stderr, "unexpected end: %s\n", e.text);
                abort();
            }
        }
        std::this_thread::sleep_for(2ms);
    }
    fprintf(stderr, "timeout waiting for event %u\n", kind);
    abort();
}
static uint8_t gray(unsigned x, unsigned y, unsigned frame) {
    unsigned band = (x + frame * 9) % 512;
    if (band < 56 && y % 160 < 100)
        return 235;
    return 24 + ((x / 16 + y / 8) % 156);
}
static CVPixelBufferRef picture(luma::Size size, unsigned frame) {
    CVPixelBufferRef b = nullptr;
    auto attrs = @{(__bridge NSString*)kCVPixelBufferIOSurfacePropertiesKey : @{}};
    assert(CVPixelBufferCreate(nullptr, size.w, size.h, kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,
                               (__bridge CFDictionaryRef)attrs, &b) == noErr);
    CVPixelBufferLockBaseAddress(b, 0);
    auto luma = (uint8_t*)CVPixelBufferGetBaseAddressOfPlane(b, 0);
    auto row = CVPixelBufferGetBytesPerRowOfPlane(b, 0);
    for (unsigned y = 0; y < size.h; ++y) {
        for (unsigned x = 0; x < size.w; ++x)
            luma[y * row + x] = gray(x, y, frame);
    }
    memset(CVPixelBufferGetBaseAddressOfPlane(b, 1), 128,
           CVPixelBufferGetBytesPerRowOfPlane(b, 1) * size.h / 2);
    CVPixelBufferUnlockBaseAddress(b, 0);
    return b;
}
static void verify(CVPixelBufferRef b, luma::Size size, unsigned frame) {
    assert(CVPixelBufferGetWidth(b) >= size.w && CVPixelBufferGetHeight(b) >= size.h);
    CVPixelBufferLockBaseAddress(b, kCVPixelBufferLock_ReadOnly);
    auto pixels = (uint8_t*)CVPixelBufferGetBaseAddressOfPlane(b, 0);
    auto row = CVPixelBufferGetBytesPerRowOfPlane(b, 0);
    double error = 0;
    unsigned n = 0;
    for (unsigned y = 7; y < size.h; y += 29)
        for (unsigned x = 9; x < size.w; x += 31) {
            double diff = double(pixels[y * row + x]) - gray(x, y, frame);
            error += diff * diff;
            ++n;
        }
    CVPixelBufferUnlockBaseAddress(b, kCVPixelBufferLock_ReadOnly);
    double psnr = 10 * log10(255. * 255. / std::max(error / n, 1e-7));
    printf("sampled Y-PSNR %.1f dB ", psnr);
    assert(psnr > 26);
}

static void exercise(luma::Size size, unsigned fps, unsigned mbps, unsigned codec, bool tcp, unsigned frames,
                     bool mixed = false) {
    unsigned port = 50000 + arc4random_uniform(9000);
    std::string host = "127.0.0.1:" + std::to_string(port), peer = "127.0.0.1:" + std::to_string(port + 1);
    std::string pin = std::to_string(ld_pin());
    LDConfig cfg = {LD_MAC, size.w, fps, mbps, codec, (tcp ? LD_TCP_ONLY : 0u) | LD_MAP};
    if (mixed)
        cfg.flags |= LD_AUDIO | LD_CLIP;
    auto sender = std::make_shared<Link>(ld_start(1, peer.c_str(), port, pin.c_str(), cfg));
    assert(sender->s);
    until(sender, LD_READY);
    auto receiver = std::make_shared<Link>(ld_start(0, host.c_str(), port + 1, pin.c_str(), cfg));
    assert(receiver->s);
    until(sender, LD_APPROVE);
    ld_approve(sender->s);
    until(sender, LD_LIVE);
    auto live = until(receiver, LD_LIVE);
    printf("%ux%u @%u %s %s\n", size.w, size.h, fps, codec == LD_HEVC ? "HEVC" : "H264", live.text);
    assert(ld_stats(receiver->s).transport == (tcp ? 2 : 1));
    receiver->input(LD_KEY, 4, 1);
    Media key;
    assert(ld_receive(sender->s, &key, 1000) == 1 && key.input.kind == LD_KEY && key.input.x == 4);

    std::atomic<unsigned> encoded{0}, decoded{0}, failed{0};
    std::vector<std::atomic<Clock::time_point>> starts(frames);
    std::vector<double> ms;
    Encoder enc([&](const Bytes& b, unsigned c, bool key) {
        assert(c == codec);
        if (ld_video(sender->s, b.data(), b.size(), size.w, size.h, c, key))
            ++encoded;
        else
            ++failed;
    });
    assert(enc.prepare(size, cfg));
    Decoder dec([&](CVPixelBufferRef buffer) {
        unsigned i = decoded++;
        if (i < frames)
            ms.push_back(std::chrono::duration<double, std::milli>(Clock::now() - starts[i].load()).count());
        if (i == 0)
            verify(buffer, size, 0);
    });
    std::atomic<bool> done = false;
    std::thread display([&] {
        while (!done) {
            @autoreleasepool {
                Media f;
                int r = ld_receive(receiver->s, &f, 50);
                if (r < 0)
                    break;
                if (r && !dec.feed(f)) {
                    ++failed;
                    ld_request_key(receiver->s);
                }
            }
        }
    });
    std::thread extras;
    if (mixed)
        extras = std::thread(mixedMedia, sender, receiver, std::ref(done));
    auto begin = Clock::now();
    for (unsigned i = 0; i < frames; ++i) {
        @autoreleasepool {
            auto b = picture(size, i);
            std::this_thread::sleep_until(begin + std::chrono::microseconds(i * 1000000ull / fps));
            unsigned demand = 0;
            for (int j = 0; j < 200 && !demand; ++j) {
                if (enc.ready())
                    demand = ld_wants_frame(sender->s);
                if (!demand)
                    std::this_thread::sleep_for(1ms);
            }
            assert(demand);
            starts[i] = Clock::now();
            assert(enc.submit(b, CMTimeMake(i, fps), demand == 2, mbps * 1000));
            CVPixelBufferRelease(b);
        }
    }
    enc.flush();
    for (int j = 0; j < 200 && decoded < encoded; ++j)
        std::this_thread::sleep_for(10ms);
    double seconds = std::chrono::duration<double>(Clock::now() - begin).count();
    done = true;
    display.join();
    if (extras.joinable())
        extras.join();
    std::sort(ms.begin(), ms.end());
    printf("HW encode/decode %d/%d, %u encoded, %u decoded, %u errors, %.1f fps, p50/p95 %.2f/%.2f ms\n",
           enc.hardware(), dec.hardware(), encoded.load(), decoded.load(), failed.load(), decoded / seconds,
           ms.empty() ? 0 : ms[ms.size() / 2], ms.empty() ? 0 : ms[ms.size() * 95 / 100]);
    printf("video stats sent drops=%u received drops=%u\n", ld_stats(sender->s).dropped,
           ld_stats(receiver->s).dropped);
    assert(decoded == frames && failed == 0);
    receiver->cancel();
    sender->cancel();
}
int main(int argc, char** argv) {
    @autoreleasepool {
        setbuf(stdout, nullptr);
        for (auto k : codes) {
            if (k.mac >= 0)
                assert(fromMac(toMac(k.hid)) == int(k.hid));
            assert(fromScan(toScan(k.hid)) == int(k.hid));
        }
        int seconds = argc > 1 ? std::clamp(atoi(argv[1]), 1, 600) : 2;
        unsigned slow = 60u * seconds, fast = 120u * seconds;
        if (argc > 2 && std::string(argv[2]) == "displays") {
            // The virtual desktop dimensions are generated here, so the benchmark
            // never needs screen capture permission or a real display.
            for (unsigned n : {1u, 2u, 4u, 5u}) {
                const auto p = profiles[n];
                auto dimensions = virtualCanvas(p.maxEdge);
                assert(dimensions.w == p.maxEdge && dimensions.h * 16 == dimensions.w * 9);
                exercise(dimensions, p.fps, p.mbps, LD_HEVC, false, p.fps * seconds);
            }
            return 0;
        }
        if (argc > 2 && std::string(argv[2]) == "mixed") {
            for (bool tcp : {false, true})
                exercise({1920, 1080}, 120, 35, LD_AVC, tcp, fast, true);
            return 0;
        }
        exercise({1920, 1080}, 60, 18, LD_AVC, false, slow);
        exercise({1920, 1080}, 60, 18, LD_HEVC, true, slow);
        exercise({1920, 1080}, 120, 35, LD_AVC, false, fast);
        if (argc > 2)
            exercise({2560, 1440}, 120, 55, LD_HEVC, false, fast);
        exercise({3840, 2160}, 60, 55, LD_HEVC, false, slow);
        if (argc > 2)
            exercise({3840, 2160}, 120, 90, LD_HEVC, false, fast);
    }
    return 0;
}
