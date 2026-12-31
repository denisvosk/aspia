// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#include "host/host_preferences_service.h"
#include "host/system_settings.h"
#include "base/crypto/generic_hash.h"
#include "base/crypto/random.h"
#include "base/net/address.h"
#include "base/peer/user_list.h"
#include "base/strings/string_util.h"
#include "base/strings/unicode.h"
#include "build/build_config.h"
#if defined(OS_WIN)
#include "base/win/windows_version.h"
#endif
#include <chrono>
#include <mutex>

namespace host {
namespace {
using namespace common::host_preferences;
bool supportsMirror() {
#if defined(OS_WIN)
    return base::win::windowsVersion() == base::win::VERSION_WIN7;
#else
    return false;
#endif
}
Values readPreferences(const SystemSettings& s, bool extended) {
    Values v;
    v.set_diagnostic_modules(s.diagnosticModules());
    v.set_disk_percent(s.diagnosticDiskPercent());
    v.set_shadow_days(s.diagnosticShadowDays());
    v.set_traffic(s.trafficSplitEnabled());
    v.set_remote_totals(s.trafficToolsEnabled());
    v.set_weekly_cleanup(s.automaticCleanupEnabled());
    v.set_auto_update(s.isAutoUpdateEnabled());
    v.set_update_days(s.updateCheckFrequency());
    if (!extended) return v;
    auto* a = v.mutable_admin();
    a->set_remote_journal(s.remoteJournalEnabled() ? 2 : 1);
    a->set_catalog(s.trafficCatalogEnabled());
    a->set_protected_settings(s.passwordProtection());
    a->set_disable_shutdown(s.isApplicationShutdownDisabled());
    a->set_tcp_port(s.tcpPort());
    a->set_update_server(base::utf8FromUtf16(s.updateServer()));
    a->set_one_time(s.oneTimePassword());
    a->set_expire_ms(static_cast<uint32_t>(s.oneTimePasswordExpire().count()));
    a->set_characters(s.oneTimePasswordCharacters());
    a->set_length(s.oneTimePasswordLength());
    a->set_confirm_connection(s.connConfirm());
    a->set_confirm_ms(static_cast<uint32_t>(s.autoConnConfirmInterval().count()));
    a->set_reject_without_user(s.connConfirmNoUserAction() == SystemSettings::NoUserAction::REJECT);
    a->set_router_enabled(s.isRouterEnabled());
    base::Address router(DEFAULT_ROUTER_TCP_PORT);
    router.setHost(s.routerAddress());
    router.setPort(s.routerPort());
    a->set_router(base::utf8FromUtf16(router.toString()));
    a->set_router_public_key(base::toStdString(s.routerPublicKey()));
    a->set_capturer(s.preferredVideoCapturer());
    for (const auto& user : s.userList()->list()) {
        auto* u = a->add_accounts();
        u->set_name(base::utf8FromUtf16(user.name));
        u->set_enabled((user.flags & base::User::ENABLED) != 0);
        u->set_sessions(user.sessions);
    }
    return v;
}

// Include credential-only changes in optimistic concurrency checks. The revision is
// scoped to this service lifetime and carries no reusable credential or login salt.
std::string revision(const SystemSettings& s, const Values& v) {
    static const auto nonce = base::Random::byteArray(32);
    if (nonce.empty()) return {};
    base::GenericHash h(base::GenericHash::SHA256);
    h.addData(nonce);
    h.addData(v.SerializeAsString());
    h.addData(s.passwordHashSalt());
    h.addData(s.passwordHash());
    for (const auto& user : s.userList()->list())
        h.addData(user.serialize().SerializeAsString());
    return base::toStdString(h.result());
}

bool validServer(const std::string& url) {
    if (url.compare(0, 8, "https://") || url.find_first_of("@?#\\") != std::string::npos ||
        std::any_of(url.begin(),url.end(),[](unsigned char c){ return c <= 32 || c == 127; }))
        return false;
    const auto host = url.substr(8, url.find('/',8) - 8);
    return base::Address::fromString(base::utf16FromUtf8(host),443).isValid();
}

bool validAdminChanges(const Admin& old, const Admin& next) {
    if (next.update_server() != old.update_server() && !validServer(next.update_server()))
        return false;
    if (next.capturer() != old.capturer() && next.capturer() != 0 &&
        next.capturer() != 2 && next.capturer() != 3 && !(next.capturer() == 6 && supportsMirror()))
        return false;
    if (next.router_enabled() || old.router() != next.router() ||
        old.router_public_key() != next.router_public_key()) {
        auto router = base::Address::fromString(base::utf16FromUtf8(next.router()),DEFAULT_ROUTER_TCP_PORT);
        if (!router.isValid() || next.router_public_key().size() != 32 ||
            base::utf8FromUtf16(router.toString()) != next.router()) return false;
    }
    return true;
}

bool sameAccounts(const Admin& a, const Admin& b) {
    if (a.accounts_size() != b.accounts_size()) return false;
    for (int i=0; i<a.accounts_size(); ++i)
        if (a.accounts(i).SerializeAsString() != b.accounts(i).SerializeAsString()) return false;
    return true;
}

std::unique_ptr<base::UserList> prepareAccounts(const SystemSettings& s, const Request& q) {
    auto before = s.userList();
    auto result = base::UserList::createEmpty();
    result->setSeedKey(before->seedKey());
    int consumed = 0;
    for (const auto& a : q.desired().admin().accounts()) {
        const auto name = base::utf16FromUtf8(a.name());
        if (!base::User::isValidUserName(name) || result->find(name).isValid() ||
            (a.sessions() & ~31u)) return {};
        auto user = before->find(name);
        bool replaced = false;
        for (const auto& change : q.changes()) {
            if (change.name() != a.name()) continue;
            if (replaced) return {};
            replaced = true;
            ++consumed;
            user.name = name;
            user.group = "4096";
            user.salt = base::fromStdString(change.salt());
            user.verifier = base::fromStdString(change.verifier());
        }
        // A new name always needs a new credential. Never reuse another user's verifier.
        if (user.name != name || !user.isValid()) return {};
        user.sessions = a.sessions();
        user.flags = (user.flags & ~uint32_t(base::User::ENABLED)) |
                     (a.enabled() ? uint32_t(base::User::ENABLED) : 0u);
        result->add(user);
    }
    if (consumed != q.changes_size()) return {};
    return result;
}
void applyAdmin(SystemSettings& s, const Admin& old, const Admin& a) {
    if (a.catalog() != old.catalog()) s.setTrafficCatalogEnabled(a.catalog());
    if (a.disable_shutdown() != old.disable_shutdown()) s.setApplicationShutdownDisabled(a.disable_shutdown());
    if (a.tcp_port() != old.tcp_port()) s.setTcpPort(static_cast<uint16_t>(a.tcp_port()));
    if (a.update_server() != old.update_server()) s.setUpdateServer(base::utf16FromUtf8(a.update_server()));
    if (a.one_time() != old.one_time()) s.setOneTimePassword(a.one_time());
    if (a.expire_ms() != old.expire_ms()) s.setOneTimePasswordExpire(std::chrono::milliseconds(a.expire_ms()));
    if (a.characters() != old.characters()) s.setOneTimePasswordCharacters(a.characters());
    if (a.length() != old.length()) s.setOneTimePasswordLength(int(a.length()));
    if (a.confirm_connection() != old.confirm_connection()) s.setConnConfirm(a.confirm_connection());
    if (a.confirm_ms() != old.confirm_ms()) s.setAutoConnConfirmInterval(std::chrono::milliseconds(a.confirm_ms()));
    if (a.reject_without_user() != old.reject_without_user())
        s.setConnConfirmNoUserAction(a.reject_without_user() ? SystemSettings::NoUserAction::REJECT :
                                                               SystemSettings::NoUserAction::ACCEPT);
    if (a.router_enabled() != old.router_enabled()) s.setRouterEnabled(a.router_enabled());
    if (a.router() != old.router()) {
        const auto address = base::Address::fromString(base::utf16FromUtf8(a.router()), DEFAULT_ROUTER_TCP_PORT);
        s.setRouterAddress(address.host());
        s.setRouterPort(address.port());
    }
    if (a.router_public_key() != old.router_public_key())
        s.setRouterPublicKey(base::fromStdString(a.router_public_key()));
    if (a.remote_journal() && a.remote_journal() != old.remote_journal())
        s.setRemoteJournalEnabled(a.remote_journal() == 2);
    if (a.capturer() != old.capturer()) s.setPreferredVideoCapturer(a.capturer());
}
void applyBasic(SystemSettings& s, const Values& old, const Values& v) {
    if (v.diagnostic_modules() != old.diagnostic_modules()) s.setDiagnosticModules(v.diagnostic_modules());
    if (v.disk_percent() != old.disk_percent()) s.setDiagnosticDiskPercent(v.disk_percent());
    if (v.shadow_days() != old.shadow_days()) s.setDiagnosticShadowDays(v.shadow_days());
    if (v.traffic() != old.traffic()) s.setTrafficSplitEnabled(v.traffic());
    if (v.remote_totals() != old.remote_totals()) s.setTrafficToolsEnabled(v.remote_totals());
    if (v.weekly_cleanup() != old.weekly_cleanup()) s.setAutomaticCleanupEnabled(v.weekly_cleanup());
    if (v.auto_update() != old.auto_update()) s.setAutoUpdateEnabled(v.auto_update());
    if (v.update_days() != old.update_days()) s.setUpdateCheckFrequency(v.update_days());
}
bool verifySecrets(const SystemSettings& s, const Request& q) {
    if (q.has_protection() && (base::toStdString(s.passwordHash()) != q.protection().password_hash() ||
                               base::toStdString(s.passwordHashSalt()) != q.protection().salt())) return false;
    if (q.action() == Request::APPLY_ADMIN && q.expected().admin().protected_settings() &&
        !q.desired().admin().protected_settings() && (!s.passwordHash().empty() || !s.passwordHashSalt().empty()))
        return false;
    if (q.changes_size()) {
        auto users = s.userList();
        for (const auto& change : q.changes()) {
            const auto user = users->find(base::utf16FromUtf8(change.name()));
            if (user.group != "4096" || base::toStdString(user.salt) != change.salt() ||
                base::toStdString(user.verifier) != change.verifier()) return false;
        }
    }
    return true;
}
} // namespace

common::host_preferences::Report::Status processPreferences(
    const common::host_preferences::Request& q, common::host_preferences::Report* report) {
    using namespace common::host_preferences;
    if (!valid(q)) return Report::INVALID;
    static std::mutex writer;
    std::unique_lock<std::mutex> guard(writer, std::try_to_lock);
    if (!guard.owns_lock()) return Report::BUSY;
    SystemSettings s;
    if (!s.matchesStoredSettings()) return Report::IO_ERROR;
    const bool extended = q.settings_version() == kVersion;
    auto values = readPreferences(s, extended);
    if (!valid(values) || values.ByteSizeLong() > kMaxResponse - 128) return Report::INVALID;
    if (q.action() != Request::READ) {
        const bool initial = q.action() == Request::PROTECT_IF_UNSET;
        if ((initial || !extended) && s.passwordProtection()) return Report::PROTECTED;
        if (extended && revision(s, values) != q.revision()) return Report::CONFLICT;
        if (!initial && !equal(values, q.expected())) return Report::CONFLICT;
        Values desired = initial ? values : q.desired();
        if (initial) desired.mutable_admin()->set_protected_settings(true);
        if (desired.ByteSizeLong() > kMaxResponse - 128) return Report::INVALID;
        std::unique_ptr<base::UserList> accounts;
        if (q.action() == Request::APPLY_ADMIN) {
            if (!validAdminChanges(values.admin(), desired.admin())) return Report::INVALID;
            if (q.changes_size() || !sameAccounts(values.admin(), desired.admin())) {
                accounts = prepareAccounts(s, q);
                if (!accounts) return Report::INVALID;
            }
        }
        // No setters before all validation succeeds. JsonSettings flushes on destruction.
        if (!s.matchesStoredSettings()) return Report::CONFLICT;
        if (!initial) {
            applyBasic(s, values, desired);
            if (extended) applyAdmin(s, values.admin(), desired.admin());
            if (accounts) s.setUserList(*accounts);
        }
        if (q.has_protection()) {
            s.setPasswordHash(base::fromStdString(q.protection().password_hash()));
            s.setPasswordHashSalt(base::fromStdString(q.protection().salt()));
            s.setPasswordProtection(true);
        } else if (extended && values.admin().protected_settings() && !desired.admin().protected_settings()) {
            s.setPasswordProtection(false);
            s.setPasswordHash({});
            s.setPasswordHashSalt({});
        }
        const bool flushed = s.flush();
        s.sync(); // Do not retry a failed write from the destructor.
        if (!flushed || !s.matchesStoredSettings() || !verifySecrets(s, q)) return Report::IO_ERROR;
        values = readPreferences(s, extended);
        if (!equal(values, desired)) return Report::IO_ERROR;
    }
    if (extended) {
        report->set_revision(revision(s, values));
        if (report->revision().size() != 32) return Report::IO_ERROR;
        report->set_settings_version(kVersion);
        report->set_supports_mirror(supportsMirror());
    }
    report->mutable_values()->Swap(&values);
    report->set_password_protected(s.passwordProtection());
    report->set_catalog_allowed(s.trafficCatalogEnabled());
    report->set_supports_disk_review(true);
    return Report::SUCCESS;
}
} // namespace host
