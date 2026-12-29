// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#include "console/monitoring_model.h"
#include "console/traffic_log.h"
#include "console/program_catalog.h"
#include "console/live_network.h"
#include "host/meter_history.h"
#include "host/traffic_processes.h"
#include <gtest/gtest.h>
#include <limits>
#include <algorithm>
namespace console {
namespace {
using Event=proto::system_info::MonitoringEvent;
MonitoringMarker marker(quint64 seq,qint64 utc,Event::Kind kind,quint32 session=1,const std::string& id={}) {
    MonitoringMarker m;m.seq=seq;m.utc=utc;m.event.set_kind(kind);m.event.set_session_id(session);m.event.set_connection_id(id);return m;
}
TEST(MonitoringModel, CatalogMergesCopiesByFullDigestAcrossHostsOnly) {
    programs::Builds builds;
    auto add=[&](const QString& machine,const std::string& path,const std::string& digest,quint64 creation){
        proto::system_info::NetworkCatalog catalog;
        auto* r=catalog.add_images();
        r->set_pid(114);r->set_creation(creation);r->set_path(path);r->set_sha256(digest);
        r->set_rx(100);r->set_tx(55);
        programs::merge(builds,machine,machine,catalog);
    };
    const std::string a(32,'a'),b=std::string(31,'a')+"b";
    add(QStringLiteral("PC1"),"C:\\a\\AnyDesk.exe",a,1);
    add(QStringLiteral("PC2"),"C:\\b\\1.exe",a,1);
    add(QStringLiteral("PC2"),"C:\\b\\1.exe",b,2);
    add(QStringLiteral("PC2"),"C:\\b\\1.exe","",3);
    add(QStringLiteral("PC2"),"C:\\b\\1.exe","",4);
    ASSERT_EQ(builds.size(),4);
    const auto group=builds.value(QString::fromLatin1(QByteArray::fromStdString(a).toHex()));
    EXPECT_EQ(group.instances.size(),2);EXPECT_EQ(group.hosts.size(),2);
    EXPECT_EQ(group.received,200u);EXPECT_EQ(group.sent,110u);
    EXPECT_EQ(group.aliases.size(),2);
}
TEST(MonitoringModel, DifferentBuildsAndRenamesStillHaveOneApplicationRule) {
    programs::Builds builds;
    proto::system_info::NetworkCatalog catalog;
    auto* a=catalog.add_images();a->set_sha256(std::string(32,'a'));
    a->set_path("C:\\a\\1.exe");a->set_original_exe("Something.EXE");
    auto* b=catalog.add_images();b->set_sha256(std::string(32,'b'));
    b->set_path("C:\\b\\something.exe");
    programs::merge(builds,QStringLiteral("PC"),QStringLiteral("PC"),catalog);
    ASSERT_EQ(builds.size(),2);
    const auto first=programs::group(builds.first(),builds.firstKey());
    const auto second=programs::group(builds.last(),builds.lastKey());
    EXPECT_TRUE(first.selectable);EXPECT_EQ(first.key,second.key);
    builds.first().tool=1;builds.last().tool=1;
    EXPECT_EQ(programs::group(builds.first(),builds.firstKey()).key,QStringLiteral("F1"));
    EXPECT_EQ(programs::group(builds.last(),builds.lastKey()).key,QStringLiteral("F1"));
    builds.first().conflict=true;
    EXPECT_FALSE(programs::group(builds.first(),builds.firstKey()).selectable);
}
TEST(MonitoringModel, RemoteSummaryCombinesProcessesPerComputerAndExcludesOldNames) {
    proto::system_info::NetworkCatalog c;
    c.set_enabled(true);
    auto add=[&](unsigned pid,unsigned tool,unsigned bytes){
        auto* e=c.add_images();e->set_pid(pid);e->set_tool(tool);e->set_rx(bytes);e->set_tx(7);
        return e;
    };
    add(20,1,4);add(21,1,9);add(0,1,123);add(50,4,36);
    add(22,0,44);add(23,1,80)->set_kind(3);
    const auto totals=programs::toolTotals(c);
    EXPECT_EQ(totals[0].rx,13u);EXPECT_EQ(totals[0].tx,14u);
    EXPECT_EQ(totals[3].rx,36u);
    c.set_enabled(false);
    EXPECT_EQ(programs::toolTotals(c)[0].rx,0u);
}
TEST(MonitoringModel, ToolTrafficKeepsSimultaneousProgramsAndGapsButNotDuplicateBuilds) {
    MonitoringPoint a;
    a.utc=120; a.seq=1; a.duration_ms=60000;
    a.programs.append(ProgramPoint{QByteArray(32,'a'),20,10,5,1});
    a.programs.append(ProgramPoint{QByteArray(32,'b'),10,5,4,1});
    a.programs.append(ProgramPoint{QByteArray(32,'c'),25,22,4,4});
    a.programs.append(ProgramPoint{QByteArray(32,'d'),12,22,2,0});
    const auto lanes=programs::toolBands({a});
    EXPECT_EQ(lanes[0].duration(60000,120000),10000);
    EXPECT_EQ(lanes[0].duration(65000,70000),0);
    EXPECT_EQ(lanes[0].duration(70000,75000),5000);
    EXPECT_EQ(lanes[3].duration(70000,75000),5000);
    EXPECT_EQ(lanes[2].duration(60000,120000),0);
    MonitoringPoint newer;
    newer.utc=75; newer.seq=2; newer.duration_ms=5000;
    const auto replaced=programs::toolBands({a,newer});
    EXPECT_EQ(replaced[0].duration(60000,120000),5000);
    EXPECT_EQ(replaced[3].duration(60000,120000),0);
}
TEST(MonitoringModel, UnicodeInNetworkDescriptionsSurvivesTheBuildCodePage) {
    proto::system_info::LiveNetwork net;
    net.set_mean_ms(5000);
    const auto label=live::details(net.lan(),net,5000,false);
    EXPECT_EQ(label.count(QChar(0x2193)),2);
    EXPECT_EQ(label.count(QChar(0x2191)),2);
    EXPECT_FALSE(label.contains(QChar(0xfffd)));
}
TEST(MonitoringModel, PidReuseAndSelectedTracksAreBounded) {
    host::traffic::PidWindow batch;
    batch.observe(4100,90,8,false);batch.observe(4100,101,21,true);
    batch.observe(4100,111,4,false);
    const auto p=std::find_if(batch.rows.begin(),batch.rows.end(),[](const auto& item){return item.pid==4100;});
    ASSERT_NE(p,batch.rows.end());
    EXPECT_TRUE(p->matches(90));EXPECT_FALSE(p->matches(91));
    EXPECT_EQ(p->rx,12u);EXPECT_EQ(p->tx,21u);
    for(unsigned i=5;i<1000;++i)batch.observe(i,100,1,true);
    EXPECT_TRUE(batch.partial);
    host::traffic::Family names;
    names.hint(1);names.hint(0);names.hint(1);EXPECT_EQ(names.id,1u);
    names.hint(4);names.hint(1);EXPECT_TRUE(names.conflict);EXPECT_EQ(names.id,0u);
}
TEST(MonitoringModel, ApplicationsPreserveBuildAndHideDetailsFromJson) {
    proto::system_info::MonitoringRecord record;
    auto& s=*record.mutable_sample();
    const std::string a(32,'a'),b(32,'b');
    host::traffic::addTrack(s,a,1,10,20,1);
    host::traffic::addTrack(s,a,1,3,4,1);
    host::traffic::addTrack(s,a,1,11,20,8);
    host::traffic::addTrack(s,b,1,20,0,4);
    host::traffic::addTrack(s,"",0,123,4,1);
    auto point=monitoringComputerPoint(record);
    ASSERT_EQ(point.programs.size(),2);
    EXPECT_EQ(point.programs.at(0).rx,24u);
    EXPECT_EQ(point.programs.at(0).tx,44u);
    EXPECT_EQ(point.programs.at(0).activity,9u);
    EXPECT_NE(point.programs.at(0).digest,point.programs.at(1).digest);
    for(int i=0;i<40;++i)host::traffic::addTrack(s,std::string(32,char(i)),0,1,1,1);
    EXPECT_EQ(s.tracks_size(),32);EXPECT_TRUE(s.tracks_partial());
    EXPECT_EQ(host::traffic::meterSample(s).tracks_size(),0);
}
TEST(MonitoringModel, MeterHistoryExcludesMissingCpuAndPreservesSeparateToolCounters) {
    proto::system_info::MonitoringMeter bucket,first,last;
    first.set_cpu_known(true);first.set_cpu_samples(1);first.set_cpu_milli_percent(2000);
    first.set_peak_cpu(2000);first.set_events_lost(4);first.set_tools_enabled(true);
    auto* tool=first.add_tool_traffic();tool->set_tool(2);tool->set_rx_bytes(431);tool->set_present_samples(1);
    last=first;last.set_cpu_milli_percent(4000);last.set_peak_cpu(4000);last.set_events_lost(0);
    last.mutable_tool_traffic(0)->set_tx_bytes(5);
    last.add_tool_traffic()->set_tool(3);
    host::traffic::accumulateMeter(&bucket,first);
    host::traffic::accumulateMeter(&bucket,proto::system_info::MonitoringMeter{});
    host::traffic::accumulateMeter(&bucket,last);
    EXPECT_EQ(bucket.cpu_milli_percent(),3000);EXPECT_EQ(bucket.peak_cpu(),4000);
    EXPECT_EQ(bucket.events_lost(),4);EXPECT_EQ(bucket.samples(),3);EXPECT_EQ(bucket.cpu_samples(),2);
    ASSERT_EQ(bucket.tool_traffic_size(),2);
    EXPECT_EQ(bucket.tool_traffic(0).rx_bytes(),862);EXPECT_EQ(bucket.tool_traffic(0).tx_bytes(),5);
    EXPECT_EQ(bucket.tool_traffic(0).present_samples(),2);
}
TEST(MonitoringModel, MeterLogBoundsAndRedactsBothResolutions) {
    proto::system_info::MonitoringReport report;
    report.set_note("secret");report.set_meter_host_version("secret");
    auto* current=report.mutable_current();current->set_time_utc(1800000000);current->set_duration_ms(5000);
    current->add_network()->set_name("secret");current->add_sessions()->set_user_name("secret");
    current->add_active_remote()->set_connection_id("secret");
    auto* meter=current->mutable_meter();meter->set_tools_enabled(true);meter->set_windivert(true);
    auto* tool=meter->add_tool_traffic();tool->set_tool(1);tool->set_present_samples(1);tool->set_rx_bytes(91);
    auto* alien=meter->add_tool_traffic();alien->set_tool(999);alien->set_rx_bytes(76);
    const auto filtered=host::traffic::meterSample(*current);
    EXPECT_EQ(filtered.network_size()+filtered.sessions_size()+filtered.active_remote_size(),0);
    for(int i=0;i<365;++i){
        auto* s=report.add_meter_samples();*s=filtered;
        s->set_time_utc(current->time_utc()-5*i);
    }
    auto* old=report.add_records();old->set_time_utc(current->time_utc()-12000);
    *old->mutable_sample()=*current;
    EXPECT_FALSE(trafficLogJson(report).contains("monitoring_storage"));
    report.mutable_storage()->set_history_bytes(1400000);
    report.mutable_storage()->set_daily_bytes(400);
    report.mutable_storage()->set_total_bytes(1400500);
    const auto raw=trafficLogJson(report);
    EXPECT_FALSE(raw.contains("secret"));
    const auto json=QJsonDocument::fromJson(raw).object();
    const auto storage=json["monitoring_storage"].toObject();
    EXPECT_EQ(storage["history_with_tracks_bytes"].toInt(),1400000);
    EXPECT_EQ(storage["daily_app_bytes"].toInt(),400);
    EXPECT_EQ(storage["total_bytes"].toInt(),1400500);
    EXPECT_EQ(json["meter_samples"].toArray().size(),360);
    EXPECT_TRUE(json["minute_samples"].toArray().isEmpty());
    const auto now=json["current"].toObject();
    const auto tools=now["tool_traffic"].toArray();
    ASSERT_EQ(tools.size(),1);
    EXPECT_EQ(tools.first().toObject()["rx_bytes"].toInt(),91);
    EXPECT_FALSE(now.contains("events_lost"));
    EXPECT_FALSE(now.contains("host_cpu_pct"));
}
TEST(MonitoringModel, SelectsRequestedWindowsSessionAndMasksUnknownInput) {
    proto::system_info::MonitoringRecord r;r.set_seq(7);r.set_time_utc(120);
    auto* sample=r.mutable_sample();sample->set_duration_ms(60000);sample->set_network_known(true);
    auto* other=sample->add_sessions();other->set_session_id(2);other->set_observed_5s(4095);other->set_input_5s(4095);
    auto* selected=sample->add_sessions();selected->set_session_id(1);selected->set_observed_5s(3);selected->set_input_5s(5);selected->set_idle_ms(500);
    sample->add_network()->set_rx_bytes(100);sample->add_network()->set_rx_bytes(200);
    const auto p=monitoringPoint(r,1);EXPECT_EQ(p.observed,3);EXPECT_EQ(p.input,1);EXPECT_EQ(p.idle_ms,500);EXPECT_EQ(p.rx_bytes,300);
    EXPECT_EQ(monitoringPoint(r,3).observed,0);
}
TEST(MonitoringModel, ComputerHistoryKeepsEarlierWindowsSessionsWithoutDoubleCounting) {
    proto::system_info::MonitoringRecord r;r.set_seq(1);r.set_time_utc(60);r.mutable_sample()->set_duration_ms(60000);
    auto* earlier=r.mutable_sample()->add_sessions();earlier->set_session_id(1);earlier->set_observed_5s(0x00f);earlier->set_input_5s(0x003);
    auto* current=r.mutable_sample()->add_sessions();current->set_session_id(4);current->set_observed_5s(0x0fc);current->set_input_5s(0x084);
    const auto point=monitoringComputerPoint(r);
    EXPECT_EQ(point.observed,0x0ff);EXPECT_EQ(point.input,0x087);
    const auto total=monitoringTotals({point},{},0,60);
    EXPECT_EQ(total.observed_seconds,40);EXPECT_EQ(total.input_seconds,20);
}
TEST(MonitoringModel, AllSessionRemoteHistoryKeepsConnectionsAcrossLogons) {
    QVector<MonitoringMarker> records={marker(1,10,Event::REMOTE_START,1,"old"),marker(2,20,Event::REMOTE_END,1,"old"),
        marker(3,30,Event::REMOTE_START,4,"new"),marker(4,40,Event::REMOTE_END,4,"new")};
    records[1].event.set_exact_end(true);records[3].event.set_exact_end(true);
    const auto intervals=monitoringRemoteIntervals(records,{},kAllMonitoringSessions);
    EXPECT_EQ(intervals.size(),2);EXPECT_EQ(monitoringRemoteIntervals(records,{},4).size(),1);
}
TEST(MonitoringModel, ClipsObservedIntervalsAndBytesWithoutFillingGaps) {
    MonitoringPoint p;p.utc=120;p.duration_ms=60000;p.network_known=true;p.rx_bytes=600;p.tx_bytes=120;
    p.observed=0xFFF;p.input=0x801;
    const auto totals=monitoringTotals({p},{},63,118);
    EXPECT_EQ(totals.observed_seconds,55);EXPECT_EQ(totals.input_seconds,5);EXPECT_EQ(totals.rx_bytes,550);EXPECT_EQ(totals.tx_bytes,110);
    p.utc=240;p.observed=0x001;p.input=0x001;
    const auto gap=monitoringTotals({p},{},120,240);EXPECT_EQ(gap.observed_seconds,5);EXPECT_EQ(gap.input_seconds,5);
    EXPECT_EQ(monitoringTotals({p},{},250,200).rx_bytes,0);
}
TEST(MonitoringModel, NetworkTotalsUseTheNewestOverlappingSampleAndExcludeUnknownTime) {
    MonitoringPoint a;a.seq=1;a.utc=120;a.duration_ms=60000;a.network_known=true;a.rx_bytes=600;
    MonitoringPoint b=a;b.seq=2;b.utc=150;b.rx_bytes=1200;b.tx_bytes=31;
    EXPECT_EQ(monitoringTotals({b,a,b},{},60,150).rx_bytes,1500);
    MonitoringPoint missing;missing.seq=3;missing.utc=130;missing.duration_ms=10000;
    const auto total=monitoringTotals({b,missing,a},{},60,150);
    EXPECT_EQ(total.rx_bytes,1300); // 30s of a and 50s of b.
    EXPECT_EQ(total.tx_bytes,26); // floor(31/2) + 31 - floor(31*40/60).
    b.rx_bytes=std::numeric_limits<quint64>::max();
    EXPECT_EQ(monitoringTotals({b},{},120,150).rx_bytes,quint64(1)<<63);
}
TEST(MonitoringModel, DoesNotCallServiceRestartsOperatingSystemBoots) {
    const QVector<MonitoringMarker> records={marker(1,10,Event::HOST_START),marker(2,20,Event::HOST_STOP),
        marker(3,30,Event::BOOT),marker(4,40,Event::LOGON),marker(5,50,Event::LOCK),marker(6,60,Event::BOOT)};
    const auto total=monitoringTotals({},records,10,60);EXPECT_EQ(total.boots,1);EXPECT_EQ(total.logons,1);EXPECT_EQ(total.locks,1);
}
TEST(MonitoringModel, ShutdownIsNotHostStopAndDoesNotInventAReboot) {
    const QVector<MonitoringMarker> records={marker(1,10,Event::HOST_STOP),marker(2,20,Event::SHUTDOWN),marker(3,30,Event::HOST_START)};
    const auto total=monitoringTotals({},records,0,40);EXPECT_EQ(total.boots,0);EXPECT_EQ(total.shutdowns,1);
}
TEST(MonitoringModel, RemoteSessionsAreBoundToBinaryIdAndWindowsSession) {
    const std::string id("\0\xFF\xC0",3);
    QVector<MonitoringMarker> records={marker(1,10,Event::REMOTE_START,1,id),marker(2,12,Event::REMOTE_START,2,"other"),marker(3,30,Event::REMOTE_END,1,id)};
    records[2].event.set_exact_end(true);records[2].event.set_router_role(2);
    proto::system_info::MonitoringSnapshot current;current.set_time_utc(40);
    const auto intervals=monitoringRemoteIntervals(records,current,1);ASSERT_EQ(intervals.size(),1);
    EXPECT_EQ(intervals[0].from,10);EXPECT_EQ(intervals[0].to,30);EXPECT_TRUE(intervals[0].exact);EXPECT_EQ(intervals[0].role,2);
}
TEST(MonitoringModel, UnknownRemoteEndNeverInventsContinuousConnection) {
    const QVector<MonitoringMarker> records={marker(1,10,Event::REMOTE_START,1,"lost"),marker(2,20,Event::HOST_START)};
    proto::system_info::MonitoringSnapshot current;current.set_time_utc(500);
    const auto intervals=monitoringRemoteIntervals(records,current,1);ASSERT_EQ(intervals.size(),1);
    EXPECT_EQ(intervals[0].from,10);EXPECT_EQ(intervals[0].to,10);EXPECT_FALSE(intervals[0].exact);
}
TEST(MonitoringModel, LiveSnapshotConfirmsActualRemoteIntervalWithoutHistoryStart) {
    proto::system_info::MonitoringSnapshot current;current.set_time_utc(500);
    auto* live=current.add_active_remote();live->set_connection_id("active");live->set_session_id(1);live->set_started_at(100);live->set_router_role(2);
    auto* wrong=current.add_active_remote();*wrong=*live;wrong->set_session_id(2);
    const auto intervals=monitoringRemoteIntervals({marker(1,100,Event::REMOTE_START,1,"active")},current,1);
    ASSERT_EQ(intervals.size(),1);EXPECT_EQ(intervals[0].from,100);EXPECT_EQ(intervals[0].to,500);EXPECT_TRUE(intervals[0].ongoing);
}
TEST(MonitoringModel, CompletedIntervalCanStartBeforeRetainedHistory) {
    auto m=marker(1,500,Event::REMOTE_END,1,"old");m.event.set_duration_s(200);m.event.set_exact_end(true);
    const auto intervals=monitoringRemoteIntervals({m},{},1);ASSERT_EQ(intervals.size(),1);EXPECT_EQ(intervals[0].from,300);EXPECT_TRUE(intervals[0].exact);
}
TEST(MonitoringModel, NetworkTotalsSaturateInsteadOfWrapping) {
    proto::system_info::MonitoringRecord r;auto* s=r.mutable_sample();
    s->add_network()->set_rx_bytes(std::numeric_limits<quint64>::max());s->add_network()->set_rx_bytes(1);
    EXPECT_EQ(monitoringPoint(r,1).rx_bytes,std::numeric_limits<quint64>::max());
    MonitoringPoint p;p.utc=60;p.duration_ms=60000;p.network_known=true;p.rx_bytes=std::numeric_limits<quint64>::max();
    EXPECT_EQ(monitoringTotals({p},{},0,60).rx_bytes,std::numeric_limits<quint64>::max());
}
}
}
