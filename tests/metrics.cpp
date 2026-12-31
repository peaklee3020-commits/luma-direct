#include "../native/mac/metrics.hpp"
#include <cassert>
#include <cstdio>
#include <string>

int main() {
    using namespace luma;
    using namespace std::chrono_literals;
    LocalMetrics meter;
    auto output = std::tmpfile();
    assert(output);
    auto t = Clock::now();
    LDStats stats{};
    stats.viewer_fps = 60;
    stats.viewer_decoded = 61;
    stats.viewer_generated = 2;
    stats.viewer_work_us = 405;
    stats.rtt_ms = 7;
    stats.path_rtt_ms = 4;
    stats.netbird = 2;
    stats.rgb_fps = 52;
    stats.detail_version = 7;
    stats.first_percent = 42;
    stats.route = 1;
    stats.routes = 3;
    stats.switches = 2;
    stats.origin_rtt_us = 24321;
    stats.route_rtt_us = 702;
    stats.transport = 1;
    stats.modern = 1;
    meter.sample(t, stats, true, 1920, 1080, LD_AVC, true, true, 58);
    assert(std::ftell(output) == 0);
    meter.enable(output, t);
    meter.sample(t, stats, true, 1920, 1080, LD_AVC, true, true, 58);
    auto n = std::ftell(output);
    assert(n > 0);
    meter.sample(t + 250ms, stats, true, 1920, 1080, LD_AVC, true, true, 58);
    assert(std::ftell(output) == n);
    meter.sample(t + 1060ms, stats, true, 1920, 1080, LD_AVC, true, true, 58);
    assert(std::ftell(output) > n);
    std::rewind(output);
    char row[1024];
    assert(std::fgets(row, sizeof(row), output));
    std::string data(row);
    assert(data.starts_with("perf ms=0 ") && data.ends_with("\n"));
    assert(data.find("show=60 gen=2 decode=61 work_us=405") != std::string::npos);
    assert(data.find("capture=58") != std::string::npos && data.find("rtt=7 ") != std::string::npos);
    assert(data.find("path_ms=4 netbird=2 rgb_fps=52") != std::string::npos);
    assert(data.find("detail_version=7 first_percent=42") != std::string::npos);
    assert(data.find("route=1 routes=3 switches=2 origin_us=24321 selected_us=702") != std::string::npos);
    assert(data.find_first_not_of("abcdefghijklmnopqrstuvwxyz_0123456789= \n") == std::string::npos);
    std::fseek(output, 0, SEEK_END);
    auto previous = std::ftell(output);
    LDWebStats web{};
    meter.browser(t + 2s, web);
    assert(std::ftell(output) == previous);
    web.tcp = 2;
    web.tls = web.pages = 1;
    meter.browser(t + 4s, web);
    auto changed = std::ftell(output);
    assert(changed > previous);
    meter.browser(t + 8s, web);
    assert(std::ftell(output) == changed);
    std::fseek(output, previous, SEEK_SET);
    assert(std::fgets(row, sizeof(row), output));
    assert(std::string(row) == "web ms=4000 tcp=2 tls=1 pages=1 verified=0 denied=0 offers=0 busy=0\n");
    std::fclose(output);
    puts("PASS local aggregate performance output");
}
