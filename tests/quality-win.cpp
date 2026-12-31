// Windows software decoder and the application's actual GDI paint path.
// Only our own in-memory 32-bit surface is inspected.
#include "../native/windows/codec.hpp"
#include "quality-common.hpp"
#include "windows-video.hpp"
using namespace quality;
int main(int argc, char** argv) {
    assert(argc == 4);
    setbuf(stdout, nullptr);
    MediaRuntime runtime;
    assert(runtime);
    videoPlanes();
    Device cpu;
    const auto port = unsigned(atoi(argv[1]));
    const bool sharp = atoi(argv[3]) != 0;
    auto cfg =
        config(LD_WINDOWS, test_canvas::profile, test_canvas::mbps, LD_AVC, sharp ? unsigned(LD_SHARP) : 0u);
    auto address = "127.0.0.1:" + std::to_string(port);
    auto c = std::make_shared<Link>(ld_start(0, address.c_str(), port + 1, argv[2], cfg));
    auto remote = wait(c, LD_LIVE).config;
    assert(remote.max_edge == w && remote.mbps == test_canvas::mbps && remote.fps == 60);
    assert(ld_stats(c->s).transport == 1);
    const auto reference = quality::read("target/quality-page.bgra");
    auto expected = reference;
    HWND window = CreateWindowW(L"STATIC", L"Luma RGB test", WS_POPUP, 0, 0, w, h, nullptr, nullptr,
                                GetModuleHandleW(nullptr), nullptr);
    assert(window);
    Renderer viewer(cpu, window);
    HDC dc = CreateCompatibleDC(nullptr);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biPlanes = 1;
    void* bits = nullptr;
    auto dib = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    assert(dc && dib && bits);
    auto prev = SelectObject(dc, dib);
    unsigned decoded = 0, exact = 0;
    uint64_t error = 0, channels = 0;
    Transform decoder(false, [&](IMFSample* sample, luma::Size coded) {
        ++decoded;
        return viewer.show(sample, coded, {w, h});
    });
    assert(decoder.open(cpu, {w, h}, cfg, LD_AVC, false, false));
    auto start = Clock::now();
    for (int i = 0; i < count; ++i) {
        Media f;
        assert(ld_receive(c->s, &f, 3000) == 1);
        if (i == 0)
            start = Clock::now();
        draw(expected, reference, i);
        assert(f.width == w && f.height == h);
        if (f.codec == LD_RGB) {
            assert(sharp && f.len == expected.size() * 4 && !memcmp(f.data, expected.data(), f.len));
            assert(viewer.showStill(f));
            ++exact;
        } else {
            auto packet = sampleWithBytes(f.data, f.len);
            assert(f.codec == LD_AVC && decoder.feed(packet.Get(), f.key, 0));
        }
        assert(decoded + exact == unsigned(i + 1));
        assert(viewer.paintTo(dc, w, h));
        GdiFlush();
        const auto got = (const uint32_t*)bits;
        if (i == 101)
            quality::write(sharp ? "target/quality-new.bgra" : "target/quality-old.bgra", got);
        if (i == 101)
            quality::write("target/quality-source.bgra", expected.data());
        if (f.codec == LD_RGB) {
            for (int p = 0; p < w * h; ++p)
                assert(((got[p] ^ expected[p]) & 0xffffff) == 0);
        }
        for (int y = px(36); y < px(1008); y += 2)
            for (int x = px(238); x < px(1120); x++) {
                const int p = y * w + x;
                if ((expected[p] & 0xffffff) == 0x161616)
                    continue;
                for (int bit = 0; bit < 24; bit += 8) {
                    error += abs(int(got[p] >> bit & 255) - int(expected[p] >> bit & 255));
                    ++channels;
                }
            }
    }
    auto st = ld_stats(c->s);
    printf("Windows %dx%d GDI: %u H.264, %u pixel-exact RGB, glyph MAE %.3f, active %.2f fps incl. checks, "
           "RTT %u ms, dropped %u\n",
           w, h, decoded, exact, double(error) / channels,
           (count - 1) / std::chrono::duration<double>(Clock::now() - start).count(), st.rtt_ms, st.dropped);
    assert(channels > 0 && !st.dropped);
    std::ofstream record(sharp ? "target/quality-new.txt" : "target/quality-old.txt");
    record << decoded << " " << exact << " " << error << " " << channels << " " << st.dropped << " "
           << remote.mbps << "\n";
    SelectObject(dc, prev);
    DeleteObject(dib);
    DeleteDC(dc);
    DestroyWindow(window);
    if (sharp)
        assert(exact >= unsigned(count / 2) && double(error) / channels < 7);
    return 0;
}
