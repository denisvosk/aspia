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
#include <cmath>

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
    if (key == QStringLiteral("kes_update")) return QCoreApplication::translate("Diagnostics", "KES modules");
    if (key == QStringLiteral("kes_restart")) return QCoreApplication::translate("Diagnostics", "KES restart");
    if (key == QStringLiteral("system_uptime")) return QCoreApplication::translate("Diagnostics", "Windows uptime");
    if (key == QStringLiteral("antivirus")) return QCoreApplication::translate("Diagnostics", "Antivirus");
    if (key == QStringLiteral("antivirus_signatures")) return QCoreApplication::translate("Diagnostics", "Antivirus signatures");
    if (key == QStringLiteral("windows_update_restart")) return QStringLiteral("Windows Update");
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
    if (r.has_inventory() && r.inventory().collected_at() > 0) {
        const auto& source = r.inventory();
        QJsonObject inventory;
        inventory.insert(QStringLiteral("collected_at_utc"), QString::number(source.collected_at()));
        inventory.insert(QStringLiteral("cpu_model"), QString::fromStdString(source.cpu_model()));
        inventory.insert(QStringLiteral("cpu_cores"), static_cast<qint64>(source.cpu_cores()));
        inventory.insert(QStringLiteral("cpu_threads"), static_cast<qint64>(source.cpu_threads()));
        inventory.insert(QStringLiteral("ram_bytes"), QString::number(source.ram_bytes()));
        inventory.insert(QStringLiteral("ram_source"), QString::fromStdString(source.ram_source()));
        inventory.insert(QStringLiteral("os_name"), QString::fromStdString(source.os_name()));
        inventory.insert(QStringLiteral("os_version"), QString::fromStdString(source.os_version()));
        inventory.insert(QStringLiteral("os_arch"), QString::fromStdString(source.os_arch()));
        inventory.insert(QStringLiteral("collection_note"), QString::fromStdString(source.collection_note()));
        QJsonArray volumes, disks;
        for (const auto& source_volume : source.volumes()) {
            QJsonObject volume;
            volume.insert(QStringLiteral("path"), QString::fromStdString(source_volume.path()));
            volume.insert(QStringLiteral("file_system"), QString::fromStdString(source_volume.file_system()));
            volume.insert(QStringLiteral("volume_label"), QString::fromStdString(source_volume.volume_label()));
            volume.insert(QStringLiteral("volume_label_known"), source_volume.volume_label_known());
            volume.insert(QStringLiteral("disk_mapping_complete"), source_volume.disk_mapping_complete());
            volume.insert(QStringLiteral("system_volume"), source_volume.system_volume());
            volume.insert(QStringLiteral("total_bytes"), QString::number(source_volume.total_bytes()));
            volume.insert(QStringLiteral("free_bytes"), QString::number(source_volume.free_bytes()));
            QJsonArray numbers;
            for (const auto number : source_volume.disk_numbers()) numbers.append(static_cast<qint64>(number));
            volume.insert(QStringLiteral("disk_numbers"), numbers); volumes.append(volume);
        }
        for (const auto& source_disk : source.disks()) {
            QJsonObject disk;
            disk.insert(QStringLiteral("device_number"), static_cast<qint64>(source_disk.device_number()));
            disk.insert(QStringLiteral("model"), QString::fromStdString(source_disk.model()));
            disk.insert(QStringLiteral("media"), source_disk.media());
            disk.insert(QStringLiteral("media_evidence"), QString::fromStdString(source_disk.media_evidence()));
            disk.insert(QStringLiteral("bus_type"), static_cast<qint64>(source_disk.bus_type()));
            disks.append(disk);
        }
        inventory.insert(QStringLiteral("volumes"), volumes); inventory.insert(QStringLiteral("disks"), disks);
        page.insert(QStringLiteral("inventory"), inventory);
    }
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
QJsonObject diagnosticInventory(const QJsonObject& result) {
    if (result.value(QStringLiteral("permission_denied")).toBool()) return {};
    QJsonObject inventory; qint64 collected = 0;
    for (const auto& item : result.value(QStringLiteral("pages")).toArray()) {
        const auto page = item.toObject();
        if (page.value(QStringLiteral("status")).toInt() == proto::system_info::DiagnosticsReport::ACCESS_DENIED)
            return {};
        if (page.value(QStringLiteral("channel")).toInt() != 0) continue;
        const auto candidate = page.value(QStringLiteral("inventory")).toObject();
        const qint64 stamp = candidate.value(QStringLiteral("collected_at_utc")).toString().toLongLong();
        if (stamp > collected) { inventory = candidate; collected = stamp; }
    }
    return inventory;
}
QString diagnosticInventoryValue(const QJsonObject& inventory, const QString& key) {
    const auto unknown = []() { return QCoreApplication::translate("Diagnostics", "No data"); };
    if (key == QStringLiteral("cpu_cores") || key == QStringLiteral("cpu_threads")) {
        const auto count = inventory.value(key).toDouble();
        return count > 0 && count <= 4294967295. && count == std::floor(count) ?
            QString::number(static_cast<quint64>(count)) : unknown();
    }
    if (key == QStringLiteral("ram_bytes")) {
        const auto bytes = inventory.value(key).toString().toULongLong();
        if (!bytes) return unknown();
        const auto text = displayBytes(bytes);
        return inventory.value(QStringLiteral("ram_source")).toString() == QStringLiteral("usable_physical_memory") ?
            QCoreApplication::translate("Diagnostics", "%1 usable").arg(text) : text;
    }
    const auto value = inventory.value(key).toString();
    if (key == QStringLiteral("os_arch")) {
        if (value.compare(QStringLiteral("AMD64"), Qt::CaseInsensitive) == 0) return QStringLiteral("x64");
        if (value.compare(QStringLiteral("X86"), Qt::CaseInsensitive) == 0) return QStringLiteral("x86");
    }
    return value.isEmpty() ? unknown() : value;
}
QJsonObject diagnosticVolume(const QJsonObject& inventory, const QString& check_key) {
    auto normal = [](QString path) {
        path.replace(QLatin1Char('/'), QLatin1Char('\\'));
        while (path.endsWith(QLatin1Char('\\'))) path.chop(1);
        return path.toCaseFolded();
    };
    const bool system = check_key == QStringLiteral("system_disk");
    if (!system && !check_key.startsWith(QStringLiteral("disk:"))) return {};
    const auto path = normal(check_key.mid(5));
    QJsonObject result; int matches = 0;
    for (const auto& item : inventory.value(QStringLiteral("volumes")).toArray()) {
        const auto volume = item.toObject();
        if (system ? volume.value(QStringLiteral("system_volume")).toBool() :
            normal(volume.value(QStringLiteral("path")).toString()) == path) {
            result = volume; ++matches;
        }
    }
    return matches == 1 ? result : QJsonObject();
}
QString diagnosticVolumeLabel(const QJsonObject& volume) {
    if (!volume.value(QStringLiteral("volume_label_known")).toBool())
        return QCoreApplication::translate("Diagnostics", "Unknown");
    const auto label = volume.value(QStringLiteral("volume_label")).toString();
    return label.isEmpty() ? QCoreApplication::translate("Diagnostics", "No label") : label;
}
QString diagnosticVolumeMedia(const QJsonObject& inventory, const QJsonObject& volume) {
    const auto unknown = []() { return QCoreApplication::translate("Diagnostics", "Unknown"); };
    if (!volume.value(QStringLiteral("disk_mapping_complete")).toBool()) return unknown();
    QSet<quint32> numbers;
    for (const auto& item : volume.value(QStringLiteral("disk_numbers")).toArray()) {
        const double value = item.toDouble(-1);
        if (value < 0 || value > 4294967295. || value != std::floor(value)) return unknown();
        numbers.insert(static_cast<quint32>(value));
    }
    if (numbers.size() > 1) return QCoreApplication::translate("Diagnostics", "Multiple disks");
    if (numbers.size() != 1) return unknown();
    QJsonObject match; int count = 0;
    for (const auto& item : inventory.value(QStringLiteral("disks")).toArray()) {
        const auto disk = item.toObject();
        if (disk.value(QStringLiteral("device_number")).toDouble(-1) == *numbers.cbegin()) {
            match = disk; ++count;
        }
    }
    if (count != 1) return unknown();
    const int media = match.value(QStringLiteral("media")).toInt();
    // Only the collector's storage-driver evidence is accepted, never a model-name guess.
    if (match.value(QStringLiteral("media_evidence")).toString().isEmpty()) return unknown();
    if (media == proto::InventoryDisk::SSD) return QStringLiteral("SSD");
    if (media == proto::InventoryDisk::HDD) return QStringLiteral("HDD");
    return unknown();
}
QJsonObject diagnosticMergeAttempt(const QJsonObject& previous, QJsonObject attempt) {
    QJsonArray denied_pages;
    for (const auto& item : attempt.value(QStringLiteral("pages")).toArray()) {
        auto page = item.toObject();
        if (page.value(QStringLiteral("status")).toInt() == proto::system_info::DiagnosticsReport::ACCESS_DENIED) {
            page.remove(QStringLiteral("checks")); page.remove(QStringLiteral("events"));
            page.remove(QStringLiteral("inventory"));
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
                !page.value(QStringLiteral("checks")).toArray().isEmpty() ||
                !page.value(QStringLiteral("inventory")).toObject().isEmpty()) return true;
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
QString diagnosticKesSummary(const QJsonObject& modules, const QJsonObject& restart) {
    if (diagnosticKesReview(restart)) {
        if (diagnosticKesReview(modules)) return QCoreApplication::translate("Diagnostics", "Two notices");
        return QCoreApplication::translate("Diagnostics", "Restart?");
    }
    const auto code = modules.value(QStringLiteral("detail")).toString().section(QLatin1Char(';'), 0, 0);
    if (code == QStringLiteral("approval")) return QCoreApplication::translate("Diagnostics", "Approve?");
    if (code == QStringLiteral("installed")) return QCoreApplication::translate("Diagnostics", "Install logged");
    if (code == QStringLiteral("available")) return QCoreApplication::translate("Diagnostics", "Available");
    if (code == QStringLiteral("failed")) return QCoreApplication::translate("Diagnostics", "Error");
    if (code == QStringLiteral("declined")) return QCoreApplication::translate("Diagnostics", "Declined");
    if (code == QStringLiteral("unavailable")) return QCoreApplication::translate("Diagnostics", "No log");
    if (code == QStringLiteral("disabled")) return QCoreApplication::translate("Diagnostics", "Disabled");
    return QCoreApplication::translate("Diagnostics", "No data");
}
bool diagnosticKesReview(const QJsonObject& c) {
    const auto key = c.value(QStringLiteral("key")).toString();
    if (key != QStringLiteral("kes_update") && key != QStringLiteral("kes_restart")) return false;
    const auto code = c.value(QStringLiteral("detail")).toString().section(QLatin1Char(';'), 0, 0);
    return c.value(QStringLiteral("value")).toString().toLongLong() > 0 &&
        (code == QStringLiteral("approval") || code == QStringLiteral("restart") || code == QStringLiteral("declined") ||
         code == QStringLiteral("failed") || code == QStringLiteral("available"));
}
DiagnosticAction diagnosticAction(const QJsonObject& result) {
    using Check = proto::system_info::DiagnosticCheck;
    const auto av = diagnosticCheck(result, QStringLiteral("antivirus"));
    const auto signatures = diagnosticCheck(result, QStringLiteral("antivirus_signatures"));
    const auto update = diagnosticCheck(result, QStringLiteral("windows_update_restart"));
    const int protection = av.value(QStringLiteral("state")).toInt();
    const int bases = signatures.value(QStringLiteral("state")).toInt();
    const int restart = update.value(QStringLiteral("state")).toInt();
    const bool outdated = bases == Check::WARNING;
    const bool inspect = protection == Check::CRITICAL || (protection == Check::WARNING && !outdated);
    const bool reboot = restart == Check::WARNING;
    QStringList tips;
    tips << diagnosticCheckName(QStringLiteral("antivirus")) + QStringLiteral(": ") + diagnosticCheckValue(av)
         << diagnosticCheckName(QStringLiteral("antivirus_signatures")) + QStringLiteral(": ") + diagnosticCheckValue(signatures)
         << QStringLiteral("Windows Update: ") + diagnosticCheckValue(update);
    const auto kes = diagnosticCheck(result, QStringLiteral("kes_update"));
    const auto kes_restart = diagnosticCheck(result, QStringLiteral("kes_restart"));
    const auto uptime = diagnosticCheck(result, QStringLiteral("system_uptime"));
    for (const auto& c : {kes, kes_restart, uptime}) {
        if (c.isEmpty()) continue;
        tips << diagnosticCheckName(c.value(QStringLiteral("key")).toString()) + QStringLiteral(": ") +
                diagnosticCheckValue(c) + QStringLiteral(" · ") + diagnosticCheckDetail(c);
    }
    if (result.value(QStringLiteral("showing_previous_observations")).toBool()) {
        tips.prepend(QCoreApplication::translate("Diagnostics", "Previous observations; latest request failed"));
        return {QCoreApplication::translate("Diagnostics", "Previous data"), tips.join(QLatin1Char('\n')), 0};
    }
    // Never infer an expired license, old signatures or a pending restart from event text.
    DiagnosticAction action;
    action.detail = tips.join(QLatin1Char('\n'));
    if (inspect || outdated || reboot) {
        action.severity = protection == Check::CRITICAL ? Check::CRITICAL : Check::WARNING;
        if (inspect) action.text = reboot ? QCoreApplication::translate("Diagnostics", "AV + restart")
                                          : QCoreApplication::translate("Diagnostics", "Check protection");
        else if (outdated) action.text = reboot ? QCoreApplication::translate("Diagnostics", "Signatures + restart")
                                                : QCoreApplication::translate("Diagnostics", "Update signatures");
        else action.text = QCoreApplication::translate("Diagnostics", "Restart PC");
    } else if (protection == Check::OK || bases == Check::OK || restart == Check::OK) {
        action.text = QStringLiteral("\u2014");
        action.severity = Check::OK;
    } else {
        action.text = QCoreApplication::translate("Diagnostics", "No data");
    }
    // The operator may need to review a notice. This does not change the
    // confirmed protection state, Windows Update status or health severity.
    const bool approval = diagnosticKesReview(kes);
    const bool check_restart = diagnosticKesReview(kes_restart);
    if (approval || check_restart) {
        const auto prompt = check_restart && !approval ? QCoreApplication::translate("Diagnostics", "Check KES restart") :
            !check_restart && kes.value(QStringLiteral("detail")).toString().startsWith(QStringLiteral("approval"))
            ? QCoreApplication::translate("Diagnostics", "Check KES approval") : QCoreApplication::translate("Diagnostics", "Check KES");
        if (action.severity >= Check::WARNING) action.text += QStringLiteral(" + KES");
        else action.text = prompt;
        action.severity = qMax(action.severity, int(Check::WARNING));
    }
    return action;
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
    warnings.append(QCoreApplication::translate("Diagnostics", "Details in Computer diagnostics"));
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
    using Check = proto::system_info::DiagnosticCheck;
    if (key == QStringLiteral("system_uptime")) {
        const auto secs = c.value(QStringLiteral("value")).toString().toULongLong();
        return QCoreApplication::translate("Diagnostics", "%1 d %2 h %3 min").arg(secs / 86400).arg(secs / 3600 % 24).arg(secs / 60 % 60);
    }
    if (key == QStringLiteral("kes_update") || key == QStringLiteral("kes_restart")) {
        const auto code = c.value(QStringLiteral("detail")).toString().section(QLatin1Char(';'), 0, 0);
        if (code == QStringLiteral("approval")) return QCoreApplication::translate("Diagnostics", "Approval requested");
        if (code == QStringLiteral("restart")) return QCoreApplication::translate("Diagnostics", "Restart requested");
        if (code == QStringLiteral("installed")) return QCoreApplication::translate("Diagnostics", "Installation reported");
        if (code == QStringLiteral("declined")) return QCoreApplication::translate("Diagnostics", "Update declined");
        if (code == QStringLiteral("failed")) return QCoreApplication::translate("Diagnostics", "Installation failed");
        if (code == QStringLiteral("available")) return QCoreApplication::translate("Diagnostics", "Update available");
        if (code == QStringLiteral("unavailable")) return QCoreApplication::translate("Diagnostics", "Log unavailable");
        if (code == QStringLiteral("disabled")) return QCoreApplication::translate("Diagnostics", "Disabled");
        return QCoreApplication::translate("Diagnostics", "No matching notice");
    }
    if (key == QStringLiteral("antivirus_signatures")) {
        if (state == Check::WARNING) return QCoreApplication::translate("Diagnostics", "Outdated");
        if (state == Check::OK) return QCoreApplication::translate("Diagnostics", "Up to date");
    }
    if (key == QStringLiteral("windows_update_restart")) {
        if (state == Check::WARNING) return QCoreApplication::translate("Diagnostics", "Restart required");
        if (state == Check::OK) return QCoreApplication::translate("Diagnostics", "No restart required");
    }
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
    if (key == QStringLiteral("system_uptime")) return QCoreApplication::translate("Diagnostics", "Elapsed system time, including sleep.");
    if (key == QStringLiteral("kes_update") || key == QStringLiteral("kes_restart")) {
        const auto detail = c.value(QStringLiteral("detail")).toString();
        if (detail == QStringLiteral("disabled")) return QCoreApplication::translate("Diagnostics", "Antivirus event collection is disabled on the Host.");
        const auto stamp = c.value(QStringLiteral("value")).toString().toLongLong();
        QString text;
        if (stamp > 0) {
            text = QCoreApplication::translate("Diagnostics", "%1 · %2 · event %3.")
                .arg(QDateTime::fromSecsSinceEpoch(stamp).toString(QStringLiteral("dd.MM.yyyy HH:mm:ss")),
                    diagnosticChannel(c.value(QStringLiteral("maximum")).toString().toInt()),
                    c.value(QStringLiteral("total")).toString());
            const auto code = detail.section(QLatin1Char(';'), 0, 0);
            text += QLatin1Char('\n');
            if (code == QStringLiteral("approval"))
                text += QCoreApplication::translate("Diagnostics", "KES reported a module update. Open KES to see if you still need to approve installation.");
            else if (code == QStringLiteral("restart"))
                text += QCoreApplication::translate("Diagnostics", "KES asked for a restart to finish updating. Check the current prompt in KES before scheduling a restart.");
            else if (code == QStringLiteral("available"))
                text += QCoreApplication::translate("Diagnostics", "KES reported an available update. There is no separate approval request in this message.");
            else if (code == QStringLiteral("failed"))
                text += QCoreApplication::translate("Diagnostics", "KES reported an installation error. Check the update report in KES for the cause and any subsequent retry.");
            else if (code == QStringLiteral("installed"))
                text += QCoreApplication::translate("Diagnostics", "KES reported an installation. Check the restart notice separately.");
            else if (code == QStringLiteral("declined"))
                text += QCoreApplication::translate("Diagnostics", "The update was declined or cancelled. Check in KES whether it is still offered.");
            else text += QCoreApplication::translate("Diagnostics", "The message is a past observation. Check the current status in KES.");
        } else text = QCoreApplication::translate("Diagnostics", "No recognized KES notification in the available records. Current status unknown.");
        if (detail.endsWith(QStringLiteral(";partial"))) text += QCoreApplication::translate("Diagnostics", " The log read was incomplete.");
        return text;
    }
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
    if (key == QStringLiteral("antivirus_signatures")) return QStringLiteral("Windows Security Center");
    if (key == QStringLiteral("windows_update_restart")) return QStringLiteral("Windows Update");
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
        for (const auto& c : page.value(QStringLiteral("checks")).toArray()) {
            const auto check = c.toObject();
            // Old Hosts always emitted an unknown license placeholder. Keep the raw JSON intact.
            if (check.value(QStringLiteral("key")).toString() == QStringLiteral("antivirus_license") &&
                check.value(QStringLiteral("state")).toInt() == proto::system_info::DiagnosticCheck::UNKNOWN)
                continue;
            checks.append(check);
        }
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
    const auto inventory = diagnosticInventory(r);
    if (!inventory.isEmpty()) {
        text += QCoreApplication::translate("Diagnostics", "\nProcessor: %1; cores: %2; threads: %3\nRAM: %4\nSystem: %5 (%6)\n")
            .arg(diagnosticInventoryValue(inventory, QStringLiteral("cpu_model")),
                diagnosticInventoryValue(inventory, QStringLiteral("cpu_cores")),
                diagnosticInventoryValue(inventory, QStringLiteral("cpu_threads")),
                diagnosticInventoryValue(inventory, QStringLiteral("ram_bytes")),
                diagnosticInventoryValue(inventory, QStringLiteral("os_name")),
                diagnosticInventoryValue(inventory, QStringLiteral("os_arch")));
    }
    for (const auto& c : diagnosticChecks(r)) {
        const auto key = c.value(QStringLiteral("key")).toString();
        text += QStringLiteral("\n%1: %2\n%3\n").arg(diagnosticCheckName(key), diagnosticCheckValue(c), diagnosticCheckDetail(c));
        if (key == QStringLiteral("system_disk") || key.startsWith(QStringLiteral("disk:"))) {
            const auto volume = diagnosticVolume(inventory, key);
            text += QCoreApplication::translate("Diagnostics", "Volume label: %1; media: %2\n")
                .arg(diagnosticVolumeLabel(volume), diagnosticVolumeMedia(inventory, volume));
        }
    }
    for (const auto& p : r.value(QStringLiteral("pages")).toArray()) {
        const auto page = p.toObject();
        text += QStringLiteral("\n%1 — %2 — %3\n%4\n").arg(diagnosticChannel(page.value(QStringLiteral("channel")).toInt()),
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
        html += QStringLiteral("<h2>%1 — %2</h2><p>%3</p>")
            .arg(r.value(QStringLiteral("name")).toString().toHtmlEscaped(), r.value(QStringLiteral("address")).toString().toHtmlEscaped(),
                 r.value(QStringLiteral("result")).toString().toHtmlEscaped());
        const auto inventory = diagnosticInventory(r);
        if (!inventory.isEmpty()) {
            const QStringList headers = {QCoreApplication::translate("Diagnostics", "Processor"),
                QCoreApplication::translate("Diagnostics", "Cores"), QCoreApplication::translate("Diagnostics", "Threads"),
                QCoreApplication::translate("Diagnostics", "RAM"), QCoreApplication::translate("Diagnostics", "Windows"),
                QCoreApplication::translate("Diagnostics", "Architecture")};
            html += QStringLiteral("<table><tr>");
            for (const auto& header : headers) html += QStringLiteral("<th>%1</th>").arg(header.toHtmlEscaped());
            html += QStringLiteral("</tr><tr>");
            for (const auto* key : {"cpu_model", "cpu_cores", "cpu_threads", "ram_bytes", "os_name", "os_arch"})
                html += htmlCell(diagnosticInventoryValue(inventory, QString::fromLatin1(key)));
            html += QStringLiteral("</tr></table>");
            const auto volumes = inventory.value(QStringLiteral("volumes")).toArray();
            if (!volumes.isEmpty()) {
                html += QStringLiteral("<table><tr>");
                const QStringList columns = {QCoreApplication::translate("Diagnostics", "Disk"),
                    QCoreApplication::translate("Diagnostics", "Volume label"), QCoreApplication::translate("Diagnostics", "Media"),
                    QCoreApplication::translate("Diagnostics", "Size"), QCoreApplication::translate("Diagnostics", "Free")};
                for (const auto& column : columns) html += QStringLiteral("<th>%1</th>").arg(column.toHtmlEscaped());
                html += QStringLiteral("</tr>");
                for (const auto& value : volumes) {
                    const auto volume = value.toObject();
                    const bool capacity_known = volume.value(QStringLiteral("total_bytes")).toString().toULongLong() > 0;
                    html += QStringLiteral("<tr>") + htmlCell(volume.value(QStringLiteral("path")).toString()) +
                        htmlCell(diagnosticVolumeLabel(volume)) + htmlCell(diagnosticVolumeMedia(inventory, volume)) +
                        htmlCell(capacity_known ? formatBytes(volume.value(QStringLiteral("total_bytes"))) : QCoreApplication::translate("Diagnostics", "No data")) +
                        htmlCell(capacity_known ? formatBytes(volume.value(QStringLiteral("free_bytes"))) : QCoreApplication::translate("Diagnostics", "No data")) + QStringLiteral("</tr>");
                }
                html += QStringLiteral("</table>");
            }
        }
        html += QStringLiteral("<table><tr><th>%1</th><th>%2</th><th>%3</th></tr>")
            .arg(QCoreApplication::translate("Diagnostics", "Check").toHtmlEscaped(),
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
            html += QStringLiteral("<details><summary>%1 · %2 · %3 · %4</summary><p>%5</p>")
                .arg(diagnosticEventTitle(first).toHtmlEscaped(), first.value(QStringLiteral("provider")).toString().toHtmlEscaped(),
                     QString::number(first.value(QStringLiteral("event_id")).toInt()), QCoreApplication::translate("Diagnostics", "%1 occurrences").arg(group.size()).toHtmlEscaped(), diagnosticAdvice(first).toHtmlEscaped());
            const auto source = diagnosticAdviceSource(first);
            if (!source.isEmpty()) html += QStringLiteral("<p><a href=\"%1\">%2</a></p>").arg(source.toHtmlEscaped(), QCoreApplication::translate("Diagnostics", "Explanation source").toHtmlEscaped());
            for (const auto& event : group) {
                html += QStringLiteral("<details><summary>%1 · %2</summary><pre>%3</pre><details><summary>XML</summary><pre>%4</pre></details></details>")
                    .arg(date(event.value(QStringLiteral("time_utc"))), diagnosticEventLevel(event.value(QStringLiteral("level")).toInt()).toHtmlEscaped(),
                         event.value(QStringLiteral("message")).toString().toHtmlEscaped(), diagnosticPrettyXml(event.value(QStringLiteral("xml")).toString()).toHtmlEscaped());
            }
            html += QStringLiteral("</details>");
        }
    }
    return html + QStringLiteral("</body></html>");
}
}
