// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef CONSOLE_NETWORK_RESOURCES_MODEL_H
#define CONSOLE_NETWORK_RESOURCES_MODEL_H
#include "console/inventory_report.h"
#include <QHash>
namespace console {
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
