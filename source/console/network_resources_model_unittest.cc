// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#include "console/network_resources_model.h"
#include <gtest/gtest.h>
#include "common/network_resources_policy.h"
namespace console {
namespace {
InventoryTarget endpoint(const char* key,const char* name,const char* ip){InventoryTarget t;t.key=key;t.local_name=name;t.local_addresses=QStringList{QString::fromLatin1(ip)};return t;}
TEST(NetworkResources,MatchesOnlyUniqueClientIdentity){
    QVector<InventoryTarget> targets{endpoint("a","PC-ONE.example","192.0.2.10"),endpoint("b","PC-TWO","192.0.2.11")};
    EXPECT_EQ(networkEndpointForClient("\\\\PC-ONE",targets),QString("a"));
    EXPECT_EQ(networkEndpointForClient("pc-one.example.",targets),QString("a"));
    EXPECT_EQ(networkEndpointForClient("192.0.2.11",targets),QString("b"));
    EXPECT_TRUE(networkEndpointForClient("unknown",targets).isEmpty());
    EXPECT_TRUE(networkEndpointForClient("",targets).isEmpty());
    targets.push_back(endpoint("c","PC-ONE.other","192.0.2.10"));
    EXPECT_TRUE(networkEndpointForClient("PC-ONE",targets).isEmpty());
    EXPECT_TRUE(networkEndpointForClient("192.0.2.10",targets).isEmpty());
    EXPECT_EQ(networkEndpointForClient("PC-ONE.example",targets),QString("a"));
}
TEST(NetworkResources,NeverMatchesFriendlyAliasOrAccount){
    auto t=endpoint("a","PC-ONE","192.0.2.10");t.name="ivanova";
    EXPECT_TRUE(networkEndpointForClient("ivanova",{t}).isEmpty());
    EXPECT_TRUE(networkEndpointForClient("domain\\ivanova",{t}).isEmpty());
}
TEST(NetworkResources,RejectsHandleReuseOrUnresolvedClient){
    proto::system_info::NetworkOpenFile a;a.set_id(12);a.set_backend(2);a.set_path("C:\\share\\file.xlsx");a.set_user("domain\\user");a.set_client("pc-one");a.set_client_known(true);
    auto b=a;EXPECT_TRUE(networkFileIdentityMatches(a,b));
    b.set_user("other");EXPECT_FALSE(networkFileIdentityMatches(a,b));b=a;
    b.set_path("C:\\other.xlsx");EXPECT_FALSE(networkFileIdentityMatches(a,b));b=a;
    b.set_client("pc-two");EXPECT_FALSE(networkFileIdentityMatches(a,b));b=a;
    b.set_backend(1);EXPECT_FALSE(networkFileIdentityMatches(a,b));b=a;
    b.set_client_known(false);EXPECT_FALSE(networkFileIdentityMatches(a,b));
}
TEST(NetworkResources,OnlyFileServerCredentialMetadata){
    using namespace common::network_resources;
    EXPECT_TRUE(savedFileAccountAllowed("Domain:target=FILES01","files01"));
    EXPECT_TRUE(savedFileAccountAllowed("\\\\FILES01\\share","files01"));
    EXPECT_FALSE(savedFileAccountAllowed("TERMSRV/files01","files01"));
    EXPECT_FALSE(savedFileAccountAllowed("Domain:target=TERMSRV/files01","files01"));
    EXPECT_FALSE(savedFileAccountAllowed("https://files01","files01"));
    EXPECT_FALSE(savedFileAccountAllowed("MicrosoftAccount:target=files01","files01"));
    EXPECT_FALSE(savedFileAccountAllowed("files02","files01"));
    EXPECT_TRUE(fileServerIdentity("LegacyGeneric:target=app").empty());
    EXPECT_TRUE(fileServerIdentity("user@files01").empty());
}

TEST(NetworkResources,FilesystemHandlesExcludePipesAndDevices){
    using common::network_resources::localFilesystemPath;
    EXPECT_TRUE(localFilesystemPath("C:\\share\\report.xlsx"));
    EXPECT_TRUE(localFilesystemPath("\\\\?\\D:\\share\\report.xlsx"));
    EXPECT_FALSE(localFilesystemPath("\\PIPE\\svcctl"));
    EXPECT_FALSE(localFilesystemPath("\\\\.\\pipe\\svcctl"));
    EXPECT_FALSE(localFilesystemPath("\\\\server\\IPC$"));
    EXPECT_FALSE(localFilesystemPath("C:relative.txt"));
}

}
}
