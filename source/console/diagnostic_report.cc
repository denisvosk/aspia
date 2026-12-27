// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#include "console/diagnostic_report.h"
#include "console/display_units.h"
#include "common/diagnostic_policy.h"
#include <QCoreApplication>
#include <QDateTime>
#include <QJsonArray>
#include <QMap>
#include <QSet>
#include <QRegularExpression>
#include <QStringList>
#include <QXmlStreamReader>
#include <QXmlStreamWriter>
#include <algorithm>

namespace console {
namespace {
QString stateName(int value) {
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
    if (key.startsWith(QStringLiteral("disk:"))) return QCoreApplication::translate("Diagnostics", "Disk %1").arg(key.mid(5));
    if (key == QStringLiteral("antivirus_events")) return QCoreApplication::translate("Diagnostics", "Antivirus events");
    if (key == QStringLiteral("cleanup")) return QCoreApplication::translate("Diagnostics", "Automatic cleanup");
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
        default: return QCoreApplication::translate("Diagnostics", "An explanation for this event is not available yet. The original Windows message is shown below.");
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
    QJsonArray denied_pages;
    for (const auto& item : attempt.value(QStringLiteral("pages")).toArray()) {
        auto page = item.toObject();
        if (page.value(QStringLiteral("status")).toInt() == proto::system_info::DiagnosticsReport::ACCESS_DENIED) {
            page.remove(QStringLiteral("checks")); page.remove(QStringLiteral("events"));
            denied_pages.append(page);
        }
    }
    if (!denied_pages.isEmpty() || attempt.value(QStringLiteral("permission_denied")).toBool()) {
        // Revocation is different from a temporary network failure. Do not leave
        // previously authorized observations visible after an explicit denial.
        attempt.insert(QStringLiteral("pages"), denied_pages);
        attempt.insert(QStringLiteral("permission_denied"), true);
        attempt.insert(QStringLiteral("showing_previous_observations"), false);
        return attempt;
    }
    const auto has_observations = [](const QJsonObject& result) {
        for (const auto& item : result.value(QStringLiteral("pages")).toArray()) {
            const auto page = item.toObject();
            if (page.value(QStringLiteral("status")).toInt() ==
                proto::system_info::DiagnosticsReport::SUCCESS ||
                !page.value(QStringLiteral("events")).toArray().isEmpty() ||
                !page.value(QStringLiteral("checks")).toArray().isEmpty()) return true;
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
    // Attention describes the latest health snapshot, not the event history.
    // Even a recorded antivirus detection does not establish an active threat.
    for (const auto& check : diagnosticChecks(result)) {
        const int state = check.value(QStringLiteral("state")).toInt();
        if (state >= proto::system_info::DiagnosticCheck::OK &&
            state <= proto::system_info::DiagnosticCheck::CRITICAL)
            severity = qMax(severity, state);
    }
    return severity;
}
QString diagnosticAttentionText(const QJsonObject& result) {
    QStringList warnings;
    for (const auto& check : diagnosticChecks(result)) {
        const int state = check.value(QStringLiteral("state")).toInt();
        if (state == proto::system_info::DiagnosticCheck::WARNING ||
            state == proto::system_info::DiagnosticCheck::CRITICAL)
            warnings.append(QStringLiteral("%1: %2").arg(
                diagnosticCheckName(check.value(QStringLiteral("key")).toString()),
                diagnosticCheckValue(check)));
    }
    if (warnings.isEmpty()) return {};
    if (result.value(QStringLiteral("showing_previous_observations")).toBool())
        warnings.prepend(QCoreApplication::translate("Diagnostics", "Previous observations; latest request failed"));
    warnings.append(QCoreApplication::translate("Diagnostics", "Details in Diagnostics"));
    return warnings.join(QLatin1Char('\n'));
}
namespace {
QMap<QString, QString> eventData(const QString& xml) {
    QMap<QString, QString> data;
    QXmlStreamReader reader(xml);
    int unnamed = 0;
    // Inputs are already bounded by transport, and no DTD/entity resolution is enabled.
    while (!reader.atEnd()) {
        reader.readNext();
        if (reader.isDTD()) return {};
        if (reader.isStartElement() && reader.name() == QLatin1String("Data")) {
            QString name = reader.attributes().value(QStringLiteral("Name")).toString();
            if (name.isEmpty()) name = QString::number(unnamed++);
            data.insert(name.toLower(), reader.readElementText().left(8192));
        }
    }
    return reader.hasError() ? QMap<QString, QString>() : data;
}
QString dataValue(const QMap<QString, QString>& data, const QStringList& names) {
    for (const auto& name : names) if (data.contains(name)) return data.value(name);
    return {};
}
QString formatBytes(const QJsonValue& value) {
    return displayBytes(value.toString().toULongLong());
}
QString htmlCell(const QString& value) { return QStringLiteral("<td>%1</td>").arg(value.toHtmlEscaped()); }
}
QString diagnosticCheckState(int state) { return stateName(state); }
QString diagnosticEventLevel(int level) {
    switch (level) {
        case 1: return QCoreApplication::translate("Diagnostics", "Critical");
        case 2: return QCoreApplication::translate("Diagnostics", "Error");
        case 3: return QCoreApplication::translate("Diagnostics", "Warning");
        case 4: return QCoreApplication::translate("Diagnostics", "Information");
        default: return QCoreApplication::translate("Diagnostics", "Other");
    }
}
QString diagnosticCheckValue(const QJsonObject& c) {
    if (c.isEmpty()) return QCoreApplication::translate("Diagnostics", "No data");
    const QString key = c.value(QStringLiteral("key")).toString();
    const auto total = c.value(QStringLiteral("total")).toString().toDouble();
    const auto value = c.value(QStringLiteral("value")).toString().toDouble();
    const int state = c.value(QStringLiteral("state")).toInt();
    if (key == QStringLiteral("system_disk") || key.startsWith(QStringLiteral("disk:"))) {
        if (total <= 0) return diagnosticCheckState(c.value(QStringLiteral("state")).toInt());
        return QStringLiteral("%1 (%2%)")
            .arg(formatBytes(c.value(QStringLiteral("value")))).arg(100.0 * value / total, 0, 'f', 1);
    }
    if ((key == QStringLiteral("shadow_storage") || key == QStringLiteral("shadow_copies")) &&
        (state == proto::system_info::DiagnosticCheck::UNKNOWN || state == proto::system_info::DiagnosticCheck::DISABLED))
        return diagnosticCheckState(state);
    if (key == QStringLiteral("shadow_storage"))
        return QCoreApplication::translate("Diagnostics", "%1 used / %2 limit")
            .arg(formatBytes(c.value(QStringLiteral("value"))), formatBytes(c.value(QStringLiteral("maximum"))));
    if (key == QStringLiteral("shadow_copies"))
        return QCoreApplication::translate("Diagnostics", "%1 copies").arg(c.value(QStringLiteral("value")).toString());
    return diagnosticCheckState(c.value(QStringLiteral("state")).toInt());
}
QString diagnosticCheckDetail(const QJsonObject& c) {
    const QString key = c.value(QStringLiteral("key")).toString();
    if (key == QStringLiteral("cleanup")) {
        QMap<QString, QString> values;
        for (const auto& part : c.value(QStringLiteral("detail")).toString().split(QLatin1Char(';')))
            values.insert(part.section(QLatin1Char('='), 0, 0), part.section(QLatin1Char('='), 1));
        const int outcome = values.value(QStringLiteral("outcome")).toInt();
        if (values.value(QStringLiteral("enabled")) != QStringLiteral("1"))
            return QCoreApplication::translate("Diagnostics", "Automatic cleanup is disabled in Host settings.");
        if (!outcome) return QCoreApplication::translate("Diagnostics", "Automatic cleanup is enabled; no completed attempt has been recorded yet.");
        if (outcome == 1) return QCoreApplication::translate("Diagnostics", "Cleanup is running. Its final result is not available yet.");
        if (outcome == 4) return QCoreApplication::translate("Diagnostics", "The last cleanup did not complete. Windows error: %1. The number of deleted files is not known.").arg(values.value(QStringLiteral("error")));
        return QCoreApplication::translate("Diagnostics", "Finished (UTC): %1. Deleted files: %2; logical file size: %3. Skipped by policy or unavailable: %4. %5")
            .arg(date(c.value(QStringLiteral("total"))), values.value(QStringLiteral("deleted")), formatBytes(c.value(QStringLiteral("value"))),
                 values.value(QStringLiteral("skipped")), outcome == 3 ? QCoreApplication::translate("Diagnostics", "The scan reached a limit; remaining files were left unchanged.") : QString());
    }
    if (key == QStringLiteral("system_disk") || key.startsWith(QStringLiteral("disk:"))) {
        if (c.value(QStringLiteral("total")).toString().toULongLong() == 0)
            return QCoreApplication::translate("Diagnostics", "Volume capacity and free space could not be read.");
        return QCoreApplication::translate("Diagnostics", "Free: %1; total: %2. Physical free space on the volume.")
            .arg(formatBytes(c.value(QStringLiteral("value"))), formatBytes(c.value(QStringLiteral("total"))));
    }
    if (key == QStringLiteral("antivirus_license"))
        return QCoreApplication::translate("Diagnostics", "Windows Security Center does not provide license expiry. Unknown does not mean expired.");
    if (key == QStringLiteral("antivirus_events"))
        return QCoreApplication::translate("Diagnostics", "A dedicated supported antivirus event channel is unavailable. Antivirus events may also be in Application.");
    if (key == QStringLiteral("shadow_copies"))
        return QCoreApplication::translate("Diagnostics", "Existing copies: %1. Latest copy (UTC): %2. This does not verify a backup schedule.")
            .arg(c.value(QStringLiteral("value")).toString(), date(c.value(QStringLiteral("total"))));
    if (key == QStringLiteral("shadow_storage"))
        return QCoreApplication::translate("Diagnostics", "Used: %1; allocated: %2; limit: %3. Shared shadow-copy storage, not the size of one copy.")
            .arg(formatBytes(c.value(QStringLiteral("value"))), formatBytes(c.value(QStringLiteral("total"))), formatBytes(c.value(QStringLiteral("maximum"))));
    const QString raw = c.value(QStringLiteral("detail")).toString();
    if (key == QStringLiteral("antivirus")) {
        if (raw.startsWith(QStringLiteral("Aggregate Windows Security Center")))
            return QCoreApplication::translate("Diagnostics", "Aggregate Windows Security Center state. Detailed product information is unavailable on this computer.");
        if (raw == QStringLiteral("No antivirus registered with Windows Security Center"))
            return QCoreApplication::translate("Diagnostics", "Windows Security Center has no registered antivirus product.");
        QString text = raw;
        text.replace(QStringLiteral(": on"), QCoreApplication::translate("Diagnostics", ": enabled"));
        text.replace(QStringLiteral(": inactive"), QCoreApplication::translate("Diagnostics", ": inactive"));
        text.replace(QStringLiteral(": unknown"), QCoreApplication::translate("Diagnostics", ": unknown"));
        text.replace(QStringLiteral(", signature status unknown"), QCoreApplication::translate("Diagnostics", ", signature status unknown"));
        text.replace(QStringLiteral(", outdated"), QCoreApplication::translate("Diagnostics", ", signatures outdated"));
        text.replace(QStringLiteral(", current"), QCoreApplication::translate("Diagnostics", ", signatures current"));
        return text;
    }
    return raw;
}
QString diagnosticNote(const QString& note) {
    if (note.startsWith(QStringLiteral("Only retained matching Windows events")))
        return QCoreApplication::translate("Diagnostics", "Only retained matching Windows events are available. No recorded events does not prove that no faults occurred.");
    if (note.startsWith(QStringLiteral("Event query time budget reached")))
        return QCoreApplication::translate("Diagnostics", "The event query reached its time limit. Received events are shown; older records can be requested separately.");
    if (note.startsWith(QStringLiteral("Partial event query, Windows error ")))
        return QCoreApplication::translate("Diagnostics", "Event collection is incomplete; Windows error %1.").arg(note.section(QLatin1Char(' '), -1));
    if (note.startsWith(QStringLiteral("Channel unavailable or access denied, Windows error ")))
        return QCoreApplication::translate("Diagnostics", "Event channel unavailable or access denied; Windows error %1.").arg(note.section(QLatin1Char(' '), -1));
    if (note == QStringLiteral("Diagnostic helper failed or timed out"))
        return QCoreApplication::translate("Diagnostics", "The diagnostic helper failed or reached its time limit.");
    if (note == QStringLiteral("Current Router administrator authorization required"))
        return QCoreApplication::translate("Diagnostics", "The Router did not confirm current administrator access for this request.");
    if (note == QStringLiteral("Event metadata cannot be rendered"))
        return QCoreApplication::translate("Diagnostics", "Windows could not read the event metadata. Already received events are retained.");
    if (note == QStringLiteral("Unexpected event field types"))
        return QCoreApplication::translate("Diagnostics", "Windows returned an unexpected event structure. Already received events are retained.");
    return note;
}
QVector<QJsonObject> diagnosticChecks(const QJsonObject& result) {
    QVector<QJsonObject> checks;
    for (const auto& p : result.value(QStringLiteral("pages")).toArray()) {
        const auto page = p.toObject();
        if (page.value(QStringLiteral("channel")).toInt() != 0) continue;
        for (const auto& c : page.value(QStringLiteral("checks")).toArray()) checks.append(c.toObject());
    }
    return checks;
}
QJsonObject diagnosticCheck(const QJsonObject& result, const QString& key) {
    for (const auto& c : diagnosticChecks(result)) if (c.value(QStringLiteral("key")).toString() == key) return c;
    return {};
}
QVector<QJsonObject> diagnosticEvents(const QJsonObject& result) {
    QVector<QJsonObject> events;
    QSet<QString> seen;
    for (const auto& p : result.value(QStringLiteral("pages")).toArray()) {
        const auto page = p.toObject();
        for (const auto& value : page.value(QStringLiteral("events")).toArray()) {
            auto event = value.toObject();
            event.insert(QStringLiteral("channel"), page.value(QStringLiteral("channel")));
            const QString identity = QStringLiteral("%1:%2:%3:%4").arg(page.value(QStringLiteral("channel")).toInt())
                .arg(event.value(QStringLiteral("record_id")).toString(), event.value(QStringLiteral("time_utc")).toString(), event.value(QStringLiteral("provider")).toString());
            if (seen.contains(identity)) continue;
            seen.insert(identity); events.append(event);
        }
    }
    std::stable_sort(events.begin(), events.end(), [](const QJsonObject& a, const QJsonObject& b) {
        return a.value(QStringLiteral("time_utc")).toString().toLongLong() > b.value(QStringLiteral("time_utc")).toString().toLongLong();
    });
    return events;
}
QString diagnosticEventGroupKey(const QJsonObject& event) {
    const auto provider = event.value(QStringLiteral("provider")).toString().toLower();
    const int id = event.value(QStringLiteral("event_id")).toInt();
    const auto data = eventData(event.value(QStringLiteral("xml")).toString());
    QString distinguishing;
    if (provider == QStringLiteral("schannel") && (id == 36887 || id == 36888))
        distinguishing = data.value(QStringLiteral("alertdesc"));
    else if (provider == QStringLiteral("application error") && id == 1000) {
        const auto application = dataValue(data, {QStringLiteral("appname"), QStringLiteral("0")});
        const auto module = dataValue(data, {QStringLiteral("modulename"), QStringLiteral("3")});
        const auto exception = dataValue(data, {QStringLiteral("exceptioncode"), QStringLiteral("6")});
        if (!application.isEmpty()) distinguishing = application + QLatin1Char('|') + module + QLatin1Char('|') + exception;
    } else if (provider == QStringLiteral("restartmanager") && id == 10010)
        distinguishing = dataValue(data, {QStringLiteral("appname"), QStringLiteral("applicationname")});
    // Conservative fallback: do not collapse different failures merely because their event IDs match.
    if (distinguishing.isEmpty()) distinguishing = event.value(QStringLiteral("message")).toString().simplified();
    if (distinguishing.isEmpty()) distinguishing = event.value(QStringLiteral("xml")).toString();
    return QStringLiteral("%1|%2|%3|%4").arg(event.value(QStringLiteral("channel")).toInt()).arg(provider).arg(id).arg(distinguishing);
}
QString diagnosticEventTitle(const QJsonObject& event) {
    const auto provider = event.value(QStringLiteral("provider")).toString();
    const int id = event.value(QStringLiteral("event_id")).toInt();
    const auto data = eventData(event.value(QStringLiteral("xml")).toString());
    if (provider.compare(QStringLiteral("Schannel"), Qt::CaseInsensitive) == 0 && (id == 36887 || id == 36888)) {
        const QString alert = data.value(QStringLiteral("alertdesc"));
        if (alert == QStringLiteral("70")) return QCoreApplication::translate("Diagnostics", "TLS protocol version rejected (70)");
        if (!alert.isEmpty()) return QCoreApplication::translate("Diagnostics", "TLS connection alert %1").arg(alert);
    }
    if (provider.compare(QStringLiteral("RestartManager"), Qt::CaseInsensitive) == 0 && id == 10010)
        return QCoreApplication::translate("Diagnostics", "Application restart was not completed");
    const QString message = event.value(QStringLiteral("message")).toString().simplified();
    return message.isEmpty() ? QCoreApplication::translate("Diagnostics", "Windows event %1").arg(id) : message.left(180);
}
QString diagnosticAdvice(const QJsonObject& event) {
    const QString provider = event.value(QStringLiteral("provider")).toString();
    const int id = event.value(QStringLiteral("event_id")).toInt();
    if (provider.compare(QStringLiteral("Schannel"), Qt::CaseInsensitive) == 0 && id == 36887 &&
        eventData(event.value(QStringLiteral("xml")).toString()).value(QStringLiteral("alertdesc")) == QStringLiteral("70"))
        return QCoreApplication::translate("Diagnostics", "The remote side rejected the TLS protocol version (protocol_version, 70). Compare this time with a failed connection and check that application's supported TLS versions. This event alone does not identify the application or server and is not a certificate-name error.");
    if (provider.compare(QStringLiteral("RestartManager"), Qt::CaseInsensitive) == 0 && id == 10010)
        return QCoreApplication::translate("Diagnostics", "Windows Restart Manager did not restart an application. If the message mentions different security identifiers, the application and installer were in different security contexts. This can occur during an update; verify the installed version and that the application or service is running. This event alone does not prove that installation failed.");
    return diagnosticAdvice(provider, id);
}
QString diagnosticAdviceSource(const QJsonObject& event) {
    const auto provider = event.value(QStringLiteral("provider")).toString();
    const int id = event.value(QStringLiteral("event_id")).toInt();
    if (provider.compare(QStringLiteral("Schannel"), Qt::CaseInsensitive) == 0 && id == 36887)
        return QStringLiteral("https://www.iana.org/assignments/tls-parameters/tls-parameters.xhtml#tls-parameters-6");
    if (provider.compare(QStringLiteral("RestartManager"), Qt::CaseInsensitive) == 0 && id == 10010)
        return QStringLiteral("https://learn.microsoft.com/en-us/windows/win32/api/restartmanager/nf-restartmanager-rmrestart");
    return {};
}
QString diagnosticPrettyXml(const QString& xml) {
    if (xml.isEmpty()) return {};
    QXmlStreamReader reader(xml);
    QString formatted;
    QXmlStreamWriter writer(&formatted); writer.setAutoFormatting(true); writer.setAutoFormattingIndent(2);
    while (!reader.atEnd()) {
        reader.readNext();
        if (reader.isDTD()) return xml; // Never process declarations from remote event text.
        writer.writeCurrentToken(reader);
    }
    return reader.hasError() ? xml : formatted;
}
int diagnosticGroupCount(const QJsonObject& result) {
    QSet<QString> groups;
    for (const auto& event : diagnosticEvents(result)) groups.insert(diagnosticEventGroupKey(event));
    return groups.size();
}
bool diagnosticIncomplete(const QJsonObject& result) {
    if (result.isEmpty() || result.value(QStringLiteral("showing_previous_observations")).toBool()) return true;
    QMap<int, QJsonObject> last_pages;
    for (const auto& p : result.value(QStringLiteral("pages")).toArray()) {
        const auto page = p.toObject();
        if (page.value(QStringLiteral("status")).toInt() != proto::system_info::DiagnosticsReport::SUCCESS) return true;
        last_pages[page.value(QStringLiteral("channel")).toInt()] = page;
    }
    for (const auto& page : last_pages) if (page.value(QStringLiteral("more")).toBool()) return true;
    return last_pages.isEmpty();
}
qint64 diagnosticCollectedAt(const QJsonObject& result) {
    qint64 stamp = 0;
    for (const auto& p : result.value(QStringLiteral("pages")).toArray()) {
        const auto value = p.toObject().value(QStringLiteral("collected_at_utc")).toString().toLongLong();
        if (value > stamp) stamp = value;
    }
    return stamp;
}
QString diagnosticDetails(const QJsonObject& r) {
    QString text = QCoreApplication::translate("Diagnostics", "Last attempt (UTC): %1\n%2\n").arg(date(r.value(QStringLiteral("attempted_at_utc"))), r.value(QStringLiteral("result")).toString());
    if (r.value(QStringLiteral("permission_denied")).toBool()) {
        text += QCoreApplication::translate("Diagnostics", "Administrative diagnostics require a confirmed Router administrator. Check the Router account in the address book and update Host and Router. A Host administrator password alone does not grant access.");
        text += QLatin1Char('\n');
    }
    for (const auto& c : diagnosticChecks(r))
        text += QStringLiteral("\n%1: %2\n%3\n").arg(diagnosticCheckName(c.value(QStringLiteral("key")).toString()), diagnosticCheckValue(c), diagnosticCheckDetail(c));
    for (const auto& p : r.value(QStringLiteral("pages")).toArray()) {
        const auto page = p.toObject();
        text += QStringLiteral("\n%1 \u2014 %2 \u2014 %3\n%4\n").arg(diagnosticChannel(page.value(QStringLiteral("channel")).toInt()),
            diagnosticStatus(page.value(QStringLiteral("status")).toInt()), date(page.value(QStringLiteral("collected_at_utc"))), diagnosticNote(page.value(QStringLiteral("note")).toString()));
        if (page.value(QStringLiteral("more")).toBool()) text += QCoreApplication::translate("Diagnostics", "More matching events exist; this page is not the complete history.\n");
    }
    return text;
}
QString diagnosticHtml(const QJsonObject& report) {
    QString html = QStringLiteral("<!doctype html><html><head><meta charset=\"utf-8\"><title>Aspia diagnostics</title><style>body{font:15px sans-serif;max-width:1200px;margin:auto;padding:24px;color:#202b36}pre{white-space:pre-wrap;overflow-wrap:anywhere}details{border-bottom:1px solid #ddd;padding:8px}h2{color:#174a6b}table{border-collapse:collapse;width:100%;margin:12px 0}td,th{padding:8px;border:1px solid #dce3e8;text-align:left}th{background:#eff4f7}.muted{color:#596976}</style></head><body>");
    html += QStringLiteral("<h1>%1</h1><p>%2</p>").arg(QCoreApplication::translate("Diagnostics", "Aspia diagnostics").toHtmlEscaped(),
        QCoreApplication::translate("Diagnostics", "Read-only observations. Missing or old data are not a clean bill of health. All timestamps below are UTC.").toHtmlEscaped());
    for (const auto& value : report.value(QStringLiteral("computers")).toArray()) {
        const auto r = value.toObject();
        html += QStringLiteral("<h2>%1 \u2014 %2</h2><p>%3</p><table><tr><th>%4</th><th>%5</th><th>%6</th></tr>")
            .arg(r.value(QStringLiteral("name")).toString().toHtmlEscaped(), r.value(QStringLiteral("address")).toString().toHtmlEscaped(),
                 r.value(QStringLiteral("result")).toString().toHtmlEscaped(), QCoreApplication::translate("Diagnostics", "Check").toHtmlEscaped(),
                 QCoreApplication::translate("Diagnostics", "State / value").toHtmlEscaped(), QCoreApplication::translate("Diagnostics", "Details").toHtmlEscaped());
        for (const auto& c : diagnosticChecks(r))
            html += QStringLiteral("<tr>") + htmlCell(diagnosticCheckName(c.value(QStringLiteral("key")).toString())) + htmlCell(diagnosticCheckValue(c)) + htmlCell(diagnosticCheckDetail(c)) + QStringLiteral("</tr>");
        html += QStringLiteral("</table><details><summary>%1</summary><pre>%2</pre></details>")
            .arg(QCoreApplication::translate("Diagnostics", "Collection details and source coverage").toHtmlEscaped(), diagnosticDetails(r).toHtmlEscaped());
        QMap<QString, QVector<QJsonObject>> groups;
        for (const auto& event : diagnosticEvents(r)) groups[diagnosticEventGroupKey(event)].append(event);
        html += QStringLiteral("<h3>%1</h3>").arg(QCoreApplication::translate("Diagnostics", "Event groups: %1; received events: %2").arg(groups.size()).arg(diagnosticEvents(r).size()).toHtmlEscaped());
        for (const auto& group : groups) {
            const auto& first = group.front();
            html += QStringLiteral("<details><summary>%1 \u00b7 %2 \u00b7 %3 \u00b7 %4</summary><p>%5</p>")
                .arg(diagnosticEventTitle(first).toHtmlEscaped(), first.value(QStringLiteral("provider")).toString().toHtmlEscaped(),
                     QString::number(first.value(QStringLiteral("event_id")).toInt()), QCoreApplication::translate("Diagnostics", "%1 occurrences").arg(group.size()).toHtmlEscaped(), diagnosticAdvice(first).toHtmlEscaped());
            const auto source = diagnosticAdviceSource(first);
            if (!source.isEmpty()) html += QStringLiteral("<p><a href=\"%1\">%2</a></p>").arg(source.toHtmlEscaped(), QCoreApplication::translate("Diagnostics", "Explanation source").toHtmlEscaped());
            for (const auto& event : group) {
                html += QStringLiteral("<details><summary>%1 \u00b7 %2</summary><pre>%3</pre><details><summary>XML</summary><pre>%4</pre></details></details>")
                    .arg(date(event.value(QStringLiteral("time_utc"))), diagnosticEventLevel(event.value(QStringLiteral("level")).toInt()).toHtmlEscaped(),
                         event.value(QStringLiteral("message")).toString().toHtmlEscaped(), diagnosticPrettyXml(event.value(QStringLiteral("xml")).toString()).toHtmlEscaped());
            }
            html += QStringLiteral("</details>");
        }
    }
    return html + QStringLiteral("</body></html>");
}
}
