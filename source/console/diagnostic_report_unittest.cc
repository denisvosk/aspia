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
}
