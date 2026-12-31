// A disposable signing key and six synthetic artifacts are made by test-updates.sh.
// Neither installed user data nor the production signing key are used.
#include "../native/shared/update-ui.hpp"
#include <fstream>
#include <cassert>
#include <iostream>
using namespace luma::updates;
using namespace std::chrono_literals;

static Snapshot wait(const Client& c) {
    auto deadline = std::chrono::steady_clock::now() + 15s;
    while (c.read().working()) {
        assert(std::chrono::steady_clock::now() < deadline);
        std::this_thread::sleep_for(1ms);
    }
    return c.read();
}

struct Fake : Prepared {};
int main() {
    assert(allowedHost("api.github.com"));
    assert(allowedHost("release-assets.githubusercontent.com"));
    assert(!allowedHost("github.com.evil.invalid"));
    assert(!allowedHost("unknown.githubusercontent.com"));
    Snapshot offer{};
    offer.phase = Phase::Available;
    assert(shouldCheck(90000, 100, true, offer));
    assert(!shouldCheck(90000, 100, false, offer));
    for (auto phase : {Phase::Checking, Phase::Downloading, Phase::Preparing, Phase::Ready}) {
        offer.phase = phase;
        assert(!shouldCheck(90000, 100, true, offer));
    }
    assert(!describe(offer, true).enabled);
    assert(describe(offer, false).enabled);
    assert(!due(86400, 100, false));
    assert(!due(86400, 100, true));
    assert(due(86500, 100, true));
    assert(due(100, 0, true));
    assert(due(100, 86400, true));
    auto base = "https://github.com/peaklee3020-commits/luma-direct/releases/download/v2.0.0/";
    for (unsigned platform : {LD_MAC, LD_WINDOWS}) {
        for (std::string mode : {"ok", "offline", "bad-signature", "wrong-hash", "truncated", "bad-manifest",
                                 "no-space", "oversize", "cancel", "staging-failure"}) {
            std::atomic<int> calls{}, attempts{};
            std::atomic<bool> ready{};
            auto fetch = [&](const std::string& url, Sink& sink) {
                calls++;
                if (mode == "offline")
                    return false;
                std::string name;
                if (calls == 1) {
                    assert(url ==
                           "https://api.github.com/repos/peaklee3020-commits/luma-direct/releases/latest");
                    while (!ready && !sink.cancelled())
                        std::this_thread::sleep_for(1ms);
                    if (sink.cancelled())
                        return false;
                    name = "metadata";
                } else {
                    assert(url.starts_with(base));
                    name = url.substr(strlen(base));
                    assert(name.find_first_of("/\\?%#") == std::string::npos);
                }
                std::ifstream file(name, std::ios::binary);
                assert(file.is_open());
                luma::Bytes bytes{std::istreambuf_iterator<char>(file), {}};
                bool payload = name.ends_with(".exe") || name.ends_with(".dmg");
                if (mode == "bad-manifest" && name.ends_with(".txt"))
                    bytes.back() ^= 1;
                if (mode == "bad-signature" && name.ends_with(".sig"))
                    bytes.back() ^= 1;
                if (mode == "wrong-hash" && payload)
                    bytes[0] ^= 1;
                if (mode == "truncated" && payload)
                    bytes.pop_back();
                if (mode == "oversize" && payload)
                    bytes.push_back(0);
                return sink.write(bytes.data(), bytes.size());
            };
            auto stage = [&](const LDUpdateInfo& info, const luma::Bytes& bytes, const Hash&,
                             const Cancel&) -> Staged {
                attempts++;
                assert(info.size == bytes.size());
                assert(std::string(info.asset) == std::string(bytes.begin(), bytes.end()));
                if (mode == "no-space")
                    return {nullptr, Failure::Location};
                if (mode == "staging-failure")
                    return {nullptr, Failure::Install};
                return {std::make_shared<Fake>()};
            };
            Client client(platform, fetch, stage);
            assert(!client.download());
            assert(client.check());
            if (mode != "offline") {
                assert(!client.check());
                assert(!client.download());
                if (mode == "cancel")
                    client.cancel();
            }
            ready = true;
            auto s = wait(client);
            if (mode == "cancel") {
                assert(s.phase == Phase::Idle);
                continue;
            }
            if (mode == "offline") {
                assert(s.failure == Failure::Network);
                continue;
            }
            assert(s.phase == Phase::Available && calls == 1 && attempts == 0);
            assert(client.download());
            s = wait(client);
            if (mode == "ok") {
                assert(s.phase == Phase::Ready && s.prepared && attempts == 1);
                assert(!client.check() && !client.download());
            } else {
                assert(s.phase == Phase::Failed && !s.prepared);
                if (mode == "no-space" || mode == "staging-failure") {
                    assert(attempts == 1);
                } else {
                    assert(attempts == 0);
                    if (mode == "bad-manifest" || mode == "bad-signature")
                        assert(calls <= 3);
                }
            }
        }
    }
    std::cout
        << "Both platforms verified. Auto-check timing, integrity, staging, failures and cancellation OK\n";
}
