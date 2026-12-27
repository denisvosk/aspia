// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#include "console/monitoring_model.h"
#include <gtest/gtest.h>
#include <limits>
namespace console {
namespace {
using Event=proto::system_info::MonitoringEvent;
MonitoringMarker marker(quint64 seq,qint64 utc,Event::Kind kind,quint32 session=1,const std::string& id={}) {
    MonitoringMarker m;m.seq=seq;m.utc=utc;m.event.set_kind(kind);m.event.set_session_id(session);m.event.set_connection_id(id);return m;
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
