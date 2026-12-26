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

void ComputerItem::setDesktopState(uint32_t state, bool active)
{
    QPixmap image(22,22); image.fill(Qt::transparent); QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing);
    const QColor color = active ? QColor(30,125,65) : QColor(100,110,120);
    painter.setPen(QPen(color,2)); painter.setBrush(Qt::NoBrush);
    const bool unlocked = state == proto::HostStatus::DESKTOP_UNLOCKED;
    const bool locked = state == proto::HostStatus::DESKTOP_LOCKED;
    if (unlocked || locked) {
        painter.drawRoundedRect(QRectF(5,10,13,10),2,2);
        QPainterPath arch; arch.moveTo(8,10); arch.lineTo(8,7);
        arch.cubicTo(8,1,17,1,17,7); if(locked)arch.lineTo(17,10);
        painter.drawPath(arch); painter.drawLine(11,14,11,17);
    } else { painter.drawEllipse(QRectF(5,5,12,12)); painter.drawLine(7,15,15,7); }
    painter.end(); setIcon(COLUMN_INDEX_DESKTOP,QIcon(image));
    const char* label = unlocked ? "Desktop unlocked" : locked ? "Desktop locked" :
        state == proto::HostStatus::DESKTOP_SIGNED_OUT ? "Signed out" :
        state == proto::HostStatus::DESKTOP_DISCONNECTED ? "Session disconnected" : "No data";
    setText(COLUMN_INDEX_DESKTOP,QString());
    setToolTip(COLUMN_INDEX_DESKTOP,QCoreApplication::translate("ComputerItem",label));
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
    const proto::system_info::MonitoringSession* session=nullptr;
    for(const auto& candidate:sample.sessions())
        if(candidate.session_id()==report.target_session_id()) {session=&candidate;break;}
    if(session) {
        setDesktopState(session->desktop_state(),!stale && session->input_known() && session->idle_ms()<600000);
        setText(COLUMN_INDEX_WINDOWS_USER,QString::fromStdString(session->user_name()));
        setText(COLUMN_INDEX_IDLE,!session->input_known()?unknown:session->idle_ms()<60000?
            QCoreApplication::translate("ComputerItem","Active"):
            QCoreApplication::translate("ComputerItem","%1 min").arg(session->idle_ms()/60000));
        setData(COLUMN_INDEX_IDLE,Qt::UserRole,QVariant::fromValue<qulonglong>(session->idle_ms()));
    } else {setText(COLUMN_INDEX_IDLE,unknown);setText(COLUMN_INDEX_WINDOWS_USER,unknown);}
    setText(COLUMN_INDEX_CPU,sample.cpu_known()?QStringLiteral("%1%").arg(sample.cpu_permille()/10.0,0,'f',1):unknown);
    setData(COLUMN_INDEX_CPU,Qt::UserRole,int(sample.cpu_permille()));
    setText(COLUMN_INDEX_RAM,sample.ram_total()?QStringLiteral("%1 / %2 GiB").arg(sample.ram_used()/1073741824.0,0,'f',1).arg(sample.ram_total()/1073741824.0,0,'f',1):unknown);
    setData(COLUMN_INDEX_RAM,Qt::UserRole,QVariant::fromValue<qulonglong>(sample.ram_used()));
    quint64 rx=0,tx=0;for(const auto& nic:sample.network()){rx+=nic.rx_bytes();tx+=nic.tx_bytes();}
    auto speed=[&](quint64 value){return sample.network_known() && sample.duration_ms()?QStringLiteral("%1 KiB/s").arg(double(value)*1000.0/sample.duration_ms()/1024,0,'f',1):unknown;};
    setText(COLUMN_INDEX_RX,speed(rx));setText(COLUMN_INDEX_TX,speed(tx));
    setData(COLUMN_INDEX_RX,Qt::UserRole,QVariant::fromValue<qulonglong>(rx));setData(COLUMN_INDEX_TX,Qt::UserRole,QVariant::fromValue<qulonglong>(tx));
    const QString time=QLocale().toString(QDateTime::fromSecsSinceEpoch(sample.time_utc()),QLocale::ShortFormat);
    const QString tip=QCoreApplication::translate("ComputerItem","Observed: %1").arg(time)+(stale?
        QCoreApplication::translate("ComputerItem"," (stale)"):QString());
    for(int col=COLUMN_INDEX_IDLE;col<=COLUMN_INDEX_WINDOWS_USER;++col) {
        setToolTip(col,tip);setForeground(col,QBrush(stale?QColor(125,125,125):QColor(35,35,35)));
    }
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
