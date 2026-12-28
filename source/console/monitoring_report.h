// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef CONSOLE_MONITORING_REPORT_H
#define CONSOLE_MONITORING_REPORT_H

#include "console/monitoring_model.h"
#include <QDate>
#include <QTimeZone>
#include <QStringList>

namespace console {

struct MonitoringReportSource {
    QString name, id, group, status;
    QVector<MonitoringPoint> points;
    QVector<MonitoringMarker> markers;
    proto::system_info::MonitoringSnapshot current;
    bool history_received = false;
    bool history_gap = false;
};

struct MonitoringReportRow {
    QDate day; // Invalid for the period total.
    qint64 from = 0, to = 0;
    quint64 observed_ms = 0, input_ms = 0, network_ms = 0, remote_ms = 0;
    quint64 rx_bytes = 0, tx_bytes = 0;
    quint64 boots = 0, shutdowns = 0, logons = 0, logoffs = 0;
    quint64 locks = 0, unlocks = 0, remote_starts = 0, clock_changes = 0;
    bool events_available = false;
};

struct MonitoringComputerReport {
    QString name, id, group, status;
    MonitoringReportRow total;
    QVector<MonitoringReportRow> days;
    QVector<MonitoringMarker> clock_changes;
};

struct MonitoringExportReport {
    qint64 from = 0, to = 0;
    QTimeZone timezone;
    QVector<MonitoringComputerReport> computers;
};

MonitoringExportReport buildMonitoringReport(const QVector<MonitoringReportSource>& sources,
    qint64 from, qint64 to, const QTimeZone& timezone = QTimeZone::systemTimeZone());
QByteArray monitoringReportCsv(const MonitoringExportReport& report);
QByteArray monitoringReportHtml(const MonitoringExportReport& report);

} // namespace console
#endif // CONSOLE_MONITORING_REPORT_H
