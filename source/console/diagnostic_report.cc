// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#include "console/diagnostic_report.h"
#include "common/diagnostic_policy.h"
#include <QCoreApplication>
#include <QDateTime>
#include <QJsonArray>

namespace console {
namespace {
QString checkState(int value) {
    switch (value) {
        case 1: return QCoreApplication::translate("Diagnostics", "OK");
        case 2: return QCoreApplication::translate("Diagnostics", "Warning");
        case 3: return QCoreApplication::translate("Diagnostics", "Critical");
        case 4: return QCoreApplication::translate("Diagnostics", "Disabled");
        default: return QCoreApplication::translate("Diagnostics", "Unknown");
    }
}
QString date(const QJsonValue& value) {
    const auto stamp = value.toString().toLongLong();
    return stamp > 0 ? QDateTime::fromSecsSinceEpoch(stamp, Qt::UTC).toString(Qt::ISODate) : QCoreApplication::translate("Diagnostics", "Unknown");
}
}
QString diagnosticChannel(int c) {
    switch(c) {
        case 0: return QCoreApplication::translate("Diagnostics", "Health snapshot");
        case 1: return QStringLiteral("System");
        case 2: return QStringLiteral("Application");
        case 3: return QStringLiteral("Microsoft Defender");
        case 4: return QStringLiteral("Kaspersky Event Log");
        default: return QCoreApplication::translate("Diagnostics", "Unknown source");
    }
}
QString diagnosticStatus(int s) {
    using R = proto::system_info::DiagnosticsReport;
    switch(s) {
        case R::SUCCESS: return QCoreApplication::translate("Diagnostics", "Received");
        case R::DISABLED: return QCoreApplication::translate("Diagnostics", "Disabled in Host settings");
        case R::ACCESS_DENIED: return QCoreApplication::translate("Diagnostics", "Diagnostic permission denied");
        case R::UNAVAILABLE: return QCoreApplication::translate("Diagnostics", "Source unavailable or incomplete");
        case R::BUSY: return QCoreApplication::translate("Diagnostics", "Host diagnostic collector is busy");
        default: return QCoreApplication::translate("Diagnostics", "No data");
    }
}
QString diagnosticCheckName(const QString& key) {
    if (key == QStringLiteral("antivirus")) return QCoreApplication::translate("Diagnostics", "Antivirus");
    if (key == QStringLiteral("antivirus_license")) return QCoreApplication::translate("Diagnostics", "Antivirus license");
    if (key == QStringLiteral("system_disk")) return QCoreApplication::translate("Diagnostics", "Windows disk");
    if (key == QStringLiteral("shadow_copies")) return QCoreApplication::translate("Diagnostics", "Shadow copies");
    if (key == QStringLiteral("shadow_storage")) return QCoreApplication::translate("Diagnostics", "Shadow storage");
    return key;
}
QString diagnosticAdvice(const QString& provider, int id) {
    using A = common::diagnostics::Advice;
    switch (common::diagnostics::advice(provider.toStdString(), static_cast<uint32_t>(id))) {
        case A::UnexpectedShutdown: return QCoreApplication::translate("Diagnostics", "Unexpected shutdown was recorded. Compare nearby disk, hardware and power events; this event alone does not identify the cause.");
        case A::Storage: return QCoreApplication::translate("Diagnostics", "Review disk/controller events and storage health; verify a usable backup before repair operations.");
        case A::FileSystem: return QCoreApplication::translate("Diagnostics", "Review the affected volume and backup status before planning a file-system check. No repair has been started.");
        case A::ApplicationCrash: return QCoreApplication::translate("Diagnostics", "Compare repeated failures by application and faulting module; check the application version and its own logs.");
        case A::ApplicationHang: return QCoreApplication::translate("Diagnostics", "Compare the time with CPU, RAM, disk and network load. A hang event alone does not prove insufficient hardware.");
        case A::ServiceFailure: return QCoreApplication::translate("Diagnostics", "Identify the failed service and dependency errors around the same time before restarting it.");
        case A::Hardware: return QCoreApplication::translate("Diagnostics", "Inspect the hardware error details, recurrence and component named by Windows. The event ID alone is insufficient for a diagnosis.");
        case A::ThreatDetected: return QCoreApplication::translate("Diagnostics", "An antivirus detection was recorded. Check its action result and current antivirus state; this is not proof that a threat is still active.");
        case A::ThreatAction: return QCoreApplication::translate("Diagnostics", "Read the antivirus action and result. An action event may mean Allow or No action, not necessarily successful removal.");
        case A::ThreatActionFailed: return QCoreApplication::translate("Diagnostics", "The antivirus reported an action failure. Review the threat details and the antivirus console promptly.");
        default: return QCoreApplication::translate("Diagnostics", "No specific recommendation. Review the event text, recurrence and related events.");
    }
}
QJsonObject diagnosticPage(const proto::system_info::DiagnosticsReport& r) {
    QJsonObject page;
    page.insert(QStringLiteral("status"), r.status());
    page.insert(QStringLiteral("channel"), static_cast<int>(r.channel()));
    page.insert(QStringLiteral("collected_at_utc"), QString::number(r.collected_at()));
    page.insert(QStringLiteral("computer_name"), QString::fromStdString(r.computer_name()));
    page.insert(QStringLiteral("host_version"), QString::fromStdString(r.host_version()));
    page.insert(QStringLiteral("enabled_modules"), static_cast<int>(r.enabled_modules()));
    page.insert(QStringLiteral("days"), static_cast<int>(r.days()));
    page.insert(QStringLiteral("more"), r.more());
    page.insert(QStringLiteral("next_before_record"), QString::number(r.next_before_record()));
    page.insert(QStringLiteral("oldest_retained_record"), QString::number(r.oldest_record()));
    page.insert(QStringLiteral("newest_matching_record_in_page"), QString::number(r.newest_record()));
    page.insert(QStringLiteral("note"), QString::fromStdString(r.note()));
    QJsonArray checks, events;
    for (const auto& c : r.checks()) {
        QJsonObject o;
        o.insert(QStringLiteral("key"), QString::fromStdString(c.key()));
        o.insert(QStringLiteral("state"), c.state()); o.insert(QStringLiteral("detail"), QString::fromStdString(c.detail()));
        o.insert(QStringLiteral("value"), QString::number(c.value())); o.insert(QStringLiteral("total"), QString::number(c.total()));
        o.insert(QStringLiteral("maximum"), QString::number(c.maximum())); checks.append(o);
    }
    for (const auto& e : r.events()) {
        QJsonObject o;
        o.insert(QStringLiteral("record_id"), QString::number(e.record_id()));
        o.insert(QStringLiteral("event_id"), static_cast<int>(e.event_id()));
        o.insert(QStringLiteral("level"), static_cast<int>(e.level()));
        o.insert(QStringLiteral("time_utc"), QString::number(e.time_utc()));
        o.insert(QStringLiteral("provider"), QString::fromStdString(e.provider()));
        o.insert(QStringLiteral("message"), QString::fromStdString(e.message()));
        o.insert(QStringLiteral("xml"), QString::fromStdString(e.xml()));
        o.insert(QStringLiteral("truncated"), e.truncated()); events.append(o);
    }
    page.insert(QStringLiteral("checks"), checks); page.insert(QStringLiteral("events"), events);
    return page;
}
QJsonObject diagnosticMergeAttempt(const QJsonObject& previous, QJsonObject attempt) {
    const auto has_observations = [](const QJsonObject& result) {
        for (const auto& item : result.value(QStringLiteral("pages")).toArray()) {
            const auto page = item.toObject();
            if (page.value(QStringLiteral("status")).toInt() ==
                proto::system_info::DiagnosticsReport::SUCCESS) return true;
        }
        return false;
    };
    // An earlier denied/failed attempt is not a cached observation.
    const bool retain = !has_observations(attempt) && has_observations(previous);
    if (retain) attempt.insert(QStringLiteral("pages"), previous.value(QStringLiteral("pages")));
    attempt.insert(QStringLiteral("showing_previous_observations"), retain);
    return attempt;
}
int diagnosticSeverity(const QJsonObject& result) {
    int severity = 0;
    for (const auto& p : result.value(QStringLiteral("pages")).toArray()) {
        const auto page = p.toObject();
        for (const auto& c : page.value(QStringLiteral("checks")).toArray()) {
            const int s = c.toObject().value(QStringLiteral("state")).toInt();
            if (s >= 1 && s <= 3) severity = qMax(severity, s);
        }
        for (const auto& e : page.value(QStringLiteral("events")).toArray()) {
            const auto event = e.toObject();
            const int level = event.value(QStringLiteral("level")).toInt();
            // Historical errors flag review, never assert a currently active infection.
            if (level >= 1 && level <= 3) severity = qMax(severity, level == 1 ? 3 : 2);
            const auto advice = common::diagnostics::advice(event.value(QStringLiteral("provider")).toString().toStdString(),
                static_cast<uint32_t>(event.value(QStringLiteral("event_id")).toInt()));
            if (advice == common::diagnostics::Advice::ThreatDetected ||
                advice == common::diagnostics::Advice::ThreatActionFailed) severity = qMax(severity, 3);
        }
    }
    return severity;
}
QString diagnosticDetails(const QJsonObject& r) {
    QString text = QCoreApplication::translate("Diagnostics", "Last attempt (UTC): %1\n%2\n").arg(date(r.value(QStringLiteral("attempted_at_utc"))), r.value(QStringLiteral("result")).toString());
    if (r.value(QStringLiteral("permission_denied")).toBool()) {
        text += QCoreApplication::translate("Diagnostics", "In Host settings, open Users and edit the account used by this address-book entry. Enable Read administrative diagnostics and event logs, and System information. Enabling diagnostic sources alone does not grant account access.");
        text += QLatin1Char('\n');
    }
    for (const auto& p : r.value(QStringLiteral("pages")).toArray()) {
        const auto page = p.toObject();
        text += QStringLiteral("\n%1 \u2014 %2 \u2014 %3\n%4\n").arg(diagnosticChannel(page.value(QStringLiteral("channel")).toInt()),
            diagnosticStatus(page.value(QStringLiteral("status")).toInt()), date(page.value(QStringLiteral("collected_at_utc"))), page.value(QStringLiteral("note")).toString());
        for (const auto& value : page.value(QStringLiteral("checks")).toArray()) {
            const auto c = value.toObject(); const QString key = c.value(QStringLiteral("key")).toString();
            text += QStringLiteral("%1 [%2]: %3\n").arg(diagnosticCheckName(key), checkState(c.value(QStringLiteral("state")).toInt()), c.value(QStringLiteral("detail")).toString());
            if (key == QStringLiteral("system_disk") || key == QStringLiteral("shadow_storage"))
                text += QCoreApplication::translate("Diagnostics", "  Value / total / maximum: %1 / %2 / %3 GiB\n")
                    .arg(c.value(QStringLiteral("value")).toString().toDouble() / 1073741824.0, 0, 'f', 2)
                    .arg(c.value(QStringLiteral("total")).toString().toDouble() / 1073741824.0, 0, 'f', 2)
                    .arg(c.value(QStringLiteral("maximum")).toString().toDouble() / 1073741824.0, 0, 'f', 2);
            if (key == QStringLiteral("shadow_copies")) text += QCoreApplication::translate("Diagnostics", "  Latest copy (UTC): %1\n").arg(date(c.value(QStringLiteral("total"))));
        }
        if (page.value(QStringLiteral("more")).toBool()) text += QCoreApplication::translate("Diagnostics", "More matching events exist; this page is not the complete history.\n");
    }
    return text;
}
QString diagnosticHtml(const QJsonObject& report) {
    QString html = QStringLiteral("<!doctype html><html><head><meta charset=\"utf-8\"><title>Aspia diagnostics</title><style>body{font:15px sans-serif;max-width:1200px;margin:auto;padding:24px}pre{white-space:pre-wrap;overflow-wrap:anywhere}details{border-bottom:1px solid #bbb;padding:8px}h2{color:#174a6b}</style></head><body>");
    html += QStringLiteral("<h1>%1</h1><p>%2</p>").arg(QCoreApplication::translate("Diagnostics", "Aspia diagnostics").toHtmlEscaped(),
        QCoreApplication::translate("Diagnostics", "Read-only observations. Missing or old data are not a clean bill of health. All timestamps below are UTC.").toHtmlEscaped());
    for (const auto& v : report.value(QStringLiteral("computers")).toArray()) {
        const auto r = v.toObject();
        html += QStringLiteral("<h2>%1 \u2014 %2</h2><pre>%3</pre>").arg(r.value(QStringLiteral("name")).toString().toHtmlEscaped(),
            r.value(QStringLiteral("address")).toString().toHtmlEscaped(), diagnosticDetails(r).toHtmlEscaped());
        for (const auto& p : r.value(QStringLiteral("pages")).toArray()) for (const auto& e : p.toObject().value(QStringLiteral("events")).toArray()) {
            const auto event = e.toObject();
            html += QStringLiteral("<details><summary>%1 \u00b7 %2 \u00b7 %3 \u00b7 %4</summary><pre>%5</pre><p>%6</p></details>")
                .arg(date(event.value(QStringLiteral("time_utc"))), diagnosticChannel(p.toObject().value(QStringLiteral("channel")).toInt()).toHtmlEscaped(),
                     event.value(QStringLiteral("provider")).toString().toHtmlEscaped(), QString::number(event.value(QStringLiteral("event_id")).toInt()),
                     event.value(QStringLiteral("message")).toString().toHtmlEscaped(), diagnosticAdvice(event.value(QStringLiteral("provider")).toString(), event.value(QStringLiteral("event_id")).toInt()).toHtmlEscaped());
        }
    }
    return html + QStringLiteral("</body></html>");
}
}
