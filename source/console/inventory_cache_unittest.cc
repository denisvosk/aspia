// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#include "console/inventory_cache_policy.h"
#include <gtest/gtest.h>
namespace console {
namespace {
QJsonObject cache(const QString& scope){return QJsonObject{{QStringLiteral("version"),2},{QStringLiteral("scope"),scope},
    {QStringLiteral("entries"),QJsonObject{{QStringLiteral("pc"),QJsonObject{{QStringLiteral("summary"),QJsonObject{{QStringLiteral("cpu"),QStringLiteral("Private hardware")}}},
        {QStringLiteral("presence"),QJsonObject{{QStringLiteral("last_seen"),QStringLiteral("123")}}}}}}}};}
TEST(InventoryCache,RestoreCannotDiscloseBeforeFreshAuthorizationAndClearsOnRevocation){
    InventoryTarget target;target.key=QStringLiteral("pc");InventoryCachePending pending;
    ASSERT_TRUE(pending.restore(cache(QStringLiteral("scope-a")),QStringLiteral("scope-a"),{target}));
    EXPECT_TRUE(pending.snapshots(false).isEmpty());EXPECT_TRUE(pending.presence(false).isEmpty());
    EXPECT_EQ(pending.snapshots(true).size(),1);EXPECT_EQ(pending.presence(true).size(),1);
    ASSERT_TRUE(pending.restore(cache(QStringLiteral("scope-a")),QStringLiteral("scope-a"),{target}));pending.clear();
    EXPECT_TRUE(pending.snapshots(true).isEmpty());EXPECT_TRUE(pending.presence(true).isEmpty());
}
TEST(InventoryCache,AccountScopeMismatchAndLegacyPlaintextAreNotRestored){
    InventoryTarget target;target.key=QStringLiteral("pc");InventoryCachePending pending;
    EXPECT_FALSE(pending.restore(cache(QStringLiteral("scope-a")),QStringLiteral("scope-b"),{target}));EXPECT_TRUE(pending.snapshots(true).isEmpty());
    auto legacy=cache(QStringLiteral("scope-a"));legacy.insert(QStringLiteral("version"),1);
    EXPECT_FALSE(pending.restore(legacy,QStringLiteral("scope-a"),{target}));
}
TEST(InventoryCache,ScopeIncludesRouterAccountEndpointAndBook){
    client::RouterConfig router;router.address=u"router";router.port=8060;router.username=u"alice";
    const auto a=inventoryCacheScope(QStringLiteral("book"),router);router.username=u"bob";EXPECT_NE(a,inventoryCacheScope(QStringLiteral("book"),router));
    router.username=u"alice";router.port=8061;EXPECT_NE(a,inventoryCacheScope(QStringLiteral("book"),router));
    router.port=8060;EXPECT_NE(a,inventoryCacheScope(QStringLiteral("other-book"),router));
    EXPECT_TRUE(inventoryCacheScope(QStringLiteral("book"),std::nullopt).isEmpty());
}
}
}
