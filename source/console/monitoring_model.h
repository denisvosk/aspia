// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef CONSOLE_MONITORING_MODEL_H
#define CONSOLE_MONITORING_MODEL_H
#include "proto/system_info.pb.h"
#include <QVector>
#include <QByteArray>
#include <QString>
#include <cstdint>
namespace console {
// Compact samples avoid retaining a Protobuf allocation tree for every minute and adapter.
struct ProgramPoint {
    QByteArray digest;
    quint64 rx=0,tx=0;
    quint16 activity=0;
    quint8 family=0;
};
struct MonitoringPoint {
    quint64 seq = 0;
    qint64 utc = 0;
    quint64 rx_bytes = 0, tx_bytes = 0;
    quint32 duration_ms = 0, idle_ms = 0;
    quint16 observed = 0, input = 0;
    quint8 desktop_state = 0;
    bool input_known = false, network_known = false;
    qint64 router_utc = 0;
    qint64 host_utc = 0; // Uncorrected Host reading; absent on legacy Hosts.
    quint64 lan_bytes=0,wan_bytes=0,private_bytes=0;
    quint32 traffic_ms=0;
    bool traffic_incomplete=false,windivert=false;
    QVector<ProgramPoint> programs;
    bool programs_partial=false;
};
struct MonitoringMarker {
    quint64 seq = 0;
    qint64 utc = 0;
    proto::system_info::MonitoringEvent event;
};
constexpr quint32 kAllMonitoringSessions = 0xffffffffU;
struct MonitoringRemoteInterval {
    qint64 from=0, to=0;
    quint32 role=0;
    bool exact=false, ongoing=false;
};
QVector<MonitoringRemoteInterval> monitoringRemoteIntervals(
    const QVector<MonitoringMarker>&, const proto::system_info::MonitoringSnapshot&, quint32 target_session);
bool monitoringSessionEvent(const proto::system_info::MonitoringEvent&);
struct MonitoringTotals {
    quint64 observed_seconds = 0, input_seconds = 0;
    quint64 rx_bytes = 0, tx_bytes = 0;
    quint64 boots = 0, shutdowns = 0, logons = 0, locks = 0;
};
MonitoringPoint monitoringPoint(const proto::system_info::MonitoringRecord&, quint32 target_session);
MonitoringPoint monitoringComputerPoint(const proto::system_info::MonitoringRecord&);
MonitoringTotals monitoringTotals(const QVector<MonitoringPoint>&, const QVector<MonitoringMarker>&,
                                   qint64 from, qint64 to);
void projectMonitoringRun(proto::system_info::MonitoringReport& report, qint64 offset);
QString monitoringBytes(quint64 value);
QString monitoringDuration(quint64 seconds);
}
#endif
