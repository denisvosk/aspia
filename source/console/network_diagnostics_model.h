// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef CONSOLE_NETWORK_DIAGNOSTICS_MODEL_H
#define CONSOLE_NETWORK_DIAGNOSTICS_MODEL_H
#include "console/inventory_report.h"
#include <QRectF>
#include <QVariant>
#include <optional>
namespace console {
using NetworkDiagnosticReport = proto::system_info::NetworkDiagnosticsReport;
struct NetworkDiagnosticEntry {InventoryTarget target;NetworkDiagnosticReport report;QString error;QString progress;};
enum NetworkDiagnosticColumn { NdName, NdId, NdOnline, NdIp, NdLink, NdPing, NdLoss, NdReceive, NdSend, NdInternet, NdState, NdColumnCount };
struct NetworkDiagnosticRow {QStringList cells;QVector<QVariant> sort_values;};
QStringList networkDiagnosticHeaders();
const proto::system_info::NetworkDiagnosticAdapter* networkDiagnosticAdapter(const NetworkDiagnosticReport&);
QString networkDiagnosticSubnet(const QString& address,int prefix);
QString networkDiagnosticStatus(NetworkDiagnosticReport::Status);
QString networkTransferStatus(proto::system_info::NetworkTransferResult::Status);
QString networkPingText(const proto::system_info::NetworkPingResult&);
QString networkLossText(const proto::system_info::NetworkPingResult&);
std::optional<double> networkTransferMbps(const proto::system_info::NetworkTransferResult&);
QString networkTransferText(const proto::system_info::NetworkTransferResult&);
QString networkLinkText(const proto::system_info::NetworkDiagnosticAdapter*);
NetworkDiagnosticRow networkDiagnosticRow(const NetworkDiagnosticEntry&);
NetworkDiagnosticReport networkDiagnosticSnapshotMerge(const NetworkDiagnosticReport&,const NetworkDiagnosticReport&);
bool networkDiagnosticReportValid(const NetworkDiagnosticReport&);
struct NetworkMapNode {enum Kind { Computer,Server,Gateway };QString id,endpoint_key,title,detail;Kind kind=Computer;int online=-1;QRectF rect;};
struct NetworkMapEdge {QString from,to,label;int health=-1;};
struct NetworkMapGroup {QString name;QRectF rect;};
struct NetworkDiagnosticMap {QVector<NetworkMapNode> nodes;QVector<NetworkMapEdge> edges;QVector<NetworkMapGroup> groups;QSizeF size;};
NetworkDiagnosticMap networkDiagnosticMap(const QVector<NetworkDiagnosticEntry>&);
QString networkDiagnosticMapSvg(const NetworkDiagnosticMap&);
QByteArray networkDiagnosticCsv(const QVector<NetworkDiagnosticEntry>&);
QString networkDiagnosticHtml(const QVector<NetworkDiagnosticEntry>&);
}
#endif
