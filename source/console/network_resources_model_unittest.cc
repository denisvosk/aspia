// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#include "console/network_resources_model.h"
#include <gtest/gtest.h>
#include "host/network_resource_snapshot.h"
#include "common/network_resources_policy.h"
namespace console {
namespace {
InventoryTarget endpoint(const char* key,const char* name,const char* ip){InventoryTarget t;t.key=key;t.local_name=name;t.local_addresses=QStringList{QString::fromLatin1(ip)};return t;}
TEST(NetworkResources,ReturnToGroupDoesNotDropSnapshotsOrChangeTheirAge) {
    auto a=endpoint("a","A","192.0.2.1"),b=endpoint("b","B","192.0.2.2");
    a.config.username=u"operator";
    NetworkResourceCache cache;
    NetworkResourceCache::Report r;
    r.set_status(r.PARTIAL);
    r.add_files()->set_id(42);
    ASSERT_TRUE(cache.store(a,r,100));
    cache.retain({a,b}); // The full directory stays the same while selecting B.
    EXPECT_FALSE(cache.find(b));
    ASSERT_TRUE(cache.store(b,r,200));
    cache.retain({a,b});
    ASSERT_TRUE(cache.find(a));
    EXPECT_EQ(cache.find(a)->report.files(0).id(),42u);
    EXPECT_EQ(cache.find(a)->received,100);
    cache.fail(a,"timeout",false);
    EXPECT_EQ(cache.find(a)->received,100);
    EXPECT_FALSE(cache.find(a)->error.isEmpty());
    cache.fail(a,"permission denied",true);
    ASSERT_TRUE(cache.find(a));
    EXPECT_EQ(cache.find(a)->report.files_size(),0);
    EXPECT_EQ(cache.find(a)->received,0);
    cache.retain({b});
    EXPECT_FALSE(cache.find(a));
    auto other=b;other.config.username=u"different";
    EXPECT_FALSE(cache.find(other));
    cache.retain({other});
    EXPECT_FALSE(cache.find(b));
}
TEST(NetworkResources,CacheBudgetEvictsOldObservations) {
    NetworkResourceCache cache(9000);
    auto a=endpoint("a","A",""),b=endpoint("b","B",""),c=endpoint("c","C","");
    cache.store(a,{},100);cache.store(b,{},200);
    ASSERT_TRUE(cache.find(a));
    cache.store(c,{},300);
    EXPECT_TRUE(cache.find(a));EXPECT_TRUE(cache.find(c));EXPECT_FALSE(cache.find(b));
}

TEST(NetworkResources,OneScanForAllPagesAndIndependentAccountExpiry) {
    using Snapshot=host::NetworkResourceSnapshot;
    using namespace std::chrono_literals;
    Snapshot cache;
    const auto now=Snapshot::Time{}+1h;
    const Snapshot::Owner owner{"operator","host_user"};
    bool read_names=false;
    const auto generation=cache.begin(owner,false,now,&read_names);
    ASSERT_TRUE(read_names);
    Snapshot::Report data;
    data.set_status(data.PARTIAL);data.set_local_handles(true);data.set_files_available(true);
    data.set_accounts_available(true);data.set_accounts_complete(true);
    data.add_accounts()->set_network_user("saved");
    for(unsigned i=0;i<300;++i)data.add_files()->set_id(i);
    Snapshot::Request query;query.set_limit(128);
    auto page=cache.complete(generation,data,query,now,now);
    ASSERT_TRUE(page.more());ASSERT_EQ(page.files_size(),128);
    ASSERT_NE(page.snapshot_id(),0u);
    EXPECT_EQ(page.accounts_size(),1);
    query.set_snapshot_id(page.snapshot_id());query.set_cursor(page.next_cursor());
    EXPECT_EQ(cache.next({"other","host_user"},query,now).status(),data.STALE);
    page=cache.next(owner,query,now+1s);
    ASSERT_EQ(page.files_size(),128);EXPECT_EQ(page.files(0).id(),128u);
    EXPECT_EQ(page.accounts_size(),0);
    query.set_cursor(page.next_cursor());
    page=cache.next(owner,query,now+2s);
    ASSERT_EQ(page.files_size(),44);EXPECT_EQ(page.files(43).id(),299u);
    EXPECT_FALSE(page.more());
    EXPECT_EQ(cache.next(owner,query,now+3s).status(),data.STALE);
    auto second=cache.begin(owner,false,now+30s,&read_names);
    EXPECT_FALSE(read_names);
    data.clear_accounts();data.set_accounts_complete(false);
    data.mutable_files(0)->set_id(500);
    page=cache.complete(second,data,{},now+30s,now+31s);
    ASSERT_EQ(page.accounts_size(),1);EXPECT_EQ(page.accounts_age_seconds(),31u);
    EXPECT_EQ(page.files(0).id(),500u);
    EXPECT_EQ(cache.next(owner,query,now+32s).status(),data.STALE);
    query.set_snapshot_id(page.snapshot_id());
    EXPECT_EQ(cache.next(owner,query,now+160s).status(),data.STALE);
    cache.begin(owner,false,now+301s,&read_names);EXPECT_TRUE(read_names);
    const auto ongoing=cache.begin(owner,true,now+310s,&read_names);EXPECT_TRUE(read_names);
    cache.reset();
    EXPECT_EQ(cache.complete(ongoing,data,{},now+310s,now+311s).status(),data.STALE);
}
TEST(NetworkResources,LoginMatchesOwnerSessionServerAndShare){
    using A=proto::system_info::NetworkAccount;
    proto::system_info::NetworkResourcesReport r;
    auto* f=r.add_files();f->set_server("files");f->set_path("\\\\files\\shared\\doc.xlsx");
    f->set_user("PC\\owner");f->set_session_id(3);
    auto* a=r.add_accounts();a->set_server("FILES");a->set_session_id(3);a->set_windows_user("pc\\Owner");
    a->set_network_user("PC\\owner");a->set_state(A::CONNECTED);a->set_share("shared");
    EXPECT_TRUE(networkLogin(*a).isEmpty());
    auto* b=r.add_accounts();*b=*a;b->set_state(A::SAVED);b->clear_share();b->set_network_user("files\\User-03");
    auto match=[&](){return accountForFile(r,*f);};
    EXPECT_EQ(match().name,QString("User-03"));
    auto* c=r.add_accounts();*c=*b;c->set_network_user("Domain\\other");c->set_session_id(4);
    EXPECT_EQ(match().source,FileAccount::Saved);
    c->set_session_id(3);c->set_windows_user("PC\\other");
    EXPECT_EQ(match().name,QString("User-03"));
    c->set_windows_user("PC\\owner");
    EXPECT_EQ(match().source,FileAccount::Ambiguous);
    a->set_smb_verified(true);a->set_network_user("Domain\\active");a->set_share("elsewhere");
    EXPECT_TRUE(match().name.isEmpty());
    a->set_share("SHARED");
    EXPECT_EQ(match().source,FileAccount::Ambiguous);
    c->set_session_id(4);
    EXPECT_EQ(match().name,QString("User-03"));
    EXPECT_EQ(match().source,FileAccount::Saved);
    b->set_session_id(4);
    EXPECT_TRUE(match().name.isEmpty());
    EXPECT_EQ(match().source,FileAccount::None);
    a->set_share("elsewhere");
    EXPECT_EQ(match().source,FileAccount::None);
    b->set_server("192.0.2.1");b->set_network_user("192.0.2.1\\example");
    EXPECT_EQ(networkLogin(*b),QString("example"));
}
TEST(NetworkResources,SavedLoginReplacesVerifiedDesktopEchoInFilesAndMatrix){
    using A=proto::system_info::NetworkAccount;
    proto::system_info::NetworkResourcesReport r;
    r.set_computer_name("WS");r.set_status(r.PARTIAL);r.set_accounts_available(true);
    auto* a=r.add_accounts();a->set_server("FILES");a->set_share("docs");
    a->set_session_id(2);a->set_windows_user("WS\\owner");a->set_network_user("ws\\Owner");
    a->set_state(A::CONNECTED);a->set_smb_verified(true);
    EXPECT_TRUE(networkLogin(*a).isEmpty());
    auto* b=r.add_accounts();*b=*a;b->set_server("files");b->clear_share();
    b->set_network_user("FILES\\User-03");b->set_state(A::SAVED);b->set_smb_verified(false);
    EXPECT_EQ(networkLogin(*b),QString("User-03"));
    proto::system_info::NetworkOpenFile f;f.set_server("files");f.set_path("\\\\files\\docs\\");
    f.set_user("ws\\OWNER");f.set_session_id(2);f.set_object_kind(f.FOLDER);
    f.set_launch_path("\\\\files\\docs\\a.log");
    EXPECT_EQ(accountForFile(r,f).name,QString("User-03"));
    EXPECT_EQ(accountForFile(r,f).source,FileAccount::Saved);
    f.set_object_kind(f.REGULAR_FILE);f.clear_launch_path();f.set_path("\\\\files\\docs\\book.xlsx");
    EXPECT_EQ(accountForFile(r,f).name,QString("User-03"));
    EXPECT_EQ(accountForFile(r,f).source,FileAccount::Saved);
    auto pc=endpoint("pc","WS","192.0.2.1"),server=endpoint("srv","files","192.0.2.2");
    const auto matrix=networkAccountsMatrix({pc},{server},{{pc.key,r}},{});
    EXPECT_EQ(matrix.rows[0][4],QString("User-03"));
    r.mutable_accounts()->RemoveLast();
    EXPECT_EQ(accountForFile(r,f).source,FileAccount::None);
    const auto empty=networkAccountsMatrix({pc},{server},{{pc.key,r}},{});
    EXPECT_EQ(empty.rows[0][4],QString("Not found in partial data"));
}
TEST(NetworkResources,SeparateDocumentsFromFolderHandlesAndLaunchHints){
    using F=proto::system_info::NetworkOpenFile;
    proto::system_info::NetworkResourcesReport r;
    auto* f=r.add_files();f->set_object_kind(F::FOLDER);f->set_path("\\\\files\\share\\folder\\");
    auto* a=r.add_files();*a=*f;a->set_launch_path("\\\\files\\share\\folder\\test.log");
    auto* b=r.add_files();b->set_object_kind(F::REGULAR_FILE);b->set_path("\\\\files\\share\\~$one.xlsx");
    auto* c=r.add_files();*c=*b;c->set_path("\\\\files\\share\\one.xlsx");
    *r.add_files()=*c;
    auto* d=r.add_files();*d=*c;d->set_process_id(2);
    r.add_files()->set_path("\\\\files\\share\\legacy");
    const auto v=networkFileView(r,false);
    EXPECT_EQ(v.files,2);EXPECT_EQ(v.folders,1);EXPECT_EQ(v.launches,1);EXPECT_EQ(v.unknown,1);
    EXPECT_EQ(v.rows,QVector<int>({1,3,5,6}));
    EXPECT_EQ(networkFileView(r,true).rows.size(),7);
    using common::network_resources::documentArgument;
    EXPECT_TRUE(documentArgument(a->launch_path()));
    for(auto invalid:{"\\\\files\\share","\\\\files\\share\\","\\\\files\\share\\..\\x","C:\\doc","\\\\files\\share\\file:stream"})
        EXPECT_FALSE(documentArgument(invalid));
}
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

TEST(NetworkResources,ConfirmedClosePreservesEnumerationAndAccounts){
    using Report=proto::system_info::NetworkResourcesReport;
    Report report;report.set_status(Report::PARTIAL);report.set_files_available(true);
    report.set_accounts_available(true);report.set_collected_at(1234);report.add_notes("Some records unavailable");
    auto* account=report.add_accounts();account->set_server("files01");account->set_network_user("alice");
    auto* file=report.add_files();file->set_id(71);file->set_backend(2);file->set_path("C:\\Share\\report.xlsx");
    file->set_user("alice");file->set_client("pc-one");file->set_client_known(true);file->set_locks(1);
    auto closed=*file;closed.set_locks(0); // The lock count may change while the identity remains stable.
    auto* other=report.add_files();*other=closed;other->set_id(72);other->set_path("C:\\Share\\other.xlsx");
    EXPECT_TRUE(networkRemoveClosedFile(&report,closed));
    ASSERT_EQ(report.files_size(),1);EXPECT_EQ(report.files(0).id(),72U);
    EXPECT_EQ(report.accounts_size(),1);EXPECT_EQ(report.collected_at(),1234);
    EXPECT_EQ(report.status(),Report::PARTIAL);EXPECT_EQ(report.notes_size(),1);
    EXPECT_TRUE(report.accounts_available());EXPECT_TRUE(report.files_available());
    EXPECT_FALSE(networkRemoveClosedFile(&report,closed));
}

TEST(NetworkResources,ConfirmedCloseDoesNotRemoveReusedOrUnresolvedHandle){
    proto::system_info::NetworkResourcesReport report;
    auto* file=report.add_files();file->set_id(71);file->set_backend(2);file->set_path("C:\\Share\\report.xlsx");
    file->set_user("alice");file->set_client("pc-one");file->set_client_known(true);
    auto original=*file;
    file->set_user("bob");
    EXPECT_FALSE(networkRemoveClosedFile(&report,original));
    ASSERT_EQ(report.files_size(),1);EXPECT_EQ(report.files(0).user(),"bob");
    original=*file;original.set_client_known(false);
    EXPECT_FALSE(networkRemoveClosedFile(&report,original));
    EXPECT_EQ(report.files_size(),1);
}

void addAccount(proto::system_info::NetworkResourcesReport& report,const char* server,const char* user){
    auto* account=report.add_accounts();account->set_state(account->SAVED);
    account->set_server(server);account->set_network_user(user);
}

TEST(NetworkResources,AccountMatrixUsesServerIdentitiesAndKeepsDomainDistinctions){
    auto pc=endpoint("pc","PC-ONE","192.0.2.10");pc.name="Reception";pc.host_id=42;
    auto one=endpoint("server-one","FILES01.example","192.0.2.20");one.name="Documents";one.host_id=5;
    auto two=endpoint("server-two","FILES02","192.0.2.21");two.name="Archives";
    proto::system_info::NetworkResourcesReport report;report.set_status(report.SUCCESS);report.set_accounts_available(true);
    addAccount(report,"FILES01","FILES01\\alice");
    addAccount(report,"192.0.2.20","192.0.2.20\\ALICE");
    addAccount(report,"files01.example.","alice");
    addAccount(report,"files01","DOMAIN-A\\alice");
    addAccount(report,"files01","DOMAIN-B\\alice");
    addAccount(report,"files02","bob");
    const auto matrix=networkAccountsMatrix({pc},{one,two,one},{{pc.key,report}},{});
    ASSERT_EQ(matrix.headers.size(),6);ASSERT_EQ(matrix.rows.size(),1);
    EXPECT_TRUE(matrix.headers[4].contains("Documents"));EXPECT_TRUE(matrix.headers[4].contains("FILES01.example"));
    EXPECT_EQ(matrix.rows[0][0],QString("Reception"));EXPECT_EQ(matrix.rows[0][1],QString("42"));
    EXPECT_EQ(matrix.rows[0][2],QString("PC-ONE"));EXPECT_EQ(matrix.rows[0][3],QString("192.0.2.10"));
    EXPECT_EQ(matrix.rows[0][4],QString("alice; DOMAIN-A\\alice; DOMAIN-B\\alice"));
    EXPECT_EQ(matrix.rows[0][5],QString("bob"));
}

TEST(NetworkResources,AccountMatrixKeepsEveryComputerAndDistinguishesMissingData){
    auto server=endpoint("server","FILES01","192.0.2.20");
    QVector<InventoryTarget> pcs;
    for(const char* key:{"complete","missing","failed","partial","unavailable","denied"}){
        InventoryTarget pc;pc.key=key;pc.name=key;pcs.push_back(pc);
    }
    proto::system_info::NetworkResourcesReport complete;complete.set_status(complete.SUCCESS);complete.set_accounts_available(true);
    auto partial=complete;partial.set_status(partial.PARTIAL);
    auto unavailable=complete;unavailable.set_accounts_available(false);
    auto denied=complete;denied.set_status(denied.ACCESS_DENIED);addAccount(denied,"FILES01","old-secret-user");
    const auto matrix=networkAccountsMatrix(pcs,{server},
        {{"complete",complete},{"partial",partial},{"unavailable",unavailable},{"denied",denied}},{{"failed","Timeout"}});
    ASSERT_EQ(matrix.rows.size(),6);
    EXPECT_EQ(matrix.rows[0][4],QString("No account observed"));
    EXPECT_EQ(matrix.rows[1][4],QString("No data"));
    EXPECT_EQ(matrix.rows[2][4],QString("Collection failed"));
    EXPECT_EQ(matrix.rows[3][4],QString("Not found in partial data"));
    EXPECT_EQ(matrix.rows[4][4],QString("No data"));
    EXPECT_EQ(matrix.rows[5][4],QString("Collection failed"));
}

TEST(NetworkResources,AccountMatrixDoesNotGuessAmbiguousServerOrFriendlyAlias){
    InventoryTarget pc;pc.key="pc";
    auto one=endpoint("one","FILES.example","192.0.2.20");one.name="Documents";
    auto two=endpoint("two","FILES.other","192.0.2.21");two.name="Documents";
    proto::system_info::NetworkResourcesReport report;report.set_status(report.SUCCESS);report.set_accounts_available(true);
    addAccount(report,"FILES","alice");addAccount(report,"Documents","bob");
    const auto matrix=networkAccountsMatrix({pc},{one,two},{{pc.key,report}},{});
    ASSERT_EQ(matrix.rows.size(),1);
    EXPECT_EQ(matrix.rows[0][4],QString("Not found in partial data"));
    EXPECT_EQ(matrix.rows[0][5],QString("Not found in partial data"));
    EXPECT_NE(matrix.headers[4],matrix.headers[5]);
}

TEST(NetworkResources,AccountMatrixCsvIsExcelFriendlyAndEscapesAllData){
    InventoryTarget pc;pc.key="pc";pc.name="=SUM(A1:A2)";pc.local_name="+PC";pc.local_addresses=QStringList{"@IP"};
    auto server=endpoint("server","FILES01","192.0.2.20");server.name="-Server";
    proto::system_info::NetworkResourcesReport report;report.set_status(report.SUCCESS);report.set_accounts_available(true);
    addAccount(report,"FILES01","@command;\"quoted\"\nline");
    const auto bytes=networkAccountsMatrixCsv(networkAccountsMatrix({pc},{server},{{pc.key,report}},{}));
    EXPECT_TRUE(bytes.startsWith("\xEF\xBB\xBF"));
    EXPECT_TRUE(bytes.contains("\"'=SUM(A1:A2)\""));
    EXPECT_TRUE(bytes.contains("\"'+PC\""));EXPECT_TRUE(bytes.contains("\"'@IP\""));
    EXPECT_TRUE(bytes.contains("\"'-Server (FILES01 / 192.0.2.20)\""));
    EXPECT_TRUE(bytes.contains("\"'@command;\"\"quoted\"\"\nline\""));
    EXPECT_TRUE(bytes.endsWith("\r\n"));
}

}
}

TEST(NetworkResourcePolicy, UncServersExcludeDeviceNamespacesAndPipes) {
    using common::network_resources::uncServer;
    EXPECT_EQ(uncServer("\\\\Server2008\\Share\\File.docx"), "server2008");
    EXPECT_EQ(uncServer("\\\\192.168.84.11\\Share\\"), "192.168.84.11");
    EXPECT_TRUE(uncServer("C:\\Users\\file.docx").empty());
    EXPECT_TRUE(uncServer("\\\\?\\C:\\file.docx").empty());
    EXPECT_TRUE(uncServer("\\\\server\\IPC$\\pipe").empty());
    EXPECT_TRUE(uncServer("\\\\server").empty());
}
