// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#include "console/support_widget.h"
#include "console/monitoring_request.h"
#include "console/support_history.h"
#include "common/support_policy.h"
#include <QComboBox>
#include <QHeaderView>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QSplitter>
#include <QTableWidget>
#include <QVBoxLayout>

namespace console {
namespace {
using E=proto::system_info::MonitoringEvent;
using O=proto::system_info::SupportObservation;
using Report=proto::system_info::MonitoringReport;
enum Column { Computer,Address,Observe,Filter,Any,Rust,Team,RuDesktop,Kontur,RuDesk,Accepted,Requests,Rdp,Tcp,Status };
QString product(O::Product p)
{
    switch(p) {
    case O::ANYDESK:return QStringLiteral("AnyDesk");
    case O::RUSTDESK:return QStringLiteral("RustDesk");
    case O::TEAMVIEWER:return QStringLiteral("TeamViewer");
    case O::RUDESKTOP:return QStringLiteral("RuDesktop");
    case O::KONTUR:return SupportWidget::tr("Kontur Admin");
    case O::RUDESK:return QStringLiteral("RuDesk");
    case O::RDP:return QStringLiteral("RDP");
    default:return QString();
    }
}
QString stamp(qint64 t) { return QDateTime::fromSecsSinceEpoch(t).toString(QStringLiteral("dd.MM.yyyy HH:mm:ss")); }
QString duration(quint64 s) {
    return QStringLiteral("%1:%2:%3").arg(s/3600,2,10,QLatin1Char('0')).arg(s/60%60,2,10,QLatin1Char('0')).arg(s%60,2,10,QLatin1Char('0'));
}
void setup(QTableWidget* table,const QStringList& headers)
{
    table->setColumnCount(headers.size());
    table->setHorizontalHeaderLabels(headers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setAlternatingRowColors(true);
    table->verticalHeader()->hide();
    table->verticalHeader()->setDefaultSectionSize(24);
    table->horizontalHeader()->setStretchLastSection(true);
    table->resizeColumnsToContents();
}
}

QString SupportWidget::tooltip(const E& e) {
    const auto name=product(e.support().product());
    return name.isEmpty()?describe(e):name+QStringLiteral(" · ")+describe(e);
}
QString SupportWidget::describe(const E& e)
{
    if(e.support().flow_id()) {
        const auto protocol=e.support().udp()?QStringLiteral("UDP"):QStringLiteral("TCP");
        return (e.kind()==E::SUPPORT_TCP_SEEN?tr("%1 flow (WinDivert)"):tr("%1 flow ended")).arg(protocol);
    }
    switch(e.kind()) {
    case E::SUPPORT_RDP_SEEN:return tr("Active RDP session");
    case E::SUPPORT_RDP_GONE:return tr("RDP no longer observed");
    case E::SUPPORT_TCP_SEEN:return tr("TCP observed");
    case E::SUPPORT_TCP_GONE:return tr("TCP no longer observed");
    case E::SUPPORT_ACCEPTED:return tr("Incoming accepted");
    case E::SUPPORT_REQUEST:return tr("Request, result unknown");
    case E::SUPPORT_GAP:return tr("Observation gap");
    case E::SUPPORT_POLICY:return tr("Settings changed");
    default:return {};
    }
}

SupportWidget::SupportWidget(MonitoringController* c,QWidget* parent)
    : QWidget(parent),controller_(c)
{
    controls_=new QWidget(this);
    auto* bar=new QHBoxLayout(controls_);
    bar->setContentsMargins(2,0,2,0);
    period_=new QComboBox(controls_);
    period_->addItem(tr("24 hours"),1);
    period_->addItem(tr("7 days"),7);
    period_->addItem(tr("35 days"),35);
    bar->addWidget(period_);
    auto* reload=new QPushButton(tr("Refresh"),controls_);
    bar->addWidget(reload);
    result_=new QLabel(controls_);
    bar->addWidget(result_);bar->addStretch();
    controls_->hide();
    auto* outer=new QVBoxLayout(this);
    outer->setContentsMargins(4,4,4,4);
    auto* split=new QSplitter(Qt::Vertical,this);
    outer->addWidget(split);
    grid_=new QTableWidget(split);
    setup(grid_,{tr("Computer"),tr("ID / address"),tr("Monitor"),tr("Filter"),tr("Block AnyDesk"),
        tr("Block RustDesk"),tr("Block TeamViewer"),tr("Block RuDesktop"),tr("Block Kontur"),tr("Block RuDesk"),tr("Accepted"),tr("Unclear"),tr("RDP seen"),tr("TCP / UDP"),tr("Host status")});
    grid_->setColumnWidth(Computer,150);
    grid_->setColumnWidth(Address,96);
    grid_->setColumnWidth(Status,340);
    auto* lower=new QWidget(split);
    auto* v=new QVBoxLayout(lower);
    v->setContentsMargins(0,0,0,0);
    details_=new QLabel(lower);
    details_->setTextFormat(Qt::PlainText);details_->setWordWrap(true);
    v->addWidget(details_);
    journal_=new QTableWidget(lower);
    setup(journal_,{tr("Start / observed"),tr("Program"),tr("Event"),tr("End / observed"),tr("Duration"),
        tr("Peer ID"),tr("RDP account"),tr("PID"),tr("Ports: local / remote"),tr("Product log time")});
    for(int col : {0,2,3,9}) journal_->setColumnWidth(col,180);
    journal_->setColumnWidth(1,146);journal_->setColumnWidth(2,228);
    journal_->setColumnWidth(7,78);
    v->addWidget(journal_);
    auto* hint=new QLabel(tr("TCP/UDP activity does not prove a login. ~ is observed duration. A dash means no data. Blocking covers standard installations only."),lower);
    hint->setWordWrap(true);v->addWidget(hint);
    split->setSizes({340,260});
    connect(reload,&QPushButton::clicked,this,&SupportWidget::refresh);
    connect(period_,QOverload<int>::of(&QComboBox::currentIndexChanged),this,[this]{refresh();});
    connect(grid_,&QTableWidget::cellChanged,this,&SupportWidget::change);
    connect(grid_,&QTableWidget::currentCellChanged,this,[this]{updateLog();});
    connect(c,&MonitoringController::resultChanged,this,[this](const QString& key){
        if(!isVisible())return;
        for(int i=0;i<targets_.size();++i) if(targets_[i].key==key){
            updateRow(i);if(i==grid_->currentRow())updateLog();
        }
    });
}

qint64 SupportWidget::from() const {
    return QDateTime::currentSecsSinceEpoch()-qint64(period_->currentData().toInt())*86400;
}
void SupportWidget::refresh() {
    controller_->setHistoryFrom(from());
    if(controller_->isHistoryEnabled())controller_->refresh(true);
    else controller_->setHistoryEnabled(true);
    for(int r=0;r<targets_.size();++r)updateRow(r);
    updateLog();
}
void SupportWidget::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);refresh();
}
void SupportWidget::hideEvent(QHideEvent* event) {
    controller_->setHistoryEnabled(false);
    QWidget::hideEvent(event);
}

void SupportWidget::setTargets(const QVector<InventoryTarget>& targets)
{
    const int row=grid_->currentRow();
    const QString key=row>=0 && row<targets_.size()?targets_[row].key:QString();
    QSignalBlocker block(grid_);
    targets_.clear();
    QSet<QString> seen;
    for(const auto& t:targets)if(!seen.contains(t.key)){seen.insert(t.key);targets_.append(t);}
    grid_->clearContents();grid_->setRowCount(targets_.size());
    int selected=0;
    for(int r=0;r<targets_.size();++r) {
        if(targets_[r].key==key)selected=r;
        for(int i=0;i<grid_->columnCount();++i)grid_->setItem(r,i,new QTableWidgetItem);
        if(isVisible())updateRow(r);
    }
    if(!targets_.isEmpty())grid_->setCurrentCell(selected,Computer);
    if(isVisible())updateLog();
}
void SupportWidget::selectEndpoint(const QString& key) {
    for(int r=0;r<targets_.size();++r)if(targets_[r].key==key){grid_->setCurrentCell(r,Computer);break;}
}

void SupportWidget::updateRow(int row)
{
    QSignalBlocker block(grid_);
    const auto& t=targets_[row];
    auto report=controller_->latest(t.key);
    const auto& state=report.support_state();
    const bool present=report.status()==Report::SUCCESS && report.has_support_state() &&
        !state.settings_error() && state.revision().size()==16;
    const bool editable=present && state.manageable() && !writing_.contains(t.key);
    grid_->item(row,Computer)->setText(t.name);
    grid_->item(row,Address)->setText(t.host_id?QString::number(t.host_id):t.address);
    for(int col=Observe;col<=RuDesk;++col) {
        auto* item=grid_->item(row,col);
        const unsigned bit=col>=Any?1u<<(col-Any):0;
        const bool checked=col==Observe?state.enabled():col==Filter?state.filter_enabled():bool(state.block_mask() & bit);
        item->setFlags(Qt::ItemIsSelectable|Qt::ItemIsEnabled|(editable?Qt::ItemIsUserCheckable:Qt::NoItemFlags));
        item->setData(Qt::CheckStateRole,present?QVariant(int(checked?Qt::Checked:Qt::Unchecked)):QVariant());
        item->setBackground(QBrush());item->setText(QString());
        if(!present||!bit)continue;
        if(state.applied_mask()&bit) {
            item->setText(tr("Rule"));item->setBackground(QColor(255,215,209));
        } else if(checked && state.filter_enabled()) {
            item->setText(tr("Not applied"));item->setBackground(QColor(255,231,173));
        } else if(state.tcp_mask()&bit) {
            item->setText(QStringLiteral("TCP"));item->setBackground(QColor(218,231,255));
        } else if(state.running_mask()&bit) item->setText(tr("Running"));
        else if(state.installed_mask()&bit)item->setText(tr("Installed"));
    }
    const auto h=supportHistory(controller_->markers(t.key),from());
    const bool known=present && controller_->historyReceived(t.key);
    const bool logs=known && (state.log_mask() || h.accepted || h.requests);
    auto count=[&](int col,int n,bool valid) {
        grid_->item(row,col)->setText(valid?QString::number(n):QStringLiteral("—"));
    };
    count(Accepted,h.accepted,logs);count(Requests,h.requests,logs);
    count(Tcp,h.tcp,known && (state.enabled()||h.tcp));
    count(Rdp,h.rdp,known && (state.enabled()||h.rdp));
    QStringList text;
    if(!present)text<< (report.status()==Report::SUCCESS?
        (state.settings_error()?tr("Settings error"):tr("Update Host")):controller_->status(t.key));
    else {
        QStringList rdp;
        for(const auto& user:state.active_rdp_accounts())rdp<<QString::fromStdString(user);
        if(!rdp.isEmpty())text<<tr("RDP at poll: %1").arg(rdp.join(QStringLiteral(", ")));
        if(state.enabled() && state.flow_enabled()) {
            if(state.flow_ready())text<<QStringLiteral("WinDivert FLOW");
            else if(state.flow_error())text<<tr("WinDivert error %1: TCP polling").arg(state.flow_error());
            else text<<tr("Starting WinDivert");
        }
        if(writing_.contains(t.key))text<<tr("Saving...");
        if(!state.manageable())text<<tr("Read only");
        if(state.incomplete() || h.gap || controller_->historyGap(t.key) || report.more())text<<tr("Partial data");
        if(state.filter_error())text<<tr("Filter error %1").arg(state.filter_error());
        if(state.enabled() && !state.log_mask())text<<tr("No product logs");
        text<<QDateTime::fromSecsSinceEpoch(report.current().time_utc()).toString(QStringLiteral("HH:mm:ss"));
    }
    if(!replies_.value(t.key).isEmpty())text.prepend(replies_.value(t.key));
    grid_->item(row,Status)->setText(text.join(QStringLiteral(" · ")));
    grid_->item(row,Status)->setToolTip(grid_->item(row,Status)->text());
}

void SupportWidget::updateLog()
{
    const int row=grid_->currentRow();
    journal_->setRowCount(0);details_->clear();
    if(row<0||row>=targets_.size())return;
    const auto& t=targets_[row];
    const auto report=controller_->latest(t.key);
    const auto h=supportHistory(controller_->markers(t.key),from());
    QStringList sources;
    if(report.support_state().log_mask()&1)sources<<QStringLiteral("AnyDesk");
    if(report.support_state().log_mask()&4)sources<<QStringLiteral("TeamViewer");
    QString heading=tr("Events: %1 · %2 · Available logs: %3").arg(t.name,
        h.rows.isEmpty()?controller_->historyStatus(t.key):tr("%1 events").arg(h.rows.size()),sources.isEmpty()?QStringLiteral("—"):sources.join(QStringLiteral(", ")));
    const int n=std::min(1000,h.rows.size());
    if(n<h.rows.size()) heading+=tr(" · Last %1 of %2").arg(n).arg(h.rows.size());
    details_->setText(heading);
    journal_->setRowCount(n);
    for(int i=0;i<n;++i) {
        const auto& r=h.rows[h.rows.size()-1-i];
        const auto& e=r.marker.event;
        const auto& s=e.support();
        const QString dash=QStringLiteral("—");
        QString length=dash;
        if(r.end)length=QStringLiteral("~")+duration(quint64(r.end-r.marker.utc));
        else if(e.exact_end())length=duration(e.duration_s());
        qint64 begin=0,end=0;bool exact=false;
        const bool interval=supportInterval(r,begin,end,exact);
        QStringList values{stamp(interval?begin:r.marker.utc),product(s.product()),describe(e),
            interval?stamp(end):r.end?stamp(r.end):dash,length,
            QString::fromStdString(s.peer_id()),QString::fromStdString(s.account()),
            s.pid()?QString::number(s.pid()):QString(),
            s.port()?QStringLiteral("%1 / %2").arg(s.local_port()).arg(s.port()):QString(),
            QString::fromStdString(s.log_time())};
        for(int j=0;j<values.size();++j){
            auto* item=new QTableWidgetItem(values[j].isEmpty()?dash:values[j]);
            if(j==2){
                if(e.kind()==E::SUPPORT_ACCEPTED || e.kind()==E::SUPPORT_RDP_SEEN)
                    item->setBackground(QColor(231,211,255));
                if(e.kind()==E::SUPPORT_TCP_SEEN)item->setBackground(QColor(218,231,255));
                if(e.kind()==E::SUPPORT_GAP||e.kind()==E::SUPPORT_REQUEST)item->setBackground(QColor(255,231,173));
            }
            journal_->setItem(i,j,item);
        }
    }
}

void SupportWidget::change(int row,int column)
{
    if(row<0||row>=targets_.size()||column<Observe||column>RuDesk)return;
    const auto t=targets_[row];
    const auto report=controller_->latest(t.key);
    const auto s=report.support_state();
    const auto checked=grid_->item(row,column)->checkState()==Qt::Checked;
    const auto label=grid_->horizontalHeaderItem(column)->text();
    updateRow(row); // display only the last state acknowledged by this Host
    if(report.status()!=Report::SUCCESS||!s.manageable()||writing_.contains(t.key))return;
    proto::system_info::MonitoringRequest query;
    auto* p=query.mutable_support_change();
    p->set_expected_revision(s.revision());
    p->set_enabled(column==Observe?checked:s.enabled());
    unsigned mask=s.block_mask();
    if(column>=Any) {
        unsigned bit=1u<<(column-Any);
        mask=checked?mask|bit:mask&~bit;
    }
    p->set_filter_enabled(column==Filter?checked:(s.filter_enabled()&&mask));
    p->set_block_mask(mask);
    if(!common::support::validChange(s,*p,false)){
        result_->setText(tr("Select programs before enabling the filter."));return;
    }
    QStringList apps;
    for(int col=Any;col<=RuDesk;++col) if(mask&(1u<<(col-Any)))
        apps<<grid_->horizontalHeaderItem(col)->text();
    QString prompt=tr("Computer: %1 (%2)\n%3: %4\nFilter: %5\n%6")
        .arg(t.name,t.host_id?QString::number(t.host_id):t.address,label,
             checked?tr("On"):tr("Off"),p->filter_enabled()?tr("On"):tr("Off"),apps.join(QStringLiteral(", ")));
    QMessageBox dialog(QMessageBox::Question,tr("Apply to one computer?"),prompt,
                       QMessageBox::Yes|QMessageBox::Cancel,this);
    dialog.setTextFormat(Qt::PlainText);
    dialog.setDefaultButton(QMessageBox::Cancel);
    if(dialog.exec()!=QMessageBox::Yes || row>=targets_.size() || targets_[row].key!=t.key ||
       controller_->latest(t.key).support_state().revision()!=s.revision())return;
    writing_.insert(t.key);replies_.remove(t.key);updateRow(row);
    result_->clear();
    auto* req=new MonitoringRequest(t.config,query,[this,key=t.key](const Report& r,const QString& error){
        auto* request=pending_.take(key);
        if(request){request->close();request->deleteLater();}
        writing_.remove(key);
        const bool ok=error.isEmpty()&&r.status()==Report::SUCCESS;
        if(!ok)replies_[key]=!error.isEmpty()?error:r.status()==Report::ACCESS_DENIED?
            tr("Permission denied"):tr("Not saved: refresh settings");
        result_->setText(ok?tr("Saved. Waiting for Host status."):tr("Check the Host status."));
        for(int i=0;i<targets_.size();++i) if(targets_[i].key==key)updateRow(i);
        QTimer::singleShot(5500,this,[this]{if(isVisible())controller_->refresh(true);});
    },this);
    pending_.insert(t.key,req);
    req->begin();
}
} // namespace console
