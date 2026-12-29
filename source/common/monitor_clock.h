// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef COMMON_MONITOR_CLOCK_H
#define COMMON_MONITOR_CLOCK_H
#include <cstdint>

namespace common {
namespace monitor_clock {
constexpr std::int64_t kMaxUtc = 253402300799LL;
constexpr int kHostRetentionDays = 90;
constexpr std::int64_t kRetention = kHostRetentionDays * 86400;
constexpr std::int64_t kStepSeconds = 30;
constexpr std::int64_t kWarningSeconds = 300;

inline bool valid(std::int64_t utc) { return utc > 0 && utc <= kMaxUtc; }
inline bool warning(std::int64_t seconds) {
    return seconds > kWarningSeconds || seconds < -kWarningSeconds;
}

struct Reading {
    std::int64_t utc;
    std::uint64_t uptime_ms;
};
// Repeated reads of one sample (e.g. during paged history replay) must
// not renew its freshness. Uptime still advances if the wall clock freezes.
inline bool newReading(Reading previous, Reading incoming) {
    return valid(incoming.utc) && (incoming.utc != previous.utc ||
                                    incoming.uptime_ms != previous.uptime_ms);
}
// Project a recent Router timestamp onto the uptime of a sample. A live
// snapshot can precede the request by one polling tick. Never extrapolate
// over a long outage or change any OS time or authorization deadlines.
inline std::int64_t referenceAt(Reading reference, std::uint64_t sample_ms) {
    if (!valid(reference.utc)) return 0;
    const bool earlier=sample_ms<reference.uptime_ms;
    const auto distance=earlier?reference.uptime_ms-sample_ms:sample_ms-reference.uptime_ms;
    if (distance>(earlier?10000u:300000u)) return 0;
    const auto delta=static_cast<std::int64_t>((distance+500)/1000);
    const auto utc=reference.utc+(earlier?-delta:delta);
    return valid(utc)?utc:0;
}

struct Step {
    std::int64_t before = 0, after = 0, seconds = 0;
};

// One anchor per service lifetime. Wall clock corrections must not reorder
// the journal, age out good segments or disappear behind the read cursor.
class Timeline {
public:
    explicit Timeline(Reading initial) : origin_(initial), previous_(initial) {}
    std::int64_t at(std::uint64_t tick) const {
        if (tick <= origin_.uptime_ms) return origin_.utc;
        return origin_.utc + static_cast<std::int64_t>((tick - origin_.uptime_ms) / 1000);
    }
    Step observe(Reading sample) {
        const auto last = previous_;
        previous_ = sample;
        if (!valid(last.utc) || !valid(sample.utc) || sample.uptime_ms < last.uptime_ms) return {};
        const auto elapsed = static_cast<std::int64_t>((sample.uptime_ms - last.uptime_ms) / 1000);
        const auto delta = sample.utc - last.utc - elapsed;
        if (delta > -kStepSeconds && delta < kStepSeconds) return {};
        return {last.utc, sample.utc, delta};
    }
private:
    Reading origin_, previous_;
};

// Keep one offset across successive pages. Ignore ordinary latency and the
// native five-second sample period. Never apply this to another Host run.
inline std::int64_t projection(std::int64_t received, std::int64_t timeline, std::int64_t previous) {
    if (!valid(received) || !valid(timeline)) return 0;
    const auto offset = received - timeline;
    if (offset > -kStepSeconds && offset < kStepSeconds) return 0;
    const auto diff = offset - previous;
    return diff > -kStepSeconds && diff < kStepSeconds ? previous : offset;
}
inline std::int64_t shifted(std::int64_t time, std::int64_t offset) {
    return valid(time) && valid(time + offset) ? time + offset : time;
}
} // namespace monitor_clock
} // namespace common
#endif
