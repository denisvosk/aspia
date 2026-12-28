// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef CONSOLE_PROGRAM_CATALOG_H
#define CONSOLE_PROGRAM_CATALOG_H
#include "console/monitoring_model.h"
#include <QCoreApplication>
#include <QMap>
#include <QSet>
#include <QStringList>
#include <algorithm>
#include <limits>

namespace console::programs {
inline QString tx(const char* text){return QCoreApplication::translate("ProgramPanel",text);}
inline QString family(unsigned id) {
    static const char* const names[]={"","AnyDesk","RustDesk","TeamViewer","RuDesktop","Kontur","RuDesk"};
    return id<=6?QString::fromLatin1(names[id]):QString();
}
inline QString familyKey(unsigned id) {
    return QStringLiteral("F%1").arg(id);
}
inline QString shortId(const QString& key){
    return key.size()==64?key.left(12):tx("No SHA-256");
}
inline quint64 sum(quint64 a,quint64 b){
    return a+(std::min)(b,(std::numeric_limits<quint64>::max)()-a);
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
    QString machine,path,version;
    quint32 pid;
    quint64 received,sent;
    unsigned tool,kind;
};
struct Build {
    QVector<Instance> instances;
    QStringList aliases;
    QSet<QString> hosts;
    quint64 received=0,sent=0;
    unsigned tool=0,kind=0;
    bool conflict=false;
    void add(const QString& host,const Instance& item) {
        hosts.insert(host);instances.push_back(item);
        const auto base=item.path.section(QLatin1Char('\\'),-1);
        if(!aliases.contains(base))aliases.append(base);
        if((tool && item.tool && tool!=item.tool) || item.kind==3)conflict=true;
        if(item.tool)tool=item.tool;
        kind=instances.size()==1?item.kind:(std::min)(kind,item.kind);
        received=sum(received,item.received);sent=sum(sent,item.sent);
    }
};
using Builds=QMap<QString,Build>;
inline void merge(Builds& builds,const QString& key,const QString& machine,
                  const proto::system_info::NetworkCatalog& catalog) {
    for(const auto& image:catalog.images()){
        const QString id=image.sha256().size()==32?
            QString::fromLatin1(QByteArray::fromStdString(image.sha256()).toHex()):
            QStringLiteral("?%1:%2:%3").arg(key).arg(image.pid()).arg(qulonglong(image.creation()));
        builds[id].add(key,{safe(machine),safe(QString::fromStdString(image.path())),
            safe(QString::fromStdString(image.version())),image.pid(),image.rx(),image.tx(),image.tool(),image.kind()});
    }
}
}
#endif
