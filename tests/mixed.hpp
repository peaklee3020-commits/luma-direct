#pragma once
// All media is synthetic. This worker never opens hardware devices, emits
// native input, or touches any system clipboard.
#include "../native/shared/access.hpp"
#include "../native/shared/sound.hpp"
#include <thread>
#include <cstdio>
namespace luma {
inline void mixedMedia(Connection desktop, Connection remote, std::atomic<bool>& done) {
    using namespace std::chrono_literals;
    SoundSender tx(desktop);
    SoundReceiver rx(remote);
    assert(tx.ready() && rx.ready());
    std::string down(850000, 'c'), up(990000, 'd');
    unsigned tick = 0, moves = 0, keys = 0, verified = 0, batches = 0;
    std::vector<double> arrival;
    auto start = Clock::now();
    std::vector<Clock::time_point> sent;
    std::array<float, stereoSamples> output{};
    double energy = 0;
    auto drain = [&] {
        for (;;) {
            Media event;
            int result = ld_receive(desktop->s, &event, 0);
            assert(result >= 0);
            if (!result)
                break;
            if (event.input.kind == LD_DELTA) {
                // Back-to-back relative moves can be coalesced while the
                // writer is busy. Check the actual displacement and charge
                // each original move from its own timestamp.
                const auto dx = event.input.x;
                assert(dx > 0 && event.input.y == -dx && size_t(dx) <= sent.size() - moves);
                auto now = Clock::now();
                for (int i = 0; i < dx; ++i)
                    arrival.push_back(std::chrono::duration<double, std::milli>(now - sent[moves++]).count());
            } else {
                assert(event.input.kind == LD_KEY && event.input.x == 225 &&
                       event.input.y == int((keys % 2) == 0));
                ++keys;
            }
        }
        for (auto& c : {remote, desktop}) {
            ClipItem item;
            if (!ld_copy_read(c->s, &item))
                continue;
            auto& expected = c == remote ? down : up;
            assert(item.kind == LD_TEXT && item.len == expected.size() &&
                   !memcmp(item.data, expected.data(), item.len));
            ld_copy_result(c->s, item.serial, 1);
            ++verified;
        }
    };
    while (!done) {
        if (tick % 5 == 0) {
            for (unsigned i = 0; i < blockFrames; ++i) {
                float t = 6.2831853f * i / blockFrames;
                tx.frame(.25f * std::sin(5 * t), .1f * std::sin(9 * t));
            }
            rx.render(output.data(), blockFrames);
            for (auto v : output)
                energy += v * v;
        }
        sent.push_back(Clock::now());
        remote->input(LD_DELTA, 1, -1);
        if (tick % 250 == 0) {
            remote->input(LD_KEY, 225, 1);
            remote->input(LD_KEY, 225, 0);
        }
        if (tick % 1000 == 150) {
            assert(verified == batches * 2);
            down[0] = char('a' + batches % 24);
            up[0] = char('B' + batches % 24);
            assert(ld_copy_send(desktop->s, LD_TEXT, (const uint8_t*)down.data(), down.size()));
            assert(ld_copy_send(remote->s, LD_TEXT, (const uint8_t*)up.data(), up.size()));
            ++batches;
        }
        drain();
        std::this_thread::sleep_until(start + 2ms * ++tick);
    }
    for (unsigned i = 0;
         i < 1000 && (moves < tick || verified < batches * 2 || keys < 2 * ((tick + 249) / 250)); ++i) {
        drain();
        std::this_thread::sleep_for(2ms);
    }
    assert(moves == tick && !arrival.empty() && keys == 2 * ((tick + 249) / 250));
    assert(verified == 2 * batches && batches > 0);
    auto received = remote->soundPackets.load(), encoded = desktop->soundPackets.load();
    assert(energy > tick && received >= encoded * .95);
    std::sort(arrival.begin(), arrival.end());
    printf("Mixed: %u/%u Opus blocks decoded, %u/%u moves, %u keys, input p50/p95 %.2f/%.2f ms, %u clipboard "
           "transfers (%llu bytes)\n",
           received, encoded, moves, tick, keys, arrival[moves / 2], arrival[moves * 95 / 100], verified,
           (unsigned long long)batches * (up.size() + down.size()));
}
} // namespace luma
