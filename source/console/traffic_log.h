// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef CONSOLE_TRAFFIC_LOG_H
#define CONSOLE_TRAFFIC_LOG_H

#include "proto/system_info.pb.h"
#include "console/traffic_meter_display.h"
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <algorithm>
#include <map>
#include <string>

namespace console {
// Explicit scalar allowlist: never serialize a report, a note, adapter names,
// sessions, identifiers or raw events. The two time resolutions overlap.
inline QByteArray trafficLogJson(const proto::system_info::MonitoringReport& report) {
    using Sample=proto::system_info::MonitoringSnapshot;
    using Series=std::map<qint64,const Sample*>;
    const auto backend=[](bool pilot){return pilot?QStringLiteral("windivert"):QStringLiteral("etw");};
    const auto row=[&](const Sample& s,qint64 utc,bool minute) {
        QJsonObject o{{"time_utc",double(utc)},{"duration_ms",double(s.duration_ms())}};
        if(s.uptime_ms())o["uptime_ms"]=double(s.uptime_ms());
        if(s.host_time_utc())o["host_time_utc"]=double(s.host_time_utc());
        if(s.router_time_utc())o["router_time_utc"]=double(s.router_time_utc());
        if(s.cpu_known()) {
            o["system_cpu_pct"]=s.cpu_permille()/10.;
            o["system_peak_cpu_pct"]=std::max(s.cpu_permille(),s.cpu_peak_permille())/10.;
        }
        if(s.ram_total()){
            o["system_ram_bytes"]=double(s.ram_total());
            o["system_used_bytes"]=double(s.ram_used());
        }
        if(s.has_traffic() && s.traffic().observed_ms()){
            const auto& t=s.traffic();
            o["traffic"]=QJsonObject{{"source",backend(t.windivert())},{"lan_bytes",double(t.lan_bytes())},
                {"wan_bytes",double(t.wan_bytes())},{"other_private_bytes",double(t.private_bytes())},
                {"observed_ms",double(t.observed_ms())},{"incomplete",t.incomplete() || t.observed_ms()!=s.duration_ms()}};
        }
        if(!s.has_meter())return o;
        const auto& m=s.meter();
        o["source"]=backend(m.windivert());
        o["enabled"]=m.enabled();o["active"]=m.active();o["win_error"]=double(m.win_error());
        o["tools_enabled"]=m.tools_enabled();
        o["tool_samples"]=double(m.tool_samples());
        o["tool_partial"]=double(m.tool_partial());
        QJsonArray tools;
        visitTrafficTools(m,[&](const auto& item,const QString& name){
            tools.append(QJsonObject{{"tool",double(item.tool())},{"name",name},
                {"rx_bytes",double(item.rx_bytes())},{"tx_bytes",double(item.tx_bytes())},
                {"present_samples",double(item.present_samples())}});
        });
        o["tool_traffic"]=tools;
        if(m.logical_processors())o["logical_processors"]=double(m.logical_processors());
        o["service_elapsed_ms"]=double(m.service_elapsed_ms());
        if(m.host_cpu_known()){
            o["host_cpu_pct"]=m.host_cpu_milli_percent()/1000.;
            o["host_peak_cpu_pct"]=std::max(m.host_peak_cpu(),m.host_cpu_milli_percent())/1000.;
        }
        if(m.cpu_known()){
            o["collector_cpu_pct"]=m.cpu_milli_percent()/1000.;
            o["collector_peak_cpu_pct"]=std::max(m.peak_cpu(),m.cpu_milli_percent())/1000.;
        }
        if(m.host_memory_kib())o["host_working_set_kib"]=double(m.host_memory_kib());
        if(m.host_private_kib())o["host_private_kib"]=double(m.host_private_kib());
        if(m.host_handles())o["host_handles"]=double(m.host_handles());
        if(m.host_threads())o["host_threads"]=double(m.host_threads());
        if(m.io_known()){
            o["host_read_bytes"]=double(m.host_read_bytes());
            o["host_write_bytes"]=double(m.host_write_bytes());
        }
        if(s.network_known()){
            o["adapter_rx_bytes"]=double(m.adapter_rx_bytes());
            o["adapter_tx_bytes"]=double(m.adapter_tx_bytes());
        }
        if(m.windivert()){
            if(m.memory_kib())o["helper_working_set_kib"]=double(m.memory_kib());
            if(m.active() || m.active_samples())o["packets"]=double(m.events());
        }else{
            if(m.memory_kib())o["etw_buffers_kib"]=double(m.memory_kib());
            if(m.active() || m.active_samples()){
                o["events"]=double(m.events());
                o["events_lost"]=double(m.events_lost());o["buffers_lost"]=double(m.buffers_lost());
            }
        }
        o["bootstraps"]=double(m.bootstraps());
        if(minute){
            o["samples"]=double(m.samples());o["active_samples"]=double(m.active_samples());
            o["error_samples"]=double(m.error_samples());o["io_samples"]=double(m.io_samples());
            o["host_cpu_samples"]=double(m.host_cpu_samples());o["collector_cpu_samples"]=double(m.cpu_samples());
        }
        return o;
    };
    Series live,minutes;
    for(const auto& s:report.meter_samples())if(s.time_utc()>0)live[s.time_utc()]=&s;
    if(report.has_current() && report.current().time_utc()>0)live[report.current().time_utc()]=&report.current();
    while(live.size()>360)live.erase(live.begin());
    for(const auto& r:report.records())if(r.has_sample()){
        const auto time=r.time_utc()?r.time_utc():r.sample().time_utc();
        if(time>0)minutes[time]=&r.sample();
    }
    if(!minutes.empty()){
        const auto end=live.empty()?minutes.rbegin()->first:live.rbegin()->first;
        minutes.erase(minutes.begin(),minutes.upper_bound(end-3*3600));
        minutes.erase(minutes.upper_bound(end),minutes.end());
    }
    const auto series=[&](const Series& records,bool minute){
        QJsonArray array;
        qint64 previous=0;
        for(const auto& [utc,s]:records){
            auto o=row(*s,utc,minute);
            // Timestamps have one-second precision. Never bridge missing time.
            const double gap=double(utc-previous)*1000.-s->duration_ms();
            if(previous && gap>1000.)o["gap_before_ms"]=gap;
            array.append(o);previous=utc;
        }
        return array;
    };
    QJsonObject summary;
    for(const bool pilot:{false,true}){
        int count=0,active=0,errors=0;
        double cpu=0,measured=0,peak=0,host_sum=0,host_ms=0,host_peak=0;
        double combined_sum=0,combined_ms=0,system_sum=0,system_ms=0;
        double peak_rss=0,peak_private=0,peak_handles=0,peak_threads=0,peak_helper=0;
        double lan=0,wan=0,other=0,covered=0,partial=0,received=0,sent=0,adapter_ms=0;
        for(const auto& entry:live){
            const auto& s=*entry.second;
            const auto& m=s.meter();
            if(!s.has_meter() || m.windivert()!=pilot)continue;
            ++count;active+=m.active();errors+=(m.win_error()!=0);
            peak_rss=std::max(peak_rss,double(m.host_memory_kib()));
            peak_private=std::max(peak_private,double(m.host_private_kib()));
            peak_handles=std::max(peak_handles,double(m.host_handles()));
            peak_threads=std::max(peak_threads,double(m.host_threads()));
            peak_helper=std::max(peak_helper,double(m.memory_kib()));
            if(s.cpu_known()){system_sum+=s.duration_ms()*(s.cpu_permille()/10.);system_ms+=s.duration_ms();}
            if(m.host_cpu_known() && s.duration_ms()){
                const auto host=m.host_cpu_milli_percent()/1000.;
                host_sum+=s.duration_ms()*host;host_ms+=s.duration_ms();host_peak=std::max(host,host_peak);
                if(!pilot || m.cpu_known() || !m.enabled()){
                    combined_sum+=s.duration_ms()*(host+(pilot?m.cpu_milli_percent()/1000.:0));
                    combined_ms+=s.duration_ms();
                }
            }
            if(s.has_traffic() && s.traffic().observed_ms()){
                const auto& t=s.traffic();covered+=t.observed_ms();
                if(t.incomplete() || t.observed_ms()!=s.duration_ms())++partial;
                lan+=double(t.lan_bytes());wan+=double(t.wan_bytes());other+=double(t.private_bytes());
            }
            if(s.network_known()){adapter_ms+=s.duration_ms();received+=double(m.adapter_rx_bytes());sent+=double(m.adapter_tx_bytes());}
            if(!m.cpu_known() || !s.duration_ms())continue;
            const double pct=m.cpu_milli_percent()/1000.;
            measured+=s.duration_ms();cpu+=pct*s.duration_ms();peak=std::max(peak,pct);
        }
        if(!count)continue;
        QJsonObject totals{{"samples",count},{"active_samples",active},{"error_samples",errors},
                           {"collector_cpu_observed_ms",measured}};
        if(measured>0){totals["collector_mean_cpu_pct"]=cpu/measured;totals["collector_peak_cpu_pct"]=peak;}
        if(host_ms){totals["host_mean_cpu_pct"]=host_sum/host_ms;totals["host_peak_cpu_pct"]=host_peak;}
        if(combined_ms)totals["service_and_helper_mean_cpu_pct"]=combined_sum/combined_ms;
        if(system_ms)totals["system_mean_cpu_pct"]=system_sum/system_ms;
        if(peak_rss)totals["host_peak_working_set_kib"]=peak_rss;
        if(peak_private)totals["host_peak_private_kib"]=peak_private;
        if(peak_handles)totals["host_peak_handles"]=peak_handles;
        if(peak_threads)totals["host_peak_threads"]=peak_threads;
        if(peak_helper)totals[pilot?"helper_peak_working_set_kib":"etw_peak_buffers_kib"]=peak_helper;
        if(covered){
            totals["traffic_observed_ms"]=covered;totals["traffic_partial_samples"]=partial;
            totals["lan_bytes"]=lan;totals["wan_bytes"]=wan;totals["other_private_bytes"]=other;
        }
        if(adapter_ms){totals["adapter_observed_ms"]=adapter_ms;totals["adapter_rx_bytes"]=received;totals["adapter_tx_bytes"]=sent;}
        summary[backend(pilot)]=totals;
    }
    const auto& version=report.meter_host_version();
    const QJsonObject units{
        {"time_utc",QStringLiteral("interval end, Unix seconds; gap_before_ms is approximate")},
        {"cpu_pct",QStringLiteral("percent of machine capacity; ETW consumer thread is part of Host, WinDivert helper is separate")},
        {"bytes",QStringLiteral("interval deltas except RAM; Host I/O includes non-disk I/O; traffic is received + sent")},
        {"tool_traffic",QStringLiteral("Known tool families only. Interval RX/TX bytes and presence counts do not confirm a remote session. tool_samples counts scans; tool_partial counts incomplete samples.")},
        {"kib",QStringLiteral("1024 bytes; ETW buffers are not a process working set")},
        {"series",QStringLiteral("current is in meter_samples; summary_5s uses only meter_samples; do not add minute_samples")},
        {"missing",QStringLiteral("unavailable readings omitted; loss counters are ETW only")}};
    QJsonObject root{{"schema",QStringLiteral("aspia.traffic.v1")},{"units",units},
        {"exported_utc",QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
        {"report_status",int(report.status())},{"meter_storage_ok",report.meter_storage_ok()},
        {"gap",report.gap()},{"more",report.more()},{"meter_samples",series(live,false)},
        {"minute_samples",series(minutes,true)},{"summary_5s",summary}};
    if(report.has_storage()){
        const auto& d=report.storage();
        root["monitoring_storage"]=QJsonObject{
            {"total_bytes",double(d.total_bytes())},{"history_with_tracks_bytes",double(d.history_bytes())},
            {"daily_app_bytes",double(d.daily_bytes())},{"budget_bytes",double(d.budget_bytes())},
            {"history_days",int(d.history_days())},{"daily_days",int(d.daily_days())},
            {"daily_cleanup_issue",d.cleanup_issue()},{"attention_bytes",double(d.attention_bytes())},
            {"oldest_utc",double(d.oldest_utc())},{"newest_utc",double(d.newest_utc())},
            {"history_24h_bytes",double(d.history_24h_bytes())},{"partial_24h",d.partial_24h()}};
    }
    if(!version.empty() && version.size()<=32 && version.find_first_not_of("0123456789.")==std::string::npos)
        root["meter_host_version"]=QString::fromStdString(version);
    if(report.has_current())root["current"]=row(report.current(),report.current().time_utc(),false);
    return QJsonDocument(root).toJson(QJsonDocument::Compact);
}
} // namespace console
#endif
