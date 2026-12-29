// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef COMMON_SHADOW_COPIES_POLICY_H
#define COMMON_SHADOW_COPIES_POLICY_H
#include "proto/shadow_copies.pb.h"
#include "common/shadow_task_identity.h"
#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
namespace common::shadow_copies {
constexpr size_t kMaxRequestBytes = 512;
constexpr size_t kMaxResponseBytes = 2 * 1024 * 1024;
constexpr int kMaxVolumes = 128;
constexpr int kMaxSnapshots = 4096;
constexpr int kReadTimeoutSeconds = 45;
constexpr int kCreateTimeoutSeconds = 180;
inline bool guid(std::string_view value) {
    if (value.size() != 38 || value.front() != '{' || value.back() != '}') return false;
    for (size_t i = 1; i < 37; ++i) {
        if (i == 9 || i == 14 || i == 19 || i == 24) { if (value[i] != '-') return false; }
        else if (!((value[i] >= '0' && value[i] <= '9') || (value[i] >= 'a' && value[i] <= 'f') ||
            (value[i] >= 'A' && value[i] <= 'F'))) return false;
    }
    return value != "{00000000-0000-0000-0000-000000000000}";
}
inline std::string canonicalGuid(std::string value) {
    if (!guid(value)) return {};
    for (auto& ch : value) if (ch >= 'A' && ch <= 'F') ch += 'a' - 'A';
    return value;
}
inline std::string volumePath(std::string_view id) {
    return guid(id) ? "\\\\?\\Volume" + canonicalGuid(std::string(id)) + "\\" : std::string();
}
inline bool valid(const proto::system_info::ShadowCopiesRequest& request, bool local) {
    using R = proto::system_info::ShadowCopiesRequest;
    if (request.ByteSizeLong() > kMaxRequestBytes || request.hour() > 23 || request.minute() > 59) return false;
    if (request.action() != R::SET_LIMIT && (request.maximum_bytes() || request.allow_shrink())) return false;
    if (request.action() != R::SET_SCHEDULE && request.catch_up()) return false;
    switch (request.action()) {
        case R::SET_LIMIT: return guid(request.volume_id()) && request.snapshot_id().empty() &&
            !request.enabled() && !request.hour() && !request.minute() &&
            request.maximum_bytes() >= (uint64_t(1) << 30) && request.maximum_bytes() <= (uint64_t(1) << 60);
        case R::DELETE_SCHEDULE: return guid(request.volume_id()) && request.snapshot_id().empty() &&
            !request.enabled() && !request.hour() && !request.minute();
        case R::LIST: return request.volume_id().empty() && request.snapshot_id().empty() &&
            !request.enabled() && !request.hour() && !request.minute();
        case R::CREATE: return guid(request.volume_id()) && request.snapshot_id().empty() &&
            !request.enabled() && !request.hour() && !request.minute();
        case R::SET_SCHEDULE: return guid(request.volume_id()) && request.snapshot_id().empty();
        case R::OPEN_LOCAL: return local && guid(request.volume_id()) && guid(request.snapshot_id()) &&
            !request.enabled() && !request.hour() && !request.minute();
        default: return false;
    }
}
inline bool mutation(const proto::system_info::ShadowCopiesRequest& request) {
    return request.action() == proto::system_info::ShadowCopiesRequest::CREATE ||
        request.action() == proto::system_info::ShadowCopiesRequest::SET_SCHEDULE ||
        request.action() == proto::system_info::ShadowCopiesRequest::SET_LIMIT ||
        request.action() == proto::system_info::ShadowCopiesRequest::DELETE_SCHEDULE;
}
inline int timeoutSeconds(const proto::system_info::ShadowCopiesRequest& request) {
    return request.action() == proto::system_info::ShadowCopiesRequest::CREATE ? kCreateTimeoutSeconds : kReadTimeoutSeconds;
}
inline std::string encode(const proto::system_info::ShadowCopiesRequest& request) {
    if (!valid(request, true)) return {};
    constexpr char digits[] = "0123456789abcdef";
    std::string text;
    for (unsigned char ch : request.SerializeAsString()) { text += digits[ch >> 4]; text += digits[ch & 15]; }
    // Empty proto is the valid LIST request; use one canonical encoded action.
    return text.empty() ? "0800" : text;
}
inline bool decode(std::string_view text, proto::system_info::ShadowCopiesRequest* request) {
    if (!request || text.empty() || text.size() > kMaxRequestBytes * 2 || text.size() % 2) return false;
    const auto digit = [](char ch) { return ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : -1; };
    std::string bytes;
    for (size_t i = 0; i < text.size(); i += 2) {
        const int hi = digit(text[i]), lo = digit(text[i + 1]);
        if (hi < 0 || lo < 0) return false;
        bytes += static_cast<char>((hi << 4) | lo);
    }
    return request->ParseFromString(bytes) && valid(*request, true);
}
inline bool confirmedSchedule(const proto::system_info::ShadowCopiesRequest& request,
                              const proto::system_info::ShadowCopiesReport& report) {
    using Request = proto::system_info::ShadowCopiesRequest;
    for (const auto& volume : report.volumes()) {
        if (volume.id() != canonicalGuid(request.volume_id()) || !volume.schedule_known()) continue;
        if (request.action() == Request::DELETE_SCHEDULE) return !volume.schedule_present();
        if (request.action() != Request::SET_SCHEDULE) return false;
        if (!request.enabled()) return !volume.schedule_enabled();
        return volume.schedule_present() && volume.schedule_enabled() &&
            volume.hour() == request.hour() && volume.minute() == request.minute() &&
            volume.catch_up() == request.catch_up();
    }
    return false;
}
inline proto::system_info::ShadowCopiesReport helperFailure(const proto::system_info::ShadowCopiesRequest& request) {
    proto::system_info::ShadowCopiesReport report;
    report.set_status(proto::system_info::ShadowCopiesReport::FAILED);
    report.set_error_code("helper_failed_or_timed_out");
    report.set_mutation_outcome_unknown(mutation(request));
    return report;
}
inline bool snapshotDevice(std::string_view value) {
    constexpr std::string_view prefix = "\\\\?\\GLOBALROOT\\Device\\HarddiskVolumeShadowCopy";
    if (value.substr(0, prefix.size()) != prefix || value.size() <= prefix.size() || value.size() > prefix.size() + 10) return false;
    return std::all_of(value.begin() + prefix.size(), value.end(), [](char c) { return c >= '0' && c <= '9'; });
}
// Only names produced by the GUID-only and dated Aspia browse helpers.
inline bool browseLinkName(std::string_view value) {
    if (guid(value)) return true;
    constexpr std::string_view pattern = "D_0000-00-00_00-00-00_aaaaaaaa";
    if (value.size() != pattern.size() ||
        (value[0] != '_' && !(value[0] >= 'A' && value[0] <= 'Z'))) return false;
    for (size_t i = 1; i < pattern.size(); ++i) {
        const char ch = value[i];
        if (pattern[i] == 'a' && ch >= 'a' && ch <= 'f') continue;
        if (pattern[i] == 'a' || pattern[i] == '0') {
            if (ch < '0' || ch > '9') return false;
        } else if (ch != pattern[i]) return false;
    }
    return true;
}
inline std::string browseLinkDevice(std::string target) {
    // The substitute name is the actual link destination, not its display text.
    if (target.compare(0, 4, "\\??\\") != 0) return {};
    target[1] = '\\';
    if (target.back() == '\\') target.pop_back();
    return snapshotDevice(target) ? target : std::string();
}
}
#endif
