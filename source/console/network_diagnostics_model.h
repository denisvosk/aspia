// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef CONSOLE_NETWORK_DIAGNOSTICS_MODEL_H
#define CONSOLE_NETWORK_DIAGNOSTICS_MODEL_H
#include "console/inventory_report.h"
#include <QRectF>
#include <QVariant>
#include <QCache>
#include <optional>
namespace console {
using NetworkDiagnosticReport = proto::system_info::NetworkDiagnosticsReport;
inline bool networkDiagnosticSameAuth(const client::Config& a,const client::Config& b) {
    if(a.address_or_id!=b.address_or_id||a.port!=b.port||a.username!=b.username||a.password!=b.password||
       a.router_config.has_value()!=b.router_config.has_value())return false;
    if(!a.router_config)return true;
    const auto& x=*a.router_config;const auto& y=*b.router_config;
    return x.address==y.address&&x.port==y.port&&x.username==y.username&&x.password==y.password;
}
// Memory only, owned by one address-book tab. Group selection is a view filter,
// not an authorization boundary. Credentials changing for a cached endpoint are.
class NetworkDiagnosticCache {
public:
    explicit NetworkDiagnosticCache(int budget=32*1024*1024):values_(budget) {}
    NetworkDiagnosticReport value(const QString& key) const {
        const auto* entry=values_.object(key);return entry?entry->report:NetworkDiagnosticReport();
    }
    void remove(const QString& key) { values_.remove(key); }
    void validate(const InventoryTarget& target) {
        const auto* entry=values_.object(target.key);
        if(entry&&!networkDiagnosticSameAuth(entry->config,target.config))values_.remove(target.key);
    }
    void insert(const InventoryTarget& target,const NetworkDiagnosticReport& report) {
        if(report.status()==NetworkDiagnosticReport::ACCESS_DENIED){remove(target.key);return;}
        const auto bytes=report.ByteSizeLong()+4096;
        if(bytes>static_cast<size_t>(values_.maxCost())){remove(target.key);return;}
        values_.insert(target.key,new Entry{target.config,report},static_cast<int>(bytes));
    }
private:
    struct Entry { client::Config config; NetworkDiagnosticReport report; };
    QCache<QString,Entry> values_;
};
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
