//
// Aspia Project
// Copyright (C) 2016-2024 Dmitry Chapyshev <dmitry@aspia.ru>
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program. If not, see <https://www.gnu.org/licenses/>.
//

#include "console/computer_item.h"

#include "base/net/address.h"
#include "base/strings/unicode.h"
#include "console/computer_group_item.h"
#include "console/display_units.h"

#include <QCollator>
#include <QDateTime>
#include <QCoreApplication>
#include <QPainter>
#include <QPainterPath>
#include "proto/router_peer.pb.h"

namespace console {

//--------------------------------------------------------------------------------------------------
ComputerItem::ComputerItem(proto::address_book::Computer* computer,
                           ComputerGroupItem* parent_group_item)
    : computer_(computer),
      parent_group_item_(parent_group_item)
{
    static int computer_id = 0;
    computer_id_ = computer_id;
    ++computer_id;

    setFlags(flags() | Qt::ItemIsUserCheckable);
    setIcon(0, QIcon(":/img/computer.png"));
    updateItem();
}

//--------------------------------------------------------------------------------------------------
void ComputerItem::updateItem()
{
    QString address_title = QString::fromStdString(computer_->address());
    bool host_id_entered = true;

    for (int i = 0; i < address_title.length(); ++i)
    {
        if (!address_title[i].isDigit())
        {
            host_id_entered = false;
            break;
        }
    }

    if (!host_id_entered)
    {
        base::Address address(DEFAULT_HOST_TCP_PORT);
        address.setHost(base::utf16FromUtf8(computer_->address()));
        address.setPort(static_cast<uint16_t>(computer_->port()));

        address_title = QString::fromStdU16String(address.toString());
    }

    if (computer_->last_known_name_address() == computer_->address())
        setText(COLUMN_INDEX_LOCAL_NAME, QString::fromStdString(computer_->last_known_computer_name()));
    else
        setText(COLUMN_INDEX_LOCAL_NAME, QString());

    setCheckState(COLUMN_INDEX_MARKED, computer_->operator_marked() ? Qt::Checked : Qt::Unchecked);
    setText(COLUMN_INDEX_NAME, QString::fromStdString(computer_->name()));
    setText(COLUMN_INDEX_ADDRESS, address_title);
    setText(COLUMN_INDEX_COMMENT, QString::fromStdString(
        computer_->comment()).replace(QLatin1Char('\n'), QLatin1Char(' ')));

    QLocale system_locale = QLocale::system();

    QString create_time = system_locale.toString(
        QDateTime::fromSecsSinceEpoch(computer_->create_time()), QLocale::ShortFormat);
    setText(COLUMN_INDEX_CREATED, create_time);

    QString modify_time = system_locale.toString(
        QDateTime::fromSecsSinceEpoch(computer_->modify_time()), QLocale::ShortFormat);
    setText(COLUMN_INDEX_MODIFIED, modify_time);
}

void ComputerItem::setDesktopState(uint32_t state, bool active, qint64 changed_at, qint64 observed_at, bool stale)
{
    const bool unlocked = state == proto::HostStatus::DESKTOP_UNLOCKED;
    const bool locked = state == proto::HostStatus::DESKTOP_LOCKED;
    QPixmap image(48, 48); image.fill(Qt::transparent); image.setDevicePixelRatio(2);
    QPainter painter(&image); painter.setRenderHint(QPainter::Antialiasing);
    const QColor color = stale ? QColor(125, 133, 142) : locked ? QColor(191, 57, 47) :
        unlocked && active ? QColor(17, 137, 70) : unlocked ? QColor(36, 115, 172) : QColor(125, 133, 142);
    painter.setPen(QPen(color.darker(120), 2.2, Qt::SolidLine, Qt::RoundCap));
    if (unlocked || locked) {
        // Open shackle is swung visibly to the right, not a tiny gap in a closed arch.
        QPainterPath shackle;
        if (locked) {
            shackle.moveTo(7, 11); shackle.lineTo(7, 7); shackle.cubicTo(7, 1, 17, 1, 17, 7); shackle.lineTo(17, 11);
        } else {
            shackle.moveTo(15, 11); shackle.lineTo(15, 6); shackle.cubicTo(15, 1, 22, 1, 22, 6); shackle.lineTo(22, 8);
        }
        painter.setBrush(Qt::NoBrush); painter.drawPath(shackle);
        painter.setBrush(color); painter.drawRoundedRect(QRectF(4, 11, 15, 11), 2, 2);
        painter.setPen(QPen(Qt::white, 2.1)); painter.drawLine(11, 15, 11, 19);
    } else {
        painter.setBrush(Qt::NoBrush); painter.drawEllipse(QRectF(5, 6, 13, 13)); painter.drawLine(7, 17, 16, 8);
    }
    painter.end(); setIcon(COLUMN_INDEX_DESKTOP, QIcon(image));
    const char* label = unlocked ? "Desktop unlocked" : locked ? "Desktop locked" :
        state == proto::HostStatus::DESKTOP_SIGNED_OUT ? "Signed out" :
        state == proto::HostStatus::DESKTOP_DISCONNECTED ? "Session disconnected" : "No data";
    QString tooltip = QCoreApplication::translate("ComputerItem", label);
    const qint64 now = stale ? observed_at : QDateTime::currentSecsSinceEpoch();
    const bool known_time = changed_at > 0 && observed_at >= changed_at && now >= changed_at;
    setText(COLUMN_INDEX_DESKTOP, known_time ? elapsedLabel(now - changed_at) : QString());
    if (known_time) tooltip += QLatin1Char('\n') + QLocale().toString(QDateTime::fromSecsSinceEpoch(changed_at), QLocale::ShortFormat);
    if (stale) tooltip += QCoreApplication::translate("ComputerItem", " (stale)");
    setToolTip(COLUMN_INDEX_DESKTOP, tooltip);
}

void ComputerItem::clearMonitoring()
{
    for(int col=COLUMN_INDEX_IDLE;col<=COLUMN_INDEX_WINDOWS_USER;++col) {
        setText(col,QCoreApplication::translate("ComputerItem","No data"));
        setData(col,Qt::UserRole,QVariant());
    }
}

void ComputerItem::setMonitoring(const proto::system_info::MonitoringReport& report, bool stale)
{
    using Report=proto::system_info::MonitoringReport;
    if (!report.has_current() || report.current().time_utc()==0) return;
    const auto& sample=report.current();
    stale = stale || report.status()!=Report::SUCCESS;
    const auto unknown=QCoreApplication::translate("ComputerItem","No data");
    bool inactive = false;
    const proto::system_info::MonitoringSession* session=nullptr;
    for(const auto& candidate:sample.sessions())
        if(candidate.session_id()==report.target_session_id()) {session=&candidate;break;}
    if(session) {
        // Advance the last observed idle time only while this snapshot is fresh.
        // A new Host sample corrects the estimate if input happened between polls.
        const quint64 age = static_cast<quint64>(qMax<qint64>(0,
            QDateTime::currentSecsSinceEpoch() - sample.time_utc()));
        const quint64 idle_seconds = session->idle_ms() / 1000 + (stale ? 0 : qMin<quint64>(age, 60));
        const bool known_input = !stale && session->input_known();
        inactive = known_input && idle_seconds >= 600;
        setDesktopState(session->desktop_state(), known_input && !inactive,
            session->state_changed_at(), sample.time_utc(), stale);
        setText(COLUMN_INDEX_WINDOWS_USER,QString::fromStdString(session->user_name()));
        const QString elapsed = elapsedLabel(static_cast<qint64>(idle_seconds));
        setText(COLUMN_INDEX_IDLE, !known_input ? unknown : inactive ?
            QCoreApplication::translate("ComputerItem", "No activity - %1").arg(elapsed) :
            idle_seconds < 60 ? QCoreApplication::translate("ComputerItem", "Now") : elapsed);
        setData(COLUMN_INDEX_IDLE,Qt::UserRole,known_input ?
            QVariant::fromValue<qulonglong>(idle_seconds) : QVariant());
    } else {
        setDesktopState(0);
        setText(COLUMN_INDEX_IDLE,unknown);setText(COLUMN_INDEX_WINDOWS_USER,unknown);
        setData(COLUMN_INDEX_IDLE,Qt::UserRole,QVariant());
    }
    setText(COLUMN_INDEX_CPU,sample.cpu_known()?QStringLiteral("%1%").arg(sample.cpu_permille()/10.0,0,'f',1):unknown);
    setData(COLUMN_INDEX_CPU,Qt::UserRole,int(sample.cpu_permille()));
    setText(COLUMN_INDEX_RAM, sample.ram_total() ? displayBytes(sample.ram_used()) + QStringLiteral(" / ") + displayBytes(sample.ram_total()) : unknown);
    setData(COLUMN_INDEX_RAM,Qt::UserRole,QVariant::fromValue<qulonglong>(sample.ram_used()));
    quint64 rx=0,tx=0;for(const auto& nic:sample.network()){rx+=nic.rx_bytes();tx+=nic.tx_bytes();}
    auto speed=[&](quint64 value){return sample.network_known() && sample.duration_ms()?displayBytes(static_cast<quint64>(double(value)*1000.0/sample.duration_ms())) + QCoreApplication::translate("ConsoleUnits", "/s"):unknown;};
    setText(COLUMN_INDEX_RX,speed(rx));setText(COLUMN_INDEX_TX,speed(tx));
    setData(COLUMN_INDEX_RX,Qt::UserRole,QVariant::fromValue<qulonglong>(rx));setData(COLUMN_INDEX_TX,Qt::UserRole,QVariant::fromValue<qulonglong>(tx));
    const QString time=QLocale().toString(QDateTime::fromSecsSinceEpoch(sample.time_utc()),QLocale::ShortFormat);
    const QString tip=QCoreApplication::translate("ComputerItem","Observed: %1").arg(time)+(stale?
        QCoreApplication::translate("ComputerItem"," (stale)"):QString());
    for(int col=COLUMN_INDEX_IDLE;col<=COLUMN_INDEX_WINDOWS_USER;++col) {
        setToolTip(col,tip);setForeground(col,QBrush(stale?QColor(125,125,125):QColor(35,35,35)));
    }
    if (inactive) setForeground(COLUMN_INDEX_IDLE, QBrush(QColor(165, 75, 30)));
    setToolTip(COLUMN_INDEX_IDLE,
        text(COLUMN_INDEX_IDLE) + QLatin1Char('\n') +
        QCoreApplication::translate("ComputerItem", "Time since the last mouse or keyboard input. Inactive after 10 minutes.") +
        QLatin1Char('\n') + tip);
}

//--------------------------------------------------------------------------------------------------
proto::address_book::Computer ComputerItem::computerToConnect()
{
    proto::address_book::Computer computer(*computer_);

    if (!computer.has_inherit())
    {
        proto::address_book::InheritConfig* inherit = computer.mutable_inherit();
        inherit->set_credentials(false);
        inherit->set_desktop_manage(false);
        inherit->set_desktop_view(false);
    }

    ComputerGroupItem* group_item = parentComputerGroupItem();
    if (group_item)
    {
        proto::address_book::ComputerGroupConfig default_config = group_item->defaultConfig();
        const proto::address_book::InheritConfig& inherit = computer.inherit();

        if (inherit.credentials())
        {
            computer.set_username(default_config.username());
            computer.set_password(default_config.password());
        }

        if (inherit.desktop_manage())
        {
            computer.mutable_session_config()->mutable_desktop_manage()->CopyFrom(
                default_config.session_config().desktop_manage());
        }

        if (inherit.desktop_view())
        {
            computer.mutable_session_config()->mutable_desktop_view()->CopyFrom(
                default_config.session_config().desktop_view());
        }
    }

    return computer;
}

//--------------------------------------------------------------------------------------------------
ComputerGroupItem* ComputerItem::parentComputerGroupItem()
{
    return parent_group_item_;
}

//--------------------------------------------------------------------------------------------------
bool ComputerItem::operator<(const QTreeWidgetItem& other) const
{
    switch (treeWidget()->sortColumn())
    {
        case COLUMN_INDEX_NAME:
        {
            QString this_computer_name = text(COLUMN_INDEX_NAME);
            QString other_computer_name = other.text(COLUMN_INDEX_NAME);

            QCollator collator;
            collator.setCaseSensitivity(Qt::CaseInsensitive);
            collator.setNumericMode(true);

            return collator.compare(this_computer_name, other_computer_name) < 0;
        }
        break;

        case COLUMN_INDEX_IDLE:
        case COLUMN_INDEX_CPU:
        case COLUMN_INDEX_RAM:
        case COLUMN_INDEX_RX:
        case COLUMN_INDEX_TX:
            return data(treeWidget()->sortColumn(),Qt::UserRole).toULongLong() <
                other.data(treeWidget()->sortColumn(),Qt::UserRole).toULongLong();

        case COLUMN_INDEX_HOST_VERSION:
        {
            QCollator collator;
            collator.setNumericMode(true);
            return collator.compare(text(COLUMN_INDEX_HOST_VERSION),
                                    other.text(COLUMN_INDEX_HOST_VERSION)) < 0;
        }

        case COLUMN_INDEX_MARKED:
            return checkState(COLUMN_INDEX_MARKED) < other.checkState(COLUMN_INDEX_MARKED);

        case COLUMN_INDEX_CREATED:
        {
            const ComputerItem* other_item = dynamic_cast<const ComputerItem*>(&other);
            if (other_item)
                return computer_->create_time() < other_item->computer_->create_time();
        }
        break;

        case COLUMN_INDEX_MODIFIED:
        {
            const ComputerItem* other_item = dynamic_cast<const ComputerItem*>(&other);
            if (other_item)
                return computer_->modify_time() < other_item->computer_->modify_time();
        }
        break;

        default:
            break;
    }

    return QTreeWidgetItem::operator<(other);
}

} // namespace console
