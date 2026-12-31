// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef CONSOLE_DIAGNOSTIC_REPORT_H
#define CONSOLE_DIAGNOSTIC_REPORT_H
#include "proto/system_info.pb.h"
#include <QJsonObject>
#include <QVector>
#include <QString>
namespace console {
QJsonObject diagnosticPage(const proto::system_info::DiagnosticsReport&);
// Hardware/volume observations from the snapshot page. Missing fields remain unknown.
QJsonObject diagnosticInventory(const QJsonObject& result);
QString diagnosticInventoryValue(const QJsonObject& inventory, const QString& key);
QJsonObject diagnosticVolume(const QJsonObject& inventory, const QString& check_key);
QString diagnosticVolumeMedia(const QJsonObject& inventory, const QJsonObject& volume);
QString diagnosticVolumeLabel(const QJsonObject& volume);
QString diagnosticStatus(int status);
QString diagnosticChannel(int channel);
QString diagnosticAdvice(const QString& provider, int event_id);
QString diagnosticAdvice(const QJsonObject& event);
QString diagnosticAdviceSource(const QJsonObject& event);
QString diagnosticCheckName(const QString& key);
QString diagnosticCheckState(int state);
QString diagnosticKesSummary(const QJsonObject& modules, const QJsonObject& restart);
bool diagnosticKesReview(const QJsonObject& check);
QString diagnosticCheckValue(const QJsonObject& check);
QString diagnosticCheckDetail(const QJsonObject& check);
QString diagnosticNote(const QString& note);
QString diagnosticEventLevel(int level);
QString diagnosticEventGroupKey(const QJsonObject& event);
QString diagnosticEventTitle(const QJsonObject& event);
QString diagnosticPrettyXml(const QString& xml);
QVector<QJsonObject> diagnosticEvents(const QJsonObject& result);
QVector<QJsonObject> diagnosticChecks(const QJsonObject& result);
QJsonObject diagnosticCheck(const QJsonObject& result, const QString& key);
int diagnosticGroupCount(const QJsonObject& result);
bool diagnosticIncomplete(const QJsonObject& result);
qint64 diagnosticCollectedAt(const QJsonObject& result);
// Preserve only observations when a later attempt fails; retain their original dates.
QJsonObject diagnosticMergeAttempt(const QJsonObject& previous, QJsonObject attempt);
// Health checks only: 0 unknown, 1 no alert in the collected subset, 2 warning, 3 critical.
// Historical events never raise Attention. No result is a security guarantee.
int diagnosticSeverity(const QJsonObject& result);
struct DiagnosticAction {
    QString text;
    QString detail;
    int severity = 0;
};
DiagnosticAction diagnosticAction(const QJsonObject& result);
QString diagnosticAttentionText(const QJsonObject& result);
QString diagnosticDetails(const QJsonObject& result);
QString diagnosticHtml(const QJsonObject& report);
}
#endif
