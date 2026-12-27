// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef CONSOLE_COMPUTER_VISUAL_H
#define CONSOLE_COMPUTER_VISUAL_H
#include "console/display_units.h"
#include "proto/router_peer.pb.h"
#include <QDateTime>
#include <QIcon>
#include <QPainter>
#include <QPainterPath>
namespace console {
constexpr int kComputerIconSize = 16;
inline QIcon computerPresenceIcon(int state) {
    return QIcon(state > 0 ? ":/img/computer-online.png" :
        state == 0 ? ":/img/computer-offline.png" : ":/img/computer.png");
}
struct DesktopPresentation { QIcon icon; QString text; QString tooltip; QColor color; };
inline DesktopPresentation desktopPresentation(uint32_t state, bool active, bool input_known,
    qint64 changed_at, qint64 observed_at, bool stale, qint64 current_time)
{
    DesktopPresentation result;
    const bool unlocked = state == proto::HostStatus::DESKTOP_UNLOCKED;
    const bool locked = state == proto::HostStatus::DESKTOP_LOCKED;
    result.color = stale ? QColor(125,133,142) : locked ? QColor(191,57,47) :
        unlocked && input_known ? (active ? QColor(17,137,70) : QColor(36,115,172)) : QColor(125,133,142);
    QPixmap image(kComputerIconSize * 2, kComputerIconSize * 2);
    image.fill(Qt::transparent); image.setDevicePixelRatio(2);
    QPainter painter(&image); painter.setRenderHint(QPainter::Antialiasing);
    painter.scale(kComputerIconSize / 24.0, kComputerIconSize / 24.0);
    painter.setPen(QPen(result.color.darker(120), 2.2, Qt::SolidLine, Qt::RoundCap));
    if (unlocked || locked) {
        QPainterPath shackle;
        if (locked) {
            shackle.moveTo(7,11); shackle.lineTo(7,7); shackle.cubicTo(7,1,17,1,17,7); shackle.lineTo(17,11);
        } else {
            shackle.moveTo(15,11); shackle.lineTo(15,6); shackle.cubicTo(15,1,22,1,22,6); shackle.lineTo(22,8);
        }
        painter.setBrush(Qt::NoBrush); painter.drawPath(shackle);
        painter.setBrush(result.color); painter.drawRoundedRect(QRectF(4,11,15,11),2,2);
        painter.setPen(QPen(Qt::white,2.1)); painter.drawLine(11,15,11,19);
    } else {
        painter.setBrush(Qt::NoBrush); painter.drawEllipse(QRectF(5,6,13,13)); painter.drawLine(7,17,16,8);
    }
    painter.end(); result.icon = QIcon(image);
    const char* label = unlocked ? QT_TRANSLATE_NOOP("ComputerItem", "Desktop unlocked") :
        locked ? QT_TRANSLATE_NOOP("ComputerItem", "Desktop locked") :
        state == proto::HostStatus::DESKTOP_SIGNED_OUT ? QT_TRANSLATE_NOOP("ComputerItem", "Signed out") :
        state == proto::HostStatus::DESKTOP_DISCONNECTED ? QT_TRANSLATE_NOOP("ComputerItem", "Session disconnected") :
        QT_TRANSLATE_NOOP("ComputerItem", "No data");
    result.tooltip = QCoreApplication::translate("ComputerItem", label);
    const qint64 now = stale ? observed_at : current_time;
    const bool known_time = (unlocked || locked) && changed_at > 0 && observed_at >= changed_at && now >= changed_at;
    result.text = known_time ? elapsedLabel(now - changed_at) : QString::fromUtf8("\xE2\x80\x94");
    if (unlocked || locked) {
        result.tooltip += QLatin1Char('\n') + QCoreApplication::translate("ComputerItem", "Time since the last lock or unlock.");
        result.tooltip += QLatin1Char('\n') + (known_time ?
            QLocale().toString(QDateTime::fromSecsSinceEpoch(changed_at), QLocale::ShortFormat) :
            QCoreApplication::translate("ComputerItem", "Time of the last state change is unknown."));
    }
    if (stale) result.tooltip += QLatin1Char('\n') + QCoreApplication::translate("ComputerItem", "Data is stale.");
    else if (unlocked) {
        const char* input = !input_known ? QT_TRANSLATE_NOOP("ComputerItem", "Input activity is unavailable.") :
            active ? QT_TRANSLATE_NOOP("ComputerItem", "Input within the last 10 minutes.") :
            QT_TRANSLATE_NOOP("ComputerItem", "No input for at least 10 minutes.");
        result.tooltip += QLatin1Char('\n') + QCoreApplication::translate("ComputerItem", input);
    }
    return result;
}
} // namespace console
#endif
