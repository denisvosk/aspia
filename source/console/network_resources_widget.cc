// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#include "console/network_resources_widget.h"
#include "console/network_resources_model.h"
#include "console/network_resources_request.h"
#include "common/network_resources_policy.h"
#include "qt_base/frozen_tree_column.h"
#include <QApplication>
#include <QButtonGroup>
#include <QClipboard>
#include <QComboBox>
#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QSaveFile>
#include <QSettings>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStyle>
#include <QTabWidget>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QSet>
#include <algorithm>
namespace console {
namespace {
using Report=proto::system_info::NetworkResourcesReport;
using Query=proto::system_info::NetworkResourcesRequest;
constexpr int kMaxPages=32;
constexpr qint64 kGroupBytes=32*1024*1024;
QString text(const std::string& value){return QString::fromUtf8(value.data(),int(value.size()));}
bool sameAuth(const client::Config& a,const client::Config& b) {
    if(a.address_or_id!=b.address_or_id||a.port!=b.port||a.username!=b.username||a.password!=b.password||
       a.router_config.has_value()!=b.router_config.has_value())return false;
    if(!a.router_config)return true;
    const auto& x=*a.router_config;const auto& y=*b.router_config;
    return x.address==y.address&&x.port==y.port&&x.username==y.username&&x.password==y.password;
}
QString onlineText(int value){return value>0?QObject::tr("Online"):value==0?QObject::tr("Offline"):QObject::tr("Unknown");}
void prepareTree(QTreeWidget* tree) {
    tree->setRootIsDecorated(false);tree->setUniformRowHeights(true);tree->setAlternatingRowColors(true);
    tree->header()->setSectionsMovable(true);tree->setSortingEnabled(false);
}
}
NetworkResourcesWidget::NetworkResourcesWidget(QWidget* parent):QWidget(parent) {
    auto* layout=new QVBoxLayout(this);layout->setContentsMargins(0,0,0,0);
    controls_=new QWidget(this);auto* buttons=new QHBoxLayout(controls_);buttons->setContentsMargins(0,0,0,0);
    refresh_=new QPushButton(tr("Refresh list"),controls_);stop_=new QPushButton(tr("Stop"),controls_);
    auto* servers_button=new QPushButton(tr("File servers..."),controls_);
    auto* export_button=new QPushButton(tr("Export CSV"),controls_);
    for(auto* b:{refresh_,stop_,servers_button,export_button}){b->setFixedHeight(28);buttons->addWidget(b);}buttons->addStretch();
    stop_->setEnabled(false);layout->addWidget(controls_);
    auto* split=new QSplitter(Qt::Vertical,this);layout->addWidget(split);
    computers_=new QTreeWidget(split);prepareTree(computers_);
    computers_->setHeaderLabels({tr("Computer"),tr("ID / address"),tr("Status"),tr("Files found"),tr("Server / account"),tr("Last check")});
    const int widths[]={210,95,95,100,320,240};for(int i=0;i<6;++i)computers_->setColumnWidth(i,widths[i]);
    new qt_base::FrozenTreeColumn(computers_);
    auto* bottom=new QWidget(split);auto* bottom_layout=new QVBoxLayout(bottom);bottom_layout->setContentsMargins(0,4,0,0);
    auto* filter=new QHBoxLayout;
    group_scope_=new QPushButton(tr("Whole group"),bottom);selected_scope_=new QPushButton(tr("Selected computer"),bottom);
    auto* scope=new QButtonGroup(this);scope->setExclusive(true);
    for(auto* b:{group_scope_,selected_scope_}){b->setCheckable(true);b->setFixedHeight(28);scope->addButton(b);filter->addWidget(b);}
    group_scope_->setChecked(true);
    server_filter_=new QComboBox(bottom);server_filter_->setMinimumWidth(130);server_filter_->addItem(tr("All servers"),QString());filter->addWidget(server_filter_);
    search_=new QLineEdit(bottom);search_->setPlaceholderText(tr("Search file, account or computer"));filter->addWidget(search_,1);
    bottom_layout->addLayout(filter);
    auto* tabs=new QTabWidget(bottom);detail_tabs_=tabs;bottom_layout->addWidget(tabs,1);
    connect(tabs,&QTabWidget::currentChanged,this,[this](int index){server_filter_->setVisible(index==0);});
    files_=new QTreeWidget(tabs);prepareTree(files_);
    files_->setHeaderLabels({tr("Computer"),tr("ID"),tr("Server"),tr("File / path"),tr("Network account"),tr("Computer / IP")});
    for(int i=0;i<6;++i)files_->setColumnWidth(i,i==3?420:i==1?70:180);
    files_->setColumnHidden(5,true);files_->setContextMenuPolicy(Qt::CustomContextMenu);
    tabs->addTab(files_,tr("Open files"));
    accounts_=new QTreeWidget(tabs);prepareTree(accounts_);
    accounts_->setHeaderLabels({tr("Computer"),tr("ID"),tr("Server"),tr("Network account"),tr("State"),tr("Windows user"),tr("Share")});
    for(int i=0;i<7;++i)accounts_->setColumnWidth(i,i==1?70:170);
    tabs->addTab(accounts_,tr("Network accounts"));
    details_=new QLabel(bottom);details_->setWordWrap(true);details_->setTextFormat(Qt::PlainText);bottom_layout->addWidget(details_);
    split->setStretchFactor(0,1);split->setStretchFactor(1,3);
    QSettings settings;for(const auto& key:settings.value("NetworkResources/selected-server-endpoints-v1").toStringList())selected_servers_.insert(key);
    computers_->header()->restoreState(settings.value("NetworkResources/computers-v1").toByteArray());
    files_->header()->restoreState(settings.value("NetworkResources/files-v1").toByteArray());
    accounts_->header()->restoreState(settings.value("NetworkResources/accounts-v1").toByteArray());
    for(auto* tree:{computers_,files_,accounts_}) {
        tree->header()->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(tree->header(),&QWidget::customContextMenuRequested,this,[this,tree](const QPoint& point){
            QMenu menu(this);for(int i=1;i<tree->columnCount();++i){auto* a=menu.addAction(tree->headerItem()->text(i));a->setCheckable(true);a->setChecked(!tree->isColumnHidden(i));
                connect(a,&QAction::toggled,this,[tree,i](bool show){tree->setColumnHidden(i,!show);});}
            menu.exec(tree->header()->mapToGlobal(point));});
    }
    connect(servers_button,&QPushButton::clicked,this,&NetworkResourcesWidget::chooseServers);
    connect(refresh_,&QPushButton::clicked,this,&NetworkResourcesWidget::refresh);
    connect(stop_,&QPushButton::clicked,this,&NetworkResourcesWidget::stop);
    connect(export_button,&QPushButton::clicked,this,&NetworkResourcesWidget::exportCsv);
    connect(search_,&QLineEdit::textChanged,this,&NetworkResourcesWidget::showDetails);
    connect(server_filter_,QOverload<int>::of(&QComboBox::currentIndexChanged),this,&NetworkResourcesWidget::showDetails);
    connect(group_scope_,&QPushButton::toggled,this,&NetworkResourcesWidget::showDetails);
    connect(selected_scope_,&QPushButton::toggled,this,&NetworkResourcesWidget::showDetails);
    connect(computers_,&QTreeWidget::itemSelectionChanged,this,[this](){showDetails();emit endpointSelected(selectedKey());});
    connect(computers_,&QTreeWidget::itemDoubleClicked,this,[this](QTreeWidgetItem* item,int){if(item)emit connectRequested(item->data(0,Qt::UserRole).toString());});
    for(auto* tree:{files_,accounts_})connect(tree,&QTreeWidget::itemDoubleClicked,this,[this](QTreeWidgetItem* item,int){
        if(item){const auto key=item->data(0,Qt::UserRole).toString();if(!key.isEmpty())emit connectRequested(key);}});
    connect(files_,&QWidget::customContextMenuRequested,this,&NetworkResourcesWidget::fileMenu);
    details_->setText(tr("Refresh the group. Open-file lists are read from Hosts installed on the file servers; user account metadata is read from workstations."));
}
NetworkResourcesWidget::~NetworkResourcesWidget(){stop();QSettings s;
    s.setValue("NetworkResources/computers-v1",computers_->header()->saveState());
    s.setValue("NetworkResources/files-v1",files_->header()->saveState());s.setValue("NetworkResources/accounts-v1",accounts_->header()->saveState());}
const InventoryTarget* NetworkResourcesWidget::target(const QString& key)const {
    for(const auto& t:targets_)if(t.key==key)return &t;
    for(const auto& t:directory_targets_)if(t.key==key)return &t;
    return nullptr;
}
QVector<InventoryTarget> NetworkResourcesWidget::queryTargets()const {
    QVector<InventoryTarget> values=targets_;QSet<QString> keys;for(const auto& t:values)keys.insert(t.key);
    for(const auto& t:directory_targets_)if(selected_servers_.contains(t.key)&&!keys.contains(t.key)){values.push_back(t);keys.insert(t.key);}
    return values;
}
void NetworkResourcesWidget::setDirectoryTargets(QVector<InventoryTarget> targets) {
    bool auth_changed=false;
    for(const auto& t:targets)for(const auto& old:directory_targets_)if(t.key==old.key&&!sameAuth(t.config,old.config)){auth_changed=true;break;}
    if(auth_changed){stop();reports_.clear();errors_.clear();}
    directory_targets_=std::move(targets);rebuild();
}
void NetworkResourcesWidget::chooseServers(){
    QDialog dialog(this);dialog.setWindowTitle(tr("File servers"));dialog.resize(620,420);
    auto* layout=new QVBoxLayout(&dialog);auto* explanation=new QLabel(tr("Select file-server Hosts from the address book. They are queried regardless of the selected workstation group."),&dialog);
    explanation->setWordWrap(true);layout->addWidget(explanation);
    auto* list=new QTreeWidget(&dialog);list->setRootIsDecorated(false);list->setHeaderLabels({tr("Computer"),tr("ID / address"),tr("Group")});
    list->setColumnWidth(0,250);list->setColumnWidth(1,110);layout->addWidget(list);
    const auto& directory=directory_targets_.isEmpty()?targets_:directory_targets_;
    for(const auto& t:directory){auto* item=new QTreeWidgetItem(list,{t.name,t.host_id?QString::number(t.host_id):t.address,t.group});item->setData(0,Qt::UserRole,t.key);item->setCheckState(0,selected_servers_.contains(t.key)?Qt::Checked:Qt::Unchecked);}
    auto* buttons=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel,&dialog);layout->addWidget(buttons);
    connect(buttons,&QDialogButtonBox::accepted,&dialog,&QDialog::accept);connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
    if(dialog.exec()!=QDialog::Accepted)return;
    stop();selected_servers_.clear();for(int i=0;i<list->topLevelItemCount();++i){auto* item=list->topLevelItem(i);if(item->checkState(0)==Qt::Checked)selected_servers_.insert(item->data(0,Qt::UserRole).toString());}
    QSettings settings;settings.setValue("NetworkResources/selected-server-endpoints-v1",QStringList(selected_servers_.values()));
    reports_.clear();errors_.clear();rebuild();refresh();
}
QString NetworkResourcesWidget::selectedKey()const {auto* item=computers_->currentItem();return item?item->data(0,Qt::UserRole).toString():QString();}
void NetworkResourcesWidget::setTargets(QVector<InventoryTarget> targets) {
    bool changed=targets.size()!=targets_.size();
    for(const auto& t:targets){const auto* old=target(t.key);if(!old||!sameAuth(t.config,old->config)){changed=true;break;}}
    if(changed){stop();reports_.clear();errors_.clear();}
    targets_=std::move(targets);rebuild();
}
void NetworkResourcesWidget::selectEndpoint(const QString& key){for(int i=0;i<computers_->topLevelItemCount();++i){auto* item=computers_->topLevelItem(i);if(item->data(0,Qt::UserRole).toString()==key){computers_->setCurrentItem(item);return;}}}
void NetworkResourcesWidget::setEndpointIdentity(const QString& key,const QString& name,const QStringList& addresses) {
    for(auto* list:{&targets_,&directory_targets_})for(auto& t:*list)if(t.key==key){t.local_name=name;t.local_addresses=addresses;break;}rebuild();
}
void NetworkResourcesWidget::setEndpointStatus(const QString& key,int state){for(auto* list:{&targets_,&directory_targets_})for(auto& t:*list)if(t.key==key){t.online_state=state;break;}rebuild();}
void NetworkResourcesWidget::stop(){collecting_=false;pending_.clear();for(auto& w:running_)if(w->request)delete w->request.data();running_.clear();
    // An explicit close is never replayed. Cancelling the UI cannot undo a server operation already issued.
    if(close_request_)delete close_request_.data();refresh_->setEnabled(true);stop_->setEnabled(false);}
void NetworkResourcesWidget::refresh(){if(collecting_||close_request_)return;collecting_=true;pending_.clear();
    for(const auto& t:queryTargets())if(t.online_state!=0)pending_.enqueue(t);
    refresh_->setEnabled(false);stop_->setEnabled(true);pump();}
void NetworkResourcesWidget::pump(){while(collecting_&&running_.size()<2&&!pending_.isEmpty()) {
    auto w=std::make_shared<Work>();w->target=pending_.dequeue();running_.push_back(w);next(w);}
    if(running_.isEmpty()&&pending_.isEmpty()){collecting_=false;refresh_->setEnabled(true);stop_->setEnabled(false);rebuild();}}
void NetworkResourcesWidget::next(const std::shared_ptr<Work>& work) {
    Query request;request.set_cursor(work->cursor);request.set_limit(128);
    QSet<QString> server_identities;
    for(const auto& t:directory_targets_)if(selected_servers_.contains(t.key)) {
        QStringList names=t.local_addresses;if(!t.local_name.isEmpty())names.push_back(t.local_name);
        if(!t.host_id)names.push_back(t.address);
        for(const auto& name:names){const auto value=common::network_resources::fileServerIdentity(name.toUtf8().toStdString());if(!value.empty())server_identities.insert(QString::fromStdString(value));}
    }
    for(const auto& name:server_identities) {if(request.file_servers_size()>=64||request.ByteSizeLong()+name.toUtf8().size()+8>7000)break;request.add_file_servers(name.toUtf8().toStdString());}

    work->request=new NetworkResourcesRequest(work->target.config,request,[this,work](const Report& report,const QString& error){
        work->request=nullptr;++work->pages;
        if(error.isEmpty()&&(report.status()==Report::SUCCESS||report.status()==Report::PARTIAL)) {
            if(!work->cursor){work->report=report;errors_.remove(work->target.key);}
            else {for(const auto& file:report.files()) {
                    bool exists=false;for(const auto& prior:work->report.files())if(prior.backend()==file.backend()&&prior.id()==file.id()){exists=true;break;}
                    if(!exists)*work->report.add_files()=file;
                }
                if(report.status()==Report::PARTIAL)work->report.set_status(Report::PARTIAL);}
            if(report.more()&&report.next_cursor()>work->cursor&&work->pages<kMaxPages&&work->report.ByteSizeLong()<4*1024*1024){
                work->cursor=report.next_cursor();next(work);return;}
            if(report.more()){work->report.set_status(Report::PARTIAL);work->report.add_notes("File list stopped at the bounded page limit");}
            reports_[work->target.key]=work->report;
            for(auto* list:{&targets_,&directory_targets_})for(auto& t:*list)if(t.key==work->target.key){t.online_state=1;if(!report.computer_name().empty())t.local_name=text(report.computer_name());break;}
        } else {errors_[work->target.key]=error.isEmpty()?networkResourceStatus(report.status()):error;
            // An authorization failure must not retain data from an earlier authorized refresh.
            reports_.remove(work->target.key);}
        qint64 bytes=0;for(auto i=reports_.cbegin();i!=reports_.cend();++i)bytes+=qint64(i.value().ByteSizeLong());
        if(bytes>kGroupBytes){reports_.remove(work->target.key);errors_[work->target.key]=tr("Group result limit reached; select a smaller group");}
        running_.removeOne(work);rebuild();pump();
    },this);work->request->begin();
}
void NetworkResourcesWidget::rebuild(){
    const auto selected=selectedKey();QSignalBlocker block(computers_);computers_->clear();
    QHash<QString,int> counts;
    for(auto r=reports_.cbegin();r!=reports_.cend();++r)for(const auto& file:r.value().files())if(file.client_known()){
        const auto key=networkEndpointForClient(text(file.client()),directory_targets_.isEmpty()?targets_:directory_targets_);if(!key.isEmpty())++counts[key];}
    for(const auto& t:targets_){auto* item=new QTreeWidgetItem(computers_);item->setData(0,Qt::UserRole,t.key);
        item->setText(0,t.name);item->setText(1,t.host_id?QString::number(t.host_id):t.address);item->setText(2,onlineText(t.online_state));
        item->setText(3,reports_.isEmpty()?QStringLiteral("--"):QString::number(counts.value(t.key)));
        const auto r=reports_.value(t.key);QStringList accounts;
        for(const auto& a:r.accounts()){const auto pair=text(a.server())+QStringLiteral(" / ")+text(a.network_user());if(!accounts.contains(pair))accounts.push_back(pair);}
        item->setText(4,accounts.join(QStringLiteral("; ")));item->setToolTip(4,accounts.join('\n'));
        item->setText(5,errors_.contains(t.key)?errors_.value(t.key):r.collected_at()?networkResourceStatus(r.status())+QStringLiteral(" ")+QDateTime::fromSecsSinceEpoch(r.collected_at()).toString("HH:mm:ss"):tr("Not checked"));
        if(t.key==selected)computers_->setCurrentItem(item);
    }
    QSignalBlocker filter_block(server_filter_);const auto server=server_filter_->currentData().toString();server_filter_->clear();server_filter_->addItem(tr("All servers"),QString());
    for(const auto& t:queryTargets())if(reports_.contains(t.key)&&reports_[t.key].files_available())server_filter_->addItem(t.name,t.key);
    const int index=server_filter_->findData(server);server_filter_->setCurrentIndex(index<0?0:index);showDetails();
}
void NetworkResourcesWidget::showDetails(){
    files_->clear();accounts_->clear();const auto selected=selectedKey();const auto filter=search_->text().trimmed();
    const auto server_filter=server_filter_->currentData().toString();const bool selected_only=selected_scope_->isChecked();
    int unresolved=0, available_servers=0;QSet<QString> notices;
    for(const auto& source:queryTargets()) {
        if(!reports_.contains(source.key))continue;const auto& report=reports_[source.key];
        if(report.files_available())++available_servers;
        if((!selected_only||selected==source.key)&&!errors_.contains(source.key))for(const auto& note:report.notes())notices.insert(text(note));
        if(server_filter.isEmpty()||server_filter==source.key)for(const auto& file:report.files()) {
            const auto key=file.client_known()?networkEndpointForClient(text(file.client()),directory_targets_.isEmpty()?targets_:directory_targets_):QString();
            if(selected_only&&key!=selected)continue;
            if(!selected_only&&!key.isEmpty()&&std::none_of(targets_.cbegin(),targets_.cend(),[&](const auto& t){return t.key==key;}))continue;
            const auto* pc=target(key);const QString name=pc?pc->name:tr("Unmatched computer");
            QStringList values{name,pc?(pc->host_id?QString::number(pc->host_id):pc->address):QString(),source.name,text(file.path()),text(file.user()),text(file.client())};
            if(!filter.isEmpty()&&!values.join(' ').contains(filter,Qt::CaseInsensitive))continue;
            auto* item=new QTreeWidgetItem(files_,values);item->setData(0,Qt::UserRole,key);item->setData(0,Qt::UserRole+1,source.key);
            item->setData(0,Qt::UserRole+2,QByteArray::fromStdString(file.SerializeAsString()));
            if(!pc){++unresolved;item->setToolTip(0,tr("No unique match in this group. Technical name/IP is available in the last column."));}
            item->setToolTip(3,text(file.path()));
        }
        if(selected_only&&source.key!=selected)continue;
        if(!selected_only&&std::none_of(targets_.cbegin(),targets_.cend(),[&](const auto& t){return t.key==source.key;}))continue;
        for(const auto& account:report.accounts()) {
            QString state=account.state()==proto::system_info::NetworkAccount::SAVED?tr("Saved"):tr("Connected");
            QStringList values{source.name,source.host_id?QString::number(source.host_id):source.address,text(account.server()),text(account.network_user()),state,text(account.windows_user()),text(account.share())};
            if(!filter.isEmpty()&&!values.join(' ').contains(filter,Qt::CaseInsensitive))continue;
            auto* item=new QTreeWidgetItem(accounts_,values);item->setData(0,Qt::UserRole,source.key);
        }
    }
    QString summary=tr("Files: %1. Accounts: %2. Unmatched computers: %3.").arg(files_->topLevelItemCount()).arg(accounts_->topLevelItemCount()).arg(unresolved);
    if(!available_servers)summary+=QStringLiteral(" ")+tr("No file-server data received. Select an updated Host using File servers...");
    if(selected_only&&errors_.contains(selected))summary+=QStringLiteral(" ")+errors_[selected];
    const auto list=notices.values();details_->setText(summary);details_->setToolTip(list.join('\n'));
}
void NetworkResourcesWidget::fileMenu(const QPoint& position){auto* item=files_->itemAt(position);if(!item)return;
    const auto key=item->data(0,Qt::UserRole).toString(),server=item->data(0,Qt::UserRole+1).toString();
    proto::system_info::NetworkOpenFile file;if(!file.ParseFromString(item->data(0,Qt::UserRole+2).toByteArray().toStdString()))return;
    QMenu menu(this);auto* connect_action=menu.addAction(tr("Connect to computer"));connect_action->setEnabled(!key.isEmpty());
    auto* locate=menu.addAction(tr("Select computer"));locate->setEnabled(!key.isEmpty());auto* copy=menu.addAction(tr("Copy computer, account and path"));
    menu.addSeparator();auto* close=menu.addAction(tr("Force close file on server..."));close->setEnabled(file.client_known()&&!close_request_&&!collecting_);
    auto* chosen=menu.exec(files_->viewport()->mapToGlobal(position));
    if(chosen==connect_action)emit connectRequested(key);
    else if(chosen==locate){selectEndpoint(key);emit endpointSelected(key);}
    else if(chosen==copy)QApplication::clipboard()->setText(item->text(0)+QStringLiteral("\n")+text(file.client())+QStringLiteral("\n")+text(file.user())+QStringLiteral("\n")+text(file.path()));
    else if(chosen==close)closeFile(server,file);
}
void NetworkResourcesWidget::closeFile(const QString& server_key,const proto::system_info::NetworkOpenFile& file){
    const auto* server=target(server_key);if(!server||close_request_||collecting_)return;
    const auto source=*server;
    const auto question=tr("Close this file handle on %1?\n\nComputer: %2\nAccount: %3\nFile: %4\n\nUnsaved changes may be lost. The application is not terminated and may reconnect.")
        .arg(server->name,text(file.client()),text(file.user()),text(file.path()));
    if(QMessageBox::warning(this,tr("Force close file"),question,QMessageBox::Yes|QMessageBox::Cancel,QMessageBox::Cancel)!=QMessageBox::Yes)return;
    const auto* current=target(server_key);
    if(!current||!sameAuth(source.config,current->config))return;
    Query request;request.set_action(Query::CLOSE_FILE);*request.mutable_close_file()=file;refresh_->setEnabled(false);
    close_request_=new NetworkResourcesRequest(current->config,request,[this,server_key](const Report& report,const QString& error){
        close_request_=nullptr;refresh_->setEnabled(true);
        QMessageBox::information(this,tr("Close file result"),!error.isEmpty()?error:report.status()==Report::SUCCESS?tr("The selected file handle was closed. Refresh the list."):networkResourceStatus(report.status()));
        reports_.remove(server_key);errors_[server_key]=tr("Refresh required after close request");rebuild();
    },this);close_request_->begin();
}
void NetworkResourcesWidget::exportCsv(){auto* tree=detail_tabs_->currentIndex()==0?files_:accounts_;const auto path=QFileDialog::getSaveFileName(this,tr("Export network resources"),detail_tabs_->currentIndex()==0?QStringLiteral("network-files.csv"):QStringLiteral("network-accounts.csv"),QStringLiteral("CSV (*.csv)"));if(path.isEmpty())return;
    QSaveFile out(path);if(!out.open(QIODevice::WriteOnly)){QMessageBox::warning(this,tr("Export failed"),out.errorString());return;}
    out.write("\xEF\xBB\xBF");QStringList header;for(int c=0;c<tree->columnCount();++c)header.push_back(tree->headerItem()->text(c));out.write(inventoryCsvRow(header));
    for(int i=0;i<tree->topLevelItemCount();++i){QStringList row;for(int c=0;c<tree->columnCount();++c)row.push_back(tree->topLevelItem(i)->text(c));out.write(inventoryCsvRow(row));}
    if(!out.commit())QMessageBox::warning(this,tr("Export failed"),out.errorString());
}
}
