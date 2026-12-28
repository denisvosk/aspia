// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#include "console/network_resources_model.h"
#include <QHostAddress>
#include <QSet>
#include <QObject>
#include <QCoreApplication>
#include <algorithm>
#include <utility>
namespace console {
bool resourceSameAuth(const client::Config& a,const client::Config& b) {
    if(a.address_or_id!=b.address_or_id||a.port!=b.port||a.username!=b.username||a.password!=b.password||
       a.router_config.has_value()!=b.router_config.has_value())return false;
    if(!a.router_config)return true;
    const auto& x=*a.router_config;const auto& y=*b.router_config;
    return x.address==y.address&&x.port==y.port&&x.username==y.username&&x.password==y.password;
}

const NetworkResourceCache::Entry* NetworkResourceCache::find(const InventoryTarget& target) const {
    const auto* entry=entries_.object(target.key);
    return entry && resourceSameAuth(entry->config,target.config) ? entry : nullptr;
}

void NetworkResourceCache::retain(const QVector<InventoryTarget>& directory) {
    QSet<QString> keep;
    for(const auto& target:directory)
        if(find(target))keep.insert(target.key);
    for(const auto& key:entries_.keys())
        if(!keep.contains(key))entries_.remove(key);
}

bool NetworkResourceCache::store(const InventoryTarget& target,Report report,qint64 received) {
    // Limit both payload bytes and the number of small/empty entries.
    const auto cost=report.ByteSizeLong()+4096;
    if(cost>size_t(entries_.maxCost()))return false;
    return entries_.insert(target.key,new Entry{target.config,std::move(report),{},received},int(cost));
}

void NetworkResourceCache::fail(const InventoryTarget& target,const QString& error,bool denied) {
    auto* entry=entries_.object(target.key);
    if(denied || !entry || !resourceSameAuth(entry->config,target.config)) {
        entries_.insert(target.key,new Entry{target.config,{},error,0},4096);
    } else entry->error=error;
}

QString networkLogin(const proto::system_info::NetworkAccount& a) {
    using Account=proto::system_info::NetworkAccount;
    // Display configured file-server accounts only. Even a verified SMB
    // connection can report the local Windows identity instead.
    if(a.state()!=Account::SAVED)return {};
    const auto server=QString::fromStdString(a.server());
    const auto user=QString::fromStdString(a.network_user()).trimmed();
    if(server.isEmpty()||user.isEmpty()||user==QStringLiteral("(unknown)"))return {};
    if(user.startsWith(server+QLatin1Char('\\'),Qt::CaseInsensitive))
        return user.mid(server.size()+1);
    return user;
}
FileAccount accountForFile(const proto::system_info::NetworkResourcesReport& report,
                           const proto::system_info::NetworkOpenFile& file) {
    const auto server=QString::fromStdString(file.server());
    const auto owner=QString::fromStdString(file.user());
    const auto path=QString::fromStdString(file.path());
    const auto share=path.section('\\',3,3);
    if(server.isEmpty()||owner.isEmpty()||share.isEmpty()||
       !path.startsWith(QStringLiteral("\\\\")+server+QLatin1Char('\\'),Qt::CaseInsensitive))return {};
    QStringList logins;
    for(const auto& a:report.accounts()) {
        if(a.session_id()!=file.session_id()||server.compare(QString::fromStdString(a.server()),Qt::CaseInsensitive)||
           owner.compare(QString::fromStdString(a.windows_user()),Qt::CaseInsensitive))continue;
        const auto login=networkLogin(a);
        if(login.isEmpty())continue;
        if(!logins.contains(login,Qt::CaseInsensitive))logins.append(login);
    }
    if(logins.size()>1)return {QString(),FileAccount::Ambiguous};
    if(logins.isEmpty())return {};
    return {logins.first(),FileAccount::Saved};
}
bool networkAuxiliaryFile(const proto::system_info::NetworkOpenFile& file) {
    if(file.object_kind()==proto::system_info::NetworkOpenFile::FOLDER)return false;
    const auto& path=file.path();
    const auto separator=path.rfind('\\');
    return separator!=std::string::npos && path.compare(separator+1,2,"~$")==0;
}
NetworkFileView networkFileView(const proto::system_info::NetworkResourcesReport& report, bool show_all) {
    using Object=proto::system_info::NetworkOpenFile;
    NetworkFileView view;
    QSet<QString> seen;
    for(int i=0;i<report.files_size();++i) {
        const auto& file=report.files(i);
        const bool folder=file.object_kind()==Object::FOLDER;
        if(!show_all) {
            if(networkAuxiliaryFile(file))continue;
            // Group identical handles within a process only; keep distinct PIDs and sessions.
            auto path=QString::fromStdString(file.launch_path().empty()?file.path():file.launch_path());
            if(folder && path.endsWith('\\'))path.chop(1);
            const QString key=QStringLiteral("%1:%2:%3:").arg(file.session_id()).arg(file.process_id())
                .arg(int(file.object_kind()))+path;
            if(seen.contains(key))continue;
            seen.insert(key);
        }
        const bool launch=folder&&!file.launch_path().empty();
        if(launch)++view.launches;
        else if(folder)++view.folders;
        else if(file.object_kind()==Object::REGULAR_FILE)++view.files;
        else ++view.unknown;
        // A legacy Host has no type metadata. Keep its rows accessible.
        if(show_all||!folder||launch)view.rows.push_back(i);
    }
    return view;
}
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
bool networkRemoveClosedFile(proto::system_info::NetworkResourcesReport* report,
                             const proto::system_info::NetworkOpenFile& file) {
    if (!report) return false;
    for (int i = 0; i < report->files_size(); ++i) {
        if (!networkFileIdentityMatches(report->files(i), file)) continue;
        report->mutable_files()->DeleteSubrange(i, 1);
        return true;
    }
    return false;
}
NetworkAccountsMatrix networkAccountsMatrix(const QVector<InventoryTarget>& computers,
    const QVector<InventoryTarget>& servers,
    const QHash<QString, proto::system_info::NetworkResourcesReport>& reports,
    const QHash<QString, QString>& errors) {
    using R = proto::system_info::NetworkResourcesReport;
    NetworkAccountsMatrix result;
    result.headers = QStringList{
        QCoreApplication::translate("console::NetworkResourcesWidget", "Computer"),
        QCoreApplication::translate("console::NetworkResourcesWidget", "ID / address"),
        QCoreApplication::translate("console::NetworkResourcesWidget", "Windows computer name"),
        QCoreApplication::translate("console::NetworkResourcesWidget", "Local IP")};
    QVector<InventoryTarget> unique_servers;
    QSet<QString> server_keys;
    for (const auto& server : servers) {
        if (server_keys.contains(server.key)) continue;
        unique_servers.push_back(server); server_keys.insert(server.key);
        QStringList identities;
        if (!server.local_name.isEmpty()) identities.push_back(server.local_name);
        identities.append(server.local_addresses);
        if (!server.host_id && !server.address.isEmpty()) identities.push_back(server.address);
        identities.removeDuplicates();
        QString label = identities.isEmpty() ? server.name :
            QStringLiteral("%1 (%2)").arg(server.name, identities.join(QStringLiteral(" / ")));
        if (result.headers.contains(label))
            label += QStringLiteral(" [%1]").arg(server.host_id ? QString::number(server.host_id) : server.address);
        const auto base_label = label;
        for (int suffix = 2; result.headers.contains(label); ++suffix)
            label = base_label + QStringLiteral(" #%1").arg(suffix);
        result.headers.push_back(label);
    }
    for (const auto& pc : computers) {
        QStringList row{pc.name, pc.host_id ? QString::number(pc.host_id) : pc.address,
            pc.local_name, pc.local_addresses.join(QStringLiteral("; "))};
        const auto it = reports.constFind(pc.key);
        const bool failed = errors.contains(pc.key) || (it != reports.cend() &&
            it->status() != R::SUCCESS && it->status() != R::PARTIAL);
        const bool unavailable = it == reports.cend() || !it->accounts_available();
        QHash<QString, QStringList> users;
        bool unresolved = false;
        if (!failed && !unavailable) for (const auto& account : it->accounts()) {
            if (networkLogin(account).isEmpty()) continue;
            const auto key = networkEndpointForClient(QString::fromStdString(account.server()), unique_servers);
            if (key.isEmpty()) { unresolved = true; continue; }
            QString user = QString::fromStdString(account.network_user()).trimmed();
            // Omit only a qualifier known to identify this exact server. Domain names
            // remain part of the account, including different domains with equal usernames.
            const int slash = user.indexOf(QLatin1Char('\\'));
            if (slash > 0 && networkEndpointForClient(user.left(slash), unique_servers) == key)
                user = user.mid(slash + 1);
            if (user.isEmpty()) { unresolved = true; continue; }
            if (!users[key].contains(user, Qt::CaseInsensitive)) users[key].push_back(user);
        }
        for (const auto& server : unique_servers) {
            if (failed) row.push_back(QCoreApplication::translate("console::NetworkResourcesWidget", "Collection failed"));
            else if (unavailable) row.push_back(QCoreApplication::translate("console::NetworkResourcesWidget", "No data"));
            else if (!users.value(server.key).isEmpty()) {
                auto values = users.value(server.key);
                std::sort(values.begin(), values.end(), [](const QString& a, const QString& b) {
                    return a.compare(b, Qt::CaseInsensitive) < 0;
                });
                row.push_back(values.join(QStringLiteral("; ")));
            } else row.push_back(unresolved || it->status() == R::PARTIAL ?
                QCoreApplication::translate("console::NetworkResourcesWidget", "Not found in partial data") :
                QCoreApplication::translate("console::NetworkResourcesWidget", "No account observed"));
        }
        result.rows.push_back(row);
    }
    return result;
}
QByteArray networkAccountsMatrixCsv(const NetworkAccountsMatrix& matrix) {
    QByteArray csv("\xEF\xBB\xBF");
    csv += inventoryCsvRow(matrix.headers);
    for (const auto& row : matrix.rows) csv += inventoryCsvRow(row);
    return csv;
}
}
