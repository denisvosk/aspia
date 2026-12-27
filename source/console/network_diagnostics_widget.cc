// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#include "console/network_diagnostics_widget.h"
#include "console/network_diagnostics_request.h"
#include "console/computer_visual.h"
#include "console/display_units.h"
#include "common/network_diagnostics_policy.h"
#include "qt_base/frozen_tree_column.h"
#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QCollator>
#include <QContextMenuEvent>
#include <QSet>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QGraphicsItem>
#include <QGraphicsScene>
#include <QGraphicsView>
#include <QHeaderView>
#include <QHideEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QSaveFile>
#include <QScrollBar>
#include <QSettings>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStackedWidget>
#include <QTabWidget>
#include <QTimer>
#include <QToolTip>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>
namespace console {
namespace {
using Query=proto::system_info::NetworkDiagnosticsRequest;
using Transfer=proto::system_info::NetworkTransferResult;
using Adapter=proto::system_info::NetworkDiagnosticAdapter;
QString text(const std::string& value){ return QString::fromUtf8(value.data(),int(value.size())); }
QString tooltip(const QString& value){return QStringLiteral("<qt>")+value.toHtmlEscaped().replace(QLatin1Char('\n'),QStringLiteral("<br>"))+QStringLiteral("</qt>");}
QString date(qint64 value){ return value>0?QDateTime::fromSecsSinceEpoch(value).toLocalTime().toString(QStringLiteral("dd.MM.yyyy HH:mm:ss")):QCoreApplication::translate("NetworkDiagnostics","Not tested"); }
// Only one widget may run an active queue: different address books share the same LAN.
QPointer<NetworkDiagnosticsWidget> queue_owner;
constexpr int kSortRole=Qt::UserRole+1;
constexpr int kMapKeyRole=1;
bool sameAuth(const client::Config& a,const client::Config& b){
    if(a.address_or_id!=b.address_or_id||a.port!=b.port||a.username!=b.username||a.password!=b.password||
       a.router_config.has_value()!=b.router_config.has_value())return false;
    if(!a.router_config)return true;
    const auto& x=*a.router_config;const auto& y=*b.router_config;
    return x.address==y.address&&x.port==y.port&&x.username==y.username&&x.password==y.password;
}
class DiagnosticItem final : public QTreeWidgetItem {
public:
    using QTreeWidgetItem::QTreeWidgetItem;
    bool operator<(const QTreeWidgetItem& other)const override {
        const int column=treeWidget()?treeWidget()->sortColumn():0;
        const auto a=data(column,kSortRole),b=other.data(column,kSortRole);
        if(a.isValid()!=b.isValid())return a.isValid();
        if(a.isValid()&&a.toDouble()!=b.toDouble())return a.toDouble()<b.toDouble();
        QCollator collator;collator.setNumericMode(true);collator.setCaseSensitivity(Qt::CaseInsensitive);
        const int order=collator.compare(QTreeWidgetItem::text(column),other.text(column));
        if(order)return order<0;
        return data(0,Qt::UserRole).toString()<other.data(0,Qt::UserRole).toString();
    }
};
void prepare(QTreeWidget* tree){
    tree->setRootIsDecorated(false);tree->setUniformRowHeights(true);tree->setAlternatingRowColors(true);
    tree->setIconSize(QSize(kComputerIconSize,kComputerIconSize));tree->setAllColumnsShowFocus(true);
    tree->setSelectionBehavior(QAbstractItemView::SelectRows);tree->setEditTriggers(QAbstractItemView::NoEditTriggers);
    tree->header()->setStretchLastSection(true);tree->header()->setSectionsMovable(true);
}
}
class NetworkSpeedGraph final : public QWidget {
public:
    explicit NetworkSpeedGraph(QWidget* parent):QWidget(parent){setMinimumHeight(170);setMouseTracking(true);setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Expanding);}
    void setReport(const NetworkDiagnosticReport& report){report_=report;update();}
protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);p.setRenderHint(QPainter::Antialiasing);p.fillRect(rect(),palette().base());
        plot_=QRectF(76,38,std::max(1,width()-100),std::max(1,height()-76));
        const Transfer* data[]={&report_.download(),&report_.upload(),&report_.internet_download()};
        const QColor colors[]={QColor(30,130,185),QColor(35,145,100),QColor(205,130,30)};
        const QString names[]={QCoreApplication::translate("NetworkDiagnostics","LAN receive"),QCoreApplication::translate("NetworkDiagnostics","LAN send"),report_.internet_is_local()?QCoreApplication::translate("NetworkDiagnostics","Update server (local)"):QCoreApplication::translate("NetworkDiagnostics","Internet download")};
        maximum_=1;duration_=1;bool available=false;
        for(const auto* t:data)for(const auto& sample:t->samples())if(sample.duration_ms()){
            maximum_=std::max(maximum_,double(sample.bytes())*8./sample.duration_ms()/1000.);
            duration_=std::max(duration_,double(sample.elapsed_ms())/1000.);available=true;
        }
        // Round the upper tick to 1, 2, 5 or 10 times a power of ten.
        const double magnitude=std::pow(10.,std::floor(std::log10(maximum_)));
        const double scaled=maximum_/magnitude;maximum_=magnitude*(scaled<=1?1:scaled<=2?2:scaled<=5?5:10);
        QFont font=p.font();font.setPixelSize(13);p.setFont(font);
        int legend_x=76;
        for(int i=0;i<3;++i){p.setPen(colors[i]);p.drawLine(legend_x,17,legend_x+18,17);p.setPen(palette().text().color());p.drawText(legend_x+23,22,names[i]);legend_x+=p.fontMetrics().horizontalAdvance(names[i])+52;}
        p.setPen(palette().mid().color());
        for(int tick=0;tick<=5;++tick){const double y=plot_.bottom()-plot_.height()*tick/5.;
            p.drawLine(QPointF(plot_.left(),y),QPointF(plot_.right(),y));p.setPen(palette().text().color());
            p.drawText(QRectF(0,y-9,68,18),Qt::AlignRight|Qt::AlignVCenter,QLocale().toString(maximum_*tick/5.,'f',maximum_<10?1:0));p.setPen(palette().mid().color());
            const double x=plot_.left()+plot_.width()*tick/5.;p.drawLine(QPointF(x,plot_.top()),QPointF(x,plot_.bottom()));
            p.setPen(palette().text().color());p.drawText(QRectF(x-30,plot_.bottom()+7,60,20),Qt::AlignCenter,QLocale().toString(duration_*tick/5.,'f',duration_<5?1:0));p.setPen(palette().mid().color());}
        p.setPen(palette().text().color());p.drawText(4,21,QCoreApplication::translate("NetworkDiagnostics","Mbit/s"));p.drawText(width()-22,height()-10,QCoreApplication::translate("NetworkDiagnostics","s"));
        if(!available){p.drawText(plot_,Qt::AlignCenter,QCoreApplication::translate("NetworkDiagnostics","Run a network test to view speed samples"));return;}
        for(int i=0;i<3;++i){QPainterPath line;bool started=false;double previousEnd=-1;
            for(const auto& s:data[i]->samples()){
                if(!s.duration_ms())continue;
                const double end=double(s.elapsed_ms())/1000.;const double start=std::max(0.,end-double(s.duration_ms())/1000.);
                const double rate=double(s.bytes())*8./s.duration_ms()/1000.;
                const double x1=plot_.left()+start/duration_*plot_.width(),x2=plot_.left()+end/duration_*plot_.width();
                const double y=plot_.bottom()-rate/maximum_*plot_.height();
                if(!s.bytes()){started=false;previousEnd=end;continue;}
                if(!started||start>previousEnd+0.05)line.moveTo(x1,y);else line.lineTo(x1,y);
                line.lineTo(x2,y);started=true;previousEnd=end;
            }p.setPen(QPen(colors[i],2));p.drawPath(line);
        }
    }
    void mouseMoveEvent(QMouseEvent* event) override {
        if(!plot_.contains(event->pos())){QToolTip::hideText();return;}
        const double t=(event->pos().x()-plot_.left())/plot_.width()*duration_;
        QStringList lines;const Transfer* values[]={&report_.download(),&report_.upload(),&report_.internet_download()};
        const QString names[]={QCoreApplication::translate("NetworkDiagnostics","LAN receive"),QCoreApplication::translate("NetworkDiagnostics","LAN send"),report_.internet_is_local()?QCoreApplication::translate("NetworkDiagnostics","Update server (local)"):QCoreApplication::translate("NetworkDiagnostics","Internet download")};
        for(int i=0;i<3;++i)for(const auto& s:values[i]->samples()){
            const double end=double(s.elapsed_ms())/1000.,start=end-double(s.duration_ms())/1000.;
            if(s.duration_ms()&&t>=start&&t<=end){lines<<QStringLiteral("%1: %2 Mbit/s \u00b7 %3").arg(names[i],QLocale().toString(double(s.bytes())*8./s.duration_ms()/1000.,'f',2),displayBytes(s.bytes()));break;}
        }
        if(lines.isEmpty())QToolTip::hideText();else QToolTip::showText(event->globalPos(),lines.join(QLatin1Char('\n')),this);
    }
private:
    NetworkDiagnosticReport report_;
    QRectF plot_;
    double maximum_=1,duration_=1;
};
class NetworkMapView final : public QGraphicsView {
public:
    explicit NetworkMapView(QWidget* parent):QGraphicsView(parent){setScene(new QGraphicsScene(this));setRenderHint(QPainter::Antialiasing);setDragMode(ScrollHandDrag);setTransformationAnchor(AnchorUnderMouse);}
    std::function<void(const QString&)> selected,connected;
    std::function<void(const QString&,const QPoint&)> menu;
    void setData(const NetworkDiagnosticMap& map,const QString& selectedKey){
        scene()->clear();nodes_.clear();QMap<QString,QRectF> rects;
        for(const auto& group:map.groups){scene()->addRect(group.rect,QPen(QColor(210,218,226)),QBrush(QColor(246,248,250)));
            auto* title=scene()->addSimpleText(group.name);title->setPos(group.rect.left()+12,group.rect.top()+8);}
        for(const auto& n:map.nodes)rects[n.id]=n.rect;
        for(const auto& edge:map.edges){if(!rects.contains(edge.from)||!rects.contains(edge.to))continue;
            const auto from=rects[edge.from],to=rects[edge.to];
            const QColor color=edge.health==1?QColor(45,130,85):edge.health==2?QColor(185,65,65):edge.health==0?QColor(180,120,40):QColor(155,165,175);
            auto* line=scene()->addLine(QLineF(from.right(),from.center().y(),to.left(),to.center().y()),QPen(color,1.5));line->setToolTip(tooltip(edge.label));}
        QFont font=this->font();font.setPixelSize(14);QFont bold=font;bold.setBold(true);
        for(const auto& node:map.nodes){auto* box=scene()->addRect(node.rect,QPen(QColor(125,145,165)),QBrush(Qt::white));box->setData(kMapKeyRole,node.endpoint_key);box->setToolTip(tooltip(node.title+QLatin1Char('\n')+node.detail));
            const bool pc=node.kind==NetworkMapNode::Computer;const double inset=pc?30:10;
            if(pc){auto* icon=new QGraphicsPixmapItem(computerPresenceIcon(node.online).pixmap(16,16),box);icon->setPos(node.rect.left()+8,node.rect.top()+10);}
            auto* name=new QGraphicsSimpleTextItem(box);name->setFont(bold);name->setText(QFontMetrics(bold).elidedText(node.title,Qt::ElideRight,int(node.rect.width()-inset-10)));name->setPos(node.rect.left()+inset,node.rect.top()+7);
            auto* detail=new QGraphicsSimpleTextItem(box);detail->setFont(font);detail->setText(QFontMetrics(font).elidedText(node.detail,Qt::ElideRight,int(node.rect.width()-20)));detail->setPos(node.rect.left()+10,node.rect.top()+32);
            if(!node.endpoint_key.isEmpty())nodes_[node.endpoint_key]=box;
        }scene()->setSceneRect(QRectF(QPointF(0,0),map.size));setSelected(selectedKey);
    }
    void setSelected(const QString& key){for(auto i=nodes_.begin();i!=nodes_.end();++i)i.value()->setBrush(i.key()==key?QColor(224,239,253):Qt::white);}
    void fitMap(){fitInView(scene()->sceneRect(),Qt::KeepAspectRatio);}
protected:
    QString keyAt(const QPoint& pos)const{auto* item=itemAt(pos);while(item){const auto key=item->data(kMapKeyRole).toString();if(!key.isEmpty())return key;item=item->parentItem();}return {};}
    void mousePressEvent(QMouseEvent* e)override{const auto key=keyAt(e->pos());if(!key.isEmpty()&&selected)selected(key);QGraphicsView::mousePressEvent(e);}
    void mouseDoubleClickEvent(QMouseEvent* e)override{const auto key=keyAt(e->pos());if(!key.isEmpty()&&connected){connected(key);e->accept();return;}QGraphicsView::mouseDoubleClickEvent(e);}
    void contextMenuEvent(QContextMenuEvent* e)override{const auto key=keyAt(e->pos());if(!key.isEmpty()&&menu){menu(key,e->globalPos());e->accept();}}
    void wheelEvent(QWheelEvent* e)override{const double factor=e->angleDelta().y()>0?1.15:1./1.15;const double scale=transform().m11()*factor;if(scale>=0.15&&scale<=4)QGraphicsView::scale(factor,factor);e->accept();}
private:
    QHash<QString,QGraphicsRectItem*> nodes_;
};
NetworkDiagnosticsWidget::NetworkDiagnosticsWidget(QWidget* parent):QWidget(parent){
    auto* layout=new QVBoxLayout(this);layout->setContentsMargins(0,0,0,0);
    controls_=new QWidget(this);auto* buttons=new QHBoxLayout(controls_);buttons->setContentsMargins(0,0,0,0);buttons->setSpacing(4);
    refresh_=new QPushButton(tr("Refresh parameters"),controls_);test_selected_=new QPushButton(tr("Test selected"),controls_);
    test_list_=new QPushButton(tr("Test list"),controls_);stop_=new QPushButton(tr("Stop"),controls_);
    auto* report=new QPushButton(tr("Report"),controls_);auto* menu=new QMenu(report);
    auto* csv=menu->addAction(tr("Excel (CSV)..."));auto* html=menu->addAction(tr("HTML with map..."));report->setMenu(menu);
    auto* list=new QPushButton(tr("List"),controls_);auto* map=new QPushButton(tr("Map"),controls_);
    auto* group=new QButtonGroup(this);for(auto* b:{list,map}){b->setCheckable(true);group->addButton(b);}list->setChecked(true);
    settings_=new QPushButton(tr("Test settings..."),controls_);
    for(auto* b:{refresh_,test_selected_,test_list_,stop_,report,list,map,settings_}){b->setFixedHeight(28);buttons->addWidget(b);}
    status_=new QLabel(tr("Not running"),controls_);status_->setTextFormat(Qt::PlainText);buttons->addWidget(status_);buttons->addStretch();layout->addWidget(controls_);
    refresh_->setToolTip(tr("Read adapters and available local file servers without transferring test files."));
    test_list_->setToolTip(tr("Test the displayed computers one at a time."));
    splitter_=new QSplitter(Qt::Vertical,this);layout->addWidget(splitter_,1);
    views_=new QStackedWidget(splitter_);
    computers_=new QTreeWidget(views_);prepare(computers_);computers_->setHeaderLabels(networkDiagnosticHeaders());
    computers_->setSelectionMode(QAbstractItemView::ExtendedSelection);computers_->setContextMenuPolicy(Qt::CustomContextMenu);
    const int widths[]={220,90,85,140,175,95,75,125,125,150,230};
    for(int i=0;i<NdColumnCount;++i)computers_->setColumnWidth(i,widths[i]);
    computers_->setSortingEnabled(true);computers_->sortByColumn(NdName,Qt::AscendingOrder);views_->addWidget(computers_);
    new qt_base::FrozenTreeColumn(computers_);
    auto* map_page=new QWidget(views_);auto* map_layout=new QVBoxLayout(map_page);map_layout->setContentsMargins(0,0,0,0);
    auto* map_tools=new QHBoxLayout;auto* fit=new QPushButton(tr("Fit map"),map_page);
    auto* map_hint=new QLabel(tr("Logical connections \302\267 wheel to zoom"),map_page);map_tools->addWidget(fit);map_tools->addWidget(map_hint);map_tools->addStretch();map_layout->addLayout(map_tools);
    map_=new NetworkMapView(map_page);map_layout->addWidget(map_,1);views_->addWidget(map_page);
    auto* bottom=new QWidget(splitter_);auto* lower=new QVBoxLayout(bottom);lower->setContentsMargins(4,4,4,4);lower->setSpacing(4);
    detail_=new QLabel(bottom);detail_->setTextFormat(Qt::PlainText);detail_->setWordWrap(true);detail_->setTextInteractionFlags(Qt::TextSelectableByMouse);lower->addWidget(detail_);
    auto* tabs=new QTabWidget(bottom);lower->addWidget(tabs,1);
    graph_=new NetworkSpeedGraph(tabs);tabs->addTab(graph_,tr("Speed"));
    results_=new QTreeWidget(tabs);prepare(results_);results_->setHeaderLabels({tr("Measurement"),tr("Result"),tr("Target"),tr("Details")});
    for(int i=0;i<4;++i)results_->setColumnWidth(i,i==2?280:i==3?400:170);tabs->addTab(results_,tr("Results"));
    adapters_=new QTreeWidget(tabs);prepare(adapters_);adapters_->setHeaderLabels({tr("Adapter"),tr("State"),tr("Connection"),tr("IP / prefix"),tr("Gateway"),tr("Wi-Fi signal")});
    for(int i=0;i<6;++i)adapters_->setColumnWidth(i,i==0?240:170);tabs->addTab(adapters_,tr("Adapters"));
    splitter_->setStretchFactor(0,2);splitter_->setStretchFactor(1,1);splitter_->setSizes({440,250});
    QSettings settings;computers_->header()->restoreState(settings.value(QStringLiteral("NetworkDiagnostics/columns-v1")).toByteArray());
    splitter_->restoreState(settings.value(QStringLiteral("NetworkDiagnostics/splitter-v1")).toByteArray());
    connect(computers_->header(),&QHeaderView::sectionMoved,this,[this](){if(computers_->header()->visualIndex(0)!=0)computers_->header()->moveSection(computers_->header()->visualIndex(0),0);});
    computers_->header()->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(computers_->header(),&QWidget::customContextMenuRequested,this,[this](const QPoint& point){
        QMenu menu(this);for(int i=1;i<NdColumnCount;++i){auto* a=menu.addAction(computers_->headerItem()->text(i));a->setCheckable(true);a->setChecked(!computers_->isColumnHidden(i));
            connect(a,&QAction::toggled,this,[this,i](bool show){computers_->setColumnHidden(i,!show);});}menu.exec(computers_->header()->mapToGlobal(point));});
    connect(refresh_,&QPushButton::clicked,this,[this](){run(false,false);});
    connect(test_selected_,&QPushButton::clicked,this,[this](){run(true,true);});
    connect(test_list_,&QPushButton::clicked,this,[this](){run(true,false);});
    connect(stop_,&QPushButton::clicked,this,&NetworkDiagnosticsWidget::stop);
    connect(settings_,&QPushButton::clicked,this,&NetworkDiagnosticsWidget::settingsDialog);
    connect(csv,&QAction::triggered,this,[this](){exportReport(false);});connect(html,&QAction::triggered,this,[this](){exportReport(true);});
    connect(list,&QPushButton::clicked,this,[this](){views_->setCurrentIndex(0);});
    connect(map,&QPushButton::clicked,this,[this](){rebuildMap();views_->setCurrentIndex(1);});
    connect(fit,&QPushButton::clicked,this,[this](){map_->fitMap();});
    connect(computers_,&QTreeWidget::itemSelectionChanged,this,[this](){showDetails();updateControls();map_->setSelected(selectedKey());emit endpointSelected(selectedKey());});
    connect(computers_,&QTreeWidget::itemDoubleClicked,this,[this](QTreeWidgetItem* item,int){if(item)emit connectRequested(item->data(0,Qt::UserRole).toString());});
    connect(computers_,&QWidget::customContextMenuRequested,this,[this](const QPoint& point){auto* item=computers_->itemAt(point);if(item)computerMenu(item->data(0,Qt::UserRole).toString(),computers_->viewport()->mapToGlobal(point));});
    map_->selected=[this](const QString& key){selectEndpoint(key);emit endpointSelected(key);};
    map_->connected=[this](const QString& key){emit connectRequested(key);};
    map_->menu=[this](const QString& key,const QPoint& pos){computerMenu(key,pos);};
    showDetails();updateControls();
}
NetworkDiagnosticsWidget::~NetworkDiagnosticsWidget(){
    ++generation_;pending_.clear();if(active_)active_->cancel();if(queue_owner==this)queue_owner.clear();
    QSettings settings;settings.setValue(QStringLiteral("NetworkDiagnostics/columns-v1"),computers_->header()->saveState());
    settings.setValue(QStringLiteral("NetworkDiagnostics/splitter-v1"),splitter_->saveState());
}
void NetworkDiagnosticsWidget::hideEvent(QHideEvent* event){stop();QWidget::hideEvent(event);}
QString NetworkDiagnosticsWidget::selectedKey()const{auto* item=computers_->currentItem();return item?item->data(0,Qt::UserRole).toString():QString();}
QVector<NetworkDiagnosticEntry> NetworkDiagnosticsWidget::entries()const{
    QVector<NetworkDiagnosticEntry> result;result.reserve(targets_.size());
    for(int i=0;i<computers_->topLevelItemCount();++i){const auto key=computers_->topLevelItem(i)->data(0,Qt::UserRole).toString();
        const auto it=std::find_if(targets_.cbegin(),targets_.cend(),[&key](const auto& t){return t.key==key;});if(it==targets_.cend())continue;
        result.push_back({*it,reports_.value(key),errors_.value(key),key==active_key_?(active_test_?tr("Testing..."):tr("Reading...")):QString()});}
    return result;
}
void NetworkDiagnosticsWidget::setTargets(QVector<InventoryTarget> targets){
    bool changed=targets.size()!=targets_.size();QSet<QString> keys;
    for(const auto& t:targets){keys.insert(t.key);const auto old=std::find_if(targets_.cbegin(),targets_.cend(),[&t](const auto& x){return x.key==t.key;});
        if(old==targets_.cend()){changed=true;continue;}if(!sameAuth(t.config,old->config)){reports_.remove(t.key);errors_.remove(t.key);changed=true;}if(t.group!=old->group)changed=true;}
    if(changed)stop();
    // Keep only the current address-book scope; discarded credentials cannot leave cached results behind.
    for(auto i=reports_.begin();i!=reports_.end();)if(!keys.contains(i.key()))i=reports_.erase(i);else ++i;
    for(auto i=errors_.begin();i!=errors_.end();)if(!keys.contains(i.key()))i=errors_.erase(i);else ++i;
    targets_=std::move(targets);rebuild();updateControls();
}
void NetworkDiagnosticsWidget::selectEndpoint(const QString& key){
    const QSignalBlocker blocker(computers_);for(int i=0;i<computers_->topLevelItemCount();++i){auto* item=computers_->topLevelItem(i);
        if(item->data(0,Qt::UserRole).toString()==key){computers_->clearSelection();computers_->setCurrentItem(item);item->setSelected(true);break;}}
    map_->setSelected(key);showDetails();updateControls();
}
void NetworkDiagnosticsWidget::setEndpointStatus(const QString& key,int state){
    for(auto& target:targets_)if(target.key==key){if(target.online_state==state)return;target.online_state=state;break;}rebuild();
}
void NetworkDiagnosticsWidget::stop(){
    const bool was_running=running_;++generation_;pending_.clear();
    if(active_){active_->cancel();active_.clear();}
    if(!active_key_.isEmpty())errors_[active_key_]=tr("Stopped");active_key_.clear();running_=false;
    if(queue_owner==this)queue_owner.clear();
    if(was_running&&controls_){status_->setText(tr("Stopped \302\267 %1/%2").arg(completed_).arg(total_));rebuild();}
    updateControls();
}
QString NetworkDiagnosticsWidget::settingsScope(const InventoryTarget& target,bool individual)const{
    QString identity=individual?target.key:target.group;
    if(!individual&&target.config.router_config){const auto& router=*target.config.router_config;
        identity+=QLatin1Char('|')+QString::fromStdU16String(router.address)+QLatin1Char(':')+QString::number(router.port)+QLatin1Char('|')+QString::fromStdU16String(router.username);}
    const auto digest=QCryptographicHash::hash(identity.toUtf8(),QCryptographicHash::Sha256).toHex();
    return QStringLiteral("NetworkDiagnostics/settings-v1/")+(individual?QStringLiteral("computer/"):QStringLiteral("group/"))+QString::fromLatin1(digest)+QLatin1Char('/');
}
Query NetworkDiagnosticsWidget::queryFor(const InventoryTarget& target,bool test)const{
    QSettings settings;const QString individual=settingsScope(target,true);
    const QString scope=settings.value(individual+QStringLiteral("override"),false).toBool()?individual:settingsScope(target,false);
    Query query;query.set_action(test?Query::RUN_TEST:Query::SNAPSHOT);
    query.set_test_lan(test&&settings.value(scope+QStringLiteral("lan"),true).toBool());
    query.set_test_internet(test&&settings.value(scope+QStringLiteral("internet"),true).toBool());
    const QString share=settings.value(scope+QStringLiteral("share")).toString().trimmed();query.set_preferred_share(share.toUtf8().toStdString());
    if(share.startsWith(QStringLiteral("\\\\"))){const auto server=share.mid(2).section(QLatin1Char('\\'),0,0);if(!server.isEmpty())query.add_file_servers(server.toUtf8().toStdString());}
    return query;
}
void NetworkDiagnosticsWidget::run(bool test,bool selectedOnly){
    if(running_)return;
    if(queue_owner&&queue_owner!=this){status_->setText(tr("A network test is running in another address book"));return;}
    QSet<QString> selected;for(auto* item:computers_->selectedItems())selected.insert(item->data(0,Qt::UserRole).toString());
    for(const auto& entry:entries())if(!selectedOnly||selected.contains(entry.target.key)){
        auto query=queryFor(entry.target,test);if(test&&!query.test_lan()&&!query.test_internet())continue;
        pending_.enqueue({entry.target,std::move(query)});}
    if(pending_.isEmpty()){status_->setText(tr("No computers or tests selected"));return;}
    ++generation_;completed_=0;total_=pending_.size();running_=true;queue_owner=this;updateControls();pump();
}
void NetworkDiagnosticsWidget::pump(){
    if(!running_||active_)return;
    if(pending_.isEmpty()){running_=false;active_key_.clear();if(queue_owner==this)queue_owner.clear();status_->setText(tr("Finished \302\267 %1/%2").arg(completed_).arg(total_));updateControls();return;}
    const Work work=pending_.dequeue();const auto generation=generation_;active_key_=work.target.key;active_test_=work.query.action()==Query::RUN_TEST;
    status_->setText(tr("%1/%2 \302\267 %3").arg(completed_+1).arg(total_).arg(work.target.name));rebuild();
    active_=new NetworkDiagnosticsRequest(work.target.config,work.query,[this,generation,work](const NetworkDiagnosticReport& report,const QString& error){
        if(generation!=generation_||!running_)return;
        active_.clear();active_key_.clear();++completed_;
        const auto existing=std::find_if(targets_.cbegin(),targets_.cend(),[&work](const auto& t){return t.key==work.target.key&&sameAuth(t.config,work.target.config);});
        if(existing!=targets_.cend()){
            if(report.status()==NetworkDiagnosticReport::ACCESS_DENIED){reports_.remove(work.target.key);errors_[work.target.key]=error.isEmpty()?QCoreApplication::translate("NetworkDiagnostics","Access denied"):error;}
            else if(error.isEmpty()){
                reports_[work.target.key]=work.query.action()==Query::SNAPSHOT?networkDiagnosticSnapshotMerge(reports_.value(work.target.key),report):report;errors_.remove(work.target.key);
            }else errors_[work.target.key]=error;
        }
        rebuild();QTimer::singleShot(0,this,[this,generation](){if(generation==generation_)pump();});
    },this);active_->begin();
}
void NetworkDiagnosticsWidget::rebuild(){
    const QString current=selectedKey();QSet<QString> selected;
    for(auto* item:computers_->selectedItems())selected.insert(item->data(0,Qt::UserRole).toString());
    const int scroll=computers_->verticalScrollBar()->value();
    const QSignalBlocker blocker(computers_);computers_->setUpdatesEnabled(false);computers_->setSortingEnabled(false);computers_->clear();
    for(const auto& target:targets_){const auto row=networkDiagnosticRow({target,reports_.value(target.key),errors_.value(target.key),target.key==active_key_?(active_test_?tr("Testing..."):tr("Reading...")):QString()});
        auto* item=new DiagnosticItem(computers_,row.cells);item->setData(0,Qt::UserRole,target.key);
        item->setIcon(NdName,computerPresenceIcon(target.online_state));
        for(int col=0;col<NdColumnCount;++col){item->setData(col,kSortRole,row.sort_values[col]);item->setToolTip(col,tooltip(row.cells[col]));}
        item->setSizeHint(0,QSize(0,std::max(20,computers_->fontMetrics().height()+4)));
        if(target.key==current)computers_->setCurrentItem(item);item->setSelected(selected.contains(target.key));
        const auto& report=reports_[target.key];
        item->setToolTip(NdPing,tooltip(text(report.server_ping().target())+QStringLiteral(" \u00b7 ")+networkPingText(report.server_ping())));
        item->setToolTip(NdReceive,tooltip(text(report.target().share())+QLatin1Char('\n')+text(report.download().detail())));
        item->setToolTip(NdSend,tooltip(text(report.target().share())+QLatin1Char('\n')+text(report.upload().detail())));
        item->setToolTip(NdInternet,tooltip(text(report.internet_url())+QLatin1Char('\n')+text(report.internet_download().detail())));
    }
    computers_->setSortingEnabled(true);computers_->setUpdatesEnabled(true);computers_->verticalScrollBar()->setValue(scroll);
    if(computers_->currentItem()==nullptr&&computers_->topLevelItemCount()){computers_->setCurrentItem(computers_->topLevelItem(0));computers_->topLevelItem(0)->setSelected(true);}
    showDetails();if(views_->currentIndex()==1)rebuildMap();
}
void NetworkDiagnosticsWidget::rebuildMap(){map_->setData(networkDiagnosticMap(entries()),selectedKey());}
void NetworkDiagnosticsWidget::showDetails(){
    const auto key=selectedKey();const auto target=std::find_if(targets_.cbegin(),targets_.cend(),[&key](const auto& t){return t.key==key;});
    results_->clear();adapters_->clear();const auto report=reports_.value(key);graph_->setReport(report);
    if(target==targets_.cend()){detail_->setText(tr("Select a computer"));return;}
    QStringList summary;summary<<target->name;
    if(report.test_started_at())summary<<tr("Test: %1").arg(date(report.test_started_at()));
    if(!report.target().share().empty())summary<<text(report.target().share());
    if(!report.target().windows_user().empty())summary<<text(report.target().windows_user());
    if(!errors_.value(key).isEmpty())summary<<errors_.value(key);
    if(!errors_.value(key).isEmpty()&&report.test_started_at())summary<<tr("Previous results retained");
    detail_->setText(summary.join(QStringLiteral(" \u00b7 ")));
    auto add=[this](const QString& name,const QString& result,const QString& destination,const QString& detail){auto* item=new QTreeWidgetItem(results_,{name,result,destination,detail});for(int i=0;i<4;++i)item->setToolTip(i,tooltip(item->text(i)));};
    auto pingDetail=[](const auto& p){return p.sent()?QCoreApplication::translate("NetworkDiagnostics","%1/%2 replies \302\267 min %3 / max %4 ms").arg(p.received()).arg(p.sent()).arg(QLocale().toString(p.min_ms(),'f',2),QLocale().toString(p.max_ms(),'f',2)):QString();};
    add(tr("Gateway ping"),networkPingText(report.gateway_ping()),text(report.gateway_ping().target()),pingDetail(report.gateway_ping()));
    add(tr("Server ping"),networkPingText(report.server_ping()),text(report.server_ping().target()),pingDetail(report.server_ping()));
    add(tr("Server packet loss"),networkLossText(report.server_ping()),text(report.server_ping().target()),QString());
    auto transferDetail=[](const Transfer& t){QStringList values;if(t.elapsed_ms())values<<QCoreApplication::translate("NetworkDiagnostics","%1 in %2 s").arg(displayBytes(t.bytes()),QLocale().toString(t.elapsed_ms()/1000.,'f',2));
        if(!t.detail().empty())values<<text(t.detail());if(t.windows_error())values<<QCoreApplication::translate("NetworkDiagnostics","Error %1").arg(t.windows_error());return values.join(QStringLiteral(" \u00b7 "));};
    add(tr("LAN receive"),networkTransferText(report.download()),text(report.target().share()),transferDetail(report.download()));
    add(tr("LAN send"),networkTransferText(report.upload()),text(report.target().share()),transferDetail(report.upload()));
    add(report.internet_is_local()?tr("Update server (local)"):tr("Internet download"),networkTransferText(report.internet_download()),text(report.internet_url()),transferDetail(report.internet_download()));
    add(tr("Parameters checked"),date(report.collected_at()),QString(),QString());
    for(const auto& note:report.notes())add(tr("Note"),QString(),QString(),text(note));
    for(const auto& candidate:report.candidates())add(tr("Available local share"),text(candidate.windows_user()),text(candidate.share()),text(candidate.server_ip()));
    for(const auto& a:report.adapters()){
        QStringList addresses,gateways;for(const auto& ip:a.addresses())addresses<<text(ip.address())+QLatin1Char('/')+QString::number(ip.prefix_length());for(const auto& g:a.gateways())gateways<<text(g);
        auto* item=new QTreeWidgetItem(adapters_,{text(a.name()),a.up()?tr("Connected"):tr("Disconnected"),networkLinkText(&a),addresses.join(QStringLiteral(", ")),gateways.join(QStringLiteral(", ")),a.signal_known()?QString::number(a.signal_percent())+QLatin1Char('%'):QStringLiteral("\u2014")});
        for(int col=0;col<6;++col)item->setToolTip(col,tooltip(item->text(col)));
    }
}
void NetworkDiagnosticsWidget::updateControls(){
    if(!controls_)return;const bool any=!targets_.isEmpty();refresh_->setEnabled(any&&!running_);test_list_->setEnabled(any&&!running_);
    test_selected_->setEnabled(!computers_->selectedItems().isEmpty()&&!running_);stop_->setEnabled(running_);settings_->setEnabled(any&&!running_);
}
void NetworkDiagnosticsWidget::computerMenu(const QString& key,const QPoint& position){
    if(key.isEmpty())return;selectEndpoint(key);QMenu menu(this);
    auto* connect_action=menu.addAction(tr("Connect"));auto* test=menu.addAction(tr("Test computer"));test->setEnabled(!running_);
    menu.addSeparator();auto* update=menu.addAction(tr("Update Host..."));
    const auto* chosen=menu.exec(position);if(chosen==connect_action)emit connectRequested(key);else if(chosen==test)run(true,true);else if(chosen==update)emit updateHostRequested(key);
}
void NetworkDiagnosticsWidget::settingsDialog(){
    if(targets_.isEmpty())return;
    const auto key=selectedKey();auto target=std::find_if(targets_.cbegin(),targets_.cend(),[&key](const auto& t){return t.key==key;});if(target==targets_.cend())target=targets_.cbegin();
    QDialog dialog(this);dialog.setWindowTitle(tr("Network test settings"));auto* layout=new QVBoxLayout(&dialog);
    auto* scope=new QCheckBox(tr("Only this computer: %1").arg(target->name),&dialog);layout->addWidget(scope);
    auto* form=new QFormLayout;layout->addLayout(form);
    auto* share=new QLineEdit(&dialog);share->setPlaceholderText(QStringLiteral("\\\\server\\share"));share->setMinimumWidth(420);
    share->setToolTip(tr("Leave empty to choose one accessible file server in the computer's subnet."));form->addRow(tr("Preferred share"),share);
    auto* lan=new QCheckBox(tr("LAN receive and send"),&dialog);auto* internet=new QCheckBox(tr("Download from update server"),&dialog);layout->addWidget(lan);layout->addWidget(internet);
    auto* inherited=new QCheckBox(tr("Use group settings"),&dialog);layout->addWidget(inherited);
    auto* note=new QLabel(tr("Tests run on the Host, one computer at a time. Temporary test files use the Aspia-NetTest folder."),&dialog);note->setWordWrap(true);layout->addWidget(note);
    auto* buttons=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel,&dialog);layout->addWidget(buttons);
    QSettings settings;const QString individual=settingsScope(*target,true);const bool hasOverride=settings.value(individual+QStringLiteral("override"),false).toBool();
    scope->setChecked(hasOverride);
    auto reload=[&,this](){const QString prefix=settingsScope(*target,scope->isChecked());
        const bool useGroup=scope->isChecked()&&!settings.value(individual+QStringLiteral("override"),false).toBool();
        const QString values=useGroup?settingsScope(*target,false):prefix;
        share->setText(settings.value(values+QStringLiteral("share")).toString());lan->setChecked(settings.value(values+QStringLiteral("lan"),true).toBool());internet->setChecked(settings.value(values+QStringLiteral("internet"),true).toBool());
        inherited->setVisible(scope->isChecked());inherited->setChecked(useGroup);share->setEnabled(!useGroup);lan->setEnabled(!useGroup);internet->setEnabled(!useGroup);};
    connect(scope,&QCheckBox::toggled,&dialog,[&](bool){reload();});
    connect(inherited,&QCheckBox::toggled,&dialog,[&](bool yes){share->setEnabled(!yes);lan->setEnabled(!yes);internet->setEnabled(!yes);});reload();
    connect(buttons,&QDialogButtonBox::accepted,&dialog,[&](){
        const QString path=share->text().trimmed();
        common::network_diagnostics::Share parsed;
        if(!path.isEmpty()&&!common::network_diagnostics::uncShare(path.toUtf8().toStdString(),&parsed)){
            QMessageBox::warning(&dialog,tr("Network test settings"),tr("Enter a UNC share such as \\\\server\\share."));return;}
        const QString prefix=settingsScope(*target,scope->isChecked());
        if(scope->isChecked())settings.setValue(prefix+QStringLiteral("override"),!inherited->isChecked());
        if(!scope->isChecked()||!inherited->isChecked()){settings.setValue(prefix+QStringLiteral("share"),path);settings.setValue(prefix+QStringLiteral("lan"),lan->isChecked());settings.setValue(prefix+QStringLiteral("internet"),internet->isChecked());}
        dialog.accept();
    });connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);dialog.exec();
}
void NetworkDiagnosticsWidget::exportReport(bool html){
    const QString path=QFileDialog::getSaveFileName(this,tr("Save network report"),html?QStringLiteral("network-report.html"):QStringLiteral("network-report.csv"),html?tr("HTML (*.html)"):tr("CSV (*.csv)"));
    if(path.isEmpty())return;QSaveFile file(path);const auto values=entries();const QByteArray bytes=html?networkDiagnosticHtml(values).toUtf8():networkDiagnosticCsv(values);
    if(!file.open(QIODevice::WriteOnly)||file.write(bytes)!=bytes.size()||!file.commit())QMessageBox::warning(this,tr("Network report"),tr("Could not save the report: %1").arg(file.errorString()));
}
}
