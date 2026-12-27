// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#include "console/network_diagnostics_model.h"
#include <gtest/gtest.h>
#include <limits>
namespace console {
namespace {
using Transfer=proto::system_info::NetworkTransferResult;
NetworkDiagnosticEntry computer(const char* key,const char* name,const char* ip){
    NetworkDiagnosticEntry e;e.target.key=key;e.target.name=name;e.target.group="Office";
    auto* a=e.report.add_adapters();a->set_id(1);a->set_physical(true);a->set_up(true);a->set_kind(a->ETHERNET);
    a->set_receive_link_bps(1000000000);auto* address=a->add_addresses();address->set_address(ip);address->set_prefix_length(24);
    return e;
}
TEST(NetworkDiagnostics,RateUsesBytesAndMillisecondsAndKeepsUnknownSeparate){
    Transfer value;EXPECT_FALSE(networkTransferMbps(value));
    value.set_bytes(10000000);value.set_elapsed_ms(1000);value.set_status(Transfer::SUCCESS);
    ASSERT_TRUE(networkTransferMbps(value));EXPECT_DOUBLE_EQ(*networkTransferMbps(value),80.);
    value.set_status(Transfer::TOO_SHORT);EXPECT_TRUE(networkTransferText(value).contains("Short sample"));
    value.set_status(Transfer::ACCESS_DENIED);EXPECT_FALSE(networkTransferMbps(value));EXPECT_FALSE(networkTransferText(value).contains("0 Mbit"));
    value.set_status(Transfer::SUCCESS);value.set_elapsed_ms(0);EXPECT_FALSE(networkTransferMbps(value));
}
TEST(NetworkDiagnostics,MemoryCacheSurvivesGroupSwitchButInvalidatesChangedCredentials){
    NetworkDiagnosticCache cache;
    auto a=computer("a","PC A","192.0.2.10"),b=computer("b","PC B","198.51.100.10");
    a.target.config.username=u"admin";a.target.config.password=u"old";
    a.report.set_test_started_at(123);a.report.set_status(a.report.SUCCESS);
    cache.insert(a.target,a.report);cache.validate(b.target);cache.insert(b.target,b.report);
    a.target.group="Another group";cache.validate(a.target);
    EXPECT_EQ(cache.value(a.target.key).test_started_at(),123);
    EXPECT_EQ(networkDiagnosticMap({{a.target,cache.value(a.target.key),{}, {}}}).nodes.size(),1);
    a.target.config.password=u"new";cache.validate(a.target);
    EXPECT_EQ(cache.value(a.target.key).test_started_at(),0);
    cache.insert(a.target,a.report);auto denied=a.report;denied.set_status(denied.ACCESS_DENIED);
    cache.insert(a.target,denied);EXPECT_EQ(cache.value(a.target.key).adapters_size(),0);
}
TEST(NetworkDiagnostics,MemoryCacheDoesNotCrossRouterAccountsAndIsBounded){
    NetworkDiagnosticCache cache(9000);
    auto a=computer("a","A","192.0.2.10"),b=computer("b","B","192.0.2.11"),c=computer("c","C","192.0.2.12");
    a.target.config.router_config=client::RouterConfig();
    a.target.config.router_config->username=u"admin1";
    cache.insert(a.target,a.report);a.target.config.router_config->username=u"admin2";cache.validate(a.target);
    EXPECT_EQ(cache.value(a.target.key).adapters_size(),0);
    cache.insert(a.target,a.report);cache.insert(b.target,b.report);cache.insert(c.target,c.report);
    EXPECT_EQ(cache.value(a.target.key).adapters_size(),0);
    EXPECT_EQ(cache.value(c.target.key).adapters_size(),1);
}
TEST(NetworkDiagnostics,RowsUseNumericSortKeysAndDriverLinkUnits){
    auto e=computer("a","PC 12","192.0.2.10");e.target.host_id=42;
    e.report.mutable_download()->set_status(Transfer::SUCCESS);e.report.mutable_download()->set_bytes(10000000);e.report.mutable_download()->set_elapsed_ms(1000);
    const auto row=networkDiagnosticRow(e);
    EXPECT_EQ(row.cells.size(),NdColumnCount);EXPECT_EQ(row.sort_values.size(),NdColumnCount);
    EXPECT_EQ(row.sort_values[NdId].toULongLong(),42U);EXPECT_DOUBLE_EQ(row.sort_values[NdReceive].toDouble(),80.);
    EXPECT_EQ(row.sort_values[NdLink].toULongLong(),1000000000U);EXPECT_FALSE(row.sort_values[NdSend].isValid());
    EXPECT_TRUE(row.cells[NdLink].contains("Gbit/s"));
    EXPECT_TRUE(row.cells[NdLink].contains(QChar(0x00b7)));
    EXPECT_FALSE(row.cells[NdLink].contains(QChar(0x00c2)));
}
TEST(NetworkDiagnostics,NoPingReplyIsLossRatherThanZeroLatency){
    proto::system_info::NetworkPingResult ping;EXPECT_EQ(networkLossText(ping),QString("Not tested"));
    ping.set_sent(4);ping.set_status(ping.NO_REPLY);EXPECT_EQ(networkPingText(ping),QString("No reply"));EXPECT_TRUE(networkLossText(ping).startsWith("100"));
}
TEST(NetworkDiagnostics,SnapshotPreservesDatedTestsButNotAfterDeniedAccess){
    auto previous=computer("a","PC","192.0.2.10").report;previous.set_status(previous.SUCCESS);previous.set_test_started_at(100);previous.mutable_download()->set_bytes(12345);
    NetworkDiagnosticReport snapshot;snapshot.set_status(snapshot.SUCCESS);snapshot.set_collected_at(200);snapshot.set_computer_name("NEW-NAME");
    auto merged=networkDiagnosticSnapshotMerge(previous,snapshot);EXPECT_EQ(merged.test_started_at(),100);EXPECT_EQ(merged.collected_at(),200);EXPECT_EQ(merged.download().bytes(),12345U);EXPECT_EQ(merged.computer_name(),"NEW-NAME");
    snapshot.set_status(snapshot.ACCESS_DENIED);snapshot.mutable_target()->set_windows_user("must-not-survive");merged=networkDiagnosticSnapshotMerge(previous,snapshot);EXPECT_EQ(merged.test_started_at(),0);EXPECT_FALSE(merged.has_download());EXPECT_FALSE(merged.has_target());
}
TEST(NetworkDiagnostics,SubnetUsesReportedPrefixAndDoesNotInventMasks){
    EXPECT_EQ(networkDiagnosticSubnet("192.168.10.77",24),QString("192.168.10.0/24"));
    EXPECT_EQ(networkDiagnosticSubnet("10.12.45.6",16),QString("10.12.0.0/16"));
    EXPECT_TRUE(networkDiagnosticSubnet("unknown",24).isEmpty());EXPECT_TRUE(networkDiagnosticSubnet("192.0.2.1",33).isEmpty());
}
TEST(NetworkDiagnostics,MapOnlyDrawsKnownLogicalConnections){
    auto one=computer("one","Reception","192.0.2.10"),two=computer("two","Laboratory","198.51.100.10");
    auto map=networkDiagnosticMap({one,two});EXPECT_EQ(map.groups.size(),2);EXPECT_EQ(map.nodes.size(),2);EXPECT_TRUE(map.edges.isEmpty());
    one.report.mutable_adapters(0)->add_gateways("192.0.2.1");one.report.mutable_target()->set_server("FILES");one.report.mutable_target()->set_server_ip("192.0.2.20");one.report.mutable_target()->set_share("\\\\FILES\\Shared");
    map=networkDiagnosticMap({one});EXPECT_EQ(map.nodes.size(),3);EXPECT_EQ(map.edges.size(),2);
    for(const auto& node:map.nodes)if(node.kind!=NetworkMapNode::Computer)EXPECT_TRUE(node.endpoint_key.isEmpty());
}
TEST(NetworkDiagnostics,MapKeepsRepeatedSubnetsInDifferentGroupsSeparate){
    auto one=computer("one","Reception","192.168.1.10"),two=computer("two","Laboratory","192.168.1.10");
    one.target.group="Site A";two.target.group="Site B";
    const auto map=networkDiagnosticMap({one,two});EXPECT_EQ(map.groups.size(),2);EXPECT_TRUE(map.edges.isEmpty());
}
TEST(NetworkDiagnostics,ReportsEscapeHtmlCsvAndPreserveLocalDownloadMeaning){
    auto e=computer("one","=HYPERLINK(\"bad\")","192.0.2.10");e.report.set_computer_name("<script>alert(1)</script>");e.report.set_internet_is_local(true);
    e.report.set_internet_url("https://updates.example/a?a=1&b=2");e.report.set_status(e.report.PARTIAL);e.report.set_test_started_at(1234);e.error="<old result>";
    const auto csv=networkDiagnosticCsv({e});EXPECT_TRUE(csv.startsWith("\xef\xbb\xbf"));EXPECT_TRUE(csv.contains("'=HYPERLINK"));EXPECT_TRUE(csv.contains("Local network"));EXPECT_TRUE(csv.contains("Partial")||csv.contains("<old result>"));
    const auto html=networkDiagnosticHtml({e});EXPECT_TRUE(html.contains("<svg"));EXPECT_FALSE(html.contains("%11"));EXPECT_FALSE(html.contains("<script>"));EXPECT_TRUE(html.contains("&lt;script&gt;"));EXPECT_TRUE(html.contains("a=1&amp;b=2"));
}
TEST(NetworkDiagnostics,DeniedPayloadCannotLeakThroughReportsOrMap){
    auto e=computer("a","PC","192.0.2.10");e.report.set_status(e.report.ACCESS_DENIED);
    e.report.mutable_target()->set_share("private-server-share");e.report.mutable_target()->set_server_ip("192.0.2.20");e.report.add_notes("private-note");
    const auto csv=networkDiagnosticCsv({e});EXPECT_FALSE(csv.contains("private-"));
    const auto html=networkDiagnosticHtml({e});EXPECT_FALSE(html.contains("private-"));EXPECT_TRUE(networkDiagnosticMap({e}).edges.isEmpty());
}
TEST(NetworkDiagnostics,CsvDefusesFormulasBehindInvisiblePrefixes){
    auto e=computer("a","PC","192.0.2.10");e.target.name=QString(QChar(0))+QChar(0xfeff)+QStringLiteral("=1+1");
    const auto csv=networkDiagnosticCsv({e});EXPECT_TRUE(csv.contains(QByteArray("\"'\0",3)));
}
TEST(NetworkDiagnostics,RejectsOversizedAndInvalidMetrics){
    auto r=computer("a","PC","192.0.2.10").report;EXPECT_TRUE(networkDiagnosticReportValid(r));
    r.mutable_server_ping()->set_average_ms(std::numeric_limits<double>::quiet_NaN());EXPECT_FALSE(networkDiagnosticReportValid(r));r.clear_server_ping();
    r.mutable_server_ping()->set_sent(1);r.mutable_server_ping()->set_received(2);EXPECT_FALSE(networkDiagnosticReportValid(r));r.clear_server_ping();
    for(int i=0;i<513;++i)r.mutable_download()->add_samples();EXPECT_FALSE(networkDiagnosticReportValid(r));
}
}
}
