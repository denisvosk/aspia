// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef CONSOLE_USAGE_PANEL_H
#define CONSOLE_USAGE_PANEL_H
#include "console/monitoring_model.h"
#include "console/live_network.h"
#include "console/monitoring_request.h"
#include "console/program_catalog.h"
#include "console/program_pool.h"
#include <QComboBox>
#include <QDateTime>
#include <QHeaderView>
#include <QHideEvent>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QPainter>
#include <QPushButton>
#include <QStyledItemDelegate>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <algorithm>
#include <array>
#include <optional>
#include <vector>

namespace console::programs {
class UsageBars final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    void paint(QPainter* painter,const QStyleOptionViewItem& opt,const QModelIndex& idx) const override {
        QStyledItemDelegate::paint(painter,opt,idx);
        if(!idx.data(Qt::UserRole).isValid())return;
        const auto rect=opt.rect.adjusted(5,5,-5,-5);
        if(rect.isEmpty())return;
        const int down=qRound(rect.width()*idx.data(Qt::UserRole).toDouble());
        const int total=qRound(rect.width()*idx.data(Qt::UserRole+1).toDouble());
        painter->fillRect(rect,QColor(122,140,151,35));
        painter->fillRect(rect.x(),rect.y(),down,rect.height(),QColor(42,123,184));
        painter->fillRect(rect.x()+down,rect.y(),total-down,rect.height(),QColor(199,99,20));
    }
};

// One short-lived request to the selected host. Neither scrolling the timeline
// nor refreshing the group can cause a repeat transfer of the table.
class UsagePanel final : public QWidget {
    enum Column { Name,Bar,Total,Received,Sent,WanRx,WanTx,LanRx,LanTx,PrivateRx,PrivateTx,Columns };
    struct Row {
        QString label,tip;
        std::array<quint64,Columns> value{};
    };
    std::vector<Row> rows_;
    std::optional<InventoryTarget> target_;
    MonitoringRequest* request_=nullptr;
    QTimer debounce_;
    quint64 generation_=0,observed_ms_=0;
    QTreeWidget* table_;
    QLabel* status_;
    QComboBox* days_;
    QPushButton* refresh_;
    QLineEdit* search_;
    int metric_=Total,sort_=Total;
    bool descending_=true;
public:
    explicit UsagePanel(QWidget* parent):QWidget(parent) {
        auto* layout=new QVBoxLayout(this);
        layout->setContentsMargins(0,0,0,0);layout->setSpacing(2);
        auto* controls=new QHBoxLayout;
        days_=new QComboBox(this);
        days_->addItem(QCoreApplication::translate("UsagePanel", "Last 5 minutes"),0);
        days_->addItem(QCoreApplication::translate("UsagePanel", "Today"),1);days_->addItem(QCoreApplication::translate("UsagePanel", "7 days"),7);days_->addItem(QCoreApplication::translate("UsagePanel", "30 days"),30);
        days_->setToolTip(QCoreApplication::translate("UsagePanel", "Calendar days including today, in the computer's local time."));
        controls->addWidget(days_);
        refresh_=new QPushButton(QCoreApplication::translate("UsagePanel", "Refresh"),this);refresh_->setEnabled(false);
        controls->addWidget(refresh_);
        search_=new QLineEdit(this);search_->setClearButtonEnabled(true);
        search_->setPlaceholderText(QCoreApplication::translate("UsagePanel", "Find program"));search_->setMaximumWidth(195);
        controls->addWidget(search_);
        for(bool receive:{true,false}){
            auto* legend=new QLabel(receive?QCoreApplication::translate("UsagePanel", "↓ Received"):QCoreApplication::translate("UsagePanel", "↑ Sent"),this);
            legend->setStyleSheet(receive?QStringLiteral("color:#2270ad"):QStringLiteral("color:#ad510b"));
            controls->addWidget(legend);
        }
        status_=new QLabel(this);status_->setTextFormat(Qt::PlainText);
        status_->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        controls->addWidget(status_,1);layout->addLayout(controls);
        table_=new QTreeWidget(this);table_->setRootIsDecorated(false);
        table_->setAlternatingRowColors(true);table_->setUniformRowHeights(true);
        table_->setMinimumHeight(124);table_->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
        table_->setHeaderLabels({QCoreApplication::translate("UsagePanel", "Program"),QCoreApplication::translate("UsagePanel", "Comparison"),QCoreApplication::translate("UsagePanel", "Total"),QCoreApplication::translate("UsagePanel", "Total ↓"),QCoreApplication::translate("UsagePanel", "Total ↑"),
            QStringLiteral("WAN ↓"),QStringLiteral("WAN ↑"),QStringLiteral("LAN ↓"),QStringLiteral("LAN ↑"),
            QCoreApplication::translate("UsagePanel", "Other ↓"),QCoreApplication::translate("UsagePanel", "Other ↑")});
        auto* header=table_->header();
        header->setStretchLastSection(false);header->setSectionsClickable(true);
        header->setSortIndicatorShown(true);header->setSortIndicator(sort_,Qt::DescendingOrder);
        const auto fm=header->fontMetrics();
        table_->setColumnWidth(Name,fm.horizontalAdvance(QStringLiteral("aspia_host_service.exe"))+38);
        header->setMinimumSectionSize(64);header->setSectionResizeMode(Bar,QHeaderView::Stretch);
        table_->setItemDelegateForColumn(Bar,new UsageBars(table_));
        for(int i=Total;i<Columns;++i){
            table_->setColumnWidth(i,qMax(fm.horizontalAdvance(table_->headerItem()->text(i))+26,
                                         fm.horizontalAdvance(QStringLiteral("1 023.9 MB"))+16));
            table_->headerItem()->setTextAlignment(i,Qt::AlignRight|Qt::AlignVCenter);
            table_->headerItem()->setToolTip(i,i>=PrivateRx?
                QCoreApplication::translate("UsagePanel", "Other private subnets. A locally terminated VPN may show only tunnel traffic."):
                QCoreApplication::translate("UsagePanel", "Click to rank and compare programs by this column."));
        }
        layout->addWidget(table_,1);
        connect(header,&QHeaderView::sectionClicked,this,[this](int col){
            if(col==Bar)col=Total;
            descending_=sort_==col?!descending_:col!=Name;
            sort_=col;if(col>=Total)metric_=col;
            render();
        });
        debounce_.setSingleShot(true);
        connect(&debounce_,&QTimer::timeout,this,[this](){fetch();});
        connect(days_,QOverload<int>::of(&QComboBox::currentIndexChanged),this,[this](){reload();});
        connect(refresh_,&QPushButton::clicked,this,[this](){reload();});
        connect(search_,&QLineEdit::textChanged,this,[this](){render();});
        message(QCoreApplication::translate("UsagePanel", "Select a computer"));
    }
    void denyAccess(){
        cancel();rows_.clear();table_->clear();refresh_->setEnabled(bool(target_));
        message(QCoreApplication::translate("UsagePanel", "Access denied"));
    }
    void setTarget(const InventoryTarget* target) {
        if(!target && !target_)return;
        if(target && target_ && target->key==target_->key && sameAccess(target->config,target_->config))return;
        target_.reset();
        if(target)target_=*target;
        reload();
    }
    ~UsagePanel() override {cancel();}
protected:
    void hideEvent(QHideEvent* e) override {
        setTarget(nullptr);QWidget::hideEvent(e);
    }
private:
    void message(const QString& text){status_->setText(text);status_->setToolTip(text.toHtmlEscaped());}
    void cancel(){
        ++generation_;debounce_.stop();
        if(request_){request_->close();request_->deleteLater();request_=nullptr;}
    }
    void reload(){
        cancel();rows_.clear();table_->clear();refresh_->setEnabled(false);
        if(!target_){message(QCoreApplication::translate("UsagePanel", "Select a computer"));return;}
        message(QCoreApplication::translate("UsagePanel", "Loading…"));debounce_.start(180);
    }
    void fetch(){
        if(!isVisible() || !target_){setTarget(nullptr);return;}
        using Report=proto::system_info::MonitoringReport;
        proto::system_info::MonitoringRequest query;
        query.set_program_days(days_->currentData().toUInt());
        query.set_program_recent(!query.program_days());
        request_=new MonitoringRequest(target_->config,query,
            [this,token=generation_](const Report& report,const QString& error){
                if(token!=generation_)return;
                cancel();refresh_->setEnabled(true);
                if(!error.isEmpty()){message(error);return;}
                if(report.status()==Report::ACCESS_DENIED){message(QCoreApplication::translate("UsagePanel", "Access denied"));return;}
                if(report.status()!=Report::SUCCESS){message(QCoreApplication::translate("UsagePanel", "Report unavailable"));return;}
                if(!report.has_program_usage()){message(QCoreApplication::translate("UsagePanel", "Host does not support this report."));return;}
                const auto& usage=report.program_usage();
                if(!usage.enabled()){message(QCoreApplication::translate("UsagePanel", "Application catalog disabled on Host."));return;}
                for(const auto& item:usage.apps()){
                    const auto name=safe(QString::fromStdString(item.exe()));
                    add(name,item,name==QStringLiteral("System")?
                        QCoreApplication::translate("UsagePanel", "Windows system traffic, including possible SMB transfers."):
                        QCoreApplication::translate("UsagePanel", "All instances with this executable name."));
                }
                add(QCoreApplication::translate("UsagePanel", "Other programs"),usage.other(),QCoreApplication::translate("UsagePanel", "Programs outside the size limit of this report."));
                add(QCoreApplication::translate("UsagePanel", "Unresolved"),usage.unknown(),QCoreApplication::translate("UsagePanel", "Traffic without a reliable program name."));
                observed_ms_=usage.observed_ms();
                const auto end=QDate::fromJulianDay(usage.through_day());
                auto text=QCoreApplication::translate("UsagePanel", "%1 – %2  ·  Observed: %3 of %4 days (%5)  ·  Received at %6")
                    .arg(end.addDays(1-int(usage.days())).toString(QStringLiteral("dd.MM.yyyy")),
                         end.toString(QStringLiteral("dd.MM.yyyy")))
                    .arg(usage.observed_days()).arg(usage.days())
                    .arg(monitoringDuration(usage.observed_ms()/1000),QTime::currentTime().toString(QStringLiteral("HH:mm:ss")));
                if(usage.recent())text=QCoreApplication::translate("UsagePanel", "Observed: %1 s · 5 s samples · Received at %2")
                    .arg(observed_ms_/1000).arg(QTime::currentTime().toString(QStringLiteral("HH:mm:ss")));
                if(rows_.empty())text=QCoreApplication::translate("UsagePanel", "No traffic recorded. ")+text;
                if(usage.partial())text=QCoreApplication::translate("UsagePanel", "Incomplete data. ")+text;
                if(usage.storage_issue())text=QCoreApplication::translate("UsagePanel", "History storage error. ")+text;
                message(text);render();
            },this);
        request_->begin();
    }
    void add(const QString& name,const proto::system_info::ProgramAmount& a,const QString& tip){
        Row row{name,tip,{}};
        auto& v=row.value;
        v[WanRx]=a.wan_rx();v[WanTx]=a.wan_tx();v[LanRx]=a.lan_rx();v[LanTx]=a.lan_tx();
        v[PrivateRx]=a.private_rx();v[PrivateTx]=a.private_tx();
        v[Received]=sum(sum(v[WanRx],v[LanRx]),v[PrivateRx]);
        v[Sent]=sum(sum(v[WanTx],v[LanTx]),v[PrivateTx]);
        v[Total]=sum(v[Received],v[Sent]);
        if(v[Total])rows_.push_back(std::move(row));
    }
    void render(){
        const auto filter=search_->text().trimmed();
        auto* header=table_->header();
        header->setSortIndicator(sort_,descending_?Qt::DescendingOrder:Qt::AscendingOrder);
        const auto title=table_->headerItem()->text(metric_);
        table_->headerItem()->setToolTip(Bar,QCoreApplication::translate("UsagePanel", "Relative to the largest visible value. Click here for total traffic."));
        table_->headerItem()->setText(Bar,QCoreApplication::translate("UsagePanel", "Comparison")+QStringLiteral(": ")+title);
        std::sort(rows_.begin(),rows_.end(),[this](const Row& a,const Row& b){
            if(sort_==Name)return descending_?a.label>b.label:a.label<b.label;
            if(a.value[sort_]==b.value[sort_])return a.label<b.label;
            return descending_?a.value[sort_]>b.value[sort_]:a.value[sort_]<b.value[sort_];
        });
        quint64 maximum=1;
        Row totals{filter.isEmpty()?QCoreApplication::translate("UsagePanel", "All programs"):QCoreApplication::translate("UsagePanel", "Matching programs"),{},{}};
        int visible=0;
        for(const auto& row:rows_)if(row.label.contains(filter,Qt::CaseInsensitive)){
            maximum=(std::max)(maximum,row.value[metric_]);++visible;
            for(int i=Total;i<Columns;++i)totals.value[i]=sum(totals.value[i],row.value[i]);
        }
        table_->setUpdatesEnabled(false);
        table_->clear();
        const auto insert=[&](const Row& row,bool subtotal){
            const auto& v=row.value;
            auto* item=new QTreeWidgetItem(table_);
            item->setText(Name,row.label);item->setToolTip(Name,row.label.toHtmlEscaped()+QLatin1Char('\n')+row.tip);
            if(subtotal){
                auto font=table_->font();font.setBold(true);
                for(int i=0;i<Columns;++i)item->setFont(i,font);
            }else{
                const auto down=metric_==Total?v[Received]:
                    (metric_==Sent || metric_==WanTx || metric_==LanTx || metric_==PrivateTx)?0:v[metric_];
                item->setData(Bar,Qt::UserRole,double(down)/maximum);
                item->setData(Bar,Qt::UserRole+1,double(v[metric_])/maximum);
                item->setToolTip(Bar,title+QStringLiteral(": ")+monitoringBytes(v[metric_]));
            }
            for(int i=Total;i<Columns;++i){
                item->setTextAlignment(i,Qt::AlignVCenter|Qt::AlignRight);
                item->setText(i,monitoringBytes(v[i]));
                QString tip=table_->headerItem()->text(i)+QStringLiteral(": ")+
                    QLocale().toString(v[i])+QLatin1Char(' ')+QCoreApplication::translate("MonitoringWidget","B");
                if(observed_ms_)tip+=QLatin1Char('\n')+QCoreApplication::translate("UsagePanel", "Average while observed: %1")
                    .arg(live::speed(v[i],observed_ms_));
                item->setToolTip(i,tip);
                if(!v[i])item->setForeground(i,QBrush(QColor(132,137,142)));
                else if(i!=Total){
                    const bool receive=i==Received || i==WanRx || i==LanRx || i==PrivateRx;
                    item->setForeground(i,QBrush(receive?QColor(29,98,165):QColor(167,76,8)));
                }
            }
        };
        if(visible>1)insert(totals,true);
        for(const auto& row:rows_)if(row.label.contains(filter,Qt::CaseInsensitive))insert(row,false);
        if(target_ && !rows_.empty() && !table_->topLevelItemCount()){
            auto* empty=new QTreeWidgetItem(table_);
            empty->setText(Name,QCoreApplication::translate("UsagePanel", "Nothing found"));
            empty->setFirstColumnSpanned(true);
        }
        table_->setUpdatesEnabled(true);
    }
};
}
#endif
