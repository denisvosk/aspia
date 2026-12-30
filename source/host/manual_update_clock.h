// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef HOST_MANUAL_UPDATE_CLOCK_H
#define HOST_MANUAL_UPDATE_CLOCK_H

#include "common/monitor_clock.h"

namespace host::manual_update_clock {

struct Result {
    std::int64_t reference_utc = 0;
    bool adjusted = false;
    std::uint32_t error = 0;
};

// Only the pinned Router supplies this reference. Its authorization reply has
// one-second resolution. Never use the much longer diagnostic projection window
// for a system change, or measure freshness with the clock we are correcting.
template<class SetUtc>
Result synchronize(common::monitor_clock::Reading sample, std::uint64_t now_ms,
                   std::int64_t host_utc, SetUtc set_utc)
{
    constexpr std::uint64_t kMaxAgeMs = 5000;
    constexpr std::int64_t kTolerance = 5;
    constexpr std::int64_t kFirstUtc = 1767225600; // 2026-01-01
    constexpr std::int64_t kEndUtc = 4102444800LL; // 2100-01-01
    if (now_ms < sample.uptime_ms || now_ms - sample.uptime_ms > kMaxAgeMs ||
        sample.utc < kFirstUtc || sample.utc >= kEndUtc)
        return {};

    const auto utc = common::monitor_clock::referenceAt(sample, now_ms);
    if (utc < kFirstUtc || utc >= kEndUtc)
        return {};
    if (host_utc >= utc - kTolerance && host_utc <= utc + kTolerance)
        return {utc, false, 0};

    const std::uint32_t error = set_utc(utc);
    return {utc, error == 0, error};
}

} // namespace host::manual_update_clock
#endif
