// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef COMMON_HOST_PREFERENCES_H
#define COMMON_HOST_PREFERENCES_H
#include "proto/system_info.pb.h"

namespace common::host_preferences {
using Values = proto::system_info::HostPreferences;
using Request = proto::system_info::HostPreferencesRequest;
using Report = proto::system_info::HostPreferencesReport;
inline constexpr char kCategory[] = "host-preferences.v1";
inline bool valid(const Values& v) {
    return v.diagnostic_modules() <= 127 && v.disk_percent() >= 1 && v.disk_percent() <= 50 &&
           v.shadow_days() >= 1 && v.shadow_days() <= 35 &&
           (v.update_days() == 1 || v.update_days() == 7 || v.update_days() == 30);
}
inline bool equal(const Values& a, const Values& b) {
    return a.diagnostic_modules() == b.diagnostic_modules() &&
        a.disk_percent() == b.disk_percent() && a.shadow_days() == b.shadow_days() &&
        a.traffic() == b.traffic() && a.remote_totals() == b.remote_totals() &&
        a.weekly_cleanup() == b.weekly_cleanup() && a.auto_update() == b.auto_update() &&
        a.update_days() == b.update_days();
}
inline bool valid(const Request& q) {
    if (q.action() == Request::READ) return !q.has_expected() && !q.has_desired();
    return q.action() == Request::APPLY && q.has_expected() && q.has_desired() &&
           valid(q.expected()) && valid(q.desired()) &&
           (!q.desired().remote_totals() || q.expected().remote_totals() || q.desired().traffic());
}
} // namespace common::host_preferences
#endif
