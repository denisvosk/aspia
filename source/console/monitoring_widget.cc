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
#include <QPainter>
#include <QPlainTextEdit>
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
namespace console {
namespace {
using Event=proto::system_info::MonitoringEvent;
constexpr int kHeader=40,kName=190,kRow=64;
QColor markerColor(Event::Kind kind) {
    switch(kind){case Event::LOGON:case Event::UNLOCK:return QColor(22,119,57);
    case Event::LOCK:case Event::LOGOFF:return QColor(182,49,49);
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
        connect(horizontalScrollBar(),&QScrollBar::valueChanged,this,[this](int value){if(!setting_){start_=range_from_+value;viewport()->update();}});
        setPeriod(1);
    }
    std::function<void(QString)> selected;
    std::function<void()> rangeChanged;
    void setTargets(QVector<InventoryTarget> targets){targets_=std::move(targets);updateScroll();viewport()->update();}
    void select(const QString& key){selected_=key;viewport()->update();}
    void setPeriod(int days){period_=days;span_=days*86400.;jumpNow();}
    void setSpan(double seconds){span_=std::clamp(seconds,900.,double(period_)*86400.);jumpNow();}
    void jumpNow(){const auto now=QDateTime::currentSecsSinceEpoch();range_from_=now-qint64(period_)*86400;start_=now-span_*.96;updateScroll();viewport()->update();if(rangeChanged)rangeChanged();}
    qint64 start()const{return qint64(start_);}
    qint64 end()const{return qint64(start_+span_);}
    void refresh(){updateScroll();viewport()->update();}
protected:
    void resizeEvent(QResizeEvent* event)override{QAbstractScrollArea::resizeEvent(event);updateScroll();}
    void paintEvent(QPaintEvent*)override {
        QPainter painter(viewport());painter.fillRect(viewport()->rect(),Qt::white);
        const int width=viewport()->width(),height=viewport()->height(),graph=std::max(1,width-kName);
        painter.fillRect(0,0,width,kHeader,QColor(242,245,248));painter.setPen(QColor(45,55,65));
        painter.drawText(QRect(8,0,kName-16,kHeader),Qt::AlignVCenter,MonitoringWidget::tr("Computer / ID"));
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
        double max_rate=1;
        for(int row=first;row<last;++row)for(const auto& point:controller_->points(targets_[row].key))
            if(point.utc>=start_&&point.utc<=start_+span_&&point.network_known&&point.duration_ms)
                max_rate=std::max(max_rate,1000.*double(std::max(point.rx_bytes,point.tx_bytes))/point.duration_ms);
        painter.save();painter.setClipRect(QRect(0,kHeader,width,std::max(0,height-kHeader)));
        for(int row=first;row<last;++row) {
            const auto& target=targets_[row];const int y=kHeader+row*kRow-scroll;
            painter.fillRect(0,y,width,kRow,target.key==selected_?QColor(226,239,252):(row%2?QColor(249,250,252):QColor(Qt::white)));
            painter.setPen(QColor(220,224,230));painter.drawLine(0,y+kRow-1,width,y+kRow-1);
            painter.setPen(QColor(30,35,40));
            painter.drawText(QRect(7,y+5,kName-14,22),Qt::AlignVCenter,painter.fontMetrics().elidedText(target.name,Qt::ElideRight,kName-14));
            const auto report=controller_->latest(target.key);
            QString state=target.address;
            if(report.has_current())state+=QStringLiteral("  ")+QDateTime::fromSecsSinceEpoch(report.current().time_utc()).toLocalTime().toString(QStringLiteral("hh:mm:ss"));
            painter.setPen(QColor(95,95,95));painter.drawText(QRect(7,y+29,kName-14,24),Qt::AlignVCenter,painter.fontMetrics().elidedText(state,Qt::ElideRight,kName-14));
            painter.save();painter.setClipRect(QRect(kName,y,graph,kRow-1),Qt::IntersectClip);
            // Pale hatch distinguishes missing observations from observed inactivity.
            painter.fillRect(QRect(kName,y+5,graph,11),QBrush(QColor(228,231,235),Qt::BDiagPattern));
            QVector<double> rx(graph,0),tx(graph,0);
            bool any=false;double previous_input=-1,observed_until=-1;
            for(const auto& point:controller_->points(target.key)) {
                const double duration=point.duration_ms/1000.;if(duration<=0)continue;
                const double begin=point.utc-duration;
                if(point.utc<start_||begin>start_+span_)continue;
                any=true;
                if(begin>observed_until+1)previous_input=-1;
                if(x(point.utc)-x(begin)<2) {
                    const int px=x(begin);const bool observed=point.observed!=0,input=point.input!=0;
                    if(observed)painter.fillRect(QRect(px,y+5,2,11),input?QColor(35,137,68):QColor(224,239,226));
                    previous_input=-1;
                }else for(int bit=0;bit<12;++bit) {
                    const double t=begin+bit*5.,until=std::min(double(point.utc),t+5.);if(until<=t)break;
                    if(!(point.observed&(1u<<bit))){previous_input=-1;continue;}
                    observed_until=until;
                    painter.fillRect(QRect(x(t),y+5,std::max(1,x(until)-x(t)),11),QColor(224,239,226));
                    if(point.input&(1u<<bit)) {
                        const double active_begin=previous_input>=0&&t-previous_input<=300?previous_input:t;
                        painter.fillRect(QRect(x(active_begin),y+5,std::max(1,x(until)-x(active_begin)),11),QColor(35,137,68));
                        previous_input=until;
                    }
                }
                if(point.network_known) {
                    const int a=std::clamp(x(begin)-kName,0,graph-1),b=std::clamp(x(point.utc)-kName,a,graph-1);
                    for(int px=a;px<=b;++px){rx[px]=std::max(rx[px],1000.*double(point.rx_bytes)/point.duration_ms);tx[px]=std::max(tx[px],1000.*double(point.tx_bytes)/point.duration_ms);}
                }
            }
            painter.setPen(QColor(224,143,36));
            for(int px=0;px<graph;++px)if(rx[px]>0)painter.drawLine(kName+px,y+43,kName+px,y+43-int(22*std::log1p(rx[px]/1024.)/std::log1p(max_rate/1024.)));
            painter.setPen(QColor(151,80,12));
            for(int px=0;px<graph;++px)if(tx[px]>0)painter.drawPoint(kName+px,y+43-int(22*std::log1p(tx[px]/1024.)/std::log1p(max_rate/1024.)));
            const auto markers=controller_->markers(target.key);
            auto remote=[&](qint64 from,qint64 to,unsigned role,bool exact) {
                if(to<start_||from>start_+span_||to<from)return;
                QColor color=role==2?QColor(131,65,167):role==1?QColor(40,104,173):QColor(115,115,115);
                painter.setPen(QPen(color,1,exact?Qt::SolidLine:Qt::DashLine));
                painter.setBrush(QColor(color.red(),color.green(),color.blue(),120));
                painter.drawRect(QRect(x(from),y+49,std::max(1,x(to)-x(from)),7));
            };
            for(const auto& marker:markers) {
                const auto& e=marker.event;
                if(e.kind()!=Event::REMOTE_START&&e.kind()!=Event::REMOTE_END&&marker.utc>=start_&&marker.utc<=start_+span_) {
                    const int px=x(marker.utc);painter.setPen(QPen(markerColor(e.kind()),1));painter.drawLine(px,y+3,px,y+59);
                    const auto kind=e.kind();const QString symbol=kind==Event::BOOT?QStringLiteral("B"):kind==Event::LOCK?QStringLiteral("L"):kind==Event::UNLOCK?QStringLiteral("U"):QStringLiteral("|");
                    painter.drawText(QRect(px+2,y+16,12,13),symbol);
                }
            }
            for(const auto& session:monitoringRemoteIntervals(markers,report.current(),report.target_session_id()))
                remote(session.from,session.to,session.role,session.exact);
            if(!any){painter.setPen(QColor(110,110,110));painter.drawText(QRect(kName+8,y+19,graph-16,26),Qt::AlignVCenter,controller_->status(target.key).isEmpty()?MonitoringWidget::tr("History has not been downloaded"):controller_->status(target.key));}
            painter.restore();
        }
        painter.restore();
        painter.setPen(QColor(150,160,170));painter.drawLine(kName,0,kName,height);
        const int now_x=x(QDateTime::currentSecsSinceEpoch());
        if(now_x>=kName&&now_x<width){painter.setPen(QPen(QColor(190,45,55),1));painter.drawLine(now_x,kHeader,now_x,height);}
        painter.setPen(QColor(100,75,40));painter.fillRect(QRect(kName+4,height-19,std::min(graph-8,290),18),QColor(255,255,255,225));
        painter.drawText(QRect(kName+8,height-19,graph-16,18),MonitoringWidget::tr("Network: logarithmic scale, max %1/s").arg(monitoringBytes(quint64(max_rate))));
    }
    void mousePressEvent(QMouseEvent* e)override {
        if(e->button()!=Qt::LeftButton)return;
        const int row=(e->pos().y()-kHeader+verticalScrollBar()->value())/kRow;
        if(e->pos().y()>=kHeader&&row>=0&&row<targets_.size()) {
            selected_=targets_[row].key;if(selected)selected(selected_);viewport()->update();
        }
        if(e->pos().x()>=kName){drag_=true;drag_x_=e->pos().x();drag_start_=start_;viewport()->setCursor(Qt::ClosedHandCursor);}
    }
    void mouseMoveEvent(QMouseEvent* e)override {
        if(drag_){start_=drag_start_-(e->pos().x()-drag_x_)*span_/std::max(1,viewport()->width()-kName);clampStart();updateScroll();viewport()->update();if(rangeChanged)rangeChanged();return;}
        if(e->pos().x()<kName||e->pos().y()<kHeader)return;
        const int row=(e->pos().y()-kHeader+verticalScrollBar()->value())/kRow;
        if(row<0||row>=targets_.size())return;
        const auto utc=qint64(start_+(e->pos().x()-kName)*span_/std::max(1,viewport()->width()-kName));
        QString tip=QDateTime::fromSecsSinceEpoch(utc).toLocalTime().toString(QStringLiteral("dd.MM.yyyy hh:mm:ss"));
        for(const auto& marker:controller_->markers(targets_[row].key))if(std::abs(x(marker.utc)-e->pos().x())<=4){tip+=QLatin1Char('\n')+markerText(marker.event.kind());break;}
        QToolTip::showText(e->globalPos(),tip,viewport());
    }
    void mouseReleaseEvent(QMouseEvent*)override{drag_=false;viewport()->unsetCursor();}
    void wheelEvent(QWheelEvent* e)override {
        if(e->modifiers()&Qt::ControlModifier) {
            const double ratio=std::clamp((e->position().x()-kName)/std::max(1,viewport()->width()-kName),0.,1.);
            const double anchor=start_+ratio*span_;
            span_=std::clamp(span_*(e->angleDelta().y()>0?.5:2.),900.,double(period_)*86400.);
            start_=anchor-ratio*span_;clampStart();updateScroll();viewport()->update();if(rangeChanged)rangeChanged();e->accept();
        }else if(e->modifiers()&Qt::ShiftModifier){start_-=e->angleDelta().y()*span_/1200.;clampStart();updateScroll();viewport()->update();if(rangeChanged)rangeChanged();e->accept();}
        else QAbstractScrollArea::wheelEvent(e);
    }
private:
    int x(double utc)const{return kName+int(std::clamp((utc-start_)*std::max(1,viewport()->width()-kName)/span_,-32760.,32760.));}
    void clampStart(){const double end=QDateTime::currentSecsSinceEpoch()+span_*.04;start_=std::clamp(start_,double(range_from_),std::max(double(range_from_),end-span_));}
    void updateScroll(){clampStart();setting_=true;verticalScrollBar()->setRange(0,std::max(0,targets_.size()*kRow-viewport()->height()+kHeader));verticalScrollBar()->setPageStep(std::max(1,viewport()->height()-kHeader));horizontalScrollBar()->setRange(0,std::max(0,int(QDateTime::currentSecsSinceEpoch()+span_*.04-span_-range_from_)));horizontalScrollBar()->setPageStep(int(span_));horizontalScrollBar()->setSingleStep(std::max(1,int(span_/20)));horizontalScrollBar()->setValue(int(start_-range_from_));setting_=false;}
    MonitoringController* controller_;QVector<InventoryTarget> targets_;QString selected_;
    double start_=0,span_=86400,drag_start_=0;qint64 range_from_=0;int period_=1,drag_x_=0;bool setting_=false,drag_=false;
};
MonitoringWidget::MonitoringWidget(MonitoringController* controller,QWidget* parent):QWidget(parent),controller_(controller) {
    auto* layout=new QVBoxLayout(this);layout->setContentsMargins(0,0,0,0);
    auto* splitter=new QSplitter(Qt::Vertical,this);timeline_=new MonitoringTimeline(controller,splitter);
    details_=new QPlainTextEdit(splitter);details_->setReadOnly(true);details_->setMaximumHeight(180);
    splitter->addWidget(timeline_);splitter->addWidget(details_);splitter->setStretchFactor(0,1);layout->addWidget(splitter);
    controls_=new QWidget(this);auto* controls=new QHBoxLayout(controls_);controls->setContentsMargins(2,2,2,2);
    controls->addWidget(new QLabel(tr("Period:"),controls_));
    auto* periods=new QButtonGroup(controls_);periods->setExclusive(true);
    const std::pair<QString,int> choices[]={{tr("Day"),1},{tr("Week"),7},{tr("Month"),30}};
    for(const auto& choice:choices){auto* button=new QPushButton(choice.first,controls_);button->setCheckable(true);button->setChecked(choice.second==1);button->setMinimumHeight(32);periods->addButton(button,choice.second);controls->addWidget(button);connect(button,&QPushButton::clicked,this,[this,days=choice.second](){setPeriod(days);});}
    controls->addWidget(new QLabel(tr("Scale:"),controls_));zoom_=new QComboBox(controls_);
    zoom_->addItem(tr("1 hour"),3600);zoom_->addItem(tr("6 hours"),21600);zoom_->addItem(tr("Day"),86400);zoom_->addItem(tr("Week"),604800);zoom_->addItem(tr("Month"),2592000);zoom_->setCurrentIndex(2);controls->addWidget(zoom_);
    auto* now=new QPushButton(tr("Now"),controls_);now->setMinimumHeight(32);controls->addWidget(now);
    auto* refresh=new QPushButton(tr("Load history"),controls_);refresh->setMinimumHeight(32);controls->addWidget(refresh);
    auto* stop=new QPushButton(tr("Stop"),controls_);stop->setMinimumHeight(32);controls->addWidget(stop);status_=new QLabel(controls_);controls->addWidget(status_);
    connect(zoom_,QOverload<int>::of(&QComboBox::currentIndexChanged),this,[this](){timeline_->setSpan(zoom_->currentData().toDouble());});
    connect(now,&QPushButton::clicked,this,[this](){timeline_->jumpNow();});
    connect(refresh,&QPushButton::clicked,this,[this](){controller_->setHistoryFrom(QDateTime::currentSecsSinceEpoch()-qint64(period_days_)*86400);controller_->refresh(true);});
    connect(stop,&QPushButton::clicked,controller_,&MonitoringController::stop);
    connect(controller_,&MonitoringController::resultChanged,this,[this](const QString&){timeline_->refresh();updateDetails();});
    connect(controller_,&MonitoringController::progressChanged,this,[this](int queued,int running){if(status_)status_->setText(tr("Queued: %1; receiving: %2").arg(queued).arg(running));});
    timeline_->selected=[this](QString key){selected_=key;updateDetails();emit endpointSelected(key);};
    timeline_->rangeChanged=[this](){updateDetails();};
}
QWidget* MonitoringWidget::controlsWidget()const{return controls_;}
void MonitoringWidget::setTargets(QVector<InventoryTarget> targets){targets_=std::move(targets);timeline_->setTargets(targets_);updateDetails();}
void MonitoringWidget::selectEndpoint(const QString& key){selected_=key;timeline_->select(key);updateDetails();}
void MonitoringWidget::showEvent(QShowEvent* event){QWidget::showEvent(event);controller_->setHistoryEnabled(true);controller_->setHistoryFrom(QDateTime::currentSecsSinceEpoch()-qint64(period_days_)*86400);controller_->refresh(true);}
void MonitoringWidget::hideEvent(QHideEvent* event){controller_->setHistoryEnabled(false);QWidget::hideEvent(event);}
void MonitoringWidget::setPeriod(int days){period_days_=days;if(zoom_){const QSignalBlocker blocker(zoom_);zoom_->setCurrentIndex(days==1?2:days==7?3:4);}timeline_->setPeriod(days);controller_->setHistoryFrom(QDateTime::currentSecsSinceEpoch()-qint64(days)*86400);controller_->refresh(true);updateDetails();}
void MonitoringWidget::updateDetails() {
    if(selected_.isEmpty()){details_->setPlainText(tr("Select a computer. Green: observed input intervals; orange: network; blue/purple: remote sessions. Drag the timeline; Ctrl+wheel changes scale."));return;}
    const auto points=controller_->points(selected_);const auto markers=controller_->markers(selected_);
    const auto total=monitoringTotals(points,markers,timeline_->start(),timeline_->end());
    QStringList lines;
    lines<<tr("Visible interval: %1 - %2").arg(QDateTime::fromSecsSinceEpoch(timeline_->start()).toLocalTime().toString(QStringLiteral("dd.MM.yyyy hh:mm")),QDateTime::fromSecsSinceEpoch(timeline_->end()).toLocalTime().toString(QStringLiteral("dd.MM.yyyy hh:mm")));
    lines<<tr("Observed: %1; input samples: %2; received: %3; sent: %4").arg(monitoringDuration(total.observed_seconds),monitoringDuration(total.input_seconds),monitoringBytes(total.rx_bytes),monitoringBytes(total.tx_bytes));
    lines<<tr("OS boots observed: %1; logons: %2; locks: %3").arg(total.boots).arg(total.logons).arg(total.locks);
    if(!points.isEmpty())lines<<tr("Latest observation in this Console: %1 (history is available offline)").arg(QDateTime::fromSecsSinceEpoch(points.back().utc).toLocalTime().toString(QStringLiteral("dd.MM.yyyy hh:mm:ss")));
    lines<<controller_->archiveStatus();
    lines<<tr("Input intervals do not measure productivity. Network includes LAN traffic. Missing data is not inactivity. Dashed remote sessions have an unconfirmed end.");
    if(controller_->historyGap(selected_))lines<<tr("Some history is unavailable or has rotated out. Totals cover received observations only.");
    if(!controller_->status(selected_).isEmpty())lines<<controller_->status(selected_);
    details_->setPlainText(lines.join(QLatin1Char('\n')));
}
}
