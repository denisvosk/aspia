// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef CONSOLE_PROGRAM_POOL_H
#define CONSOLE_PROGRAM_POOL_H
#include "console/inventory_report.h"
#include "console/monitoring_archive.h"
#include "common/program_name.h"
#include <QSet>
namespace console::programs {
inline bool sameAccess(const client::Config& a,const client::Config& b){
    if(a.address_or_id!=b.address_or_id || a.port!=b.port || a.username!=b.username ||
       a.password!=b.password || bool(a.router_config)!=bool(b.router_config))return false;
    if(!a.router_config)return true;
    const auto& x=*a.router_config;const auto& y=*b.router_config;
    return x.address==y.address && x.port==y.port && x.username==y.username && x.password==y.password;
}
inline QString watchKey(const QString& path,const QVector<InventoryTarget>& targets){
    if(path.isEmpty() || targets.isEmpty())return {};
    QByteArray data=path.toUtf8();
    if(const auto& router=targets.front().config.router_config){
        data.append('\0');data.append(QString::fromStdU16String(router->address).toLower().toUtf8());
        data.append('\0');data.append(QByteArray::number(router->port));
        data.append('\0');data.append(QString::fromStdU16String(router->username).toUtf8());
    }
    return QStringLiteral("Monitoring/NetworkWatch2/")+
        QString::fromLatin1(QCryptographicHash::hash(data,QCryptographicHash::Sha256).toHex());
}
inline bool encodeRules(const QStringList& rules,proto::system_info::NetworkWatch* w){
    w->Clear();w->set_persist(true);
    for(const auto& rule:rules){
        if(rule.size()==2 && rule.at(0)==QLatin1Char('F')){
            const unsigned n=rule.mid(1).toUInt();
            if(!n || n>6)return false;
            w->set_families(w->families()|(1u<<(n-1)));
        }else if(rule.startsWith(QLatin1Char('N')) && monitoring_archive_detail::validHex(rule.mid(1),64)){
            if(w->name_keys_size()>=48)return false;
            w->add_name_keys(QByteArray::fromHex(rule.mid(1).toLatin1()).toStdString());
        }else if(monitoring_archive_detail::validHex(rule,64) && w->sha256_size()<48){
            w->add_sha256(QByteArray::fromHex(rule.toLatin1()).toStdString());
        }else return false;
    }
    return true;
}
// Never add two polls of the same cumulative counters. Keep a bounded set of
// recently seen builds if an EXE has disappeared from the new snapshot. No
// stale paths or PIDs, and no invented current traffic on these entries.
inline void remember(proto::system_info::NetworkCatalog& now,
                     const proto::system_info::NetworkCatalog& before){
    if(!now.enabled() || !before.enabled())return;
    QSet<QByteArray> seen;
    for(const auto& image:now.images())seen.insert(QByteArray::fromStdString(image.sha256()));
    size_t budget=now.ByteSizeLong();
    for(const auto& image:before.images()){
        if(image.sha256().size()!=32)continue;
        const auto digest=QByteArray::fromStdString(image.sha256());
        if(seen.contains(digest))continue;
        if(now.images_size()>=768 || budget>128*1024){now.set_partial(true);break;}
        auto* prior=now.add_images();
        prior->set_path(QString::fromStdString(image.path()).section(QLatin1Char('\\'),-1).left(255).toStdString());
        prior->set_original_exe(image.original_exe());prior->set_version(image.version());
        prior->set_kind(image.kind());prior->set_tool(image.tool());prior->set_sha256(image.sha256());
        seen.insert(digest);budget+=prior->ByteSizeLong()+8;
    }
}
}
#endif
