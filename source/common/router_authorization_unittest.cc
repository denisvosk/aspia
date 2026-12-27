// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#include "common/router_authorization.h"
#include "common/router_session_policy.h"
#include "common/host_session_policy.h"
#include "common/update_staging_policy.h"
#include <gtest/gtest.h>

namespace common {
namespace {
base::User admin() {
    base::User user;
    user.entry_id = 1; user.name = u"operator"; user.group = "4096";
    user.salt = {1, 2}; user.verifier = {3, 4};
    user.flags = base::User::ENABLED;
    user.sessions = proto::ROUTER_SESSION_CLIENT | proto::ROUTER_SESSION_ADMIN;
    return user;
}
const std::string token(32, 'x');
}

TEST(RouterAuthorization, BoundToHostAndAuthenticatedAccount) {
    RouterAuthorizationGrants grants;
    auto user = admin();
    ASSERT_TRUE(grants.issue(42, token, user, user));
    EXPECT_TRUE(grants.authorize(42, token, user));
    EXPECT_FALSE(grants.authorize(43, token, user));
    EXPECT_FALSE(grants.authorize(42, std::string(32, 'y'), user));
    EXPECT_EQ(grants.accountName(42, token), user.name);
    EXPECT_TRUE(grants.accountName(43, token).empty());
    EXPECT_FALSE(grants.issue(42, token, user, user));
}

TEST(RouterAuthorization, OrdinaryAndAnonymousAccountsNeverReceiveGrant) {
    RouterAuthorizationGrants grants;
    auto user = admin(); auto ordinary = user;
    ordinary.sessions = proto::ROUTER_SESSION_CLIENT;
    EXPECT_FALSE(grants.issue(42, token, ordinary, user));
    EXPECT_FALSE(grants.issue(42, token, user, ordinary));
    EXPECT_FALSE(grants.issue(42, token, base::User(), user));
    EXPECT_FALSE(grants.issue(0, token, user, user));
    EXPECT_FALSE(grants.issue(42, "short", user, user));
    auto disabled = user; disabled.flags = 0;
    EXPECT_FALSE(grants.issue(42, token, user, disabled));
}

TEST(RouterAuthorization, EveryReadRechecksCurrentRoleAndRevocationPersists) {
    RouterAuthorizationGrants grants;
    auto user = admin(); ASSERT_TRUE(grants.issue(42, token, user, user));
    auto downgraded = user; downgraded.sessions = proto::ROUTER_SESSION_CLIENT;
    EXPECT_FALSE(grants.authorize(42, token, downgraded));
    EXPECT_FALSE(grants.authorize(42, token, user));
    ASSERT_TRUE(grants.issue(42, token, user, user));
    auto disabled = user; disabled.flags = 0;
    EXPECT_FALSE(grants.authorize(42, token, disabled));
    EXPECT_FALSE(grants.authorize(42, token, user));
}

TEST(RouterAuthorization, ModifiedRecreatedOrRecredentialedAccountRequiresNewConnection) {
    for (int change = 0; change < 5; ++change) {
        RouterAuthorizationGrants grants; auto user = admin();
        ASSERT_TRUE(grants.issue(42, token, user, user));
        auto current = user;
        if (change == 0) ++current.entry_id;
        if (change == 1) current.name = u"renamed";
        if (change == 2) current.salt.push_back(5);
        if (change == 3) current.verifier.push_back(6);
        if (change == 4) current.group = "8192";
        EXPECT_FALSE(grants.authorize(42, token, current));
    }
    RouterAuthorizationGrants grants; auto user = admin();
    ASSERT_TRUE(grants.issue(42, token, user, user));
    grants.revoke(user.entry_id);
    EXPECT_FALSE(grants.authorize(42, token, user));
}

TEST(RouterAuthorization, AnotherRouterHostConnectionCannotUseOldGrant) {
    RouterAuthorizationGrants old_connection, replacement;
    auto user = admin(); ASSERT_TRUE(old_connection.issue(42, token, user, user));
    EXPECT_FALSE(replacement.authorize(42, token, user));
    old_connection.clear(); EXPECT_FALSE(old_connection.authorize(42, token, user));
}

TEST(RouterAuthorization, BoundedIdleLifetimeAndCapacity) {
    RouterAuthorizationGrants grants; auto user = admin();
    const auto now = RouterAuthorizationGrants::Clock::now();
    ASSERT_TRUE(grants.issue(42, token, user, user, now));
    EXPECT_TRUE(grants.authorize(42, token, user, now + std::chrono::minutes(9)));
    EXPECT_FALSE(grants.authorize(42, token, user, now + std::chrono::minutes(20)));
    for (size_t i = 0; i < RouterAuthorizationGrants::kCapacity; ++i) {
        std::string key(32, 'a'); key[0] = static_cast<char>(i & 255); key[1] = static_cast<char>(i >> 8);
        ASSERT_TRUE(grants.issue(42, key, user, user, now));
    }
    EXPECT_FALSE(grants.issue(42, token, user, user, now));
    EXPECT_TRUE(grants.issue(42, token, user, user, now + std::chrono::minutes(11)));
}

TEST(RouterSessionPolicy, LegacyManagementOnlyAdministratorRemainsSupported) {
    auto management = admin(); management.sessions = proto::ROUTER_SESSION_ADMIN;
    EXPECT_TRUE(currentRouterSessionAllowed(management, management, proto::ROUTER_SESSION_ADMIN));
    EXPECT_FALSE(currentRouterSessionAllowed(management, management, proto::ROUTER_SESSION_CLIENT));
    RouterAuthorizationGrants grants;
    EXPECT_FALSE(grants.issue(42, token, management, management));
}

TEST(RouterSessionPolicy, RevokedAdministratorKeepsOnlyCurrentlyAllowedClientPresence) {
    const auto authenticated = admin(); auto current = authenticated;
    current.sessions = proto::ROUTER_SESSION_CLIENT;
    EXPECT_TRUE(currentRouterSessionAllowed(authenticated, current, proto::ROUTER_SESSION_CLIENT));
    EXPECT_FALSE(currentRouterSessionAllowed(authenticated, current, proto::ROUTER_SESSION_ADMIN));
    current.flags = 0;
    EXPECT_FALSE(currentRouterSessionAllowed(authenticated, current, proto::ROUTER_SESSION_CLIENT));
    EXPECT_FALSE(currentRouterSessionAllowed(authenticated, base::User(), proto::ROUTER_SESSION_ADMIN));
}

TEST(RouterSessionPolicy, AccountReplacementAndCredentialChangesRequireNewAuthentication) {
    const auto authenticated = admin();
    for (unsigned change = 0; change < 5; ++change) {
        auto current = authenticated;
        if (change == 0) ++current.entry_id;
        if (change == 1) current.name = u"replacement";
        if (change == 2) current.salt.push_back(99);
        if (change == 3) current.verifier.push_back(99);
        if (change == 4) current.group = "new-group";
        EXPECT_FALSE(currentRouterSessionAllowed(authenticated, current, proto::ROUTER_SESSION_ADMIN));
        EXPECT_FALSE(currentRouterSessionAllowed(authenticated, current, proto::ROUTER_SESSION_CLIENT));
    }
}

TEST(RouterSessionPolicy, OrdinarySessionCannotGainAdministrativeDetailsFromDatabasePromotion) {
    auto authenticated = admin(); authenticated.sessions = proto::ROUTER_SESSION_CLIENT;
    const auto promoted = admin();
    EXPECT_TRUE(currentRouterSessionAllowed(authenticated, promoted, proto::ROUTER_SESSION_CLIENT));
    EXPECT_FALSE(currentRouterSessionAllowed(authenticated, promoted, proto::ROUTER_SESSION_ADMIN));
    EXPECT_FALSE(currentRouterSessionAllowed(promoted, promoted, 0));
    EXPECT_FALSE(currentRouterSessionAllowed(promoted, promoted, proto::ROUTER_SESSION_HOST));
    EXPECT_FALSE(currentRouterSessionAllowed(base::User(), promoted, proto::ROUTER_SESSION_ADMIN));
}

TEST(HostSessionPolicy, RechecksBothHostAccountAndRouterRights) {
    auto authenticated = admin(); authenticated.entry_id = 0;
    authenticated.sessions = 8; // SYSTEM_INFO, independent of Router role bits.
    auto current = authenticated;
    EXPECT_TRUE(currentHostAdministrativeUserAllowed(authenticated, current, true));
    EXPECT_FALSE(currentHostAdministrativeUserAllowed(authenticated, current, false));
    current.flags = 0;
    EXPECT_FALSE(currentHostAdministrativeUserAllowed(authenticated, current, true));
    current = authenticated; current.sessions = 1;
    EXPECT_FALSE(currentHostAdministrativeUserAllowed(authenticated, current, true));
    EXPECT_FALSE(currentHostAdministrativeUserAllowed(authenticated, base::User(), true));
    auto unprivileged = authenticated; unprivileged.sessions = 1;
    EXPECT_FALSE(currentHostAdministrativeUserAllowed(unprivileged, authenticated, true));
}

TEST(HostSessionPolicy, CredentialRotationOrReplacementNeedsNewConnection) {
    auto authenticated = admin(); authenticated.entry_id = 0; authenticated.sessions = 8;
    for (unsigned change = 0; change < 4; ++change) {
        auto current = authenticated;
        if (change == 0) current.name = u"replacement";
        if (change == 1) current.group = "new-group";
        if (change == 2) current.salt.push_back(99);
        if (change == 3) current.verifier.push_back(99);
        EXPECT_FALSE(currentHostAdministrativeUserAllowed(authenticated, current, true));
    }
    EXPECT_FALSE(currentHostAdministrativeUserAllowed(base::User(), authenticated, true));
}

TEST(UpdateStagingPolicy, CleanupCannotSelectOtherFilesOrPaths) {
    EXPECT_TRUE(isOwnedUpdateStagingName(L"aspia-host-0123456789abcdef0123456789abcdef.msi"));
    for (const auto* name : { L"aspia-host-.msi", L"other.msi", L"aspia-host-0123456789abcdef0123456789abcdef.msi.bak",
        L"../aspia-host-0123456789abcdef0123456789abcdef.msi", L"aspia-host-0123456789abcdef0123456789abcdeg.msi",
        L"aspia-host-0123456789abcdef0123456789abcdef.msi:stream", L"ASPIA-HOST-0123456789abcdef0123456789abcdef.msi" })
        EXPECT_FALSE(isOwnedUpdateStagingName(name));
}
}
