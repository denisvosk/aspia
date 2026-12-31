// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef COMMON_HOST_PREFERENCES_H
#define COMMON_HOST_PREFERENCES_H
#include "proto/system_info.pb.h"
#include <algorithm>
#include <string_view>

namespace common::host_preferences {
using Values = proto::system_info::HostPreferences;
using Request = proto::system_info::HostPreferencesRequest;
using Report = proto::system_info::HostPreferencesReport;
using Admin = proto::system_info::HostAdminSettings;
using Account = proto::system_info::HostAccountInfo;
using Change = proto::system_info::HostAccountChange;
using Protection = proto::system_info::HostSettingsProtection;
inline constexpr char kCategory[] = "host-preferences.v1";
inline constexpr unsigned kVersion = 2;
inline constexpr size_t kMaxAccounts = 256;
inline constexpr size_t kMaxRequest = 384 * 1024;
inline constexpr size_t kMaxResponse = 64 * 1024;
inline constexpr size_t kSaltSize = 256;
inline bool valid(const Values& v) {
    if (v.has_admin()) {
        const auto& a = v.admin();
        if (a.remote_journal() > 2 || !a.tcp_port() || a.tcp_port() > 65535 || a.expire_ms() > 86400000 ||
            a.confirm_ms() > 60000 || !a.characters() || a.characters() > 7 ||
            a.length() < 6 || a.length() > 16 || a.update_server().size() > 2048 ||
            a.router().size() > 320 || a.router_public_key().size() > 32 ||
            (a.router_enabled() && (a.router().empty() || a.router_public_key().size() != 32)) ||
            a.accounts_size() > int(kMaxAccounts)) return false;
        for (const auto& u : a.accounts())
            if (u.name().empty() || u.name().size() > 256 || u.name().find('\0') != std::string::npos)
                return false;
    }
    return v.diagnostic_modules() <= 127 && v.disk_percent() >= 1 && v.disk_percent() <= 50 &&
           v.shadow_days() >= 1 && v.shadow_days() <= 35 &&
           (v.update_days() == 1 || v.update_days() == 7 || v.update_days() == 30);
}
inline bool equal(const Values& a, const Values& b) {
    // All fields are scalars, messages or ordered repeated fields. No maps.
    return a.SerializeAsString() == b.SerializeAsString();
}
inline bool full(const Report& r) {
    return r.settings_version() == kVersion && r.revision().size() == 32 &&
        r.has_values() && r.values().has_admin() && valid(r.values()) &&
        r.password_protected() == r.values().admin().protected_settings() &&
        r.catalog_allowed() == r.values().admin().catalog();
}
// Use the same versioned write for first-time setup and password rotation.
// Only the local settings password changes. A protected snapshot is still editable.
inline Request settingsPasswordUpdate(const Report& r) {
    Request q;
    if (r.status()!=Report::SUCCESS || !full(r)) return q;
    q.set_action(Request::APPLY_ADMIN);
    q.set_settings_version(kVersion);
    q.set_revision(r.revision());
    *q.mutable_expected() = r.values();
    *q.mutable_desired() = r.values();
    q.mutable_desired()->mutable_admin()->set_protected_settings(true);
    return q;
}
inline bool valid(const Request& q) {
    if (q.ByteSizeLong() > kMaxRequest) return false;
    const bool extended = q.settings_version() == kVersion;
    if (!extended && q.settings_version()) return false;
    const bool secrets = q.has_protection() || q.changes_size();
    if (q.action() == Request::READ)
        return !secrets && !q.has_expected() && !q.has_desired() && q.revision().empty();
    if (q.has_protection() && (q.protection().salt().size() != kSaltSize ||
                              q.protection().password_hash().size() != 32)) return false;
    if (q.action() == Request::PROTECT_IF_UNSET)
        return extended && q.revision().size() == 32 && !q.has_expected() && !q.has_desired() &&
               q.has_protection() && !q.changes_size();
    if (!q.has_expected() || !q.has_desired() || !valid(q.expected()) || !valid(q.desired()) ||
        (q.desired().remote_totals() && !q.expected().remote_totals() && !q.desired().traffic()))
        return false;
    if (!extended)
        return q.action() == Request::APPLY && !secrets && q.revision().empty() &&
               !q.expected().has_admin() && !q.desired().has_admin();
    if (q.action() != Request::APPLY_ADMIN || q.revision().size() != 32 ||
        !q.expected().has_admin() || !q.desired().has_admin()) return false;
    const auto& a = q.desired().admin();
    if (q.has_protection() && !a.protected_settings()) return false;
    if (!q.expected().admin().protected_settings() && a.protected_settings() && !q.has_protection())
        return false;
    if (q.changes_size() > a.accounts_size()) return false;
    for (const auto& change : q.changes())
        if (change.name().empty() || change.name().size() > 256 || change.salt().size() != 64 ||
            change.verifier().empty() || change.verifier().size() > 512) return false;
    return true;
}
} // namespace common::host_preferences
#endif
