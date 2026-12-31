// VideoToolbox to VideoToolbox with two localhost sockets around a delay line.
// This test uses a fixed number of 60 Hz source slots: no catch-up frames.
#define main otherVideoTests
#include "stream.mm"
#undef main
#include "scroll.hpp"
int main(int argc, char** argv) {
    @autoreleasepool {
        assert(argc == 7 || (argc == 8 && std::string(argv[7]) == "scroll"));
        std::unique_ptr<scrolling::Page> page;
        if (argc == 8)
            page = std::make_unique<scrolling::Page>();
        const bool retry = std::string(argv[6]) == "retry";
        unsigned hostPort = atoi(argv[1]), reserved = atoi(argv[2]), target = atoi(argv[3]),
                 viewerPort = atoi(argv[4]), seconds = atoi(argv[5]);
        assert(hostPort > 1024 && reserved > 1024 && target > 1024 && viewerPort > 1024 && seconds >= 5 &&
               seconds <= 120);
        auto pin = std::to_string(ld_pin());
        auto ip = [](unsigned port) { return "127.0.0.1:" + std::to_string(port); };
        auto cfg = config(LD_MAC, 0, 18, LD_AVC, LD_TCP_ONLY | LD_ADAPTIVE);
        auto h = std::make_shared<Link>(ld_start(1, ip(reserved).c_str(), hostPort, pin.c_str(), cfg));
        until(h, LD_READY);
        cfg.platform = LD_WINDOWS;
        auto v = std::make_shared<Link>(ld_start(0, ip(target).c_str(), viewerPort, pin.c_str(), cfg));
        until(h, LD_APPROVE);
        ld_approve(h->s);
        until(h, LD_LIVE);
        until(v, LD_LIVE);
        luma::Size dim{1920, 1080};
        std::atomic<unsigned> encoded{0}, decoded{0}, failed{0};
        std::atomic<bool> done{false};
        std::vector<double> gaps;
        std::vector<Clock::time_point> samples(seconds * 60);
        std::vector<double> latency;
        std::vector<unsigned> source(seconds * 60);
        std::atomic<uint64_t> bytes{0};
        std::mutex times;
        Clock::time_point previous;
        Encoder enc([&](const Bytes& b, unsigned codec, bool key) {
            bytes += b.size();
            if (ld_video(h->s, b.data(), b.size(), dim.w, dim.h, codec, key))
                ++encoded;
            else
                ++failed;
        });
        assert(enc.prepare(dim, cfg));
        Decoder dec([&](CVPixelBufferRef frame) {
            auto now = Clock::now();
            std::lock_guard guard(times);
            unsigned i = decoded++;
            latency.push_back(std::chrono::duration<double, std::milli>(now - samples[i]).count());
            if (i)
                gaps.push_back(std::chrono::duration<double, std::milli>(now - previous).count());
            previous = now;
            if (page)
                page->measure(frame, source[i]);
        });
        std::thread sink([&] {
            while (!done) {
                @autoreleasepool {
                    Media f;
                    auto r = ld_receive(v->s, &f, 40);
                    if (r < 0)
                        break;
                    if (r && !dec.feed(f))
                        ++failed;
                }
            }
        });
        auto start = Clock::now();
        unsigned count = 0, gpuWait = 0, networkWait = 0;
        for (unsigned i = 0; i < seconds * 60; ++i) {
            @autoreleasepool {
                auto pic = page ? page->next(i) : picture(dim, i);
                std::this_thread::sleep_until(start + std::chrono::microseconds(i * 1000000ull / 60));
                auto deadline = start + std::chrono::microseconds((i + 1) * 1000000ull / 60) - 1800us;
                auto now = Clock::now();
                auto demand = enc.ready() ? ld_wants_frame(h->s) : 0;
                while (retry && !demand && Clock::now() + 2ms < deadline) {
                    std::this_thread::sleep_for(2ms);
                    demand = enc.ready() ? ld_wants_frame(h->s) : 0;
                }
                if (!demand) {
                    if (enc.ready())
                        ++networkWait;
                    else
                        ++gpuWait;
                }
                auto stat = ld_stats(h->s);
                if (demand) {
                    {
                        std::lock_guard guard(times);
                        source[count] = i;
                        samples[count++] = now;
                    }
                    assert(enc.submit(pic, CMTimeMake(i, 60), demand == 2, stat.target_kbps));
                }
                CVPixelBufferRelease(pic);
                if (i % 60 == 59)
                    printf("t=%2us received=%3u rtt=%3u ms target=%5u kbps\n", i / 60 + 1, decoded.load(),
                           stat.rtt_ms, stat.target_kbps);
            }
        }
        enc.flush();
        for (int i = 0; i < 120 && decoded < encoded; ++i)
            std::this_thread::sleep_for(10ms);
        done = true;
        sink.join();
        assert(decoded == encoded && decoded == count && !failed && decoded > 2);
        if (page) {
            printf("Scroll H.264 HW %d/%d, actual %.2f Mbps, sampled Y-PSNR %.2f dB\n", enc.hardware(),
                   dec.hardware(), bytes.load() * 8.0 / 1e6 / seconds, page->lumaPsnr());
            assert(page->lumaPsnr() > 20);
        }
        std::sort(gaps.begin(), gaps.end());
        std::sort(latency.begin(), latency.end());
        printf("Capture slots skipped: encoder %u, network %u, retries %s\n", gpuWait, networkWait,
               retry ? "enabled" : "disabled");
        printf("Shaped TCP 1080p60  %u/%u frames decoded  %.2f fps  gap p50/p95 %.2f/%.2f ms  "
               "capture-to-decode p50/p95 %.2f/%.2f ms  final target %u kbps\n",
               decoded.load(), seconds * 60, decoded / double(seconds), gaps[gaps.size() / 2],
               gaps[gaps.size() * 95 / 100], latency[latency.size() / 2], latency[latency.size() * 95 / 100],
               ld_stats(h->s).target_kbps);
        v->cancel();
        h->cancel();
    }
    return 0;
}
