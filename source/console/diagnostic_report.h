// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef CONSOLE_DIAGNOSTIC_REPORT_H
#define CONSOLE_DIAGNOSTIC_REPORT_H
#include "proto/system_info.pb.h"
#include <QJsonObject>
#include <QString>
namespace console {
QJsonObject diagnosticPage(const proto::system_info::DiagnosticsReport&);
QString diagnosticStatus(int status);
QString diagnosticChannel(int channel);
QString diagnosticAdvice(const QString& provider, int event_id);
QString diagnosticCheckName(const QString& key);
// Preserve only successful observations when a later attempt fails.
QJsonObject diagnosticMergeAttempt(const QJsonObject& previous, QJsonObject attempt);
// 0 unknown, 1 no alert in the collected subset, 2 warning, 3 critical. Never a security guarantee.
int diagnosticSeverity(const QJsonObject& result);
QString diagnosticDetails(const QJsonObject& result);
QString diagnosticHtml(const QJsonObject& report);
}
#endif
