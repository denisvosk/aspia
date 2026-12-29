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
#include "console/computer_visual.h"
#include "console/clock_display.h"
#include "console/traffic_meter_display.h"
#include "console/display_units.h"
#include "console/live_network.h"
#include <QHeaderView>

#include <QCollator>
#include <QDateTime>
#include <QCoreApplication>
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
    setIcon(COLUMN_INDEX_NAME, computerPresenceIcon(-1));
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

void ComputerItem::setDesktopState(uint32_t state, bool active, qint64 changed_at,
                                  qint64 observed_at, bool stale, bool input_known, qint64 elapsed)
{
    const auto presentation = desktopPresentation(state, active, input_known,
        changed_at, observed_at, stale, observed_at + elapsed);
    setIcon(COLUMN_INDEX_DESKTOP, presentation.icon);
    setText(COLUMN_INDEX_DESKTOP, presentation.text);
    setToolTip(COLUMN_INDEX_DESKTOP, presentation.tooltip);
}

void ComputerItem::clearMonitoring()
{
    for(int col=COLUMN_INDEX_IDLE;col<=COLUMN_INDEX_PRIVATE_PROCESS;++col) {
        setText(col,QCoreApplication::translate("ComputerItem","No data"));
        setToolTip(col,QString());
        setData(col,Qt::UserRole,QVariant());
    }
}

void ComputerItem::setMonitoring(const proto::system_info::MonitoringReport& report, bool stale, qint64 received, qint64 age)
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
    const auto* reason = unavailableActivity(
        session ? session->desktop_state() : 0, stale, session != nullptr, session && session->input_known());
    const bool known_input = !reason;
    const auto unavailable = reason ? QCoreApplication::translate("ComputerItem", reason) : QString();
    const bool estimated = known_input && session && session->input_from_wts();
    if(session) {
        // Advance the last observed idle time only while this snapshot is fresh.
        // A new Host sample corrects the estimate if input happened between polls.
        const qint64 elapsed_seconds = stale ? 0 : qBound<qint64>(0,age,60);
        const quint64 idle_seconds = session->idle_ms() / 1000 + elapsed_seconds;
        inactive = known_input && idle_seconds >= 600;
        setDesktopState(session->desktop_state(), known_input && !inactive,
            session->state_changed_at(), sample.time_utc(), stale, known_input, elapsed_seconds);
        setText(COLUMN_INDEX_WINDOWS_USER,QString::fromStdString(session->user_name()));
        const QString elapsed = elapsedLabel(static_cast<qint64>(idle_seconds));
        QString activity = unavailable;
        if (known_input) {
            activity = inactive ? QCoreApplication::translate("ComputerItem", "No activity - %1").arg(elapsed) :
                idle_seconds < 60 ? QCoreApplication::translate("ComputerItem", "Now") : elapsed;
            if (estimated) activity.prepend(QStringLiteral("~ "));
        }
        setText(COLUMN_INDEX_IDLE, activity);
        setData(COLUMN_INDEX_IDLE,Qt::UserRole,known_input ?
            QVariant::fromValue<qulonglong>(idle_seconds) : QVariant());
    } else {
        setDesktopState(0);
        setText(COLUMN_INDEX_IDLE,unavailable);setText(COLUMN_INDEX_WINDOWS_USER,unknown);
        setData(COLUMN_INDEX_IDLE,Qt::UserRole,QVariant());
    }
    setText(COLUMN_INDEX_CPU,sample.cpu_known()?QStringLiteral("%1%").arg(sample.cpu_permille()/10.0,0,'f',1):unknown);
    setData(COLUMN_INDEX_CPU,Qt::UserRole,int(sample.cpu_permille()));
    setText(COLUMN_INDEX_RAM, sample.ram_total() ? displayBytes(sample.ram_used()) + QStringLiteral(" / ") + displayBytes(sample.ram_total()) : unknown);
    setData(COLUMN_INDEX_RAM,Qt::UserRole,QVariant::fromValue<qulonglong>(sample.ram_used()));
    quint64 rx=0,tx=0;for(const auto& nic:sample.network()){rx+=nic.rx_bytes();tx+=nic.tx_bytes();}
    const auto setRate=[&](int column,quint64 bytes,quint32 ms,bool partial){
        QString label=ms?live::speed(bytes,ms):unknown;
        if(ms && partial)label+=QLatin1Char('*');
        setText(column,label);
        setTextAlignment(column,Qt::AlignVCenter|Qt::AlignRight);
        setData(column,Qt::UserRole,ms && !stale ?
            QVariant::fromValue<qulonglong>(live::rate(bytes,ms)):QVariant());
    };
    setRate(COLUMN_INDEX_RX,rx,sample.network_known()?sample.duration_ms():0,false);
    setRate(COLUMN_INDEX_TX,tx,sample.network_known()?sample.duration_ms():0,false);
    const qint64 host=sample.host_time_utc() ? sample.host_time_utc() : sample.time_utc();
    const qint64 router=sample.router_time_utc();
    const qint64 offset=host-(common::monitor_clock::valid(router)?router:received);
    QString tip=clockComparison(host,received,router);
    if (stale) tip+=QLatin1Char('\n')+QCoreApplication::translate("ComputerItem","Data is stale.");
    QString meter_tip=tip;
    if(sample.has_meter() || sample.has_traffic()) {
        if(age>=0)meter_tip+=QLatin1Char('\n')+QCoreApplication::translate("ComputerItem","Received %1 s ago").arg(age);
        meter_tip+=QLatin1Char('\n')+trafficMeterDisplay(sample);
    }
    for(int col=COLUMN_INDEX_IDLE;col<=COLUMN_INDEX_WINDOWS_USER;++col) {
        setToolTip(col,col>=COLUMN_INDEX_CPU && col<=COLUMN_INDEX_TX?meter_tip:tip);
        setForeground(col,QBrush(stale?QColor(125,125,125):QColor(35,35,35)));
    }
    const auto& net=report.live_network();
    const auto ms=report.has_live_network() && !stale ? sample.traffic().observed_ms() : 0u;
    const bool partial=sample.traffic().incomplete();
    const auto lane=[&](int first,const proto::system_info::NetworkLane& n,const QColor& color){
        setRate(first,n.rx(),ms,partial);
        setRate(first+1,n.tx(),ms,partial);
        const auto dash=QStringLiteral("—");
        const auto label=!ms?unknown:(!n.rx() && !n.tx())?dash:
            !net.processes()?unknown:live::name(n.top(),false);
        setText(first+2,label);
        QString detail=meter_tip;
        if(ms)detail=live::details(n,net,ms,partial)+QLatin1Char('\n')+meter_tip;
        else if(!stale && sample.has_traffic())
            detail=QCoreApplication::translate("LiveNetwork", "Host has no directional breakdown.")+QLatin1Char('\n')+meter_tip;
        if(first==COLUMN_INDEX_PRIVATE_RX)
            detail=QCoreApplication::translate("LiveNetwork", "Other private subnets. A locally terminated VPN may show only tunnel traffic.")+QLatin1Char('\n')+detail;
        for(int col=first;col<=first+2;++col){
            setToolTip(col,detail);
            setForeground(col,QBrush(!ms?QColor(125,125,125):color));
        }
    };
    lane(COLUMN_INDEX_WAN_RX,net.wan(),QColor(160,73,10));
    lane(COLUMN_INDEX_LAN_RX,net.lan(),QColor(25,94,152));
    lane(COLUMN_INDEX_PRIVATE_RX,net.other(),QColor(109,73,145));
    if (inactive) setForeground(COLUMN_INDEX_IDLE, QBrush(QColor(165, 75, 30)));
    if (!stale && common::monitor_clock::warning(offset)) {
        setText(COLUMN_INDEX_IDLE,text(COLUMN_INDEX_IDLE)+QStringLiteral("  [")+clockDifference(offset)+QLatin1Char(']'));
        setForeground(COLUMN_INDEX_IDLE,QBrush(QColor(190,44,30)));
    }
    QString explanation;
    if (known_input) {
        explanation = QCoreApplication::translate("ComputerItem",
            "Time since the last mouse or keyboard input. Inactive after 10 minutes.");
        if (estimated)
            explanation += QLatin1Char('\n') + QCoreApplication::translate("ComputerItem",
                "Approximate time from Windows. No recent reading from the Host tray app.");
    } else if (!stale && session) {
        if (session->desktop_state() == proto::HostStatus::DESKTOP_SIGNED_OUT)
            explanation = toolTip(COLUMN_INDEX_DESKTOP);
        else if (session->desktop_state() != proto::HostStatus::DESKTOP_DISCONNECTED)
            explanation = QCoreApplication::translate("ComputerItem",
                "Host did not report a valid last input time for this Windows session.");
    }
    if (!explanation.isEmpty()) explanation += QLatin1Char('\n');
    setToolTip(COLUMN_INDEX_IDLE, text(COLUMN_INDEX_IDLE) + QLatin1Char('\n') + explanation + tip);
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
    const auto* other_item = dynamic_cast<const ComputerItem*>(&other);
    if (!other_item) return QTreeWidgetItem::operator<(other);

    const int column = treeWidget() ? treeWidget()->sortColumn() : COLUMN_INDEX_NAME;
    QCollator collator;
    collator.setCaseSensitivity(Qt::CaseInsensitive);
    collator.setNumericMode(true);
    int comparison = 0;
    switch (column)
    {
        case COLUMN_INDEX_IDLE:
        case COLUMN_INDEX_CPU:
        case COLUMN_INDEX_RAM:
        case COLUMN_INDEX_RX:
        case COLUMN_INDEX_TX:
        case COLUMN_INDEX_WAN_RX:
        case COLUMN_INDEX_WAN_TX:
        case COLUMN_INDEX_LAN_RX:
        case COLUMN_INDEX_LAN_TX:
        case COLUMN_INDEX_PRIVATE_RX:
        case COLUMN_INDEX_PRIVATE_TX:
        {
            const auto left = data(column, Qt::UserRole);
            const auto right = other.data(column, Qt::UserRole);
            if (left.isValid() != right.isValid()) {
                // Qt reverses this comparison for descending sort. Unknown is always last.
                const bool descending=treeWidget() && treeWidget()->header()->sortIndicatorOrder()==Qt::DescendingOrder;
                return descending ? right.isValid() : left.isValid();
            }
            if (left.toULongLong() != right.toULongLong())
                return left.toULongLong() < right.toULongLong();
            break;
        }
        case COLUMN_INDEX_MARKED:
            comparison = static_cast<int>(checkState(column)) - static_cast<int>(other.checkState(column));
            break;
        case COLUMN_INDEX_CREATED:
            if (computer_->create_time() != other_item->computer_->create_time())
                return computer_->create_time() < other_item->computer_->create_time();
            break;
        case COLUMN_INDEX_MODIFIED:
            if (computer_->modify_time() != other_item->computer_->modify_time())
                return computer_->modify_time() < other_item->computer_->modify_time();
            break;
        default:
            comparison = collator.compare(text(column), other.text(column));
            break;
    }
    if (comparison) return comparison < 0;

    // A stable identity tie-break keeps equal live readings and duplicate display
    // names from jumping around when rows are refreshed or rebuilt.
    comparison = collator.compare(text(COLUMN_INDEX_NAME), other.text(COLUMN_INDEX_NAME));
    if (comparison) return comparison < 0;
    comparison = collator.compare(QString::fromStdString(computer_->address()),
                                  QString::fromStdString(other_item->computer_->address()));
    if (comparison) return comparison < 0;
    if (computer_->port() != other_item->computer_->port())
        return computer_->port() < other_item->computer_->port();
    comparison = QString::compare(text(COLUMN_INDEX_NAME), other.text(COLUMN_INDEX_NAME));
    if (comparison) return comparison < 0;
    if (computer_->create_time() != other_item->computer_->create_time())
        return computer_->create_time() < other_item->computer_->create_time();
    return computer_id_ < other_item->computer_id_;
}

} // namespace console
