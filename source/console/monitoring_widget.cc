// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#include "console/monitoring_widget.h"
#include "console/support_widget.h"
#include "console/support_history.h"
#include "console/monitoring_controller.h"
#include "console/monitoring_report.h"
#include "console/computer_visual.h"
#include "console/network_plot.h"
#include <QFileDialog>
#include <QSaveFile>
#include <QMessageBox>
#include <QAbstractScrollArea>
#include <QComboBox>
#include <QCheckBox>
#include <QCollator>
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
#include <QSpinBox>
#include <QScrollBar>
#include <QSplitter>
#include <QToolTip>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QSettings>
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
    switch(kind){
    case Event::SUPPORT_ACCEPTED:case Event::SUPPORT_RDP_SEEN:return QColor(137,63,190);
    case Event::SUPPORT_TCP_SEEN:case Event::SUPPORT_TCP_GONE:return QColor(40,119,200);
    case Event::SUPPORT_REQUEST:case Event::SUPPORT_GAP:return QColor(210,133,18);
    case Event::LOGON:case Event::UNLOCK:return QColor(22,119,57);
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
QString networkTooltip(const NetworkPlotSegment& sample,double threshold) {
    if(!sample.known)return MonitoringWidget::tr("Network data unavailable at this time.");
    auto bytes=[](double value){return quint64(std::min<long double>(value,std::numeric_limits<quint64>::max()));};
    QString result=MonitoringWidget::tr("Received: %1/s - Sent: %2/s")
        .arg(monitoringBytes(bytes(sample.rx)),monitoringBytes(bytes(sample.tx)));
    if(threshold>0&&((sample.rx>0&&sample.rx<threshold)||(sample.tx>0&&sample.tx<threshold)))
        result+=QLatin1Char('\n')+MonitoringWidget::tr("Values below %1/s are hidden by the display filter.")
            .arg(monitoringBytes(quint64(threshold)));
    return result;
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
    void setTargets(QVector<InventoryTarget> targets){targets_=std::move(targets);
        if(std::none_of(targets_.cbegin(),targets_.cend(),[&](const auto& t){return t.key==selected_;}))selected_.clear();
        sortTargets();scale_dirty_=true;updateScroll();viewport()->update();}
    void setThreshold(double threshold){threshold_=std::max(0.,threshold);viewport()->update();}
    const QVector<InventoryTarget>& targets()const{return targets_;}
    void select(const QString& key){selected_=key;viewport()->update();}
    void setPeriod(int days){period_=days;span_=days*86400.;jumpNow();}
    void setSpan(double seconds){span_=std::clamp(seconds,900.,double(period_)*86400.);jumpNow();}
    void jumpNow(){follow_now_=true;scale_dirty_=true;const auto now=QDateTime::currentSecsSinceEpoch();range_from_=now-qint64(period_)*86400;start_=now-span_*.96;updateScroll();viewport()->update();if(rangeChanged)rangeChanged();}
    void pause(){follow_now_=false;}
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
        const int arrow_x=sort_column_?kName-kStateWidth-12:kName-kIdWidth-kStateWidth-16;
        const int arrow_y=kHeader/2;painter.setBrush(QColor(65,90,110));painter.setPen(Qt::NoPen);
        painter.drawPolygon(sort_order_==Qt::AscendingOrder?QPolygon({QPoint(arrow_x-3,arrow_y+2),QPoint(arrow_x+3,arrow_y+2),QPoint(arrow_x,arrow_y-2)}):
            QPolygon({QPoint(arrow_x-3,arrow_y-2),QPoint(arrow_x+3,arrow_y-2),QPoint(arrow_x,arrow_y+2)}));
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
            max_rate_=0;network_segments_.clear();
            for(const auto& target:targets_){auto segments=networkPlotSegments(controller_->points(target.key),start_,start_+span_);
                max_rate_=std::max(max_rate_,networkPlotMaximum(segments));network_segments_.insert(target.key,std::move(segments));}
            max_rate_=networkPlotNiceMaximum(max_rate_);
            scale_dirty_=false;
        }
        const double max_rate=max_rate_;
        painter.save();painter.setClipRect(QRect(0,kHeader,width,std::max(0,height-kHeader)));
        for(int row=first;row<last;++row) {
            const auto& target=targets_[row];const int y=kHeader+row*kRow-scroll;
            painter.fillRect(0,y,width,kRow,target.key==selected_?QColor(226,239,252):(row%2?QColor(249,250,252):QColor(Qt::white)));
            painter.setPen(QColor(220,224,230));painter.drawLine(0,y+kRow-1,width,y+kRow-1);
            painter.setPen(QColor(30,35,40));
            const int name_width=kName-kIdWidth-kStateWidth-34;
            computerPresenceIcon(online_.value(target.key,target.online_state)).paint(&painter,
                QRect(7,y+(kRow-kComputerIconSize)/2,kComputerIconSize,kComputerIconSize));
            painter.drawText(QRect(29,y,name_width,kRow),Qt::AlignVCenter,painter.fontMetrics().elidedText(target.name,Qt::ElideRight,name_width));
            const auto report=controller_->latest(target.key);
            painter.setPen(QColor(65,72,80));
            painter.drawText(QRect(kName-kIdWidth-kStateWidth,y,kIdWidth-4,kRow),Qt::AlignVCenter,
                painter.fontMetrics().elidedText(target.address,Qt::ElideRight,kIdWidth-4));
            painter.save();painter.setClipRect(QRect(kName,y,graph,kRow-1),Qt::IntersectClip);
            // Pale hatch distinguishes missing observations from observed inactivity.
            painter.fillRect(QRect(kName,y+2,graph,4),QBrush(QColor(228,231,235),Qt::BDiagPattern));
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
            }
            const QRectF network_plot(kName,y+8,graph,16);
            drawNetworkPlot(painter,network_plot,networkPlotProfile(network_segments_.value(target.key),
                network_plot,start_,start_+span_,max_rate,threshold_));
            const auto markers=controller_->markers(target.key);
            auto remote=[&](qint64 from,qint64 to,unsigned role,bool exact) {
                if(to<start_||from>start_+span_||to<from)return;
                QColor color=role==2?QColor(131,65,167):role==1?QColor(40,104,173):QColor(115,115,115);
                painter.setPen(QPen(color,1,exact?Qt::SolidLine:Qt::DashLine));
                painter.setBrush(QColor(color.red(),color.green(),color.blue(),120));
                painter.drawRect(QRect(x(from),y+27,std::max(1,x(to)-x(from)),3));
            };
            for(const auto& row:supportHistory(markers,0).rows) {
                qint64 begin=0,end=0;bool exact=false;
                if(!supportInterval(row,begin,end,exact)||end<start_||begin>start_+span_)continue;
                painter.setPen(QPen(QColor(137,63,190),2,exact?Qt::SolidLine:Qt::DashLine));
                painter.drawLine(x(begin),y+25,x(end),y+25);
                any=true;
            }
            for(const auto& marker:markers) {
                const auto& e=marker.event;
                if(e.kind()!=Event::REMOTE_START&&e.kind()!=Event::REMOTE_END&&marker.utc>=start_&&marker.utc<=start_+span_) {
                    const int px=x(supportTime(marker));
                    if(e.kind()==Event::SUPPORT_TCP_SEEN || e.kind()==Event::SUPPORT_TCP_GONE) {
                        painter.fillRect(QRect(px-1,y+20,3,3),markerColor(e.kind()));any=true;continue;
                    }
                    if(e.kind()>=Event::SUPPORT_TCP_SEEN)any=true;
                    painter.setPen(QPen(markerColor(e.kind()),1));painter.drawLine(px,y+1,px,y+30);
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
        const auto key=targets_[row].key;
        QMenu menu(this);auto* connect=menu.addAction(MonitoringWidget::tr("Connect to computer"));
        if(menu.exec(e->globalPos())==connect&&activated)activated(key);
    }
    void mousePressEvent(QMouseEvent* e)override {
        if(e->button()!=Qt::LeftButton)return;
        if(e->pos().y()<kHeader&&e->pos().x()<kName) {
            const int column=e->pos().x()<kName-kIdWidth-kStateWidth?0:1;
            sort_order_=column==sort_column_&&sort_order_==Qt::AscendingOrder?Qt::DescendingOrder:Qt::AscendingOrder;
            sort_column_=column;sortTargets();viewport()->update();e->accept();return;
        }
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
        for(const auto& marker:controller_->markers(targets_[row].key))if(std::abs(x(supportTime(marker))-e->pos().x())<=4){tip+=QLatin1Char('\n')+(marker.event.kind()>=Event::SUPPORT_TCP_SEEN?
            SupportWidget::tooltip(marker.event):markerText(marker.event.kind()));break;}
        for(const auto& r:supportHistory(controller_->markers(targets_[row].key),0).rows) {
            qint64 a=0,b=0;bool exact=false;
            if(!supportInterval(r,a,b,exact) || utc<a || utc>b)continue;
            const auto time=[](qint64 t){return QDateTime::fromSecsSinceEpoch(t).toString(QStringLiteral("dd.MM hh:mm:ss"));};
            tip+=QLatin1Char('\n')+SupportWidget::tooltip(r.marker.event)+QStringLiteral("  ")+
                 (exact?QString():QStringLiteral("~"))+time(a)+QStringLiteral(" – ")+time(b);
            break;
        }
        NetworkPlotSegment sample;
        for(const auto& segment:network_segments_.value(targets_[row].key))if(utc>=segment.from&&utc<segment.to){sample=segment;break;}
        tip+=QLatin1Char('\n')+networkTooltip(sample,threshold_);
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
    void sortTargets() {
        QCollator collator;collator.setCaseSensitivity(Qt::CaseInsensitive);collator.setNumericMode(true);
        std::sort(targets_.begin(),targets_.end(),[&](const InventoryTarget& a,const InventoryTarget& b) {
            int order=collator.compare(sort_column_?a.address:a.name,sort_column_?b.address:b.name);
            if(!order)order=collator.compare(sort_column_?a.name:a.address,sort_column_?b.name:b.address);
            if(!order)order=QString::compare(a.key,b.key,Qt::CaseSensitive);
            return sort_order_==Qt::AscendingOrder?order<0:order>0;
        });
    }
    int sort_column_=0;Qt::SortOrder sort_order_=Qt::AscendingOrder;
    int x(double utc)const{return kName+int(std::clamp((utc-start_)*std::max(1,viewport()->width()-kName)/span_,-32760.,32760.));}
    void clampStart(){const double end=QDateTime::currentSecsSinceEpoch()+span_*.04;start_=std::clamp(start_,double(range_from_),std::max(double(range_from_),end-span_));}
    void updateScroll(){clampStart();setting_=true;verticalScrollBar()->setRange(0,std::max(0,targets_.size()*kRow-viewport()->height()+kHeader));verticalScrollBar()->setPageStep(std::max(1,viewport()->height()-kHeader));horizontalScrollBar()->setRange(0,std::max(0,int(QDateTime::currentSecsSinceEpoch()+span_*.04-span_-range_from_)));horizontalScrollBar()->setPageStep(int(span_));horizontalScrollBar()->setSingleStep(std::max(1,int(span_/20)));horizontalScrollBar()->setValue(int(start_-range_from_));setting_=false;}
    MonitoringController* controller_;QVector<InventoryTarget> targets_;QString selected_;QHash<QString,int> online_;
    QHash<QString,QVector<NetworkPlotSegment>> network_segments_;double threshold_=10240;
    double start_=0,span_=86400,drag_start_=0,max_rate_=1024;bool scale_dirty_=true;qint64 range_from_=0;int period_=1,drag_x_=0;bool setting_=false,drag_=false,follow_now_=true;
};
namespace {
class NetworkDetail final:public QWidget {
public:
    explicit NetworkDetail(QWidget* parent):QWidget(parent){setMouseTracking(true);setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Expanding);}
    QSize minimumSizeHint()const override{return QSize(220,fontMetrics().height()*6);}
    QSize sizeHint()const override{return QSize(600,fontMetrics().height()*12);}
    void setThreshold(double threshold){threshold_=std::max(0.,threshold);update();}
    void setData(QVector<MonitoringPoint> points,qint64 from,qint64 to){
        from_=from;to_=to;segments_=networkPlotSegments(points,from,to);
        maximum_=networkPlotNiceMaximum(networkPlotMaximum(segments_));update();
    }
protected:
    void paintEvent(QPaintEvent*)override {
        QPainter p(this);p.fillRect(rect(),QColor(249,250,252));
        const QRectF plot=plotRect();const int text_height=fontMetrics().height();
        p.setPen(QColor(75,82,90));p.drawText(QRect(8,0,width()-16,text_height+6),Qt::AlignVCenter,
            threshold_>0?MonitoringWidget::tr("Received / sent - display filter applied"):
                MonitoringWidget::tr("Received / sent - all network traffic"));
        const int divisions=std::clamp(int(plot.height()/std::max(1,text_height*2)),2,10);
        const double step=networkPlotNiceMaximum(maximum_/divisions);
        auto draw_tick=[&](double rate){
            const double y=plot.bottom()-rate/maximum_*plot.height();p.setPen(QColor(220,225,232));
            p.drawLine(QPointF(plot.left(),y),QPointF(plot.right(),y));p.setPen(QColor(80,88,98));
            p.drawText(QRectF(0,y-text_height/2.,plot.left()-8,text_height),Qt::AlignRight|Qt::AlignVCenter,
                monitoringBytes(quint64(rate))+QStringLiteral("/s"));
        };
        // The ceiling is always labelled, even when the nice step does not divide
        // it exactly. Skip its near neighbour instead of overlapping both labels.
        draw_tick(maximum_);double previous_y=plot.top();
        for(double rate=std::floor(maximum_/step)*step;rate>=0;rate-=step){
            if(rate>=maximum_)continue;
            const double y=plot.bottom()-rate/maximum_*plot.height();
            if(y-previous_y<text_height+4)continue;
            draw_tick(rate);previous_y=y;
        }
        if(to_<=from_)return;
        drawNetworkPlot(p,plot,networkPlotProfile(segments_,plot,from_,to_,maximum_,threshold_));
        const double steps[]={1,5,10,15,30,60,300,900,1800,3600,10800,21600,43200,86400,172800,604800};
        const int label_width=fontMetrics().horizontalAdvance(QStringLiteral("27.12 23:59"))+24;
        double tick=steps[sizeof(steps)/sizeof(*steps)-1];
        for(double value:steps)if((to_-from_)/value<=plot.width()/label_width){tick=value;break;}
        p.setPen(QColor(80,88,98));
        for(double time=std::ceil(from_/tick)*tick;time<=to_;time+=tick){
            const double x=plot.left()+(time-from_)*plot.width()/double(to_-from_);
            p.setPen(QColor(220,225,232));p.drawLine(QPointF(x,plot.top()),QPointF(x,plot.bottom()));
            p.setPen(QColor(80,88,98));const double left=std::clamp(x-label_width/2.,plot.left(),std::max(plot.left(),plot.right()-label_width));
            p.drawText(QRectF(left,plot.bottom()+3,label_width,text_height*2),Qt::AlignHCenter|Qt::AlignTop,
                QDateTime::fromSecsSinceEpoch(qint64(time)).toLocalTime().toString(QStringLiteral("dd.MM hh:mm")));
        }
    }
    void mouseMoveEvent(QMouseEvent* event)override {
        const auto plot=plotRect();if(!plot.contains(event->pos())||to_<=from_)return;
        const double time=from_+(event->pos().x()-plot.left())/plot.width()*(to_-from_);
        NetworkPlotSegment sample;for(const auto& segment:segments_)if(time>=segment.from&&time<segment.to){sample=segment;break;}
        QToolTip::showText(event->globalPos(),QDateTime::fromSecsSinceEpoch(qint64(time)).toLocalTime().toString(QStringLiteral("dd.MM.yyyy hh:mm:ss"))+
            QLatin1Char('\n')+networkTooltip(sample,threshold_),this);
    }
private:
    QRectF plotRect()const {
        const int text_height=fontMetrics().height();
        const int left=fontMetrics().horizontalAdvance(monitoringBytes(quint64(maximum_))+QStringLiteral("/s"))+14;
        return QRectF(left,text_height*1.5+8,std::max(1,width()-left-14),std::max(1.,height()-text_height*3.5-16));
    }
    QVector<NetworkPlotSegment> segments_;qint64 from_=0,to_=0;double maximum_=1024,threshold_=0;
};
}
MonitoringWidget::MonitoringWidget(MonitoringController* controller,QWidget* parent):QWidget(parent),controller_(controller) {
    auto* layout=new QVBoxLayout(this);layout->setContentsMargins(0,0,0,0);layout->setSpacing(4);
    auto* splitter=new QSplitter(Qt::Vertical,this);timeline_=new MonitoringTimeline(controller,splitter);
    auto* lower=new QWidget(splitter);auto* lower_layout=new QVBoxLayout(lower);lower_layout->setContentsMargins(0,0,0,0);lower_layout->setSpacing(3);
    auto* network_controls=new QHBoxLayout;
    auto* expand=new QToolButton(lower);expand->setText(tr("Network details"));expand->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    expand->setArrowType(Qt::RightArrow);expand->setCheckable(true);expand->setMinimumHeight(26);network_controls->addWidget(expand);
    network_controls->addSpacing(10);network_controls->addWidget(new QLabel(tr("Track threshold:"),lower));
    auto* threshold=new QComboBox(lower);threshold->addItem(tr("All traffic"),0);threshold->addItem(tr("1 KB/s"),1024);
    threshold->addItem(tr("10 KB/s"),10240);threshold->addItem(tr("100 KB/s"),102400);
    const int saved_threshold=QSettings().value(QStringLiteral("Monitoring/track-threshold"),10240).toInt();
    const int threshold_index=threshold->findData(saved_threshold);threshold->setCurrentIndex(threshold_index<0?2:threshold_index);
    threshold->setToolTip(tr("Display filter only. Reports and traffic totals include all collected data."));network_controls->addWidget(threshold);
    auto* apply_threshold=new QCheckBox(tr("Apply threshold to details"),lower);
    apply_threshold->setChecked(QSettings().value(QStringLiteral("Monitoring/detail-threshold"),false).toBool());
    network_controls->addWidget(apply_threshold);network_controls->addStretch();lower_layout->addLayout(network_controls);
    network_detail_=new NetworkDetail(lower);network_detail_->hide();lower_layout->addWidget(network_detail_,1);
    auto set_threshold=[this,threshold,apply_threshold](){
        const int value=threshold->currentData().toInt();timeline_->setThreshold(value);
        static_cast<NetworkDetail*>(network_detail_)->setThreshold(apply_threshold->isChecked()?value:0);
        QSettings settings;settings.setValue(QStringLiteral("Monitoring/track-threshold"),value);
        settings.setValue(QStringLiteral("Monitoring/detail-threshold"),apply_threshold->isChecked());
    };
    connect(threshold,QOverload<int>::of(&QComboBox::currentIndexChanged),this,set_threshold);
    connect(apply_threshold,&QCheckBox::toggled,this,set_threshold);set_threshold();
    connect(expand,&QToolButton::toggled,this,[this,expand](bool visible){expand->setArrowType(visible?Qt::DownArrow:Qt::RightArrow);network_detail_->setVisible(visible);});
    auto* summary=new QFrame(lower);summary->setObjectName(QStringLiteral("monitoringSummary"));
    summary->setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Fixed);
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
    polling_button_=new QPushButton(tr("Stop"),controls_);polling_button_->setFixedHeight(28);controls->addWidget(polling_button_);
    controls->addWidget(new QLabel(tr("Every:"),controls_));
    polling_interval_=new QSpinBox(controls_);polling_interval_->setRange(1,3600);polling_interval_->setSuffix(tr(" s"));
    polling_interval_->setValue(controller_->historyIntervalSeconds());polling_interval_->setFixedHeight(28);controls->addWidget(polling_interval_);
    connect(polling_interval_,QOverload<int>::of(&QSpinBox::valueChanged),controller_,&MonitoringController::setHistoryIntervalSeconds);
    auto* export_button=new QPushButton(tr("Export report"),controls_);export_button->setFixedHeight(28);
    export_button->setToolTip(tr("Export this group for the full selected day, week or month."));
    auto* export_menu=new QMenu(export_button);
    auto* export_html=export_menu->addAction(tr("HTML report"));
    auto* export_csv=export_menu->addAction(tr("Excel (CSV)"));
    export_button->setMenu(export_menu);controls->addWidget(export_button);
    connect(export_html,&QAction::triggered,this,[this](){exportReport(true);});
    connect(export_csv,&QAction::triggered,this,[this](){exportReport(false);});
    status_=new QLabel(controls_);controls->addWidget(status_);
    connect(zoom_,QOverload<int>::of(&QComboBox::currentIndexChanged),this,[this](){timeline_->setSpan(zoom_->currentData().toDouble());});
    connect(now,&QPushButton::clicked,this,[this](){timeline_->jumpNow();});
    connect(refresh,&QPushButton::clicked,this,[this](){
        const bool was_running=controller_->isHistoryEnabled();setPolling(true);if(was_running)controller_->refresh(true);
    });
    connect(polling_button_,&QPushButton::clicked,this,[this](){setPolling(!controller_->isHistoryEnabled());});
    connect(controller_,&MonitoringController::pollingChanged,this,[this](){updatePollingControls();});
    connect(controller_,&MonitoringController::resultChanged,this,[this](const QString&){timeline_->refresh();updateDetails();});
    connect(controller_,&MonitoringController::historyProgressChanged,this,[this](int queued,int running){
        history_queued_=queued;history_running_=running;updatePollingControls();
    });
    timeline_->selected=[this](QString key){selected_=key;updateDetails();emit endpointSelected(key);};
    timeline_->activated=[this](QString key){emit connectRequested(key);};
    timeline_->rangeChanged=[this](){updateDetails();};
    updateDetails();updatePollingControls();
}
QWidget* MonitoringWidget::controlsWidget()const{return controls_;}
void MonitoringWidget::setTargets(QVector<InventoryTarget> targets){targets_=std::move(targets);
    if(std::none_of(targets_.cbegin(),targets_.cend(),[&](const auto& target){return target.key==selected_;}))selected_.clear();
    timeline_->setTargets(targets_);timeline_->select(selected_);updateDetails();}
void MonitoringWidget::setEndpointStatus(const QString& key,int online){timeline_->setEndpointStatus(key,online);}
void MonitoringWidget::selectEndpoint(const QString& key){selected_=key;timeline_->select(key);updateDetails();}
void MonitoringWidget::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);setPolling(polling_requested_);
}
void MonitoringWidget::hideEvent(QHideEvent* event) {
    controller_->setHistoryEnabled(false);timeline_->pause();QWidget::hideEvent(event);
}
void MonitoringWidget::setPolling(bool enabled) {
    polling_requested_=enabled;
    controller_->setHistoryFrom(QDateTime::currentSecsSinceEpoch()-qint64(period_days_)*86400);
    controller_->setHistoryEnabled(enabled&&isVisible());
    if(enabled&&isVisible())timeline_->jumpNow();else timeline_->pause();
    updatePollingControls();
}
void MonitoringWidget::updatePollingControls() {
    const bool running=controller_->isHistoryEnabled();
    if(polling_button_)polling_button_->setText(running?tr("Stop"):tr("Start"));
    if(polling_interval_) {
        const QSignalBlocker blocker(polling_interval_);polling_interval_->setValue(controller_->historyIntervalSeconds());
    }
    if(!status_)return;
    if(!running)status_->setText(tr("Stopped - received history"));
    else if(history_queued_||history_running_)status_->setText(tr("Source: Hosts - receiving %1").arg(history_queued_+history_running_));
    else status_->setText(tr("Source: Hosts"));
    status_->setToolTip(controller_->archiveStatus());
}
void MonitoringWidget::setPeriod(int days) {
    period_days_=days;if(zoom_){const QSignalBlocker blocker(zoom_);zoom_->setCurrentIndex(days==1?2:days==7?3:4);}
    timeline_->setPeriod(days);controller_->setHistoryFrom(QDateTime::currentSecsSinceEpoch()-qint64(days)*86400);
    if(controller_->isHistoryEnabled())controller_->refresh(true);else timeline_->pause();updateDetails();
}
void MonitoringWidget::exportReport(bool html) {
    if(targets_.isEmpty())return;
    const qint64 to=QDateTime::currentSecsSinceEpoch(),from=to-qint64(period_days_)*86400;
    QVector<MonitoringReportSource> sources;sources.reserve(targets_.size());
    for(const auto& target:timeline_->targets()) {
        MonitoringReportSource source;source.name=target.name;source.id=target.address;source.group=target.group;
        source.points=controller_->points(target.key);source.markers=controller_->markers(target.key);
        source.current=controller_->latest(target.key).current();source.history_received=controller_->historyReceived(target.key);
        source.history_gap=controller_->historyGap(target.key);
        QStringList statuses{controller_->status(target.key),controller_->historyStatus(target.key)};
        statuses.removeAll(QString());statuses.removeDuplicates();source.status=statuses.join(QStringLiteral("; "));
        sources.push_back(std::move(source));
    }
    const auto report=buildMonitoringReport(sources,from,to);
    const QString extension=html?QStringLiteral(".html"):QStringLiteral(".csv");
    QString path=QFileDialog::getSaveFileName(this,tr("Export report"),
        QStringLiteral("aspia-statistics-")+QDateTime::fromSecsSinceEpoch(to).toString(QStringLiteral("yyyyMMdd-HHmm"))+extension,
        html?tr("HTML report (*.html)"):tr("Excel CSV (*.csv)"));
    if(path.isEmpty())return;
    if(!path.endsWith(extension,Qt::CaseInsensitive))path+=extension;
    QSaveFile file(path);const QByteArray data=html?monitoringReportHtml(report):monitoringReportCsv(report);
    if(!file.open(QIODevice::WriteOnly)||file.write(data)!=data.size()||!file.commit())
        QMessageBox::warning(this,tr("Export report"),tr("Could not save the report: %1").arg(file.errorString()));
}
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
