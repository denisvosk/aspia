// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef COMMON_CLEANUP_POLICY_H
#define COMMON_CLEANUP_POLICY_H

#include <cstdint>

namespace common::cleanup {

constexpr int64_t kIntervalSeconds = 7 * 24 * 60 * 60;
constexpr uint64_t kMinimumAgeTicks = uint64_t(kIntervalSeconds) * 10000000;
constexpr uint32_t kMaximumVisited = 20000;
constexpr uint32_t kMaximumDeleted = 4096;
constexpr uint32_t kMaximumDirectories = 256;
constexpr unsigned kMaximumDepth = 12;
constexpr uint64_t kMaximumBytes = uint64_t(64) * 1024 * 1024 * 1024;

// A clock rollback must not cause an immediate destructive job.
constexpr bool due(int64_t now, int64_t last_attempt)
{
    return now > 0 && (last_attempt == 0 ||
        (last_attempt > 0 && now >= last_attempt && now - last_attempt >= kIntervalSeconds));
}

constexpr bool oldEnough(uint64_t now, uint64_t timestamp)
{
    return timestamp > 0 && now >= timestamp && now - timestamp >= kMinimumAgeTicks;
}

struct FileFacts {
    bool directory = false;
    bool reparse_point = false;
    bool read_only = false;
    bool system = false;
    bool offline = false;
    uint32_t links = 1;
    uint64_t created = 0;
    uint64_t modified = 0;
    uint64_t changed = 0;
    uint64_t bytes = 0;
};

constexpr bool eligible(const FileFacts& file, uint64_t now, uint64_t remaining_bytes)
{
    return !file.directory && !file.reparse_point && !file.read_only && !file.system &&
        !file.offline && file.links == 1 && file.bytes <= remaining_bytes &&
        oldEnough(now, file.created) && oldEnough(now, file.modified) && oldEnough(now, file.changed);
}

} // namespace common::cleanup
#endif
