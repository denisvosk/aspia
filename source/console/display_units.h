// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef CONSOLE_DISPLAY_UNITS_H
#define CONSOLE_DISPLAY_UNITS_H
#include <QCoreApplication>
#include <QLocale>
#include <QStringList>
namespace console {
inline QString displayBytes(quint64 bytes) {
    static const char* units[] = {
        QT_TRANSLATE_NOOP("ConsoleUnits", "B"), QT_TRANSLATE_NOOP("ConsoleUnits", "KB"),
        QT_TRANSLATE_NOOP("ConsoleUnits", "MB"), QT_TRANSLATE_NOOP("ConsoleUnits", "GB"),
        QT_TRANSLATE_NOOP("ConsoleUnits", "TB")};
    double value = static_cast<double>(bytes); int unit = 0;
    while (value >= 1024.0 && unit < 4) { value /= 1024.0; ++unit; }
    return QLocale().toString(value, 'f', unit && value < 100 ? 1 : 0) + QLatin1Char(' ') +
        QCoreApplication::translate("ConsoleUnits", units[unit]);
}
inline QString elapsedLabel(qint64 seconds) {
    seconds = qMax<qint64>(0, seconds);
    const auto days = seconds / 86400, hours = (seconds / 3600) % 24, minutes = (seconds / 60) % 60;
    QStringList parts;
    if (days) parts << QCoreApplication::translate("ConsoleUnits", "%1 d.").arg(days);
    if (days || hours) parts << QCoreApplication::translate("ConsoleUnits", "%1 h.").arg(hours);
    parts << QCoreApplication::translate("ConsoleUnits", "%1 min.").arg(minutes);
    return parts.join(QLatin1Char(' '));
}
}
#endif
