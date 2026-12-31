// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#include "common/host_preferences.h"
#include <gtest/gtest.h>

namespace common::host_preferences {
namespace {
Values snapshot() {
    Values v;
    v.set_disk_percent(10);
    v.set_shadow_days(3);
    v.set_update_days(7);
    auto* a = v.mutable_admin();
    a->set_tcp_port(8050);
    a->set_characters(7);
    a->set_length(8);
    return v;
}
Request writeRequest() {
    Request q;
    q.set_action(Request::APPLY_ADMIN);
    q.set_settings_version(kVersion);
    q.set_revision(std::string(32,'r'));
    *q.mutable_expected() = snapshot();
    *q.mutable_desired() = snapshot();
    return q;
}
void withPassword(Request& q) {
    q.mutable_protection()->set_salt(std::string(kSaltSize,'s'));
    q.mutable_protection()->set_password_hash(std::string(32,'h'));
}
TEST(HostPreferences, FullWritesCannotFallBackToLegacy) {
    auto q = writeRequest();
    ASSERT_TRUE(valid(q));
    q.set_action(Request::APPLY);
    EXPECT_FALSE(valid(q));
    q.clear_revision();
    q.clear_settings_version();
    EXPECT_FALSE(valid(q));
    q.mutable_expected()->clear_admin();
    q.mutable_desired()->clear_admin();
    EXPECT_TRUE(valid(q));
    withPassword(q);
    EXPECT_FALSE(valid(q));
    q.set_action(Request::READ);
    q.clear_desired(); q.clear_expected();
    EXPECT_FALSE(valid(q));
}
TEST(HostPreferences, GroupPasswordUpdatePreservesSettingsAndHandlesExistingProtection) {
    for (bool existing : {false,true}) {
        Report r;
        r.set_status(Report::SUCCESS);
        r.set_settings_version(kVersion);
        r.set_revision(std::string(32,'r'));
        *r.mutable_values() = snapshot();
        r.set_password_protected(existing);
        auto* admin = r.mutable_values()->mutable_admin();
        admin->set_protected_settings(existing);
        admin->add_accounts()->set_name("test");
        auto q = settingsPasswordUpdate(r);
        withPassword(q);
        ASSERT_TRUE(valid(q));
        EXPECT_EQ(q.action(),Request::APPLY_ADMIN);
        EXPECT_TRUE(equal(q.expected(),r.values()));
        EXPECT_EQ(q.revision(),r.revision());
        EXPECT_EQ(q.changes_size(),0);
        EXPECT_TRUE(q.desired().admin().protected_settings());
        q.mutable_desired()->mutable_admin()->set_protected_settings(existing);
        EXPECT_TRUE(equal(q.desired(),r.values()));
        r.set_status(Report::ACCESS_DENIED);
        EXPECT_FALSE(valid(settingsPasswordUpdate(r)));
        r.set_status(Report::SUCCESS);
        r.clear_settings_version();
        EXPECT_FALSE(valid(settingsPasswordUpdate(r)));
    }
}
TEST(HostPreferences, LegacySetIfMissingOnlyAcceptsProtectionAndRevision) {
    auto q = writeRequest();
    q.set_action(Request::PROTECT_IF_UNSET);
    withPassword(q);
    EXPECT_FALSE(valid(q));
    q.clear_desired(); q.clear_expected();
    EXPECT_TRUE(valid(q));
    q.clear_revision();
    EXPECT_FALSE(valid(q));
    q.set_revision(std::string(32,'r'));
    q.mutable_protection()->set_salt("short");
    EXPECT_FALSE(valid(q));
    q.clear_protection();
    EXPECT_FALSE(valid(q));
    withPassword(q);
    q.add_changes()->set_name("test");
    EXPECT_FALSE(valid(q));
}
TEST(HostPreferences, ActivationNeedsNewCredentialButAnOrdinaryEditKeepsIt) {
    auto q = writeRequest();
    q.mutable_desired()->mutable_admin()->set_protected_settings(true);
    EXPECT_FALSE(valid(q));
    withPassword(q);
    EXPECT_TRUE(valid(q));
    q.mutable_protection()->set_password_hash("bad");
    EXPECT_FALSE(valid(q));
    q.clear_protection();
    q.mutable_expected()->mutable_admin()->set_protected_settings(true);
    q.mutable_desired()->mutable_admin()->set_catalog(true);
    EXPECT_TRUE(valid(q));
    EXPECT_FALSE(equal(q.expected(),q.desired()));
}
TEST(HostPreferences, CapabilitiesAndPublicSnapshotMustAgree) {
    Report r;
    *r.mutable_values() = snapshot();
    EXPECT_FALSE(full(r));
    r.set_settings_version(kVersion);r.set_revision(std::string(32,'r'));
    EXPECT_TRUE(full(r));
    r.set_password_protected(true);
    EXPECT_FALSE(full(r));
    r.mutable_values()->mutable_admin()->set_protected_settings(true);
    EXPECT_TRUE(full(r));
    r.mutable_values()->mutable_admin()->set_tcp_port(65536);
    EXPECT_FALSE(full(r));
}
TEST(HostPreferences, RejectInvalidChangesAndUnboundedLists) {
    auto q = writeRequest();
    auto* admin = q.mutable_desired()->mutable_admin();
    auto* change = q.add_changes();
    change->set_name("sample");
    change->set_salt(std::string(64,'s'));
    change->set_verifier(std::string(512,'v'));
    EXPECT_FALSE(valid(q));
    admin->add_accounts()->set_name("sample");
    EXPECT_TRUE(valid(q));
    change->set_verifier(std::string(513,'v'));
    EXPECT_FALSE(valid(q));
    q.clear_changes();
    for (size_t i=0; i<kMaxAccounts; ++i) admin->add_accounts()->set_name(std::to_string(i));
    EXPECT_FALSE(valid(q));
}
} // namespace
} // namespace common::host_preferences
