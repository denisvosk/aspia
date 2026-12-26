// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#include "common/router_authorization.h"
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
}
