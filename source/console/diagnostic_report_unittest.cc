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
TEST(DiagnosticReport, HistoricalErrorsNeverRaiseComputerAttention) {
    QJsonObject host;
    EXPECT_EQ(diagnosticSeverity(host), 0);
    proto::system_info::DiagnosticsReport r;
    r.add_checks()->set_state(proto::system_info::DiagnosticCheck::UNKNOWN);
    for (unsigned level = 1; level <= 4; ++level) {
        auto* event = r.add_events();
        event->set_record_id(level);
        event->set_provider("Schannel"); event->set_event_id(36887); event->set_level(level);
    }
    for (unsigned id : {1116u, 1118u}) {
        auto* event = r.add_events();
        event->set_record_id(id);
        event->set_provider("Microsoft-Windows-Windows Defender");
        event->set_event_id(id); event->set_level(2);
    }
    host.insert(QStringLiteral("pages"), QJsonArray{diagnosticPage(r)});
    EXPECT_EQ(diagnosticSeverity(host), 0);
    EXPECT_TRUE(diagnosticAttentionText(host).isEmpty());
    EXPECT_EQ(diagnosticEvents(host).size(), 6); // The journal remains available.
    r.mutable_checks(0)->set_state(proto::system_info::DiagnosticCheck::OK);
    host.insert(QStringLiteral("pages"), QJsonArray{diagnosticPage(r)});
    EXPECT_EQ(diagnosticSeverity(host), 1);
}
TEST(DiagnosticReport, AttentionNamesOnlyHealthWarningsAndClearsAfterRecovery) {
    proto::system_info::DiagnosticsReport r;
    auto* check = r.add_checks(); check->set_key("system_disk");
    check->set_state(proto::system_info::DiagnosticCheck::WARNING);
    check->set_value(5ULL << 30); check->set_total(100ULL << 30);
    auto* event = r.add_events(); event->set_message("Historical error text"); event->set_level(1);
    QJsonObject host{{QStringLiteral("pages"), QJsonArray{diagnosticPage(r)}}};
    EXPECT_EQ(diagnosticSeverity(host), 2);
    EXPECT_TRUE(diagnosticAttentionText(host).contains(QStringLiteral("Windows disk")));
    EXPECT_FALSE(diagnosticAttentionText(host).contains(QStringLiteral("Historical error")));
    check->set_state(proto::system_info::DiagnosticCheck::CRITICAL);
    host.insert(QStringLiteral("pages"), QJsonArray{diagnosticPage(r)});
    EXPECT_EQ(diagnosticSeverity(host), 3);
    host.insert(QStringLiteral("showing_previous_observations"), true);
    EXPECT_TRUE(diagnosticAttentionText(host).contains(QStringLiteral("Previous observations")));
    check->set_state(proto::system_info::DiagnosticCheck::OK);
    host.insert(QStringLiteral("pages"), QJsonArray{diagnosticPage(r)});
    EXPECT_EQ(diagnosticSeverity(host), 1);
    EXPECT_TRUE(diagnosticAttentionText(host).isEmpty());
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
    proto::system_info::DiagnosticsReport good, unavailable;
    good.set_status(proto::system_info::DiagnosticsReport::SUCCESS);
    good.set_collected_at(123);
    unavailable.set_status(proto::system_info::DiagnosticsReport::UNAVAILABLE);
    QJsonObject previous, attempt;
    previous.insert(QStringLiteral("pages"), QJsonArray{diagnosticPage(good)});
    attempt.insert(QStringLiteral("pages"), QJsonArray{diagnosticPage(unavailable)});
    attempt.insert(QStringLiteral("attempted_at_utc"), QStringLiteral("456"));
    const auto result = diagnosticMergeAttempt(previous, attempt);
    EXPECT_TRUE(result.value(QStringLiteral("showing_previous_observations")).toBool());
    EXPECT_EQ(result.value(QStringLiteral("pages")), previous.value(QStringLiteral("pages")));
    EXPECT_EQ(result.value(QStringLiteral("attempted_at_utc")).toString(), QStringLiteral("456"));
}
TEST(DiagnosticReport, ExplicitDenialDiscardsPreviousAndPartiallyCollectedObservations) {
    proto::system_info::DiagnosticsReport good, denied;
    good.set_status(proto::system_info::DiagnosticsReport::SUCCESS);
    good.add_checks()->set_key("system_disk"); good.add_events()->set_record_id(10);
    denied.set_status(proto::system_info::DiagnosticsReport::ACCESS_DENIED);
    QJsonObject previous{{QStringLiteral("pages"), QJsonArray{diagnosticPage(good)}}};
    QJsonObject attempt{{QStringLiteral("pages"), QJsonArray{diagnosticPage(good), diagnosticPage(denied)}}};
    const auto result = diagnosticMergeAttempt(previous, attempt);
    EXPECT_FALSE(result.value(QStringLiteral("showing_previous_observations")).toBool());
    EXPECT_TRUE(diagnosticEvents(result).isEmpty()); EXPECT_TRUE(diagnosticChecks(result).isEmpty());
    EXPECT_TRUE(diagnosticDetails(result).contains(QStringLiteral("confirmed Router administrator")));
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

TEST(DiagnosticReport, SchannelAlertPayloadControlsGroupingAndExplanation) {
    QJsonObject first{{QStringLiteral("provider"), QStringLiteral("Schannel")},
        {QStringLiteral("event_id"), 36887}, {QStringLiteral("channel"), 1},
        {QStringLiteral("xml"), QStringLiteral("<Event><EventData><Data Name='AlertDesc'>70</Data></EventData></Event>")}};
    auto repeated = first;
    repeated.insert(QStringLiteral("record_id"), QStringLiteral("500"));
    auto different = first;
    different.insert(QStringLiteral("xml"), QStringLiteral("<Event><EventData><Data Name='AlertDesc'>40</Data></EventData></Event>"));
    EXPECT_EQ(diagnosticEventGroupKey(first), diagnosticEventGroupKey(repeated));
    EXPECT_NE(diagnosticEventGroupKey(first), diagnosticEventGroupKey(different));
    EXPECT_TRUE(diagnosticAdvice(first).contains(QStringLiteral("protocol_version")));
    EXPECT_FALSE(diagnosticAdvice(different).contains(QStringLiteral("protocol_version")));
    different.insert(QStringLiteral("provider"), QStringLiteral("Unrelated provider"));
    EXPECT_NE(diagnosticEventGroupKey(first), diagnosticEventGroupKey(different));
    EXPECT_TRUE(diagnosticAdviceSource(different).isEmpty());
}
TEST(DiagnosticReport, PaginatedEventsDeduplicateAndCoverageUsesLastPage) {
    proto::system_info::DiagnosticsReport page;
    page.set_status(proto::system_info::DiagnosticsReport::SUCCESS); page.set_channel(1); page.set_more(true);
    auto* event = page.add_events(); event->set_record_id(42); event->set_time_utc(123); event->set_provider("Schannel"); event->set_event_id(36887);
    QJsonObject host{{QStringLiteral("pages"), QJsonArray{diagnosticPage(page)}}};
    EXPECT_TRUE(diagnosticIncomplete(host));
    auto last = page; last.set_more(false);
    host.insert(QStringLiteral("pages"), QJsonArray{diagnosticPage(page), diagnosticPage(last)});
    EXPECT_EQ(diagnosticEvents(host).size(), 1);
    EXPECT_EQ(diagnosticGroupCount(host), 1);
    EXPECT_FALSE(diagnosticIncomplete(host));
}
TEST(DiagnosticReport, PartialObservationsAreRetainedWithoutPretendingCompleteness) {
    proto::system_info::DiagnosticsReport partial, unavailable;
    partial.set_status(proto::system_info::DiagnosticsReport::UNAVAILABLE);
    partial.add_events()->set_record_id(10);
    unavailable.set_status(proto::system_info::DiagnosticsReport::UNAVAILABLE);
    QJsonObject previous{{QStringLiteral("pages"), QJsonArray{diagnosticPage(partial)}}};
    QJsonObject attempt{{QStringLiteral("pages"), QJsonArray{diagnosticPage(unavailable)}}};
    const auto result = diagnosticMergeAttempt(previous, attempt);
    EXPECT_TRUE(result.value(QStringLiteral("showing_previous_observations")).toBool());
    EXPECT_TRUE(diagnosticIncomplete(result));
    EXPECT_EQ(diagnosticEvents(result).size(), 1);
}
TEST(DiagnosticReport, PrettyXmlAndExportRemainSafeAndUnicodeCorrect) {
    const QString xml = QStringLiteral("<Event><EventData><Data Name='name'>&lt;script&gt;</Data></EventData></Event>");
    EXPECT_TRUE(diagnosticPrettyXml(xml).contains(QLatin1Char('\n')));
    QJsonObject event{{QStringLiteral("provider"), QStringLiteral("RestartManager")}, {QStringLiteral("event_id"), 10010},
        {QStringLiteral("message"), QStringLiteral("<img src=x onerror=bad>")}, {QStringLiteral("xml"), xml}};
    QJsonObject page{{QStringLiteral("events"), QJsonArray{event}}};
    QJsonObject host{{QStringLiteral("name"), QStringLiteral("PC")}, {QStringLiteral("address"), QStringLiteral("1")}, {QStringLiteral("pages"), QJsonArray{page}}};
    const auto html = diagnosticHtml(QJsonObject{{QStringLiteral("computers"), QJsonArray{host}}});
    EXPECT_TRUE(html.contains(QStringLiteral("PC \u2014 1")));
    EXPECT_TRUE(html.contains(QStringLiteral("&lt;img")));
    EXPECT_FALSE(html.contains(QStringLiteral("<img")));
    EXPECT_TRUE(html.contains(QStringLiteral("<summary>XML</summary>")));
}
TEST(DiagnosticReport, UnknownVolumesAndInterruptedCleanupDoNotLookLikeZeroResults) {
    QJsonObject disk{{QStringLiteral("key"), QStringLiteral("system_disk")},
        {QStringLiteral("state"), proto::system_info::DiagnosticCheck::UNKNOWN},
        {QStringLiteral("value"), QStringLiteral("0")}, {QStringLiteral("total"), QStringLiteral("0")}};
    EXPECT_EQ(diagnosticCheckValue(disk), QStringLiteral("Unknown"));
    EXPECT_FALSE(diagnosticCheckDetail(disk).contains(QStringLiteral("0.0 GiB")));
    disk.insert(QStringLiteral("key"), QStringLiteral("shadow_copies"));
    EXPECT_EQ(diagnosticCheckValue(disk), QStringLiteral("Unknown"));
    QJsonObject cleanup{{QStringLiteral("key"), QStringLiteral("cleanup")},
        {QStringLiteral("detail"), QStringLiteral("enabled=1;outcome=4;deleted=0;skipped=0;error=1460")}};
    EXPECT_TRUE(diagnosticCheckDetail(cleanup).contains(QStringLiteral("not known")));
    EXPECT_FALSE(diagnosticCheckDetail(cleanup).contains(QStringLiteral("Deleted files: 0")));
}

}
