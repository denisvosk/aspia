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

// A sign-in screen is not a locked user's desktop. Keep the two columns
// consistent even with old Hosts that sent an idle value across a logoff.
constexpr const char* unavailableActivity(uint32_t state, bool stale, bool has_session, bool input_known)
{
    using Status = proto::HostStatus;
    if (stale) return QT_TRANSLATE_NOOP("ComputerItem", "Stale data");
    if (!has_session) return QT_TRANSLATE_NOOP("ComputerItem", "Session not found");
    if (state == Status::DESKTOP_SIGNED_OUT)
        return QT_TRANSLATE_NOOP("ComputerItem", "No user signed in");
    if (state == Status::DESKTOP_DISCONNECTED)
        return QT_TRANSLATE_NOOP("ComputerItem", "Session disconnected");
    if (!input_known) return QT_TRANSLATE_NOOP("ComputerItem", "No input reading");
    return nullptr;
}

inline DesktopPresentation desktopPresentation(uint32_t state, bool active, bool input_known,
    qint64 changed_at, qint64 observed_at, bool stale, qint64 current_time)
{
    DesktopPresentation result;
    const bool unlocked = state == proto::HostStatus::DESKTOP_UNLOCKED;
    const bool locked = state == proto::HostStatus::DESKTOP_LOCKED;
    const bool sign_in = state == proto::HostStatus::DESKTOP_SIGNED_OUT;
    const bool disconnected = state == proto::HostStatus::DESKTOP_DISCONNECTED;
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
    } else if (sign_in) {
        painter.setBrush(result.color);
        painter.drawEllipse(QRectF(8,3,7,7));
        painter.drawRoundedRect(QRectF(4,14,15,6),3,3);
    } else if (disconnected) {
        painter.drawRoundedRect(QRectF(3,4,18,13),2,2);
        painter.drawLine(8,21,16,21);
        painter.drawLine(8,10,16,10);
    } else {
        painter.setBrush(Qt::NoBrush); painter.drawEllipse(QRectF(5,6,13,13)); painter.drawLine(7,17,16,8);
    }
    painter.end(); result.icon = QIcon(image);
    const char* label = unlocked ? QT_TRANSLATE_NOOP("ComputerItem", "Desktop unlocked") :
        locked ? QT_TRANSLATE_NOOP("ComputerItem", "Desktop locked") :
        sign_in ? QT_TRANSLATE_NOOP("ComputerItem", "Signed out") :
        disconnected ? QT_TRANSLATE_NOOP("ComputerItem", "Session disconnected") :
        QT_TRANSLATE_NOOP("ComputerItem", "No data");
    result.tooltip = QCoreApplication::translate("ComputerItem", label);
    const qint64 now = stale ? observed_at : current_time;
    const bool known_time = (unlocked || locked) && changed_at > 0 && observed_at >= changed_at && now >= changed_at;
    result.text = known_time ? elapsedLabel(now - changed_at) : QString::fromUtf8("\xE2\x80\x94");
    if (sign_in) {
        result.text = QCoreApplication::translate("ComputerItem", "Sign-in screen");
        result.tooltip = QCoreApplication::translate("ComputerItem",
            "Windows is waiting for sign-in. No user is signed in to this session.");
    } else if (disconnected) {
        result.text = QCoreApplication::translate("ComputerItem", "Disconnected");
    }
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
