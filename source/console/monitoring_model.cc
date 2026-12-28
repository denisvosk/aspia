// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#include "console/monitoring_model.h"
#include "console/timeline_view.h"
#include "console/network_intervals.h"
#include <algorithm>
#include "common/monitor_clock.h"
#include <QCoreApplication>
#include <limits>
#include <map>
namespace console {
namespace {
quint64 saturatingAdd(quint64 a,quint64 b){return b>std::numeric_limits<quint64>::max()-a?std::numeric_limits<quint64>::max():a+b;}
}
bool monitoringSessionEvent(const proto::system_info::MonitoringEvent& event) {
    using E=proto::system_info::MonitoringEvent;
    return event.kind()==E::LOGON||event.kind()==E::LOGOFF||event.kind()==E::LOCK||event.kind()==E::UNLOCK||
        event.kind()==E::REMOTE_START||event.kind()==E::REMOTE_END;
}
QVector<MonitoringRemoteInterval> monitoringRemoteIntervals(const QVector<MonitoringMarker>& markers,
    const proto::system_info::MonitoringSnapshot& current,quint32 target) {
    using E=proto::system_info::MonitoringEvent;
    std::map<std::string,MonitoringRemoteInterval> pending;
    QVector<MonitoringRemoteInterval> result;
    auto unknown=[&](){for(const auto& item:pending)result.push_back(item.second);pending.clear();};
    for(const auto& marker:markers) {
        const auto& e=marker.event;
        if(target!=kAllMonitoringSessions&&monitoringSessionEvent(e)&&e.session_id()!=target)continue;
        if(e.kind()==E::REMOTE_START&&!e.connection_id().empty()) {
            // A missing END never implies that the session continued across missing history.
            pending[e.connection_id()]={marker.utc,marker.utc,e.router_role(),false,false};
        }else if(e.kind()==E::REMOTE_END&&!e.connection_id().empty()) {
            qint64 from=marker.utc-qint64(e.duration_s());
            const auto it=pending.find(e.connection_id());
            if(it!=pending.end()){from=it->second.from;pending.erase(it);}
            if(from>0&&from<=marker.utc)result.push_back({from,marker.utc,e.router_role(),e.exact_end(),false});
        }else if(e.kind()==E::HOST_START||e.kind()==E::HOST_STOP||e.kind()==E::BOOT||e.kind()==E::SHUTDOWN)unknown();
    }
    for(const auto& remote:current.active_remote()) {
        if((target!=kAllMonitoringSessions&&remote.session_id()!=target)||remote.connection_id().empty()||remote.started_at()<=0||remote.started_at()>current.time_utc())continue;
        pending.erase(remote.connection_id());
        result.push_back({remote.started_at(),current.time_utc(),remote.router_role(),true,true});
    }
    unknown();return result;
}

MonitoringPoint monitoringPoint(const proto::system_info::MonitoringRecord& record, quint32 target) {
    MonitoringPoint p; p.seq=record.seq();p.utc=record.time_utc();p.host_utc=record.host_time_utc();
    const auto& sample=record.sample();
    p.programs_partial=sample.tracks_partial();
    if(sample.tracks_size()<=32)for(const auto& t:sample.tracks()){
        if(!t.active_5s() || t.active_5s()>4095 || t.tool()>6 ||
           (t.sha256().empty() ? !t.tool() : t.sha256().size()!=32))continue;
        p.programs.push_back(ProgramPoint{QByteArray::fromStdString(t.sha256()),t.rx(),t.tx(),
                                         quint16(t.active_5s()),quint8(t.tool())});
    }
    p.router_utc=sample.router_time_utc(); p.duration_ms=sample.duration_ms();p.network_known=sample.network_known();
    if(sample.has_traffic() && sample.traffic().observed_ms() &&
       sample.traffic().observed_ms()<=p.duration_ms){
        const auto& split=sample.traffic();
        p.lan_bytes=split.lan_bytes();p.wan_bytes=split.wan_bytes();p.private_bytes=split.private_bytes();
        p.traffic_ms=split.observed_ms();p.windivert=split.windivert();
        p.traffic_incomplete=split.incomplete() || p.traffic_ms<p.duration_ms;
    }
    for (const auto& network:sample.network()) {p.rx_bytes=saturatingAdd(p.rx_bytes,network.rx_bytes());p.tx_bytes=saturatingAdd(p.tx_bytes,network.tx_bytes());}
    for (const auto& session:sample.sessions()) if (session.session_id()==target) {
        p.desktop_state=static_cast<quint8>(session.desktop_state());p.input_known=session.input_known();
        p.idle_ms=static_cast<quint32>(std::min<quint64>(session.idle_ms(),std::numeric_limits<quint32>::max()));
        p.observed=static_cast<quint16>(session.observed_5s()&4095);p.input=static_cast<quint16>(session.input_5s()&p.observed);break;
    }
    return p;
}
MonitoringPoint monitoringComputerPoint(const proto::system_info::MonitoringRecord& record) {
    auto point=monitoringPoint(record,kAllMonitoringSessions);
    // A computer timeline survives Windows logoff/logon and session ID changes.
    // Multiple simultaneous sessions contribute the union of slots, never double time.
    for(const auto& session:record.sample().sessions()) {
        const quint16 observed=quint16(session.observed_5s()&4095);
        point.observed|=observed;point.input|=quint16(session.input_5s()&observed);
        if(session.input_known()) {
            const auto idle=quint32(std::min<quint64>(session.idle_ms(),std::numeric_limits<quint32>::max()));
            point.idle_ms=point.input_known?std::min(point.idle_ms,idle):idle;point.input_known=true;
        }
    }
    return point;
}
MonitoringTotals monitoringTotals(const QVector<MonitoringPoint>& points,const QVector<MonitoringMarker>& events,qint64 from,qint64 to) {
    MonitoringTotals total;
    if(to<=from)return total;
    visitNetworkIntervals(points,from,to,[&](double a,double b,int index) {
        if(index<0 || !points[index].network_known)return;
        const auto& p=points[index];
        const auto left=networkOffsetMs(a,p),right=networkOffsetMs(b,p);
        auto part=[&](quint64 bytes) {
            return networkQuota(bytes,right,p.duration_ms)-networkQuota(bytes,left,p.duration_ms);
        };
        total.rx_bytes=saturatingAdd(total.rx_bytes,part(p.rx_bytes));
        total.tx_bytes=saturatingAdd(total.tx_bytes,part(p.tx_bytes));
    });
    const timeline::Activity activity(points);
    total.observed_seconds=activity.observed.duration(from*1000,to*1000)/1000;
    total.input_seconds=activity.input.duration(from*1000,to*1000)/1000;
    for(const auto& marker:events)if(marker.utc>=from&&marker.utc<to) {
        if(marker.event.kind()==proto::system_info::MonitoringEvent::BOOT)++total.boots;
        if(marker.event.kind()==proto::system_info::MonitoringEvent::SHUTDOWN)++total.shutdowns;
        if(marker.event.kind()==proto::system_info::MonitoringEvent::LOGON)++total.logons;
        if(marker.event.kind()==proto::system_info::MonitoringEvent::LOCK)++total.locks;
    }
    return total;
}
// Incoming timestamps are still retained in host_time_utc for inspection.
// Records from previous service runs have their own anchor and must never move.
void projectMonitoringRun(proto::system_info::MonitoringReport& report, qint64 offset) {
    if (!report.current().host_time_utc() || !offset) return;
    auto shift=[offset](qint64 t){return common::monitor_clock::shifted(t,offset);};
    auto* sample=report.mutable_current();
    sample->set_time_utc(shift(sample->time_utc()));
    for (auto& s:*sample->mutable_sessions())
        s.set_state_changed_at(shift(s.state_changed_at()));
    for (auto& r:*sample->mutable_active_remote())
        r.set_started_at(shift(r.started_at()));
    for (auto& r:*report.mutable_records()) {
        if (r.seq()<=report.run_after_seq() || !r.host_time_utc()) continue;
        r.set_time_utc(shift(r.time_utc()));
        if (r.has_sample()) r.mutable_sample()->set_time_utc(r.time_utc());
    }
}
QString monitoringBytes(quint64 value) {
    const char* units[]={"B","KB","MB","GB","TB"};double n=double(value);int unit=0;
    while(n>=1024&&unit<4){n/=1024;++unit;}
    const auto name=QCoreApplication::translate("MonitoringWidget",units[unit]);
    return QStringLiteral("%1 %2").arg(n,0,'f',unit?1:0).arg(name);
}
QString monitoringDuration(quint64 s) {
    const auto days=s/86400,hours=(s/3600)%24,minutes=(s/60)%60;
    if(days)return QCoreApplication::translate("MonitoringWidget","%1 d %2 h %3 min").arg(days).arg(hours).arg(minutes);
    if(hours)return QCoreApplication::translate("MonitoringWidget","%1 h %2 min").arg(hours).arg(minutes);
    if(minutes)return QCoreApplication::translate("MonitoringWidget","%1 min").arg(minutes);
    return QCoreApplication::translate("MonitoringWidget","%1 s").arg(s);
}
}
