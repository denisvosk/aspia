// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef COMMON_DIAGNOSTIC_POLICY_H
#define COMMON_DIAGNOSTIC_POLICY_H

#include <algorithm>
#include <cstdint>
#include <cstddef>
#include <string_view>

namespace common::diagnostics {
constexpr uint32_t kAntivirus = 1, kThreats = 2, kDisk = 4, kShadows = 8;
constexpr uint32_t kSystem = 16, kApplication = 32, kDiskReview = 64;
constexpr uint32_t kDiskReviewChannel = 5; // Manual only, never advertised as an event log.
constexpr int kMaxReviewItems = 500;
// Legacy Host-account flag 2 is ignored. Router administrator confirmation is required.
constexpr size_t kMaxResponseBytes = 1024 * 1024;
constexpr size_t kMaxEventText = 8192;
inline uint32_t days(uint32_t value) { return std::clamp(value ? value : 7u, 1u, 35u); }
inline uint32_t limit(uint32_t value) { return std::clamp(value ? value : 50u, 1u, 100u); }
inline uint32_t channelModule(uint32_t channel) {
    switch (channel) {
        case kDiskReviewChannel: return kDiskReview;
        case 1: return kSystem;
        case 2: return kApplication;
        case 3: case 4: return kThreats;
        default: return 0;
    }
}
inline bool canRead(uint32_t flags, uint32_t sessions, bool router_administrator) {
    return router_administrator && (flags & 1u) && (sessions & 8u);
}
enum class Advice { None, UnexpectedShutdown, Storage, FileSystem, ApplicationCrash,
    ApplicationHang, ServiceFailure, Hardware, ThreatDetected, ThreatAction, ThreatActionFailed };
// Event IDs are scoped to providers. A recommendation is a next diagnostic step, not a cause.
inline Advice advice(std::string_view provider, uint32_t id) {
    if (provider == "Microsoft-Windows-Kernel-Power" && id == 41) return Advice::UnexpectedShutdown;
    if ((provider == "disk" || provider == "Disk") && (id == 7 || id == 51 || id == 153)) return Advice::Storage;
    if ((provider == "Ntfs" || provider == "Microsoft-Windows-Ntfs") && id == 55) return Advice::FileSystem;
    if (provider == "Application Error" && id == 1000) return Advice::ApplicationCrash;
    if (provider == "Application Hang" && id == 1002) return Advice::ApplicationHang;
    if (provider == "Service Control Manager" && (id == 7031 || id == 7034)) return Advice::ServiceFailure;
    if (provider == "Microsoft-Windows-WHEA-Logger" && (id == 17 || id == 18 || id == 19)) return Advice::Hardware;
    if (provider == "Microsoft-Windows-Windows Defender") {
        if (id == 1116) return Advice::ThreatDetected;
        if (id == 1117) return Advice::ThreatAction;
        if (id == 1118 || id == 1119) return Advice::ThreatActionFailed;
    }
    return Advice::None;
}
} // namespace common::diagnostics
#endif
