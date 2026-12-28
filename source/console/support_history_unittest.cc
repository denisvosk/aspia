// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#include "console/support_history.h"
#include "common/support_policy.h"
#include <gtest/gtest.h>
namespace {
using namespace common::support;
TEST(SupportPilot, NeverReusesOldOrUnauthorizedPolicy)
{
    State s; Change c;
    s.set_revision(std::string(16,'a'));c.set_expected_revision(s.revision());
    EXPECT_FALSE(validChange(s,c,false));
    EXPECT_TRUE(validChange(s,c,true));
    s.set_manageable(true);
    c.set_block_mask(16); // dormant preset without monitoring
    EXPECT_TRUE(validChange(s,c,false));
    c.set_filter_enabled(true);
    EXPECT_TRUE(validChange(s,c,false));
    c.set_block_mask(0);EXPECT_FALSE(validChange(s,c,false));
    c.set_block_mask(64);EXPECT_FALSE(validChange(s,c,false));
    c.set_block_mask(2);s.set_revision(std::string(16,'b'));EXPECT_FALSE(validChange(s,c,false));
}
TEST(SupportPilot, OnlyFixedProductsAndNoSubstringMatches)
{
    EXPECT_EQ(identify(QStringLiteral("RuDesktop.exe")),Obs::RUDESKTOP);
    EXPECT_EQ(identify(QStringLiteral("RUSTDESK.exe")),Obs::RUSTDESK);
    EXPECT_EQ(identify(QStringLiteral("RuDesk.exe")),Obs::RUDESK);
    EXPECT_EQ(identify(QStringLiteral("Kontur.Dostup.Session.Host.exe")),Obs::KONTUR);
    EXPECT_EQ(identify(QStringLiteral("AnyDesk.exe.old")),Obs::OTHER);
    EXPECT_EQ(identify(QStringLiteral("aspia_host_service.exe")),Obs::OTHER);
    EXPECT_EQ(identify(QStringLiteral("msedge.exe")),Obs::OTHER);
}
TEST(SupportPilot, SocketActivityAndGapsDoNotBecomeLogins)
{
    Transitions t;
    QVector<console::MonitoringMarker> rows;
    auto record=[&](const Event& e) { rows.push_back({quint64(rows.size()+1),100+5*rows.size(),e}); };
    Snapshot sample;
    auto& o=sample[{Obs::RUSTDESK,42,1,{},53000,21117}];
    o.set_product(Obs::RUSTDESK);o.set_pid(42);o.set_local_port(53000);o.set_port(21117);
    t.update(sample,true,record);t.update(sample,true,record);
    ASSERT_EQ(rows.size(),1);
    t.update({},false,record);
    t.update(sample,true,record);t.update({},true,record);
    const auto h=console::supportHistory(rows,0);
    ASSERT_EQ(h.rows.size(),3);EXPECT_TRUE(h.gap);EXPECT_EQ(h.tcp,2);
    EXPECT_EQ(h.accepted,0);EXPECT_EQ(h.requests,0);
    EXPECT_EQ(h.rows[0].end,0);EXPECT_EQ(h.rows[2].end,115);
}
TEST(SupportPilot, ConcurrentFlowsUseIndependentIdsAndNeverCountAsSessions)
{
    support_flow::Wire w{support_flow::Open,8,309,1,55001,443,17,0,45,100000};
    EXPECT_TRUE(support_flow::valid(w,101000));
    EXPECT_FALSE(support_flow::valid(w,121000));
    w.product=3;EXPECT_FALSE(support_flow::valid(w,101000));
    w.product=8;w.protocol=1;EXPECT_FALSE(support_flow::valid(w,101000));
    QVector<console::MonitoringMarker> rows;
    for(int i:{1,2,-2,-1}) {
        Event e;
        e.set_kind(i>0?Event::SUPPORT_TCP_SEEN:Event::SUPPORT_TCP_GONE);
        auto* s=e.mutable_support();s->set_product(Obs::RUDESKTOP);s->set_udp(true);
        s->set_pid(309);s->set_flow_id(std::abs(i));s->set_flow_utc_ms(100000+rows.size()*1000);
        rows.push_back({quint64(rows.size()+1),105,e});
    }
    const auto h=console::supportHistory(rows,0);
    ASSERT_EQ(h.rows.size(),2);EXPECT_EQ(h.rows[0].end,103);EXPECT_EQ(h.rows[1].end,102);
    EXPECT_EQ(h.accepted,0);EXPECT_EQ(h.tcp,2);
    qint64 a,b;bool exact;
    EXPECT_FALSE(console::supportInterval(h.rows[0],a,b,exact));
}
TEST(SupportPilot, OnlyConsistentSessionEvidenceGetsAnInterval)
{
    const auto tv=incoming(Obs::TEAMVIEWER,"12345678\tname\t15-11-2026 23:59:10\t16-11-2026 00:01:10\tuser\tRemoteControl");
    const auto end=QDateTime(QDate(2026,11,16),QTime(0,1,10),Qt::UTC).toSecsSinceEpoch();
    qint64 a=0,b=0;bool exact=false;
    EXPECT_TRUE(console::supportInterval({{1,end+3,tv},0},a,b,exact));
    EXPECT_TRUE(exact);EXPECT_EQ(b,end);EXPECT_EQ(a,end-120);
    EXPECT_FALSE(console::supportInterval({{1,end+3600,tv},0},a,b,exact));
    Event rdp;rdp.set_kind(Event::SUPPORT_RDP_SEEN);
    EXPECT_FALSE(console::supportInterval({{1,100,rdp},0},a,b,exact));
    EXPECT_TRUE(console::supportInterval({{1,100,rdp},185},a,b,exact));
    EXPECT_FALSE(exact);
}
TEST(SupportPilot, OnlyRecognizedIncomingEventsHaveEvidence)
{
    const auto a=incoming(Obs::ANYDESK,"Incoming  2026-11-15, 08:03  User  12345678  ignored");
    EXPECT_EQ(a.kind(),Event::SUPPORT_ACCEPTED);EXPECT_FALSE(a.exact_end());
    EXPECT_EQ(a.support().peer_id(),"12345678");
    EXPECT_EQ(a.SerializeAsString().find("ignored"),std::string::npos);
    EXPECT_EQ(incoming(Obs::ANYDESK,"Incoming  2026-11-15, 08:03  Unknown  12345678").kind(),Event::SUPPORT_REQUEST);
    EXPECT_EQ(incoming(Obs::ANYDESK,"Outgoing  2026-11-15, 08:03  User  12345678").kind(),Event::UNKNOWN);
    const auto tv=incoming(Obs::TEAMVIEWER,"12345678\tname\t15-11-2026 23:59:10\t16-11-2026 00:01:10\tuser\tRemoteControl");
    EXPECT_EQ(tv.kind(),Event::SUPPORT_ACCEPTED);EXPECT_TRUE(tv.exact_end());EXPECT_EQ(tv.duration_s(),120u);
    EXPECT_EQ(incoming(Obs::TEAMVIEWER,"12345678\tname\t15-11-2026 23:59:10\t16-11-2026 00:01:10\tuser\tFileTransfer").kind(),Event::UNKNOWN);
}
}
