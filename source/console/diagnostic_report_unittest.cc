// SPDX-License-Identifier: GPL-3.0-or-later
#include "console/diagnostic_report.h"
#include <gtest/gtest.h>
#include <QJsonArray>
#include <limits>
namespace console {
TEST(DiagnosticReport, PreserveLargeIdentifiersWithoutFloatingPointLoss) {
    proto::system_info::DiagnosticsReport r;
    r.set_status(proto::system_info::DiagnosticsReport::SUCCESS);
    auto* event = r.add_events(); event->set_record_id(std::numeric_limits<uint64_t>::max());
    auto* check = r.add_checks(); check->set_maximum(std::numeric_limits<uint64_t>::max());
    const auto page = diagnosticPage(r);
    EXPECT_EQ(page.value(QStringLiteral("events")).toArray()[0].toObject().value(QStringLiteral("record_id")).toString(), QStringLiteral("18446744073709551615"));
    EXPECT_EQ(page.value(QStringLiteral("checks")).toArray()[0].toObject().value(QStringLiteral("maximum")).toString(), QStringLiteral("18446744073709551615"));
}
TEST(DiagnosticReport, EscapeEventAndComputerTextInStandaloneHtml) {
    proto::system_info::DiagnosticsReport r;
    auto* event = r.add_events(); event->set_message("<script>alert(1)</script>"); event->set_provider("<img src=x onerror=bad>");
    QJsonObject host; host.insert(QStringLiteral("name"), QStringLiteral("<svg onload=bad>"));
    host.insert(QStringLiteral("pages"), QJsonArray{diagnosticPage(r)});
    QJsonObject report; report.insert(QStringLiteral("computers"), QJsonArray{host});
    const auto html = diagnosticHtml(report);
    EXPECT_FALSE(html.contains(QStringLiteral("<script>")));
    EXPECT_FALSE(html.contains(QStringLiteral("<svg")));
    EXPECT_TRUE(html.contains(QStringLiteral("&lt;script&gt;")));
}
TEST(DiagnosticReport, UnknownIsNotHealthyAndHistoricalDetectionIsFlagged) {
    QJsonObject host;
    EXPECT_EQ(diagnosticSeverity(host), 0);
    proto::system_info::DiagnosticsReport r;
    r.add_checks()->set_state(proto::system_info::DiagnosticCheck::UNKNOWN);
    host.insert(QStringLiteral("pages"), QJsonArray{diagnosticPage(r)});
    EXPECT_EQ(diagnosticSeverity(host), 0);
    auto* event = r.add_events(); event->set_provider("Microsoft-Windows-Windows Defender"); event->set_event_id(1116); event->set_level(4);
    host.insert(QStringLiteral("pages"), QJsonArray{diagnosticPage(r)});
    EXPECT_EQ(diagnosticSeverity(host), 3);
}
TEST(DiagnosticReport, RepeatedDeniedAttemptsAreNotPreviousObservations) {
    proto::system_info::DiagnosticsReport denied;
    denied.set_status(proto::system_info::DiagnosticsReport::ACCESS_DENIED);
    QJsonObject attempt;
    attempt.insert(QStringLiteral("pages"), QJsonArray{diagnosticPage(denied)});
    const auto first = diagnosticMergeAttempt({}, attempt);
    const auto second = diagnosticMergeAttempt(first, attempt);
    EXPECT_FALSE(first.value(QStringLiteral("showing_previous_observations")).toBool());
    EXPECT_FALSE(second.value(QStringLiteral("showing_previous_observations")).toBool());
}
TEST(DiagnosticReport, FailedAttemptKeepsSuccessfulObservationWithOriginalDate) {
    proto::system_info::DiagnosticsReport good, denied;
    good.set_status(proto::system_info::DiagnosticsReport::SUCCESS);
    good.set_collected_at(123);
    denied.set_status(proto::system_info::DiagnosticsReport::ACCESS_DENIED);
    QJsonObject previous, attempt;
    previous.insert(QStringLiteral("pages"), QJsonArray{diagnosticPage(good)});
    attempt.insert(QStringLiteral("pages"), QJsonArray{diagnosticPage(denied)});
    attempt.insert(QStringLiteral("attempted_at_utc"), QStringLiteral("456"));
    attempt.insert(QStringLiteral("permission_denied"), true);
    const auto result = diagnosticMergeAttempt(previous, attempt);
    EXPECT_TRUE(result.value(QStringLiteral("showing_previous_observations")).toBool());
    EXPECT_EQ(result.value(QStringLiteral("pages")), previous.value(QStringLiteral("pages")));
    EXPECT_EQ(result.value(QStringLiteral("attempted_at_utc")).toString(), QStringLiteral("456"));
    EXPECT_TRUE(diagnosticDetails(result).contains(QStringLiteral("Enabling diagnostic sources alone")));
}
TEST(DiagnosticReport, FreshSuccessReplacesCachedObservation) {
    proto::system_info::DiagnosticsReport old, fresh;
    old.set_status(proto::system_info::DiagnosticsReport::SUCCESS);
    old.set_collected_at(123);
    fresh.set_status(proto::system_info::DiagnosticsReport::SUCCESS);
    fresh.set_collected_at(456);
    QJsonObject previous, attempt;
    previous.insert(QStringLiteral("pages"), QJsonArray{diagnosticPage(old)});
    attempt.insert(QStringLiteral("pages"), QJsonArray{diagnosticPage(fresh)});
    const auto result = diagnosticMergeAttempt(previous, attempt);
    EXPECT_FALSE(result.value(QStringLiteral("showing_previous_observations")).toBool());
    EXPECT_EQ(result.value(QStringLiteral("pages")), attempt.value(QStringLiteral("pages")));
}

}
