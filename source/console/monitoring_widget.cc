// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#include "console/monitoring_widget.h"
#include "console/monitoring_controller.h"
#include <QAbstractScrollArea>
#include <QComboBox>
#include <QButtonGroup>
#include <QDateTime>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QContextMenuEvent>
#include <QPainter>
#include <QFrame>
#include <QGridLayout>
#include <QToolButton>
#include <QMenu>
#include <QHash>
#include <QFont>
#include <QPushButton>
#include <QScrollBar>
#include <QSplitter>
#include <QToolTip>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QHideEvent>
#include <algorithm>
#include <cmath>
#include <functional>
#include <map>
#include <limits>
namespace console {
namespace {
using Event=proto::system_info::MonitoringEvent;
constexpr int kHeader=36,kName=280,kRow=32,kIdWidth=58,kStateWidth=26;
QColor markerColor(Event::Kind kind) {
    switch(kind){case Event::LOGON:case Event::UNLOCK:return QColor(22,119,57);
    case Event::LOCK:case Event::LOGOFF:return QColor(182,49,49);
    case Event::SHUTDOWN:return QColor(65,77,94);
    case Event::BOOT:return QColor(38,98,185);
    default:return QColor(110,110,110);}
}
QString markerText(Event::Kind kind) {
    switch(kind){case Event::HOST_START:return MonitoringWidget::tr("Host service started");
    case Event::HOST_STOP:return MonitoringWidget::tr("Host service stopped");
    case Event::LOGON:return MonitoringWidget::tr("Windows logon");
    case Event::LOGOFF:return MonitoringWidget::tr("Windows logoff");
    case Event::LOCK:return MonitoringWidget::tr("Desktop locked");
    case Event::UNLOCK:return MonitoringWidget::tr("Desktop unlocked");
    case Event::SUSPEND:return MonitoringWidget::tr("Sleep");case Event::RESUME:return MonitoringWidget::tr("Wake");
    case Event::BOOT:return MonitoringWidget::tr("OS boot observed");
    case Event::SHUTDOWN:return MonitoringWidget::tr("Windows shutdown");
    case Event::REMOTE_START:return MonitoringWidget::tr("Remote session started");
    case Event::REMOTE_END:return MonitoringWidget::tr("Remote session ended");default:return MonitoringWidget::tr("Event");}
}
}
class MonitoringTimeline final:public QAbstractScrollArea {
public:
    explicit MonitoringTimeline(MonitoringController* controller,QWidget* parent):QAbstractScrollArea(parent),controller_(controller) {
        setMouseTracking(true);viewport()->setMouseTracking(true);setMinimumHeight(180);
        verticalScrollBar()->setSingleStep(kRow);setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
        connect(verticalScrollBar(),&QScrollBar::valueChanged,this,[this](){viewport()->update();});
        connect(horizontalScrollBar(),&QScrollBar::valueChanged,this,[this](int value){if(!setting_){follow_now_=false;scale_dirty_=true;start_=range_from_+value;viewport()->update();if(rangeChanged)rangeChanged();}});
        setPeriod(1);
    }
    std::function<void(QString)> selected;
    std::function<void(QString)> activated;
    void setEndpointStatus(const QString& key,int online){online_[key]=online;viewport()->update();}
    std::function<void()> rangeChanged;
    void setTargets(QVector<InventoryTarget> targets){targets_=std::move(targets);scale_dirty_=true;updateScroll();viewport()->update();}
    void select(const QString& key){selected_=key;viewport()->update();}
    void setPeriod(int days){period_=days;span_=days*86400.;jumpNow();}
    void setSpan(double seconds){span_=std::clamp(seconds,900.,double(period_)*86400.);jumpNow();}
    void jumpNow(){follow_now_=true;scale_dirty_=true;const auto now=QDateTime::currentSecsSinceEpoch();range_from_=now-qint64(period_)*86400;start_=now-span_*.96;updateScroll();viewport()->update();if(rangeChanged)rangeChanged();}
    qint64 start()const{return qint64(start_);}
    qint64 end()const{return qint64(start_+span_);}
    void refresh(){scale_dirty_=true;if(follow_now_){const auto now=QDateTime::currentSecsSinceEpoch();range_from_=now-qint64(period_)*86400;start_=now-span_*.96;}updateScroll();viewport()->update();}
protected:
    void resizeEvent(QResizeEvent* event)override{QAbstractScrollArea::resizeEvent(event);updateScroll();}
    void paintEvent(QPaintEvent*)override {
        QPainter painter(viewport());painter.fillRect(viewport()->rect(),Qt::white);
        const int width=viewport()->width(),height=viewport()->height(),graph=std::max(1,width-kName);
        painter.fillRect(0,0,width,kHeader,QColor(242,245,248));painter.setPen(QColor(45,55,65));
        painter.drawText(QRect(8,0,kName-16,kHeader),Qt::AlignVCenter,MonitoringWidget::tr("Computer"));
        painter.drawText(QRect(kName-kIdWidth-kStateWidth,0,kIdWidth,kHeader),Qt::AlignVCenter,QStringLiteral("ID"));
        painter.save();painter.setClipRect(QRect(kName,0,graph,height));
        double tick=300;const double steps[]={300,900,1800,3600,10800,21600,43200,86400,172800,604800};
        for(double step:steps){tick=step;if(span_/step<=double(graph)/105.)break;}
        for(double t=std::ceil(start_/tick)*tick;t<start_+span_;t+=tick) {
            const int px=x(t);painter.setPen(QColor(225,229,234));painter.drawLine(px,kHeader,px,height);
            painter.setPen(QColor(60,65,70));
            const auto dt=QDateTime::fromSecsSinceEpoch(qint64(t)).toLocalTime();
            painter.drawText(QRect(px+4,1,125,kHeader-2),Qt::AlignVCenter,dt.toString(span_>172800?QStringLiteral("dd.MM\nhh:mm"):QStringLiteral("hh:mm\ndd.MM")));
        }
        painter.restore();
        const int scroll=verticalScrollBar()->value();
        const int first=std::max(0,scroll/kRow),last=std::min(targets_.size(),(scroll+height-kHeader)/kRow+1);
        // Shared scale covers the whole group, so scrolling vertically does not
        // change the apparent traffic of otherwise identical computers.
        if(scale_dirty_) {
            max_rate_=1024;
            for(int row=0;row<targets_.size();++row)for(const auto& point:controller_->points(targets_[row].key))
                if(point.utc>=start_&&point.utc-point.duration_ms/1000.<=start_+span_&&point.network_known&&point.duration_ms)
                    max_rate_=std::max(max_rate_,1000.*double(std::max(point.rx_bytes,point.tx_bytes))/point.duration_ms);
            scale_dirty_=false;
        }
        const double max_rate=max_rate_;
        painter.save();painter.setClipRect(QRect(0,kHeader,width,std::max(0,height-kHeader)));
        for(int row=first;row<last;++row) {
            const auto& target=targets_[row];const int y=kHeader+row*kRow-scroll;
            painter.fillRect(0,y,width,kRow,target.key==selected_?QColor(226,239,252):(row%2?QColor(249,250,252):QColor(Qt::white)));
            painter.setPen(QColor(220,224,230));painter.drawLine(0,y+kRow-1,width,y+kRow-1);
            painter.setPen(QColor(30,35,40));
            const int name_width=kName-kIdWidth-kStateWidth-12;
            painter.drawText(QRect(7,y,name_width,kRow),Qt::AlignVCenter,painter.fontMetrics().elidedText(target.name,Qt::ElideRight,name_width));
            const auto report=controller_->latest(target.key);
            painter.setPen(QColor(65,72,80));
            painter.drawText(QRect(kName-kIdWidth-kStateWidth,y,kIdWidth-4,kRow),Qt::AlignVCenter,
                painter.fontMetrics().elidedText(target.address,Qt::ElideRight,kIdWidth-4));
            int online=online_.value(target.key,-1);
            if(online!=0&&report.status()==proto::system_info::MonitoringReport::SUCCESS &&
               report.current().time_utc()>0&&QDateTime::currentSecsSinceEpoch()>=report.current().time_utc()&&
               QDateTime::currentSecsSinceEpoch()-report.current().time_utc()<60)online=1;
            painter.setPen(Qt::NoPen);painter.setBrush(online==1?QColor(32,132,71):online==0?QColor(175,65,65):QColor(150,157,166));
            painter.drawEllipse(QRect(kName-18,y+11,9,9));
            painter.save();painter.setClipRect(QRect(kName,y,graph,kRow-1),Qt::IntersectClip);
            // Pale hatch distinguishes missing observations from observed inactivity.
            painter.fillRect(QRect(kName,y+2,graph,4),QBrush(QColor(228,231,235),Qt::BDiagPattern));
            QVector<double> rx(graph,0),tx(graph,0);
            bool any=false;
            for(const auto& point:controller_->points(target.key)) {
                const double duration=point.duration_ms/1000.;if(duration<=0)continue;
                const double begin=point.utc-duration;
                if(point.utc<start_||begin>start_+span_)continue;
                any=true;
                if(x(point.utc)-x(begin)<2) {
                    const int px=x(begin);const bool observed=point.observed!=0,input=point.input!=0;
                    if(observed)painter.fillRect(QRect(px,y+2,2,4),input?QColor(35,137,68):QColor(224,239,226));
                }else for(int bit=0;bit<12;++bit) {
                    const double t=begin+bit*5.,until=std::min(double(point.utc),t+5.);if(until<=t)break;
                    if(!(point.observed&(1u<<bit)))continue;
                    painter.fillRect(QRect(x(t),y+2,std::max(1,x(until)-x(t)),4),QColor(224,239,226));
                    if(point.input&(1u<<bit)) {
                        painter.fillRect(QRect(x(t),y+2,std::max(1,x(until)-x(t)),4),QColor(35,137,68));
                    }
                }
                if(point.network_known) {
                    const int a=std::clamp(x(begin)-kName,0,graph-1),b=std::clamp(x(point.utc)-kName,a,graph-1);
                    for(int px=a;px<=b;++px){rx[px]=std::max(rx[px],1000.*double(point.rx_bytes)/point.duration_ms);tx[px]=std::max(tx[px],1000.*double(point.tx_bytes)/point.duration_ms);}
                }
            }
            painter.setPen(QColor(224,143,36));
            for(int px=0;px<graph;++px)if(rx[px]>0)painter.drawLine(kName+px,y+24,kName+px,y+24-int(16*std::log1p(rx[px]/1024.)/std::log1p(max_rate/1024.)));
            painter.setPen(QColor(151,80,12));
            for(int px=0;px<graph;++px)if(tx[px]>0)painter.drawPoint(kName+px,y+24-int(16*std::log1p(tx[px]/1024.)/std::log1p(max_rate/1024.)));
            const auto markers=controller_->markers(target.key);
            auto remote=[&](qint64 from,qint64 to,unsigned role,bool exact) {
                if(to<start_||from>start_+span_||to<from)return;
                QColor color=role==2?QColor(131,65,167):role==1?QColor(40,104,173):QColor(115,115,115);
                painter.setPen(QPen(color,1,exact?Qt::SolidLine:Qt::DashLine));
                painter.setBrush(QColor(color.red(),color.green(),color.blue(),120));
                painter.drawRect(QRect(x(from),y+27,std::max(1,x(to)-x(from)),3));
            };
            for(const auto& marker:markers) {
                const auto& e=marker.event;
                if(e.kind()!=Event::REMOTE_START&&e.kind()!=Event::REMOTE_END&&marker.utc>=start_&&marker.utc<=start_+span_) {
                    const int px=x(marker.utc);painter.setPen(QPen(markerColor(e.kind()),1));painter.drawLine(px,y+1,px,y+30);
                    painter.setBrush(markerColor(e.kind()));
                    const QPolygon arrow({QPoint(px-3,y+1),QPoint(px+3,y+1),QPoint(px,y+5)});
                    painter.drawPolygon(arrow);
                }
            }
            for(const auto& session:monitoringRemoteIntervals(markers,report.current(),kAllMonitoringSessions))
                remote(session.from,session.to,session.role,session.exact);
            if(!any){painter.setPen(QColor(100,108,118));const auto status=controller_->historyStatus(target.key);
                painter.drawText(QRect(kName+8,y+6,graph-16,22),Qt::AlignVCenter,
                    painter.fontMetrics().elidedText(status.isEmpty()?MonitoringController::tr("No recorded samples in this period"):status,Qt::ElideRight,graph-16));}
            painter.restore();
        }
        painter.restore();
        painter.setPen(QColor(150,160,170));painter.drawLine(kName,0,kName,height);
        const int now_x=x(QDateTime::currentSecsSinceEpoch());
        if(now_x>=kName&&now_x<width){painter.setPen(QPen(QColor(190,45,55),1));painter.drawLine(now_x,kHeader,now_x,height);}
    }
    void mouseDoubleClickEvent(QMouseEvent* e)override {
        const int row=(e->pos().y()-kHeader+verticalScrollBar()->value())/kRow;
        if(e->button()==Qt::LeftButton&&e->pos().y()>=kHeader&&row>=0&&row<targets_.size()) {
            drag_=false;viewport()->unsetCursor();if(activated)activated(targets_[row].key);e->accept();
        }
    }
    void contextMenuEvent(QContextMenuEvent* e)override {
        const int row=(e->pos().y()-kHeader+verticalScrollBar()->value())/kRow;
        if(e->pos().y()<kHeader||row<0||row>=targets_.size())return;
        QMenu menu(this);auto* connect=menu.addAction(MonitoringWidget::tr("Connect to computer"));
        if(menu.exec(e->globalPos())==connect&&activated)activated(targets_[row].key);
    }
    void mousePressEvent(QMouseEvent* e)override {
        if(e->button()!=Qt::LeftButton)return;
        const int row=(e->pos().y()-kHeader+verticalScrollBar()->value())/kRow;
        if(e->pos().y()>=kHeader&&row>=0&&row<targets_.size()) {
            selected_=targets_[row].key;if(selected)selected(selected_);viewport()->update();
        }
        if(e->pos().x()>=kName){follow_now_=false;drag_=true;drag_x_=e->pos().x();drag_start_=start_;viewport()->setCursor(Qt::ClosedHandCursor);}
    }
    void mouseMoveEvent(QMouseEvent* e)override {
        if(drag_){scale_dirty_=true;start_=drag_start_-(e->pos().x()-drag_x_)*span_/std::max(1,viewport()->width()-kName);clampStart();updateScroll();viewport()->update();if(rangeChanged)rangeChanged();return;}
        if(e->pos().x()<kName||e->pos().y()<kHeader)return;
        const int row=(e->pos().y()-kHeader+verticalScrollBar()->value())/kRow;
        if(row<0||row>=targets_.size())return;
        const auto utc=qint64(start_+(e->pos().x()-kName)*span_/std::max(1,viewport()->width()-kName));
        QString tip=QDateTime::fromSecsSinceEpoch(utc).toLocalTime().toString(QStringLiteral("dd.MM.yyyy hh:mm:ss"));
        for(const auto& marker:controller_->markers(targets_[row].key))if(std::abs(x(marker.utc)-e->pos().x())<=4){tip+=QLatin1Char('\n')+markerText(marker.event.kind());break;}
        for(const auto& point:controller_->points(targets_[row].key)) {
            if(point.duration_ms&&utc<=point.utc&&utc>=point.utc-point.duration_ms/1000 && point.network_known) {
                const auto rate=[&](quint64 bytes){return quint64(std::min<long double>(
                    std::numeric_limits<quint64>::max(),1000.L*bytes/point.duration_ms));};
                tip+=QLatin1Char('\n')+MonitoringWidget::tr("Received: %1/s - Sent: %2/s")
                    .arg(monitoringBytes(rate(point.rx_bytes)),monitoringBytes(rate(point.tx_bytes)));break;
            }
        }
        QToolTip::showText(e->globalPos(),tip,viewport());
    }
    void mouseReleaseEvent(QMouseEvent*)override{drag_=false;viewport()->unsetCursor();}
    void wheelEvent(QWheelEvent* e)override {
        if(e->modifiers()&Qt::ControlModifier) {
            follow_now_=false;scale_dirty_=true;
            const double ratio=std::clamp((e->position().x()-kName)/std::max(1,viewport()->width()-kName),0.,1.);
            const double anchor=start_+ratio*span_;
            span_=std::clamp(span_*(e->angleDelta().y()>0?.5:2.),900.,double(period_)*86400.);
            start_=anchor-ratio*span_;clampStart();updateScroll();viewport()->update();if(rangeChanged)rangeChanged();e->accept();
        }else if(e->modifiers()&Qt::ShiftModifier){follow_now_=false;scale_dirty_=true;start_-=e->angleDelta().y()*span_/1200.;clampStart();updateScroll();viewport()->update();if(rangeChanged)rangeChanged();e->accept();}
        else QAbstractScrollArea::wheelEvent(e);
    }
private:
    int x(double utc)const{return kName+int(std::clamp((utc-start_)*std::max(1,viewport()->width()-kName)/span_,-32760.,32760.));}
    void clampStart(){const double end=QDateTime::currentSecsSinceEpoch()+span_*.04;start_=std::clamp(start_,double(range_from_),std::max(double(range_from_),end-span_));}
    void updateScroll(){clampStart();setting_=true;verticalScrollBar()->setRange(0,std::max(0,targets_.size()*kRow-viewport()->height()+kHeader));verticalScrollBar()->setPageStep(std::max(1,viewport()->height()-kHeader));horizontalScrollBar()->setRange(0,std::max(0,int(QDateTime::currentSecsSinceEpoch()+span_*.04-span_-range_from_)));horizontalScrollBar()->setPageStep(int(span_));horizontalScrollBar()->setSingleStep(std::max(1,int(span_/20)));horizontalScrollBar()->setValue(int(start_-range_from_));setting_=false;}
    MonitoringController* controller_;QVector<InventoryTarget> targets_;QString selected_;QHash<QString,int> online_;
    double start_=0,span_=86400,drag_start_=0,max_rate_=1024;bool scale_dirty_=true;qint64 range_from_=0;int period_=1,drag_x_=0;bool setting_=false,drag_=false,follow_now_=true;
};
namespace {
class NetworkDetail final:public QWidget {
public:
    explicit NetworkDetail(QWidget* parent):QWidget(parent){setMinimumHeight(120);setMaximumHeight(160);}
    void setData(QVector<MonitoringPoint> points,qint64 from,qint64 to){points_=std::move(points);from_=from;to_=to;update();}
protected:
    void paintEvent(QPaintEvent*)override {
        QPainter p(this);p.fillRect(rect(),QColor(249,250,252));
        const QRect plot(90,25,std::max(1,width()-110),std::max(1,height()-48));
        double maximum=1024;
        for(const auto& item:points_)if(item.network_known&&item.duration_ms&&item.utc>=from_&&item.utc<=to_)
            maximum=std::max(maximum,1000.*double(std::max(item.rx_bytes,item.tx_bytes))/item.duration_ms);
        p.setPen(QColor(75,82,90));p.drawText(QRect(8,0,width()-16,23),Qt::AlignVCenter,
            MonitoringWidget::tr("Received / sent - all network traffic"));
        for(int n=0;n<3;++n){const int y=plot.top()+n*plot.height()/2;p.setPen(QColor(220,225,232));p.drawLine(plot.left(),y,plot.right(),y);
            p.setPen(QColor(80,88,98));p.drawText(QRect(0,y-9,84,18),Qt::AlignRight|Qt::AlignVCenter,monitoringBytes(quint64(maximum*(2-n)/2))+QStringLiteral("/s"));}
        if(to_<=from_)return;
        p.save();p.setClipRect(plot);
        for(const auto& item:points_)if(item.network_known&&item.duration_ms&&item.utc>=from_&&item.utc-item.duration_ms/1000<=to_) {
            const auto x=[&](double t){return plot.left()+int((t-from_)*plot.width()/double(to_-from_));};
            const double rx=1000.*double(item.rx_bytes)/item.duration_ms,tx=1000.*double(item.tx_bytes)/item.duration_ms;
            const int left=x(item.utc-item.duration_ms/1000.),right=x(item.utc);
            p.fillRect(QRect(left,plot.bottom()-int(rx/maximum*plot.height()),std::max(1,right-left),int(rx/maximum*plot.height())),QColor(229,145,35,180));
            p.setPen(QColor(145,75,15));p.drawLine(left,plot.bottom()-int(tx/maximum*plot.height()),right,plot.bottom()-int(tx/maximum*plot.height()));
        }
        p.restore();p.setPen(QColor(80,88,98));
        p.drawText(QRect(plot.left(),plot.bottom()+3,130,20),Qt::AlignLeft,QDateTime::fromSecsSinceEpoch(from_).toLocalTime().toString(QStringLiteral("dd.MM hh:mm")));
        p.drawText(QRect(plot.right()-130,plot.bottom()+3,130,20),Qt::AlignRight,QDateTime::fromSecsSinceEpoch(to_).toLocalTime().toString(QStringLiteral("dd.MM hh:mm")));
    }
private:QVector<MonitoringPoint> points_;qint64 from_=0,to_=0;
};
}
MonitoringWidget::MonitoringWidget(MonitoringController* controller,QWidget* parent):QWidget(parent),controller_(controller) {
    auto* layout=new QVBoxLayout(this);layout->setContentsMargins(0,0,0,0);layout->setSpacing(4);
    auto* splitter=new QSplitter(Qt::Vertical,this);timeline_=new MonitoringTimeline(controller,splitter);
    auto* lower=new QWidget(splitter);auto* lower_layout=new QVBoxLayout(lower);lower_layout->setContentsMargins(0,0,0,0);lower_layout->setSpacing(3);
    auto* expand=new QToolButton(lower);expand->setText(tr("Network details"));expand->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    expand->setArrowType(Qt::RightArrow);expand->setCheckable(true);expand->setMinimumHeight(26);lower_layout->addWidget(expand,0,Qt::AlignLeft);
    network_detail_=new NetworkDetail(lower);network_detail_->hide();lower_layout->addWidget(network_detail_);
    connect(expand,&QToolButton::toggled,this,[this,expand](bool visible){expand->setArrowType(visible?Qt::DownArrow:Qt::RightArrow);network_detail_->setVisible(visible);});
    auto* summary=new QFrame(lower);summary->setObjectName(QStringLiteral("monitoringSummary"));
    summary->setStyleSheet(QStringLiteral("QFrame#monitoringSummary { background:#f7f9fc; border:1px solid #d7dfe8; border-radius:4px; }"));
    auto* box=new QVBoxLayout(summary);box->setContentsMargins(14,9,14,9);box->setSpacing(5);
    auto* heading_row=new QHBoxLayout;heading_=new QLabel(summary);QFont heading_font=heading_->font();heading_font.setPointSize(12);heading_font.setBold(true);heading_->setFont(heading_font);
    range_=new QLabel(summary);range_->setAlignment(Qt::AlignRight|Qt::AlignVCenter);heading_row->addWidget(heading_,1);heading_row->addWidget(range_);box->addLayout(heading_row);
    auto* values=new QHBoxLayout;values->setSpacing(22);
    const QString titles[]={tr("Input activity"),tr("Observed"),tr("Received"),tr("Sent")};
    QLabel** labels[]={&input_,&observed_,&received_,&sent_};
    for(int i=0;i<4;++i){auto* cell=new QVBoxLayout;cell->setSpacing(1);auto* caption=new QLabel(titles[i],summary);caption->setStyleSheet(QStringLiteral("color:#576574;"));
        auto* value=new QLabel(QStringLiteral("\u2014"),summary);QFont font=value->font();font.setPointSize(17);font.setBold(true);value->setFont(font);value->setStyleSheet(QStringLiteral("color:#1d557b;"));
        *labels[i]=value;cell->addWidget(caption);cell->addWidget(value);values->addLayout(cell,1);}
    box->addLayout(values);events_=new QLabel(summary);events_->setWordWrap(true);box->addWidget(events_);
    message_=new QLabel(summary);message_->setWordWrap(true);message_->setStyleSheet(QStringLiteral("color:#975a10;"));box->addWidget(message_);
    summary->setToolTip(tr("Input intervals do not measure productivity. Network includes LAN traffic. Missing data is not inactivity. Dashed remote sessions have an unconfirmed end."));
    lower_layout->addWidget(summary);splitter->addWidget(timeline_);splitter->addWidget(lower);splitter->setStretchFactor(0,1);splitter->setStretchFactor(1,0);splitter->setSizes({550,180});layout->addWidget(splitter);
    controls_=new QWidget(this);auto* controls=new QHBoxLayout(controls_);controls->setContentsMargins(2,0,2,0);controls->setSpacing(5);
    auto* periods=new QButtonGroup(controls_);periods->setExclusive(true);
    const std::pair<QString,int> choices[]={{tr("Day"),1},{tr("Week"),7},{tr("Month"),30}};
    for(const auto& choice:choices){auto* button=new QPushButton(choice.first,controls_);button->setCheckable(true);button->setChecked(choice.second==1);button->setFixedHeight(28);periods->addButton(button,choice.second);controls->addWidget(button);connect(button,&QPushButton::clicked,this,[this,days=choice.second](){setPeriod(days);});}
    controls->addWidget(new QLabel(tr("Scale:"),controls_));zoom_=new QComboBox(controls_);zoom_->setFixedHeight(28);
    zoom_->addItem(tr("1 hour"),3600);zoom_->addItem(tr("6 hours"),21600);zoom_->addItem(tr("Day"),86400);zoom_->addItem(tr("Week"),604800);zoom_->addItem(tr("Month"),2592000);zoom_->setCurrentIndex(2);controls->addWidget(zoom_);
    auto* now=new QPushButton(tr("Now"),controls_);now->setFixedHeight(28);controls->addWidget(now);
    auto* refresh=new QPushButton(tr("Refresh"),controls_);refresh->setFixedHeight(28);controls->addWidget(refresh);
    auto* stop=new QPushButton(tr("Stop"),controls_);stop->setFixedHeight(28);controls->addWidget(stop);status_=new QLabel(controls_);controls->addWidget(status_);
    connect(zoom_,QOverload<int>::of(&QComboBox::currentIndexChanged),this,[this](){timeline_->setSpan(zoom_->currentData().toDouble());});
    connect(now,&QPushButton::clicked,this,[this](){timeline_->jumpNow();});
    connect(refresh,&QPushButton::clicked,this,[this](){controller_->setHistoryFrom(QDateTime::currentSecsSinceEpoch()-qint64(period_days_)*86400);controller_->refresh(true);});
    connect(stop,&QPushButton::clicked,controller_,&MonitoringController::stop);
    connect(controller_,&MonitoringController::resultChanged,this,[this](const QString&){timeline_->refresh();updateDetails();});
    connect(controller_,&MonitoringController::progressChanged,this,[this](int queued,int running){if(status_)status_->setText(queued||running?tr("Receiving: %1").arg(queued+running):QString());});
    timeline_->selected=[this](QString key){selected_=key;updateDetails();emit endpointSelected(key);};
    timeline_->activated=[this](QString key){emit connectRequested(key);};
    timeline_->rangeChanged=[this](){updateDetails();};
    updateDetails();
}
QWidget* MonitoringWidget::controlsWidget()const{return controls_;}
void MonitoringWidget::setTargets(QVector<InventoryTarget> targets){targets_=std::move(targets);timeline_->setTargets(targets_);updateDetails();}
void MonitoringWidget::setEndpointStatus(const QString& key,int online){timeline_->setEndpointStatus(key,online);}
void MonitoringWidget::selectEndpoint(const QString& key){selected_=key;timeline_->select(key);updateDetails();}
void MonitoringWidget::showEvent(QShowEvent* event){QWidget::showEvent(event);controller_->setHistoryEnabled(true);controller_->setHistoryFrom(QDateTime::currentSecsSinceEpoch()-qint64(period_days_)*86400);controller_->refresh(true);}
void MonitoringWidget::hideEvent(QHideEvent* event){controller_->setHistoryEnabled(false);QWidget::hideEvent(event);}
void MonitoringWidget::setPeriod(int days){period_days_=days;if(zoom_){const QSignalBlocker blocker(zoom_);zoom_->setCurrentIndex(days==1?2:days==7?3:4);}timeline_->setPeriod(days);controller_->setHistoryFrom(QDateTime::currentSecsSinceEpoch()-qint64(days)*86400);controller_->refresh(true);updateDetails();}
void MonitoringWidget::updateDetails() {
    auto* graph=static_cast<NetworkDetail*>(network_detail_);
    if(selected_.isEmpty()) {
        heading_->setText(tr("Select a computer"));range_->clear();events_->clear();message_->clear();message_->hide();
        for(auto* label:{input_,observed_,received_,sent_})label->setText(QStringLiteral("\u2014"));
        graph->setData({},timeline_->start(),timeline_->end());return;
    }
    QString title=selected_;for(const auto& target:targets_)if(target.key==selected_){title=target.name;break;}heading_->setText(title);
    const auto points=controller_->points(selected_);const auto markers=controller_->markers(selected_);
    const auto total=monitoringTotals(points,markers,timeline_->start(),timeline_->end());
    bool input_observed=false,network_observed=false;
    for(const auto& point:points)if(point.duration_ms&&point.utc>timeline_->start()&&point.utc-point.duration_ms/1000.<timeline_->end()) {
        input_observed=input_observed||point.observed;network_observed=network_observed||point.network_known;
    }
    range_->setText(QDateTime::fromSecsSinceEpoch(timeline_->start()).toLocalTime().toString(QStringLiteral("dd.MM hh:mm"))+QStringLiteral(" \u2014 ")+
        QDateTime::fromSecsSinceEpoch(timeline_->end()).toLocalTime().toString(QStringLiteral("dd.MM hh:mm")));
    input_->setText(!input_observed?QStringLiteral("\u2014"):monitoringDuration(total.input_seconds));
    observed_->setText(!input_observed?QStringLiteral("\u2014"):monitoringDuration(total.observed_seconds));
    received_->setText(!network_observed?QStringLiteral("\u2014"):monitoringBytes(total.rx_bytes));sent_->setText(!network_observed?QStringLiteral("\u2014"):monitoringBytes(total.tx_bytes));
    quint64 connections=0;for(const auto& marker:markers)if(marker.utc>=timeline_->start()&&marker.utc<timeline_->end()&&marker.event.kind()==Event::REMOTE_START)++connections;
    events_->setText(tr("Windows starts: %1    Shutdowns: %2    Logons: %3    Locks: %4    Remote connections: %5").arg(total.boots).arg(total.shutdowns).arg(total.logons).arg(total.locks).arg(connections));
    message_->setText(controller_->historyStatus(selected_));message_->setVisible(!message_->text().isEmpty());
    message_->setToolTip(controller_->archiveStatus());graph->setData(points,timeline_->start(),timeline_->end());
}
}
