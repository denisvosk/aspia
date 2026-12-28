// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#include "console/monitoring_report.h"
#include "console/inventory_report.h"
#include <QCoreApplication>
#include <QDateTime>
#include <QMap>
#include <algorithm>
#include <limits>
#include <set>

namespace console {
namespace {
using Event = proto::system_info::MonitoringEvent;
using Interval = std::pair<qint64, qint64>;
quint64 add(quint64 a, quint64 b) {
    return b > std::numeric_limits<quint64>::max() - a ? std::numeric_limits<quint64>::max() : a + b;
}
QVector<Interval> mergeIntervals(QVector<Interval> intervals) {
    std::sort(intervals.begin(), intervals.end());
    QVector<Interval> merged;
    for (const auto& interval : intervals) {
        if (interval.second <= interval.first) continue;
        if (!merged.isEmpty() && interval.first <= merged.back().second)
            merged.back().second = std::max(merged.back().second, interval.second);
        else merged.push_back(interval);
    }
    return merged;
}
quint64 duration(const QVector<Interval>& intervals, qint64 from, qint64 to) {
    quint64 result = 0;
    for (const auto& interval : intervals) {
        if (interval.first >= to) break;
        const auto overlap = std::min(to, interval.second) - std::max(from, interval.first);
        if (overlap > 0) result += quint64(overlap);
    }
    return result;
}
struct NetworkSegment { qint64 from, to; int point; };
struct Prepared {
    QVector<MonitoringPoint> points;
    QVector<MonitoringMarker> markers;
    QVector<Interval> observed, input, remote;
    QVector<NetworkSegment> network;
    bool overlaps = false;
};
Prepared prepare(const MonitoringReportSource& source, qint64 from, qint64 to) {
    Prepared result;
    // Sequence identity is within this endpoint's current journal. Prefer the last
    // received copy; retransmission must never multiply bytes or event counts.
    QMap<quint64, MonitoringPoint> samples;
    for (const auto& point : source.points) {
        if (!point.duration_ms || point.utc <= 0 || point.utc > std::numeric_limits<qint64>::max() / 1000) continue;
        samples.insert(point.seq, point);
    }
    result.points.reserve(samples.size());
    for (const auto& point : samples) result.points.push_back(point);
    QMap<quint64, MonitoringMarker> events;
    for (const auto& marker : source.markers) events.insert(marker.seq, marker);
    for (const auto& marker : events) result.markers.push_back(marker);

    struct Edge { qint64 time; int point; bool start; };
    QVector<Edge> edges;
    for (int index = 0; index < result.points.size(); ++index) {
        const auto& point = result.points[index];
        const qint64 end = point.utc * 1000, begin = end - point.duration_ms;
        if (end <= from || begin >= to) continue;
        for (int bit = 0; bit < 12; ++bit) {
            const qint64 a = std::max(from, begin + bit * 5000);
            const qint64 b = std::min({to, end, begin + (bit + 1) * 5000});
            if (a >= b || !(point.observed & (1u << bit))) continue;
            result.observed.push_back({a, b});
            if (point.input & (1u << bit)) result.input.push_back({a, b});
        }
        if (point.network_known) {
            edges.push_back({std::max(from, begin), index, true});
            edges.push_back({std::min(to, end), index, false});
        }
    }
    result.observed = mergeIntervals(std::move(result.observed));
    result.input = mergeIntervals(std::move(result.input));
    // Select the newest sequence on an overlap (e.g. wall-clock rollback).
    // Simultaneously summing both intervals would inflate traffic.
    std::sort(edges.begin(), edges.end(), [](const Edge& a, const Edge& b) { return a.time < b.time; });
    std::set<int> active;
    qint64 previous = from;
    for (int i = 0; i < edges.size();) {
        const qint64 time = edges[i].time;
        if (time > previous && !active.empty()) {
            result.network.push_back({previous, time, *active.rbegin()});
            if (active.size() > 1) result.overlaps = true;
        }
        int next = i;
        while (next < edges.size() && edges[next].time == time) ++next;
        for (int e = i; e < next; ++e) {
            if (edges[e].start) active.insert(edges[e].point);
            else active.erase(edges[e].point);
        }
        previous = time; i = next;
    }
    for (const auto& interval : monitoringRemoteIntervals(result.markers, source.current, kAllMonitoringSessions)) {
        if (!interval.exact || interval.from <= 0 || interval.to <= interval.from ||
            interval.to > std::numeric_limits<qint64>::max() / 1000) continue;
        const qint64 a = std::max(from, interval.from * 1000), b = std::min(to, interval.to * 1000);
        if (b > a) result.remote.push_back({a, b});
    }
    result.remote = mergeIntervals(std::move(result.remote));
    return result;
}
// Cumulative integer allocation keeps daily subtotals exactly equal to the total,
// including a counter sample crossing midnight. The quotient avoids overflow.
quint64 allocation(quint64 bytes, quint64 offset, quint64 total) {
    if (offset >= total) return bytes;
    return (bytes / total) * offset + ((bytes % total) * offset) / total;
}
MonitoringReportRow summarize(const Prepared& data, qint64 from, qint64 to, bool events_available) {
    MonitoringReportRow row; row.from = from; row.to = to; row.events_available = events_available;
    const qint64 a = from * 1000, b = to * 1000;
    row.observed_ms = duration(data.observed, a, b);
    row.input_ms = duration(data.input, a, b);
    row.remote_ms = duration(data.remote, a, b);
    for (const auto& segment : data.network) {
        if (segment.from >= b) break;
        const qint64 left = std::max(a, segment.from), right = std::min(b, segment.to);
        if (left >= right) continue;
        const auto& point = data.points[segment.point];
        const qint64 begin = point.utc * 1000 - point.duration_ms;
        row.network_ms += quint64(right - left);
        row.rx_bytes = add(row.rx_bytes, allocation(point.rx_bytes, right - begin, point.duration_ms) -
            allocation(point.rx_bytes, left - begin, point.duration_ms));
        row.tx_bytes = add(row.tx_bytes, allocation(point.tx_bytes, right - begin, point.duration_ms) -
            allocation(point.tx_bytes, left - begin, point.duration_ms));
    }
    for (const auto& marker : data.markers) {
        if (marker.utc < from || marker.utc >= to) continue;
        switch (marker.event.kind()) {
            case Event::CLOCK_CHANGE: ++row.clock_changes; break;
            case Event::BOOT: ++row.boots; break;
            case Event::SHUTDOWN: ++row.shutdowns; break;
            case Event::LOGON: ++row.logons; break;
            case Event::LOGOFF: ++row.logoffs; break;
            case Event::LOCK: ++row.locks; break;
            case Event::UNLOCK: ++row.unlocks; break;
            case Event::REMOTE_START: ++row.remote_starts; break;
            default: break;
        }
    }
    return row;
}
QString dateTime(qint64 seconds, const QTimeZone& zone) {
    return QDateTime::fromSecsSinceEpoch(seconds, zone).toString(Qt::ISODate);
}
QString seconds(quint64 milliseconds) {
    return milliseconds % 1000 ? QString::number(milliseconds / 1000., 'f', 3) : QString::number(milliseconds / 1000);
}
QString count(quint64 value, bool available) { return available ? QString::number(value) : QString(); }
QStringList csvFields(const MonitoringComputerReport& computer, const MonitoringReportRow& row, const QTimeZone& zone) {
    const quint64 window = quint64(row.to - row.from) * 1000;
    return {computer.group, computer.name, computer.id, row.day.isValid() ? QCoreApplication::translate("MonitoringReport", "Day") : QCoreApplication::translate("MonitoringReport", "Total"),
        row.day.toString(Qt::ISODate), dateTime(row.from, zone), dateTime(row.to, zone),
        seconds(row.observed_ms), row.observed_ms ? seconds(row.input_ms) : QString(),
        row.observed_ms ? seconds(row.observed_ms - row.input_ms) : QString(), seconds(window - row.observed_ms),
        seconds(row.network_ms), count(row.rx_bytes, row.network_ms), count(row.tx_bytes, row.network_ms),
        count(row.boots, row.events_available), count(row.shutdowns, row.events_available),
        count(row.logons, row.events_available), count(row.logoffs, row.events_available),
        count(row.locks, row.events_available), count(row.unlocks, row.events_available),
        count(row.remote_starts, row.events_available), row.events_available ? seconds(row.remote_ms) : QString(), computer.status,
        count(row.clock_changes,row.events_available)};
}
QString cell(QString text) { return QStringLiteral("<td>") + text.toHtmlEscaped() + QStringLiteral("</td>"); }
QString elapsed(quint64 value, bool available = true) {
    return available ? monitoringDuration(value / 1000) : QStringLiteral("\u2014");
}
QString htmlMetrics(const MonitoringReportRow& row) {
    const auto events = row.events_available ? QStringLiteral("%1 / %2 / %3 / %4 / %5 / %6")
        .arg(row.boots).arg(row.shutdowns).arg(row.logons).arg(row.logoffs).arg(row.locks).arg(row.unlocks) : QStringLiteral("\u2014");
    return cell(elapsed(row.observed_ms)) + cell(elapsed(row.input_ms, row.observed_ms)) +
        cell(elapsed(row.observed_ms - row.input_ms, row.observed_ms)) +
        cell(elapsed(quint64(row.to - row.from) * 1000 - row.observed_ms)) +
        cell(row.network_ms ? monitoringBytes(row.rx_bytes) : QStringLiteral("\u2014")) +
        cell(row.network_ms ? monitoringBytes(row.tx_bytes) : QStringLiteral("\u2014")) +
        cell(elapsed(row.network_ms)) + cell(events) + cell(count(row.remote_starts, row.events_available)) +
        cell(elapsed(row.remote_ms, row.events_available)) + cell(count(row.clock_changes, row.events_available));
}
QString tableHeader(const QStringList& columns) {
    QString html = QStringLiteral("<thead><tr>");
    for (const auto& title : columns) html += QStringLiteral("<th>") + title.toHtmlEscaped() + QStringLiteral("</th>");
    return html + QStringLiteral("</tr></thead>");
}
QStringList metricHeaders() {
    return {QCoreApplication::translate("MonitoringReport", "Observed"), QCoreApplication::translate("MonitoringReport", "Input activity"), QCoreApplication::translate("MonitoringReport", "Without input"), QCoreApplication::translate("MonitoringReport", "No input observations"),
        QCoreApplication::translate("MonitoringReport", "Received"), QCoreApplication::translate("MonitoringReport", "Sent"), QCoreApplication::translate("MonitoringReport", "Network observed"), QCoreApplication::translate("MonitoringReport", "Windows events"),
        QCoreApplication::translate("MonitoringReport", "Remote connections"), QCoreApplication::translate("MonitoringReport", "Remote time (confirmed)"),
        QCoreApplication::translate("MonitoringReport", "Clock changes")};
}
} // namespace

MonitoringExportReport buildMonitoringReport(const QVector<MonitoringReportSource>& sources,
    qint64 from, qint64 to, const QTimeZone& timezone) {
    MonitoringExportReport report; report.from = from; report.to = to;
    report.timezone = timezone.isValid() ? timezone : QTimeZone::utc();
    if (from < 0 || to <= from || to > std::numeric_limits<qint64>::max() / 1000 ||
        !QDateTime::fromSecsSinceEpoch(from, report.timezone).isValid() ||
        !QDateTime::fromSecsSinceEpoch(to, report.timezone).isValid()) return report;
    for (const auto& source : sources) {
        const auto data = prepare(source, from * 1000, to * 1000);
        MonitoringComputerReport computer; computer.name = source.name; computer.id = source.id;
        computer.group = source.group; computer.status = source.status;
        QStringList notes;
        if (!source.status.isEmpty()) notes.push_back(source.status);
        if (!source.history_received) notes.push_back(QCoreApplication::translate("MonitoringReport", "History has not been received"));
        if (source.history_gap) notes.push_back(QCoreApplication::translate("MonitoringReport", "History is incomplete"));
        if (data.overlaps) notes.push_back(QCoreApplication::translate("MonitoringReport", "Overlapping network samples counted once"));
        computer.status = notes.join(QStringLiteral("; "));
        const bool events_available = source.history_received || !source.markers.isEmpty();
        computer.total = summarize(data, from, to, events_available);
        for (const auto& marker:data.markers)
            if (marker.event.kind()==Event::CLOCK_CHANGE && marker.utc>=from && marker.utc<to)
                computer.clock_changes.push_back(marker);
        for (qint64 begin = from; begin < to;) {
            const QDate day = QDateTime::fromSecsSinceEpoch(begin, report.timezone).date();
            // startOfDay handles local DST transitions and skipped midnights.
            QDate next = day.addDays(1);
            QDateTime midnight = next.startOfDay(report.timezone);
            while (next.isValid() && !midnight.isValid()) { next = next.addDays(1); midnight = next.startOfDay(report.timezone); }
            if (!midnight.isValid()) break;
            const qint64 end = std::min(to, midnight.toSecsSinceEpoch());
            if (end <= begin) break;
            auto row = summarize(data, begin, end, events_available); row.day = day;
            computer.days.push_back(row); begin = end;
        }
        report.computers.push_back(std::move(computer));
    }
    return report;
}

QByteArray monitoringReportCsv(const MonitoringExportReport& report) {
    QByteArray output("\xEF\xBB\xBF"); // UTF-8 BOM for Excel on Windows.
    output += inventoryCsvRow({QCoreApplication::translate("MonitoringReport", "Group"), QCoreApplication::translate("MonitoringReport", "Computer"), QCoreApplication::translate("MonitoringReport", "ID / address"), QCoreApplication::translate("MonitoringReport", "Row"), QCoreApplication::translate("MonitoringReport", "Date"),
        QCoreApplication::translate("MonitoringReport", "From (local time)"), QCoreApplication::translate("MonitoringReport", "To (exclusive, local time)"), QCoreApplication::translate("MonitoringReport", "Observed (s)"), QCoreApplication::translate("MonitoringReport", "Input activity (s)"),
        QCoreApplication::translate("MonitoringReport", "Without input (s)"), QCoreApplication::translate("MonitoringReport", "No input observations (s)"), QCoreApplication::translate("MonitoringReport", "Network observed (s)"),
        QCoreApplication::translate("MonitoringReport", "Received (bytes)"), QCoreApplication::translate("MonitoringReport", "Sent (bytes)"), QCoreApplication::translate("MonitoringReport", "Windows starts"), QCoreApplication::translate("MonitoringReport", "Shutdowns"), QCoreApplication::translate("MonitoringReport", "Logons"),
        QCoreApplication::translate("MonitoringReport", "Logoffs"), QCoreApplication::translate("MonitoringReport", "Locks"), QCoreApplication::translate("MonitoringReport", "Unlocks"), QCoreApplication::translate("MonitoringReport", "Remote connections"), QCoreApplication::translate("MonitoringReport", "Remote time confirmed (s)"), QCoreApplication::translate("MonitoringReport", "Data status"),
        QCoreApplication::translate("MonitoringReport", "Clock changes")});
    for (const auto& computer : report.computers) {
        output += inventoryCsvRow(csvFields(computer, computer.total, report.timezone));
        for (const auto& row : computer.days) output += inventoryCsvRow(csvFields(computer, row, report.timezone));
    }
    return output;
}

QByteArray monitoringReportHtml(const MonitoringExportReport& report) {
    const auto title = QCoreApplication::translate("MonitoringReport", "Computer activity report").toHtmlEscaped();
    QString html = QStringLiteral("<!doctype html><html><head><meta charset=\"utf-8\"><title>") + title +
        QStringLiteral("</title><style>body{font:16px 'Segoe UI',Arial,sans-serif;color:#243447;background:#f6f8fa;margin:28px}h1{font-size:26px}h2{font-size:21px;margin-top:32px}.note{line-height:1.5;color:#526170}.table{overflow:auto;margin:16px 0}table{border-collapse:collapse;background:white;width:100%}th,td{padding:11px 12px;text-align:left;border-bottom:1px solid #dce3ea;white-space:nowrap}th{background:#e9eff5;font-weight:600}tbody tr:nth-child(even){background:#f7f9fb}.status{white-space:normal;min-width:220px}.total td{font-weight:600}a{color:#1d557b}@media print{body{margin:0;background:white}.table{overflow:visible}th,td{white-space:normal;padding:6px}}</style></head><body><h1>") + title + QStringLiteral("</h1><p>") +
        dateTime(report.from, report.timezone).toHtmlEscaped() + QStringLiteral(" \u2014 ") +
        dateTime(report.to, report.timezone).toHtmlEscaped() + QStringLiteral(" &middot; ") +
        QString::fromUtf8(report.timezone.id()).toHtmlEscaped() + QStringLiteral("</p><p class=\"note\">") +
        QCoreApplication::translate("MonitoringReport", "The selected group and full selected period are exported. Daily rows use local calendar days; the end of the range is excluded.").toHtmlEscaped() + QStringLiteral("<br>") +
        QCoreApplication::translate("MonitoringReport", "Missing observations are not inactivity. Input activity is not a measure of productivity. Traffic includes the local network; boundary samples are apportioned by time.").toHtmlEscaped() + QStringLiteral("<br>") +
        QCoreApplication::translate("MonitoringReport", "Event counts cover received records only. Remote time includes confirmed intervals, with simultaneous connections counted once.").toHtmlEscaped() + QStringLiteral("</p>");
    if (report.computers.isEmpty()) html += QStringLiteral("<p>") + QCoreApplication::translate("MonitoringReport", "No computers in the selected group").toHtmlEscaped() + QStringLiteral("</p>");
    else {
        QStringList headers{QCoreApplication::translate("MonitoringReport", "Computer"), QCoreApplication::translate("MonitoringReport", "ID / address")}; headers += metricHeaders(); headers += QCoreApplication::translate("MonitoringReport", "Data status");
        html += QStringLiteral("<div class=\"table\"><table>") + tableHeader(headers) + QStringLiteral("<tbody>");
        for (const auto& computer : report.computers) html += QStringLiteral("<tr>") + cell(computer.name) + cell(computer.id) +
            htmlMetrics(computer.total) + QStringLiteral("<td class=\"status\">") + computer.status.toHtmlEscaped() + QStringLiteral("</td></tr>");
        html += QStringLiteral("</tbody></table></div>");
    }
    html += QStringLiteral("<p class=\"note\">") + QCoreApplication::translate("MonitoringReport", "Windows events: starts / shutdowns / logons / logoffs / locks / unlocks.").toHtmlEscaped() + QStringLiteral("</p>");
    for (const auto& computer : report.computers) {
        html += QStringLiteral("<h2>") + computer.name.toHtmlEscaped() + QStringLiteral(" &middot; ") + computer.id.toHtmlEscaped() + QStringLiteral("</h2><p>") +
            computer.group.toHtmlEscaped() + QStringLiteral("</p><p class=\"note\">") + computer.status.toHtmlEscaped() + QStringLiteral("</p><div class=\"table\"><table>");
        QStringList columns{QCoreApplication::translate("MonitoringReport", "Date")}; columns += metricHeaders(); html += tableHeader(columns) + QStringLiteral("<tbody>");
        for (const auto& row : computer.days) html += QStringLiteral("<tr>") + cell(row.day.toString(Qt::ISODate)) + htmlMetrics(row) + QStringLiteral("</tr>");
        html += QStringLiteral("<tr class=\"total\">") + cell(QCoreApplication::translate("MonitoringReport", "Total")) + htmlMetrics(computer.total) + QStringLiteral("</tr></tbody></table></div>");
        if (!computer.clock_changes.isEmpty()) {
            html += QStringLiteral("<h3>") + QCoreApplication::translate("MonitoringReport", "Clock changes").toHtmlEscaped() +
                    QStringLiteral("</h3><div class=\"table\"><table>");
            html += tableHeader({QCoreApplication::translate("MonitoringReport","Detected (timeline)"),
                                 QCoreApplication::translate("MonitoringReport","Previous Host reading"),
                                 QCoreApplication::translate("MonitoringReport","Next Host reading"),
                                 QCoreApplication::translate("MonitoringReport","Clock step (s)")});
            html += QStringLiteral("<tbody>");
            for (const auto& marker:computer.clock_changes) {
                const auto& e=marker.event;
                html += QStringLiteral("<tr>") + cell(dateTime(marker.utc,report.timezone)) +
                    cell(dateTime(e.previous_clock_utc(),report.timezone)) +
                    cell(dateTime(e.observed_clock_utc(),report.timezone)) +
                    cell(QString::number(qint64(e.clock_step_seconds()))) + QStringLiteral("</tr>");
            }
            html += QStringLiteral("</tbody></table></div>");
        }
    }
    return (html + QStringLiteral("</body></html>")).toUtf8();
}
} // namespace console
