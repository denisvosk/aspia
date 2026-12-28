// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef CONSOLE_CLOCK_DISPLAY_H
#define CONSOLE_CLOCK_DISPLAY_H
#include "common/monitor_clock.h"
#include <QCoreApplication>
#include <QDateTime>
#include <QString>

namespace console {
inline QString clockStamp(qint64 utc) {
    return QDateTime::fromSecsSinceEpoch(utc).toString(QStringLiteral("dd.MM.yyyy HH:mm:ss"));
}
inline QString clockDifference(qint64 delta) {
    const auto seconds = static_cast<quint64>(delta < 0 ? -delta : delta);
    const auto zero = QLatin1Char('0');
    QString result = QStringLiteral("%1:%2:%3").arg(seconds/3600%24,2,10,zero)
        .arg(seconds/60%60,2,10,zero).arg(seconds%60,2,10,zero);
    if (seconds >= 86400)
        result = QCoreApplication::translate("ClockDisplay","%1 d %2").arg(seconds/86400).arg(result);
    if (delta) result.prepend(delta < 0 ? QLatin1Char('-') : QLatin1Char('+'));
    return result;
}
inline QString clockSource(bool router) {
    return router ? QCoreApplication::translate("ClockDisplay","Router") :
                    QCoreApplication::translate("ClockDisplay","Console");
}
inline QString clockComparison(qint64 host, qint64 received, qint64 router=0) {
    if (common::monitor_clock::valid(router))
        return QCoreApplication::translate("ClockDisplay",
            "Host: %1\nRouter: %2\nApproximate clock offset: %3 (Host minus Router)")
            .arg(clockStamp(host),clockStamp(router),clockDifference(host-router));
    return QCoreApplication::translate("ClockDisplay",
        "Host: %1\nReceived: %2\nApproximate clock offset: %3 (Host minus Console)")
        .arg(clockStamp(host),clockStamp(received),clockDifference(host-received));
}
}
#endif
