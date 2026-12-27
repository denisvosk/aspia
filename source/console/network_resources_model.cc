// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#include "console/network_resources_model.h"
#include <QHostAddress>
#include <QSet>
#include <QObject>
namespace console {
namespace {
QString normalized(QString value) {
    value=value.trimmed().toLower();
    while(value.startsWith('\\')) value.remove(0,1);
    if(value.endsWith('.')) value.chop(1);
    return value;
}
}
QString networkEndpointForClient(const QString& client,const QVector<InventoryTarget>& targets) {
    const auto key=normalized(client); if(key.isEmpty()) return {};
    QHostAddress ip(key); QSet<QString> matches;
    for(const auto& target:targets) {
        bool match=false;
        if(!ip.isNull()) {
            for(const auto& address:target.local_addresses)
                if(QHostAddress(address)==ip) {match=true;break;}
            if(!match) {QHostAddress direct(target.address); match=!direct.isNull()&&direct==ip;}
        } else {
            const auto name=normalized(target.local_name);
            match=!name.isEmpty()&&(name==key||(!key.contains('.')&&name.section('.',0,0)==key));
        }
        if(match) matches.insert(target.key);
    }
    return matches.size()==1?*matches.cbegin():QString();
}
bool networkFileIdentityMatches(const proto::system_info::NetworkOpenFile& a,
                                const proto::system_info::NetworkOpenFile& b) {
    return a.id()&&a.id()==b.id()&&a.backend()==b.backend()&&a.path()==b.path()&&
        a.user()==b.user()&&a.client()==b.client()&&a.client_known()&&b.client_known();
}
QString networkResourceStatus(proto::system_info::NetworkResourcesReport::Status status) {
    using R=proto::system_info::NetworkResourcesReport;
    switch(status) {
      case R::SUCCESS:return QObject::tr("Received");
      case R::ACCESS_DENIED:return QObject::tr("Router administrator access required");
      case R::BUSY:return QObject::tr("Host is busy; try again");
      case R::PARTIAL:return QObject::tr("Partial data; see details");
      case R::STALE:return QObject::tr("File changed or was already closed; refresh the list");
      default:return QObject::tr("Network resources unavailable on this Host");
    }
}
}
