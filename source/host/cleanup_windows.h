// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef HOST_CLEANUP_WINDOWS_H
#define HOST_CLEANUP_WINDOWS_H

#include "build/build_config.h"
#include <chrono>
#include <cstdint>
#include <filesystem>

namespace host::cleanup {

struct Result {
    uint64_t removed_bytes = 0;
    uint32_t deleted = 0;
    uint32_t skipped = 0;
    uint32_t visited = 0;
    uint32_t directories = 0;
    uint32_t windows_error = 0;
    bool limited = false;
};

#if defined(OS_WIN)
// Internal filesystem primitive, not an RPC. The service supplies two fixed system roots.
// The caller's cumulative counters and deadline bound the entire job, not each directory.
void cleanTree(const std::filesystem::path& root, uint64_t now_filetime,
               std::chrono::steady_clock::time_point deadline, Result* result);
#endif

} // namespace host::cleanup
#endif
