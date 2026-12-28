// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "console/monitoring_model.h"
#include <QDateTime>
#include <map>
#include <tuple>

namespace console {
struct SupportRow {
    MonitoringMarker marker;
    qint64 end = 0;
};
// Do not turn a TCP connection, request, unmatched start, or time-zone
// mismatch into an interval. An RDP poll is approximate; only consistent
// product log timestamps are treated as exact.
inline bool supportInterval(const SupportRow& row,qint64& begin,qint64& end,bool& exact)
{
    using E=proto::system_info::MonitoringEvent;
    using O=proto::system_info::SupportObservation;
    const auto& e=row.marker.event;
    exact=false;
    if(e.kind()==E::SUPPORT_RDP_SEEN && row.end>row.marker.utc) {
        begin=row.marker.utc;end=row.end;return true;
    }
    if(e.kind()!=E::SUPPORT_ACCEPTED || !e.exact_end() ||
       e.support().product()!=O::TEAMVIEWER || e.duration_s()>35u*86400u)return false;
    auto dt=QDateTime::fromString(QString::fromStdString(e.support().log_time()),
                                  QStringLiteral("dd-MM-yyyy HH:mm:ss"));
    if(!dt.isValid())return false;
    dt.setTimeSpec(Qt::UTC);begin=dt.toSecsSinceEpoch();end=begin+qint64(e.duration_s());
    exact=begin>0 && row.marker.utc>=end-5 && row.marker.utc<=end+300;
    return exact;
}
inline qint64 supportTime(const MonitoringMarker& m) {
    auto t=m.event.support().flow_utc_ms()/1000;
    return t>0 && t<=m.utc+1 && t>=m.utc-20?t:m.utc;
}
struct SupportHistory {
    QVector<SupportRow> rows;
    int accepted = 0, requests = 0, tcp = 0, rdp = 0;
    bool gap = false;
};
inline SupportHistory supportHistory(const QVector<MonitoringMarker>& events, qint64 from)
{
    using E=proto::system_info::MonitoringEvent;
    using Key=std::tuple<int,unsigned,unsigned,std::string,unsigned,unsigned,quint64,bool>;
    std::map<Key,int> open;
    SupportHistory result;
    for (const auto& m : events) {
        const auto& e=m.event;
        if (m.utc<from) continue;
        if (e.kind()==E::HOST_START || e.kind()==E::HOST_STOP ||
            e.kind()==E::SUSPEND || e.kind()==E::RESUME) open.clear();
        if (e.kind()<E::SUPPORT_TCP_SEEN || e.kind()>E::SUPPORT_POLICY) continue;
        if (e.kind()==E::SUPPORT_GAP) { result.gap=true;open.clear(); }
        if (e.kind()==E::SUPPORT_POLICY) open.clear();
        const auto& s=e.support();
        const Key key{s.product(),s.pid(),e.session_id(),s.account(),s.local_port(),s.port(),s.flow_id(),s.udp()};
        if (e.kind()==E::SUPPORT_TCP_GONE || e.kind()==E::SUPPORT_RDP_GONE) {
            auto it=open.find(key);
            if(it!=open.end()) {
                auto& row=result.rows[it->second];
                open.erase(it);
                if (supportTime(m)>=row.marker.utc) {row.end=supportTime(m);continue;}
            }
        }
        if (e.kind()==E::SUPPORT_TCP_SEEN || e.kind()==E::SUPPORT_RDP_SEEN)
            open[key]=result.rows.size();
        if (e.kind()==E::SUPPORT_TCP_SEEN) ++result.tcp;
        if (e.kind()==E::SUPPORT_RDP_SEEN) ++result.rdp;
        if (e.kind()==E::SUPPORT_ACCEPTED) ++result.accepted;
        if (e.kind()==E::SUPPORT_REQUEST) ++result.requests;
        result.rows.push_back({m,0});
        result.rows.last().marker.utc=supportTime(m);
    }
    return result;
}
}
