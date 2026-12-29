// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef CONSOLE_LIVE_NETWORK_H
#define CONSOLE_LIVE_NETWORK_H
#include "common/program_name.h"
#include "console/display_units.h"
#include "proto/system_info.pb.h"
#include <limits>

namespace console::live {
using namespace proto::system_info;

inline bool valid(const MonitoringReport& report){
    const auto& live=report.live_network();
    const auto& traffic=report.current().traffic();
    if(!live.has_wan() || !live.has_lan() || !live.has_other() || live.ByteSizeLong()>8*1024 ||
       !traffic.observed_ms() || traffic.observed_ms()>report.current().duration_ms() ||
       live.mean_ms()<traffic.observed_ms() || live.mean_ms()>90000)return false;
    const auto laneOk=[&](const NetworkLane& lane,quint64 total){
        if(lane.rx()>total || lane.tx()!=total-lane.rx() ||
           lane.mean_rx()<lane.rx() || lane.mean_tx()<lane.tx())return false;
        auto good=[&](const NetworkLeader& p){
            if(!live.processes() || p.pid()<4 || p.rx()>lane.rx() || p.tx()>lane.tx())return false;
            return p.exe().empty() || (p.pid()!=4 && p.exe().size()<=768 &&
                   common::program_name::valid(QString::fromStdString(p.exe())));
        };
        return (!lane.has_top() || (good(lane.top()) && (lane.top().rx() || lane.top().tx()))) &&
               (!lane.has_receiver() || (good(lane.receiver()) && lane.receiver().rx())) &&
               (!lane.has_sender() || (good(lane.sender()) && lane.sender().tx()));
    };
    return laneOk(live.wan(),traffic.wan_bytes()) && laneOk(live.lan(),traffic.lan_bytes()) &&
           laneOk(live.other(),traffic.private_bytes());
}
inline bool validUsage(const ProgramUsage& usage,unsigned requested,bool recent){
    if(bool(requested)==recent || usage.ByteSizeLong()>64*1024 || usage.apps_size()>256)return false;
    if(!usage.enabled())return !usage.apps_size() && !usage.has_other() && !usage.has_unknown();
    if(usage.recent()!=recent || usage.days()!=requested || usage.observed_days()>requested)return false;
    if(recent){
        if(usage.through_day() || usage.observed_ms()>310000)return false;
    }else if(usage.through_day()<1 || usage.through_day()>5373484 ||
             usage.observed_ms()>quint64(requested)*172800000)return false;
    if(!usage.other().exe().empty() || !usage.unknown().exe().empty())return false;
    for(const auto& item:usage.apps())
        if(item.exe().size()>112 || (item.exe()!="System" &&
           !common::program_name::valid(QString::fromStdString(item.exe()))))return false;
    return true;
}
inline quint64 rate(quint64 bytes,quint64 ms) {
    if(!ms)return 0;
    const auto ceiling=(std::numeric_limits<quint64>::max)();
    const auto tail=(bytes%ms)*1000/ms;
    return bytes/ms>(ceiling-tail)/1000 ? ceiling : (bytes/ms)*1000+tail;
}
inline QString speed(quint64 bytes,quint64 ms) {
    const auto value=rate(bytes,ms);
    const auto suffix=QCoreApplication::translate("ConsoleUnits","/s");
    if(bytes && !value)return QStringLiteral("<")+displayBytes(1)+suffix;
    return displayBytes(value)+suffix;
}
inline QString name(const NetworkLeader& leader,bool pid) {
    if(!leader.pid())return QCoreApplication::translate("LiveNetwork", "Unresolved");
    const auto id=QStringLiteral("PID %1").arg(leader.pid());
    if(leader.pid()!=4 && leader.exe().empty())return id;
    const auto label=leader.pid()==4?QStringLiteral("System"):QString::fromStdString(leader.exe());
    if(!pid)return label;
    return label+QStringLiteral(" (")+id+QLatin1Char(')');
}
inline QString details(const NetworkLane& lane,const LiveNetwork& net,quint32 ms,bool partial) {
    QStringList lines;
    lines << QCoreApplication::translate("LiveNetwork", "Last %1 s").arg(ms/1000.,0,'f',1)+
             QStringLiteral("   ↓ ")+speed(lane.rx(),ms)+QStringLiteral("   ↑ ")+speed(lane.tx(),ms);
    lines << QCoreApplication::translate("LiveNetwork", "Average over %1 s").arg(net.mean_ms()/1000.,0,'f',1)+
             QStringLiteral("   ↓ ")+speed(lane.mean_rx(),net.mean_ms())+
             QStringLiteral("   ↑ ")+speed(lane.mean_tx(),net.mean_ms())+
             (net.mean_incomplete()?QStringLiteral("*"):QString());
    if(partial || net.mean_incomplete())lines << QCoreApplication::translate("LiveNetwork", "* Incomplete traffic sample.");
    if(!net.processes())lines << QCoreApplication::translate("LiveNetwork", "Application catalog disabled on Host.");
    else if(lane.rx() || lane.tx()){
        auto describe=[&](const NetworkLeader& p) -> QString {
            if(!p.pid())return name(p,true);
            return name(p,true)+QStringLiteral("   ↓ ")+speed(p.rx(),ms)+
                   QStringLiteral("   ↑ ")+speed(p.tx(),ms);
        };
        lines << QCoreApplication::translate("LiveNetwork", "Most traffic: ")+describe(lane.top());
        if(lane.rx())lines << QCoreApplication::translate("LiveNetwork", "Top receiver: ")+describe(lane.receiver());
        if(lane.tx())lines << QCoreApplication::translate("LiveNetwork", "Top sender: ")+describe(lane.sender());
        if(lane.partial())lines << QCoreApplication::translate("LiveNetwork", "Some traffic has no PID.");
        if(lane.top().pid()==4 || lane.receiver().pid()==4 || lane.sender().pid()==4)
            lines << QCoreApplication::translate("LiveNetwork", "System traffic may include SMB. The originating application is unknown.");
    }
    return lines.join(QLatin1Char('\n'));
}
}
#endif
