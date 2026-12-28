// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#include "console/monitoring_report.h"
#include <QDateTime>
#include <gtest/gtest.h>
#include <limits>

namespace console {
namespace {
MonitoringPoint point(quint64 seq, qint64 utc, quint32 duration, quint16 observed,
                      quint16 input, quint64 rx, quint64 tx = 0) {
    MonitoringPoint result; result.seq = seq; result.utc = utc; result.duration_ms = duration;
    result.observed = observed; result.input = input; result.rx_bytes = rx; result.tx_bytes = tx;
    result.input_known = result.network_known = true; return result;
}
MonitoringMarker marker(quint64 seq, qint64 utc, proto::system_info::MonitoringEvent::Kind kind) {
    MonitoringMarker result; result.seq = seq; result.utc = utc; result.event.set_kind(kind); return result;
}
qint64 utc(const char* text) { return QDateTime::fromString(QString::fromLatin1(text), Qt::ISODate).toSecsSinceEpoch(); }
}
TEST(MonitoringReport, ClockCorrectionsAreCountedOnceAndKeepBothReadings) {
    const auto now=utc("2026-12-28T08:42:00Z");
    auto change=marker(17,now,proto::system_info::MonitoringEvent::CLOCK_CHANGE);
    change.event.set_previous_clock_utc(now-5);
    change.event.set_observed_clock_utc(now-259200);
    change.event.set_clock_step_seconds(-259200);
    MonitoringReportSource source;
    source.history_received=true; source.markers={change,change};
    auto next=change;
    next.seq=18; next.utc=now+60;
    source.markers.append(next);
    const auto report=buildMonitoringReport({source},now-60,now+60,QTimeZone::utc());
    ASSERT_EQ(report.computers.size(),1);
    EXPECT_EQ(report.computers.front().total.clock_changes,1);
    EXPECT_EQ(report.computers.front().clock_changes.size(),1);
    EXPECT_TRUE(monitoringReportHtml(report).contains("-259200"));
    EXPECT_TRUE(monitoringReportCsv(report).contains("Clock changes"));
}
TEST(MonitoringReport, ClipsAtMidnightAndKeepsDailyByteSumsExact) {
    const qint64 midnight = utc("2026-12-27T00:00:00Z");
    MonitoringReportSource source; source.history_received = true;
    source.points = {point(1, midnight + 30, 60000, 4095, 4095, 101, 37)};
    const auto report = buildMonitoringReport({source}, midnight - 10, midnight + 20, QTimeZone::utc());
    ASSERT_EQ(report.computers.size(), 1); const auto& computer = report.computers.front();
    ASSERT_EQ(computer.days.size(), 2);
    EXPECT_EQ(computer.days[0].observed_ms, 10000); EXPECT_EQ(computer.days[1].observed_ms, 20000);
    EXPECT_EQ(computer.total.observed_ms, 30000); EXPECT_EQ(computer.total.input_ms, 30000);
    EXPECT_EQ(computer.total.rx_bytes, 51);
    EXPECT_EQ(computer.days[0].rx_bytes + computer.days[1].rx_bytes, computer.total.rx_bytes);
    EXPECT_EQ(computer.days[0].tx_bytes + computer.days[1].tx_bytes, computer.total.tx_bytes);
}
TEST(MonitoringReport, DeduplicatesAndUnionsOverlapsRatherThanInflatingTotals) {
    MonitoringReportSource source; source.history_received = true;
    const auto first = point(1, 120, 60000, 4095, 3, 600);
    source.points = {first, first, point(2, 150, 60000, 4095, 3, 1200)};
    const auto boot = marker(3, 100, proto::system_info::MonitoringEvent::BOOT);
    source.markers = {boot, boot, marker(4, 150, proto::system_info::MonitoringEvent::BOOT)};
    const auto report = buildMonitoringReport({source}, 60, 150, QTimeZone::utc());
    const auto& row = report.computers.front().total;
    EXPECT_EQ(row.observed_ms, 90000); EXPECT_EQ(row.input_ms, 20000);
    EXPECT_EQ(row.network_ms, 90000); EXPECT_EQ(row.rx_bytes, 1500);
    EXPECT_EQ(row.boots, 1);
    EXPECT_TRUE(report.computers.front().status.contains(QStringLiteral("Overlapping")));
}
TEST(MonitoringReport, MissingHistoryLeavesActivityAndTrafficUnknown) {
    MonitoringReportSource source; source.name = QStringLiteral("Missing");
    source.status = QStringLiteral("Host unavailable");
    const auto report = buildMonitoringReport({source}, 60, 120, QTimeZone::utc());
    const auto& row = report.computers.front().total;
    EXPECT_EQ(row.observed_ms, 0); EXPECT_EQ(row.network_ms, 0); EXPECT_FALSE(row.events_available);
    const auto csv = monitoringReportCsv(report);
    EXPECT_TRUE(csv.contains("\"0\";\"\";\"\";\"60\";\"0\";\"\";\"\""));
    EXPECT_TRUE(csv.contains("Host unavailable")); EXPECT_TRUE(csv.contains("History has not been received"));
    EXPECT_TRUE(monitoringReportHtml(report).contains("Missing observations are not inactivity"));
}
TEST(MonitoringReport, UsesLocalCalendarDayLengthAcrossDst) {
    const QTimeZone zone("Europe/Berlin");
    if (!zone.isValid()) GTEST_SKIP();
    for (const auto& date : {QDate(2026, 3, 29), QDate(2026, 10, 25)}) {
        const qint64 from = date.startOfDay(zone).toSecsSinceEpoch();
        const qint64 to = date.addDays(1).startOfDay(zone).toSecsSinceEpoch();
        const auto report = buildMonitoringReport({MonitoringReportSource()}, from, to, zone);
        ASSERT_EQ(report.computers.front().days.size(), 1);
        const auto& day = report.computers.front().days.front();
        EXPECT_EQ(day.day, date);
        EXPECT_EQ(day.to - day.from, date.month() == 3 ? 23 * 3600 : 25 * 3600);
    }
}
TEST(MonitoringReport, EscapesUntrustedTextForHtmlAndExcel) {
    MonitoringReportSource source; source.name = QStringLiteral("=HYPERLINK(\"bad\")");
    source.group = QStringLiteral("<script>alert(1)</script>"); source.status = QStringLiteral("@SUM(1;2)\nstatus");
    const auto report = buildMonitoringReport({source}, 60, 120, QTimeZone::utc());
    const auto csv = monitoringReportCsv(report), html = monitoringReportHtml(report);
    EXPECT_TRUE(csv.startsWith("\xEF\xBB\xBF"));
    EXPECT_TRUE(csv.contains("\"'=HYPERLINK(\"\"bad\"\")\""));
    EXPECT_TRUE(csv.contains("\"'@SUM(1;2)\nstatus"));
    EXPECT_FALSE(html.contains("<script>")); EXPECT_TRUE(html.contains("&lt;script&gt;"));
}
TEST(MonitoringReport, CountsOnlyConfirmedRemoteTimeAndUnionsConcurrentSessions) {
    using Event = proto::system_info::MonitoringEvent;
    MonitoringReportSource source; source.history_received = true;
    auto a = marker(1, 100, Event::REMOTE_START); a.event.set_connection_id("a");
    auto b = marker(2, 110, Event::REMOTE_START); b.event.set_connection_id("b");
    auto c = marker(3, 115, Event::REMOTE_START); c.event.set_connection_id("missing-end");
    auto ae = marker(4, 130, Event::REMOTE_END); ae.event.set_connection_id("a"); ae.event.set_exact_end(true);
    auto be = marker(5, 140, Event::REMOTE_END); be.event.set_connection_id("b"); be.event.set_exact_end(true);
    source.markers = {a, b, c, ae, be};
    const auto report = buildMonitoringReport({source}, 90, 150, QTimeZone::utc());
    const auto& row = report.computers.front().total;
    EXPECT_EQ(row.remote_starts, 3); EXPECT_EQ(row.remote_ms, 40000);
}
TEST(MonitoringReport, HandlesLargeCountersWithoutOverflowDuringClipping) {
    MonitoringReportSource source;
    source.points = {point(1, 120, 60000, 0, 0, std::numeric_limits<quint64>::max())};
    const auto report = buildMonitoringReport({source}, 90, 120, QTimeZone::utc());
    EXPECT_EQ(report.computers.front().total.rx_bytes, quint64(1) << 63);
}
} // namespace console
