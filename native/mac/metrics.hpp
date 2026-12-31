#pragma once
#include "../shared/common.hpp"
#include <cstdio>

namespace luma {
// Only the UI thread calls this sampler. No addresses, identifiers, events,
// authentication settings, clipboard content or pixels enter this interface.
class LocalMetrics {
    std::FILE* output = nullptr;
    Clock::time_point start{}, next{};
    unsigned rows = 0, webRows = 0;
    Clock::time_point nextWeb{};
    LDWebStats web{};

  public:
    void enable(std::FILE* stream, Clock::time_point now) {
        start = next = now;
        output = stream;
    }
    bool browserDue(Clock::time_point now) const { return output && now >= nextWeb && webRows < 1200; }
    void browser(Clock::time_point now, const LDWebStats& s) {
        if (!browserDue(now))
            return;
        nextWeb = now + std::chrono::seconds(1);
        static_assert(sizeof(LDWebStats) == 7 * sizeof(uint32_t));
        if (!std::memcmp(&web, &s, sizeof(web)))
            return;
        web = s;
        if (!s.tcp)
            return;
        ++webRows;
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - start).count();
        if (std::fprintf(output,
                         "web ms=%lld tcp=%u tls=%u pages=%u verified=%u denied=%u offers=%u busy=%u\n",
                         static_cast<long long>(ms), s.tcp, s.tls, s.pages, s.verified, s.denied, s.offers,
                         s.busy) < 0 ||
            std::fflush(output) != 0)
            output = nullptr;
    }
    void sample(Clock::time_point now, const LDStats& s, bool host, unsigned width, unsigned height,
                unsigned codec, bool hardware, bool rgb, unsigned captured) {
        if (!output || now < next || rows >= 3600)
            return;
        next = now + std::chrono::milliseconds(900);
        ++rows;
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - start).count();
        if (std::fprintf(output,
                         "perf ms=%lld host=%u modern=%u transport=%u w=%u h=%u codec=%u hw=%u rgb=%u "
                         "capture=%u send=%u show=%u gen=%u decode=%u work_us=%u rtt=%u kbps=%u target=%u "
                         "dropped=%u pending=%u blocked_ms=%u silence_ms=%u recovering=%u rejoins=%u "
                         "path_ms=%u netbird=%u rgb_fps=%u window=%u gap_ms=%u "
                         "detail_version=%u first_percent=%u "
                         "route=%u routes=%u switches=%u origin_us=%u selected_us=%u\n",
                         static_cast<long long>(ms), unsigned(host), s.modern, s.transport, width, height,
                         codec, unsigned(hardware), unsigned(rgb), captured, s.fps, s.viewer_fps,
                         s.viewer_generated, s.viewer_decoded, s.viewer_work_us, s.rtt_ms, s.kbps,
                         s.target_kbps, s.dropped, s.pending, s.blocked_ms, s.silence_ms, s.recovering,
                         s.rejoins, s.path_rtt_ms, s.netbird, s.rgb_fps, s.window, s.gap_ms, s.detail_version,
                         s.first_percent, s.route, s.routes, s.switches, s.origin_rtt_us, s.route_rtt_us) < 0 ||
            std::fflush(output) != 0)
            output = nullptr;
    }
};
inline LocalMetrics metrics;
} // namespace luma
