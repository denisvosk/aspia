// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef CONSOLE_PROGRAM_CATALOG_H
#define CONSOLE_PROGRAM_CATALOG_H
#include "console/monitoring_model.h"
#include "console/network_intervals.h"
#include "console/timeline_view.h"
#include <array>
#include "common/program_name.h"
#include <QCoreApplication>
#include <QMap>
#include <QSet>
#include <QStringList>
#include <algorithm>
#include <limits>

namespace console::programs {
// The Host saves a bitmap of traffic, not a remote login or an open connection.
template<class Emit>
void visitBins(const MonitoringPoint& p, quint16 mask, double a, double b, Emit append) {
    const auto origin=p.utc*1000-p.duration_ms;
    for (int slot=0;slot<12;++slot) if (mask & (1u<<slot)) {
        const auto lo=std::max<qint64>(qRound64(a*1000),origin+slot*5000);
        const auto hi=std::min<qint64>(qRound64(b*1000),slot==11?p.utc*1000:origin+(slot+1)*5000);
        if (hi>lo) append(lo,hi);
    }
}
using ToolBands = std::array<timeline::Bands,6>;
inline ToolBands toolBands(const QVector<MonitoringPoint>& points) {
    ToolBands lanes;
    const auto hasTool=[](const MonitoringPoint& p){
        return std::any_of(p.programs.cbegin(),p.programs.cend(),[](const auto& t){return t.family!=0;});
    };
    if (std::none_of(points.cbegin(),points.cend(),hasTool)) return lanes;
    visitNetworkIntervals(points,0,double(common::monitor_clock::kMaxUtc),[&](double a,double b,int i){
        if(i<0)return;
        const auto& p=points.at(i);
        std::array<quint16,6> masks{};
        for(const auto& t:p.programs)
            if(t.family && t.family<=lanes.size()) masks[t.family-1]|=t.activity;
        for(size_t j=0;j<masks.size();++j)
            if(masks[j]) visitBins(p,masks[j],a,b,[&](auto lo,auto hi){lanes[j].add(lo,hi);});
    });
    for(auto& lane:lanes)lane.finish();
    return lanes;
}
inline QString family(unsigned id) {
    static const char* const names[]={"","AnyDesk","RustDesk","TeamViewer","RuDesktop","Kontur","RuDesk"};
    return id<=6?QString::fromLatin1(names[id]):QString();
}
inline QString familyKey(unsigned id) {
    return QStringLiteral("F%1").arg(id);
}
inline QString shortId(const QString& key){
    return key.size()==64?key.left(12):QCoreApplication::translate("ProgramPanel", "No SHA-256");
}
inline quint64 sum(quint64 a,quint64 b){
    return a+(std::min)(b,(std::numeric_limits<quint64>::max)()-a);
}
struct ToolTotal { quint64 rx=0,tx=0; };
inline std::array<ToolTotal,6> toolTotals(const proto::system_info::NetworkCatalog& catalog) {
    std::array<ToolTotal,6> totals{};
    if(catalog.enabled())for(const auto& image:catalog.images()){
        if(!image.pid() || !image.tool() || image.tool()>totals.size() || image.kind()==3)continue;
        auto& t=totals[image.tool()-1];
        t.rx=sum(t.rx,image.rx());t.tx=sum(t.tx,image.tx());
    }
    return totals;
}
inline QString safe(QString s){
    // Render untrusted paths as plain text, including in single-line labels.
    for(int i=0;i<s.size();++i){
        const auto u=s.at(i).unicode();
        if(u<32 || (u>=0x202a && u<=0x202e) || (u>=0x2066 && u<=0x2069))s[i]=QLatin1Char('?');
    }
    return s;
}
struct Instance {
    QString machine,path,version,original;
    quint32 pid;
    quint64 received,sent;
    unsigned tool,kind;
};
struct Build {
    QVector<Instance> instances;
    QStringList aliases;
    QString original;
    QSet<QString> hosts;
    quint64 received=0,sent=0;
    unsigned tool=0,kind=0;
    bool conflict=false;
    void add(const QString& host,const Instance& item) {
        hosts.insert(host);instances.push_back(item);
        const auto base=item.path.section(QLatin1Char('\\'),-1);
        if(!aliases.contains(base))aliases.append(base);
        if(common::program_name::valid(item.original)){
            if(!original.isEmpty() && original.compare(item.original,Qt::CaseInsensitive)!=0)conflict=true;
            original=item.original;
        }
        if((tool && item.tool && tool!=item.tool) || item.kind==3)conflict=true;
        if(item.tool)tool=item.tool;
        kind=instances.size()==1?item.kind:(std::min)(kind,item.kind);
        received=sum(received,item.received);sent=sum(sent,item.sent);
    }
};
using Builds=QMap<QString,Build>;
struct Group {
    QString key,label;
    bool selectable=false;
};
inline Group group(const Build& build,const QString& id){
    if(!build.conflict && build.tool)
        return {familyKey(build.tool),family(build.tool),true};
    const auto caption=build.original.isEmpty()?build.aliases.value(0):build.original;
    const auto key=common::program_name::key(caption);
    if(!build.conflict && !key.isEmpty())
        return {QStringLiteral("N")+QString::fromLatin1(key.toHex()),caption,id.size()==64};
    return {QStringLiteral("?")+id,caption,false};
}
inline void merge(Builds& builds,const QString& key,const QString& machine,
                  const proto::system_info::NetworkCatalog& catalog) {
    for(const auto& image:catalog.images()){
        const QString id=image.sha256().size()==32?
            QString::fromLatin1(QByteArray::fromStdString(image.sha256()).toHex()):
            QStringLiteral("?%1:%2:%3").arg(key).arg(image.pid()).arg(qulonglong(image.creation()));
        builds[id].add(key,{safe(machine),safe(QString::fromStdString(image.path())),
            safe(QString::fromStdString(image.version())),safe(QString::fromStdString(image.original_exe())),image.pid(),image.rx(),image.tx(),image.tool(),image.kind()});
    }
}
}
#endif
