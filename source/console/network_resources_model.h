// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef CONSOLE_NETWORK_RESOURCES_MODEL_H
#define CONSOLE_NETWORK_RESOURCES_MODEL_H
#include "console/inventory_report.h"
#include <QHash>
#include <QCache>
namespace console {
// One address book owns the cache. An endpoint key alone does not identify
// the authenticated connection; group and display names are only view state.
bool resourceSameAuth(const client::Config& a,const client::Config& b);
class NetworkResourceCache {
public:
    using Report=proto::system_info::NetworkResourcesReport;
    struct Entry {
        client::Config config;
        Report report;
        QString error;
        qint64 received=0;
    };
    explicit NetworkResourceCache(int budget=32*1024*1024):entries_(budget){}
    const Entry* find(const InventoryTarget& target) const;
    void retain(const QVector<InventoryTarget>& directory);
    bool store(const InventoryTarget& target,Report report,qint64 received);
    void fail(const InventoryTarget& target,const QString& error,bool denied);
private:
    QCache<QString,Entry> entries_;
};
struct FileAccount {
    QString name;
    enum Source { None, Saved, Ambiguous } source=None;
};
QString networkLogin(const proto::system_info::NetworkAccount& account);
FileAccount accountForFile(const proto::system_info::NetworkResourcesReport& report,
                           const proto::system_info::NetworkOpenFile& file);
// Rows index the original report; switching views never discards handles.
struct NetworkFileView {
    QVector<int> rows;
    int files=0, folders=0, unknown=0, launches=0;
};
NetworkFileView networkFileView(const proto::system_info::NetworkResourcesReport& report, bool show_all);
bool networkAuxiliaryFile(const proto::system_info::NetworkOpenFile& file);
// Resolve only one exact address/name, never an account-name guess.
QString networkEndpointForClient(const QString& client, const QVector<InventoryTarget>& targets);
bool networkFileIdentityMatches(const proto::system_info::NetworkOpenFile& a,
                                const proto::system_info::NetworkOpenFile& b);
QString networkResourceStatus(proto::system_info::NetworkResourcesReport::Status status);
// A close response is not an enumeration. Remove only the exact confirmed handle.
bool networkRemoveClosedFile(proto::system_info::NetworkResourcesReport* report,
                             const proto::system_info::NetworkOpenFile& file);
struct NetworkAccountsMatrix {
    QStringList headers;
    QVector<QStringList> rows;
};
NetworkAccountsMatrix networkAccountsMatrix(const QVector<InventoryTarget>& computers,
    const QVector<InventoryTarget>& servers,
    const QHash<QString, proto::system_info::NetworkResourcesReport>& reports,
    const QHash<QString, QString>& errors);
QByteArray networkAccountsMatrixCsv(const NetworkAccountsMatrix& matrix);
}
#endif
