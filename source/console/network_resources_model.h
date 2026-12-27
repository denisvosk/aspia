// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef CONSOLE_NETWORK_RESOURCES_MODEL_H
#define CONSOLE_NETWORK_RESOURCES_MODEL_H
#include "console/inventory_report.h"
namespace console {
// Resolve only one exact address/name, never an account-name guess.
QString networkEndpointForClient(const QString& client, const QVector<InventoryTarget>& targets);
bool networkFileIdentityMatches(const proto::system_info::NetworkOpenFile& a,
                                const proto::system_info::NetworkOpenFile& b);
QString networkResourceStatus(proto::system_info::NetworkResourcesReport::Status status);
}
#endif
