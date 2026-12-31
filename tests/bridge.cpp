// Two native executables on loopback, with real H.264 fixture frames. Mac
// uses VideoToolbox, Windows uses the same software path as the desktop app.
// The two processes exchange no OS input and capture no desktop pixels.
#ifdef _WIN32
#include "../native/windows/codec.hpp"
constexpr unsigned platform = LD_WINDOWS;
#else
#include "../native/mac/codec.hpp"
constexpr unsigned platform = LD_MAC;
#endif
#include "../native/shared/nearby.hpp"
#include <thread>
#include <cstdio>
#include <fstream>
using namespace luma;
using namespace std::chrono_literals;
static LDEvent waitFor(Connection c, unsigned kind) {
    for (int n = 0; n < 2000; ++n) {
        LDEvent e{};
        while (ld_poll(c->s, &e)) {
            if (e.kind == kind)
                return e;
            assert(e.kind != LD_APPROVE && e.kind != LD_ENROLLED);
            if (e.kind == LD_END) {
                fprintf(stderr, "%s\n", e.text);
                abort();
            }
        }
        std::this_thread::sleep_for(5ms);
    }
    fprintf(stderr, "Timed out waiting for bridge event %u\n", kind);
    abort();
}
#ifdef LUMA_TEST_APPKIT_BRIDGE
void verifyAppKitKeys(const LDInput (&keys)[2][8]);
#endif
static void stream(Connection c, bool desktop) {
    std::ifstream file(platform == LD_MAC ? "target/mac-h264.bin" : "target/win-h264.bin", std::ios::binary);
    uint32_t length = 0;
    unsigned count = 0;
    auto begin = Clock::now();
    while (file.read((char*)&length, 4)) {
        assert(length && length < 8 * 1024 * 1024);
        Bytes bytes(length);
        assert(file.read((char*)bytes.data(), length));
        std::this_thread::sleep_until(begin +
                                      std::chrono::microseconds(1000000 * count / (desktop ? 30 : 60)));
        while (!ld_wants_frame(c->s)) {
            assert(Clock::now() - begin < 8s);
            std::this_thread::sleep_for(1ms);
        }
        assert(ld_video(c->s, bytes.data(), bytes.size(), 640, 360, LD_AVC, !count));
        ++count;
    }
    assert(count == 45);
    printf("sent %u frames\n", count);
    if (desktop) {
        // Keep only verified events from this synthetic session. Reuse the
        // actual received copy/paste pairs in an isolated AppKit responder.
        const auto deadline = Clock::now() + 8s;
        auto expect = [&](uint32_t kind, int x, int y) -> LDInput {
            while (Clock::now() < deadline) {
                Media msg;
                int r = ld_receive(c->s, &msg, 100);
                if (r < 0)
                    break;
                const auto& k = msg.input;
                if (!r || (k.kind != LD_KEY && k.kind != LD_IME))
                    continue;
                assert(k.kind == kind && k.x == x && k.y == y);
                return k;
            }
            fprintf(stderr, "Timed out waiting for a shortcut from the installed viewer\n");
            abort();
        };
        for (int modifier : {227, 226}) {
            expect(LD_KEY, modifier, 1);
            expect(LD_KEY, modifier, 0);
        }
        LDInput delivered[2][8]{};
        for (unsigned hand = 0; hand < 2; ++hand) {
            int command = hand == 0 ? 227 : 231;
            auto chord = [&](int key, LDInput* out) {
                for (auto input : {expect(LD_KEY, command, 1), expect(LD_KEY, key, 1), expect(LD_KEY, key, 0),
                                   expect(LD_KEY, command, 0)}) {
                    if (out)
                        *out++ = input;
                }
            };
            chord(44, nullptr);             // Spotlight
            chord(6, delivered[hand]);      // Copy
            chord(25, delivered[hand] + 4); // Paste
        }
        expect(LD_IME, 0, 0);
#ifdef LUMA_TEST_APPKIT_BRIDGE
        verifyAppKitKeys(delivered);
#endif
        puts("PASS installed Windows viewer -> Mac left/right Ctrl+Space/C/V -> Cmd+Space/C/V, "
             "Win -> Option, F7 -> IME");
        std::this_thread::sleep_for(150ms);
        return;
    }
    Media signal;
    for (int n = 0; n < 5; ++n) {
        if (ld_receive(c->s, &signal, 1000) == 1)
            break;
    }
    assert(signal.input.kind == LD_KEY && signal.input.x == (platform == LD_MAC ? 226 : 224));
}
static void display(Connection c, LDConfig cfg) {
    unsigned decoded = 0;
#ifdef _WIN32
    MediaRuntime media;
    assert(media);
    Device gpu;
    gpu.init();
    HWND window = CreateWindowW(L"STATIC", L"Luma test", WS_POPUP, 0, 0, 640, 360, nullptr, nullptr,
                                GetModuleHandleW(nullptr), nullptr);
    assert(window);
    Renderer renderer(gpu, window);
    Transform decoder(false, [&](IMFSample* sample, luma::Size coded) {
        ++decoded;
        return renderer.show(sample, coded, {640, 360});
    });
    assert(decoder.open(gpu, {640, 360}, cfg, LD_AVC, false, false));
#else
    (void)cfg;
    Decoder decoder([&](CVPixelBufferRef pixel) {
        assert(CVPixelBufferGetWidth(pixel) == 640 && CVPixelBufferGetHeight(pixel) == 360);
        ++decoded;
    });
#endif
    for (unsigned i = 0; i < 45; ++i) {
        Media f;
        int rc = ld_receive(c->s, &f, 1000);
        if (rc != 1)
            printf("receive=%d on %u, drops=%u\n", rc, i, ld_stats(c->s).dropped);
        assert(rc == 1);
#ifdef _WIN32
        auto sample = sampleWithBytes(f.data, f.len);
        assert(decoder.feed(sample.Get(), f.key, 0));
#else
        assert(decoder.feed(f));
#endif
    }
    assert(decoded == 45);
    c->input(LD_KEY, 227, 1);
    std::this_thread::sleep_for(150ms);
}
int main(int argc, char** argv) {
    if (argc != 5 && argc != 6)
        return 2;
    setbuf(stdout, nullptr);
    bool desktop = std::string(argv[1]) == "desktop";
    bool host = desktop || std::string(argv[1]) == "host", tcp = std::string(argv[3]) == "tcp";
    const bool punch = argc == 6;
    const unsigned port = unsigned(atoi(argv[2]));
    if (port < 50000 || port >= 59000 || (!host && std::string(argv[1]) != "viewer") ||
        (punch && (desktop || std::string(argv[5]) != "punch")))
        return 2;
    auto cfg = config(platform, 0, 5, LD_AVC, LD_MAP | (tcp ? unsigned(LD_TCP_ONLY) : 0u));
    // Run the same selection as the UI, remapping its two well-known
    // ports to a private test pair. Desktop viewers always dial directly.
    const auto address = "127.0.0.1:" + std::to_string(port);
    const auto reverse = punch ? "127.0.0.1:" + std::to_string(port + 1) : "";
    const auto selected = connectionPort(host, address, punch ? address : "");
    assert(selected == (host ? unsigned(LD_PORT) : punch ? 49326u : 0u));
    const unsigned local = host ? port : selected ? port + 1 : 0;
    const auto& peer = host ? reverse : address;
    Vault vault(ld_vault_open(nullptr, 0));
    if (desktop) {
        auto password = std::string("Loopback ") + argv[4] + " 测试 ";
        assert(ld_vault_configure(vault.get(), 1, password.c_str()));
    }
    for (int stage = 0; stage < (desktop ? 3 : 1); ++stage) {
        auto c = std::make_shared<Link>(ld_connect_bound(host, peer.c_str(), local, argv[4], cfg, vault.get(),
                                                         LD_PIN, host ? "127.0.0.1" : nullptr));
        assert(c->s);
        if (host) {
            waitFor(c, LD_READY);
            if (stage == 0) {
                auto request = waitFor(c, LD_APPROVE);
                assert(!(request.config.flags & LD_CAN_TRUST));
                ld_approve(c->s);
            } else if (stage == 1) {
                auto request = waitFor(c, LD_APPROVE);
                assert(request.config.flags & LD_CAN_TRUST);
                ld_grant(c->s);
                waitFor(c, LD_ENROLLED);
                assert(ld_vault_enroll(c->s, vault.get()));
            }
        }
        waitFor(c, LD_LIVE);
        assert(ld_stats(c->s).transport == (tcp ? 2 : 1));
        if (host)
            stream(c, desktop);
        else
            display(c, cfg);
        c->cancel();
        printf("PASS 45 frames, %s %s %s %s\n", platform == LD_MAC ? "mac" : "win", argv[1], argv[3],
               punch ? "punch" : "direct");
    }
}
