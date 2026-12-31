// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#include "console/monitoring_widget.h"
#include "console/remote_journal.h"
#include "console/program_panel.h"
#include "console/usage_panel.h"
#include "console/monitoring_controller.h"
#include "console/monitoring_report.h"
#include "console/computer_visual.h"
#include "console/clock_display.h"
#include "console/network_plot.h"
#include "console/timeline_view.h"
#include "console/traffic_meter_display.h"
#include <QElapsedTimer>
#include <QTimer>
#include <QSlider>
#include <QTreeWidget>
#include <QHeaderView>
#include <QApplication>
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
constexpr int kHeader=36;
constexpr int kMinRow=26,kDefaultRow=32,kMaxRow=112;
const QColor kClockColor(186,19,104);

QString activityText(qint64 ms) {
    if (ms<0) return QStringLiteral("—");
    const auto seconds=ms/1000;
    return QStringLiteral("%1:%2:%3").arg(seconds/3600,2,10,QLatin1Char('0'))
        .arg(seconds/60%60,2,10,QLatin1Char('0')).arg(seconds%60,2,10,QLatin1Char('0'));
}

struct TimelineRow {
    timeline::Activity activity;
    programs::ToolBands tools;
    timeline::Traffic traffic;
    QVector<NetworkPlotSegment> network;
    std::vector<timeline::ClockBand> offsets;
    qint64 input_ms=-1,observed_ms=0;
    qint64 measured_start=-1,measured_end=-1;
    double measured_peak=0;
    double from=0,to=0;
    int count=0;

    TimelineRow(const QVector<MonitoringPoint>& points,const QVector<MonitoringMarker>& markers)
        : activity(points),tools(programs::toolBands(points)),count(points.size()) {
        // Keep the expensive event sweep outside wheel/drag frames.
        network=networkPlotSegments(points,0,double(common::monitor_clock::kMaxUtc));
        std::vector<timeline::ClockStep> steps;
        for (const auto& m:markers)
            if (m.event.kind()==Event::CLOCK_CHANGE)
                steps.push_back({m.utc,m.event.observed_clock_utc(),m.event.clock_step_seconds()});
        offsets=timeline::clockBands(points,std::move(steps));
        if (!points.isEmpty()) {
            from=double(common::monitor_clock::kMaxUtc);
            for (const auto& p:points) if (p.duration_ms) {
                from=std::min(from,p.utc-p.duration_ms/1000.);
                to=std::max(to,double(p.utc));
            }
        }
    }
    double measure(qint64 start,qint64 end,const QVector<MonitoringPoint>& points) {
        if(start==measured_start && end==measured_end)return measured_peak;
        measured_start=start;measured_end=end;
        traffic={};
        observed_ms=activity.observed.duration(start*1000,end*1000);
        input_ms=observed_ms?activity.input.duration(start*1000,end*1000):-1;
        double peak=0;
        auto it=std::upper_bound(network.cbegin(),network.cend(),double(start),
            [](double time,const NetworkPlotSegment& s){return time<s.to;});
        for (;it!=network.cend() && it->from<end;++it) {
            if (it->known) peak=std::max({peak,it->rx,it->tx});
            if(it->traffic_index>=0 && it->traffic_index<points.size())
                traffic.add(points[it->traffic_index],std::max(it->from,double(start)),std::min(it->to,double(end)));
            else if(it->known)traffic.incomplete=true;
        }
        measured_peak=peak;
        return peak;
    }
};
QColor markerColor(Event::Kind kind) {
    switch(kind){case Event::LOGON:case Event::UNLOCK:return QColor(22,119,57);
    case Event::LOCK:case Event::LOGOFF:return QColor(182,49,49);
    case Event::CLOCK_CHANGE:return QColor(202,32,115);
    case Event::SHUTDOWN:return QColor(65,77,94);
    case Event::BOOT:return QColor(38,98,185);
    default:return QColor(110,110,110);}
}
QString markerText(const Event& event) {
    const auto kind=event.kind();
    if (kind==Event::CLOCK_CHANGE)
        return MonitoringWidget::tr("System clock change: %1. Last reading: %2. New reading: %3.")
            .arg(clockDifference(event.clock_step_seconds()),clockStamp(event.previous_clock_utc()),
                 clockStamp(event.observed_clock_utc()));
    switch(kind){case Event::HOST_START:return MonitoringWidget::tr("Host service started");
    case Event::HOST_STOP:return MonitoringWidget::tr("Host service stopped");
    case Event::LOGON:return MonitoringWidget::tr("Windows logon");
    case Event::LOGOFF:return MonitoringWidget::tr("Windows logoff");
    case Event::LOCK:return MonitoringWidget::tr("Desktop locked");
    case Event::UNLOCK:return MonitoringWidget::tr("Desktop unlocked");
    case Event::SUSPEND:return MonitoringWidget::tr("Sleep");case Event::RESUME:return MonitoringWidget::tr("Wake");
    case Event::BOOT:return MonitoringWidget::tr("OS boot observed");
    case Event::SHUTDOWN:return MonitoringWidget::tr("Windows shutdown");
    case Event::TOOL_START:return MonitoringWidget::tr("Application activity detected");
    case Event::TOOL_END:return MonitoringWidget::tr("Application activity ended");
    case Event::TOOL_GAP:return MonitoringWidget::tr("Observation interrupted");
    case Event::REMOTE_START:return MonitoringWidget::tr("Remote session started");
    case Event::REMOTE_END:return MonitoringWidget::tr("Remote session ended");default:return MonitoringWidget::tr("Event");}
}
QString networkTooltip(const NetworkPlotSegment& sample,double threshold,const QString& category=QString()) {
    if(!sample.known)return MonitoringWidget::tr("Network data unavailable at this time.");
    auto bytes=[](double value){return quint64(std::min<long double>(value,std::numeric_limits<quint64>::max()));};
    QString result=category.isEmpty()?MonitoringWidget::tr("Received: %1/s - Sent: %2/s")
        .arg(monitoringBytes(bytes(sample.rx)),monitoringBytes(bytes(sample.tx))):
        MonitoringWidget::tr("%1: received + sent %2/s").arg(category,monitoringBytes(bytes(sample.rx)));
    if(threshold>0&&((sample.rx>0&&sample.rx<threshold)||(sample.tx>0&&sample.tx<threshold)))
        result+=QLatin1Char('\n')+MonitoringWidget::tr("Values below %1/s are hidden by the display filter.")
            .arg(monitoringBytes(quint64(threshold)));
    return result;
}
}
class MonitoringTimeline final:public QAbstractScrollArea {
public:
    explicit MonitoringTimeline(MonitoringController* controller,QWidget* parent)
        :QAbstractScrollArea(parent),controller_(controller) {
        readWidths();
        setMouseTracking(true);viewport()->setMouseTracking(true);setMinimumHeight(180);
        row_height_=std::clamp(QSettings().value(QStringLiteral("Monitoring/row-height"),kDefaultRow).toInt(),kMinRow,kMaxRow);
        verticalScrollBar()->setSingleStep(row_height_);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
        connect(verticalScrollBar(),&QScrollBar::valueChanged,this,[this](){viewport()->update();});
        connect(horizontalScrollBar(),&QScrollBar::valueChanged,this,[this](int value){
            if (setting_) return;
            stopMotion();
            follow_now_=false;
            start_=range_from_+value;
            moved();
        });
        animation_.setInterval(16);
        animation_.setTimerType(Qt::PreciseTimer);
        connect(&animation_,&QTimer::timeout,this,[this](){animate();});
        setPeriod(1);
    }
    std::function<void(QString)> selected,activated;
    std::function<void()> rangeChanged;
    std::function<void(int)> rowHeightChanged,leftChanged;
    int graphLeft() const{return edges_[5];}
    void setEndpointStatus(const QString& key,int online){online_[key]=online;viewport()->update();}
    void setTargets(QVector<InventoryTarget> targets){
        stopMotion();targets_=std::move(targets);
        if(std::none_of(targets_.cbegin(),targets_.cend(),[&](const auto& t){return t.key==selected_;}))selected_.clear();
        rows_.clear();
        if(sort_column_<2)sortTargets();
        scale_dirty_=true;updateScroll();viewport()->update();
    }
    void setThreshold(double threshold){threshold_=std::max(0.,threshold);viewport()->update();}
    const QVector<InventoryTarget>& targets()const{return targets_;}
    void select(const QString& key){selected_=key;viewport()->update();}
    void setPeriod(int days){period_=days;span_=days*86400.;jumpNow();}
    void setSpan(double seconds){span_=std::clamp(seconds,60.,double(period_)*86400.);jumpNow();}
    double span()const{return span_;}
    int rowHeight()const{return row_height_;}
    void setRowHeight(int value,int y=-1){
        value=std::clamp(value,kMinRow,kMaxRow);
        if (value==row_height_)return;
        // Toolbar changes have no pointer over the tracks. Keep the selected
        // track in view if visible, otherwise preserve the top of the list.
        if(y<0 && !selected_.isEmpty()){
            for(int i=0;i<targets_.size();++i){
                if(targets_[i].key!=selected_)continue;
                const int top=kHeader+i*row_height_-verticalScrollBar()->value();
                if(top<viewport()->height() && top+row_height_>kHeader)
                    y=top+row_height_/2;
                break;
            }
        }
        const int offset=std::max(y-kHeader,0);
        const double row=double(verticalScrollBar()->value()+offset)/row_height_;
        row_height_=value;
        verticalScrollBar()->setSingleStep(value);
        updateScroll();
        verticalScrollBar()->setValue(qRound(row*value)-offset);
        viewport()->update();
        if (rowHeightChanged)rowHeightChanged(value);
    }
    void jumpNow(){
        stopMotion();follow_now_=true;
        const auto now=QDateTime::currentSecsSinceEpoch();
        range_from_=now-qint64(period_)*86400;
        start_=timeline::liveStart(now,span_,period_);
        moved();
    }
    void pause(){stopMotion();follow_now_=false;}
    qint64 start()const{return qint64(start_);}
    qint64 end()const{return qint64(start_+span_);}
    void refresh(const QString& key){
        rows_.erase(key);scale_dirty_=true;
        if(follow_now_){
            const auto now=QDateTime::currentSecsSinceEpoch();
            range_from_=now-qint64(period_)*86400;
            start_=timeline::liveStart(now,span_,period_);
        }
        updateScroll();viewport()->update();
    }
protected:
    void changeEvent(QEvent* e)override{
        QAbstractScrollArea::changeEvent(e);
        if(e->type()==QEvent::FontChange || e->type()==QEvent::LanguageChange)readWidths();
    }
    void resizeEvent(QResizeEvent* event)override{QAbstractScrollArea::resizeEvent(event);updateScroll();}
    void paintEvent(QPaintEvent*)override {
        QPainter painter(viewport());painter.fillRect(viewport()->rect(),Qt::white);
        const int width=viewport()->width(),height=viewport()->height(),graph=graphWidth();
        painter.fillRect(0,0,width,kHeader,QColor(242,245,248));
        painter.setPen(QColor(45,55,65));
        const auto& edges=edges_;
        const QString labels[]={MonitoringWidget::tr("Computer"),QStringLiteral("ID"),MonitoringWidget::tr("Activity"),
                                QStringLiteral("LAN"),QStringLiteral("WAN")};
        for(int i=0;i<5;++i) {
            const QRect label(edges[i]+6,0,edges[i+1]-edges[i]-22,kHeader);
            painter.drawText(label,Qt::AlignVCenter,painter.fontMetrics().elidedText(labels[i],Qt::ElideRight,label.width()));
            painter.fillRect(edges[i+1]-1,0,1,kHeader,QColor(215,220,225));
        }
        const int arrow_x=edges[sort_column_+1]-10;
        const int arrow_y=kHeader/2;painter.setBrush(QColor(65,90,110));painter.setPen(Qt::NoPen);
        painter.drawPolygon(sort_order_==Qt::AscendingOrder?QPolygon({QPoint(arrow_x-3,arrow_y+2),QPoint(arrow_x+3,arrow_y+2),QPoint(arrow_x,arrow_y-2)}):
            QPolygon({QPoint(arrow_x-3,arrow_y-2),QPoint(arrow_x+3,arrow_y-2),QPoint(arrow_x,arrow_y+2)}));
        painter.save();painter.setClipRect(QRect(edges_[5],0,graph,height));
        double tick=1;const double steps[]={1,2,5,10,15,30,60,120,300,600,900,1800,3600,7200,10800,21600,43200,86400,172800,604800};
        const int spacing=painter.fontMetrics().horizontalAdvance(QStringLiteral("23:59:59"))+22;
        for(double step:steps){tick=step;if(span_/step<=double(graph)/spacing)break;}
        const QString format=tick<60?QStringLiteral("hh:mm:ss\ndd.MM"):
            span_>172800?QStringLiteral("dd.MM\nhh:mm"):QStringLiteral("hh:mm\ndd.MM");
        for(double t=std::ceil(start_/tick)*tick;t<start_+span_;t+=tick) {
            const int px=x(t);painter.setPen(QColor(60,65,70));
            const auto dt=QDateTime::fromSecsSinceEpoch(qint64(t)).toLocalTime();
            painter.drawText(QRect(px+4,1,125,kHeader-2),Qt::AlignVCenter,dt.toString(format));
        }
        painter.restore();
        const int scroll=verticalScrollBar()->value();
        const int first=std::max(0,scroll/row_height_),last=std::min(targets_.size(),(scroll+height-kHeader)/row_height_+1);
        prepareRows();
        const int strip=std::max(4,row_height_/7),bottom=std::max(3,row_height_/10);
        painter.save();painter.setClipRect(QRect(0,kHeader,width,std::max(0,height-kHeader)));
        for(int row=first;row<last;++row) {
            const auto& target=targets_[row];const int y=kHeader+row*row_height_-scroll;
            const auto& data=rows_.at(target.key);
            painter.fillRect(0,y,width,row_height_,target.key==selected_?QColor(226,239,252):(row%2?QColor(249,250,252):QColor(Qt::white)));
            painter.setPen(QColor(220,224,230));painter.drawLine(0,y+row_height_-1,width,y+row_height_-1);
            painter.setPen(QColor(30,35,40));
            const int name_width=edges_[1]-34;
            computerPresenceIcon(online_.value(target.key,target.online_state)).paint(&painter,
                QRect(7,y+(row_height_-kComputerIconSize)/2,kComputerIconSize,kComputerIconSize));
            const bool saved=controller_->archiveOnly(target.key);
            const auto badge=saved?MonitoringWidget::tr("Archive"):QString();
            const int badgeWidth=saved?std::min(name_width/2,painter.fontMetrics().horizontalAdvance(badge)+10):0;
            painter.drawText(QRect(29,y,name_width-badgeWidth,row_height_),Qt::AlignVCenter,
                             painter.fontMetrics().elidedText(target.name,Qt::ElideRight,name_width-badgeWidth));
            if(saved){
                painter.setPen(QColor(132,81,12));
                painter.drawText(QRect(29+name_width-badgeWidth,y,badgeWidth,row_height_),
                                 Qt::AlignVCenter|Qt::AlignRight,
                                 painter.fontMetrics().elidedText(badge,Qt::ElideRight,badgeWidth));
            }
            const auto report=controller_->latest(target.key);
            painter.setPen(QColor(65,72,80));
            painter.drawText(QRect(edges_[1]+6,y,edges_[2]-edges_[1]-8,row_height_),Qt::AlignVCenter,
                painter.fontMetrics().elidedText(target.address,Qt::ElideRight,edges_[2]-edges_[1]-8));
            painter.setPen(data.input_ms>0?QColor(22,110,59):QColor(98,110,123));
            painter.drawText(QRect(edges_[2],y,edges_[3]-edges_[2]-10,row_height_),
                             Qt::AlignVCenter|Qt::AlignRight,activityText(data.input_ms));
            for(int i=3;i<=4;++i){
                const auto& traffic=data.traffic;
                const auto value=i==3?traffic.lan:traffic.wan;
                QString label=traffic.observed_ms?monitoringBytes(value):QStringLiteral("—");
                if(traffic.observed_ms && traffic.incomplete)label+=QLatin1Char('*');
                const QRect area(edges[i]+2,y,edges[i+1]-edges[i]-9,row_height_);
                painter.setPen(!traffic.observed_ms?QColor(110,120,130):
                    i==3?QColor(29,98,165):QColor(167,76,8));
                painter.drawText(area,Qt::AlignVCenter|Qt::AlignRight,
                                 painter.fontMetrics().elidedText(label,Qt::ElideMiddle,area.width()));
            }
            painter.save();painter.setClipRect(QRect(edges_[5],y,graph,row_height_-1),Qt::IntersectClip);
            for(double t=std::ceil(start_/tick)*tick;t<start_+span_;t+=tick)
                painter.fillRect(x(t),y,1,row_height_-1,QColor(218,225,230,150));
            // The common axis is never moved to the Host's raw date. Tint
            // the entire time slice below the input, network and session plots.
            for(const auto& band:data.offsets) {
                if(band.from>=start_+span_)break;
                if(band.to<=start_)continue;
                const int left=x(band.from),length=std::max(1,x(band.to)-left);
                painter.fillRect(left,y,length,row_height_-1,QColor(206,31,116,32));
            }
            bool any=data.to>start_ && data.from<start_+span_;
            painter.fillRect(QRect(edges_[5],y+2,graph,strip),QBrush(QColor(228,231,235),Qt::BDiagPattern));
            auto bands=[&](const timeline::Bands& intervals,const QColor& color) {
                int last=-1;
                intervals.visible(start()*1000,end()*1000,[&](auto a,auto b){
                    const int left=x(a/1000.),right=std::max(left+1,x(b/1000.));
                    if(right<=last)return;
                    painter.fillRect(std::max(left,last),y+2,right-std::max(left,last),strip,color);
                    last=right;
                });
            };
            bands(data.activity.observed,QColor(224,239,226));
            bands(data.activity.input,QColor(35,137,68));
            // One strip per recorded tool. Keep input and confirmed Aspia sessions separate.
            int toolTop=y+strip+4;
            int visibleTools=0;
            for(const auto& lane:data.tools)
                if(lane.duration(start()*1000,end()*1000)) ++visibleTools;
            if(visibleTools){
                const int h=std::clamp((row_height_-strip-bottom-13)/visibleTools,1,3);
                for(unsigned j=0;j<data.tools.size();++j){
                    const auto& lane=data.tools[j];
                    if(!lane.duration(start()*1000,end()*1000))continue;
                    const QColor color=programs::toolColor(j+1);
                    lane.visible(start()*1000,end()*1000,[&](auto a,auto b){
                        const int l=x(a/1000.);
                        painter.fillRect(l,toolTop,std::max(1,x(b/1000.)-l),h,color);
                    });
                    toolTop+=h;
                }
                ++toolTop;
            }
            const QRectF network_plot(edges_[5],toolTop,graph,y+row_height_-bottom-5-toolTop);
            drawNetworkPlot(painter,network_plot,networkPlotProfile(data.network,network_plot,start_,start_+span_,max_rate_,threshold_));
            const auto markers=controller_->markers(target.key);
            auto remote=[&](qint64 from,qint64 to,unsigned role,bool exact) {
                if(to<start_||from>start_+span_||to<from)return;
                any=true;
                QColor color=role==2?QColor(131,65,167):role==1?QColor(40,104,173):QColor(115,115,115);
                painter.setPen(QPen(color,1,exact?Qt::SolidLine:Qt::DashLine));
                painter.setBrush(QColor(color.red(),color.green(),color.blue(),120));
                painter.drawRect(QRect(x(from),y+row_height_-bottom-2,std::max(1,x(to)-x(from)),bottom));
            };
            for(const auto& marker:markers) {
                const auto& e=marker.event;
                if(e.kind()!=Event::REMOTE_START&&e.kind()!=Event::REMOTE_END&&marker.utc>=start_&&marker.utc<=start_+span_) {
                    any=true;
                    const int px=x(marker.utc);
                    painter.setPen(QPen(markerColor(e.kind()),e.kind()==Event::CLOCK_CHANGE?3:1));
                    painter.drawLine(px,y+1,px,y+row_height_-2);
                    painter.setBrush(markerColor(e.kind()));
                    const QPolygon arrow({QPoint(px-3,y+1),QPoint(px+3,y+1),QPoint(px,y+5)});
                    painter.drawPolygon(arrow);
                }
            }
            for(const auto& session:monitoringRemoteIntervals(markers,report.current(),kAllMonitoringSessions))
                remote(session.from,session.to,session.role,session.exact);
            for(const auto& band:data.offsets) {
                if(band.from>=start_+span_)break;
                if(band.to<=start_)continue;
                const int left=std::max(edges_[5],x(band.from));
                const int right=std::min(width,x(band.to));
                if(band.from>=start_){
                    painter.fillRect(left,y,2,row_height_-1,kClockColor);
                    painter.fillRect(left,y,5,4,kClockColor);
                }
                // A clipped band still shows the original start, not the
                // left edge of the viewport. Do not cover short intervals.
                const auto label=QDateTime::fromSecsSinceEpoch(qint64(std::llround(band.from))+band.axis_delta)
                    .toLocalTime().toString(QStringLiteral("dd.MM.yyyy HH:mm:ss"));
                const int label_width=painter.fontMetrics().horizontalAdvance(label)+8;
                if(right-left>=label_width+12 && row_height_>=painter.fontMetrics().height()+10){
                    const QRect tag(left+5,y+strip+2,label_width,painter.fontMetrics().height()+1);
                    painter.fillRect(tag,QColor(255,235,244,185));
                    painter.setPen(QColor(144,54,102));
                    painter.drawText(tag,Qt::AlignCenter,label);
                }
            }
            if(!any){painter.setPen(QColor(100,108,118));const auto status=controller_->historyStatus(target.key);
                painter.drawText(QRect(edges_[5]+8,y+5,graph-16,row_height_-5),Qt::AlignVCenter,
                    painter.fontMetrics().elidedText(status.isEmpty()?MonitoringController::tr("No recorded samples in this period"):status,Qt::ElideRight,graph-16));}
            painter.restore();
        }
        painter.restore();
        painter.setPen(QColor(150,160,170));painter.drawLine(edges_[5],0,edges_[5],height);
        const int now_x=x(QDateTime::currentSecsSinceEpoch());
        if(now_x>=edges_[5]&&now_x<=width){
            const int px=std::min(width-1,now_x);
            painter.setPen(QPen(QColor(190,45,55),1));painter.drawLine(px,kHeader,px,height);
        }
    }
    void mouseDoubleClickEvent(QMouseEvent* e)override {
        stopMotion();
        const int boundary=divider(e->pos());
        if(e->button()==Qt::LeftButton && boundary>=0){
            resizing_=-1;QSettings().remove(widthKey(boundary));readWidths();e->accept();return;
        }
        const int row=rowAt(e->pos().y());
        if(e->button()==Qt::LeftButton && row>=0) {
            // Do not connect a different computer if a refresh resorted the list mid-click.
            const auto key=targets_[row].key;
            if(activated && key==selected_)activated(key);
            e->accept();
        }
    }
    void contextMenuEvent(QContextMenuEvent* e)override {
        stopMotion();
        const int row=rowAt(e->pos().y());
        if(row<0)return;
        const auto key=targets_[row].key;
        choose(key);
        QMenu menu(this);auto* connect=menu.addAction(MonitoringWidget::tr("Connect to computer"));
        if(menu.exec(e->globalPos())==connect && activated && key==selected_)activated(key);
    }
    void mousePressEvent(QMouseEvent* e)override {
        stopMotion();
        if(e->button()!=Qt::LeftButton)return;
        resizing_=divider(e->pos());
        if(resizing_>=0){
            resize_offset_=edges_[resizing_+1]-e->pos().x();
            viewport()->setCursor(Qt::SplitHCursor);QToolTip::hideText();e->accept();return;
        }
        if(e->pos().y()<kHeader && e->pos().x()<edges_[5]) {
            int column=0;
            while(column<4 && e->pos().x()>=edges_[column+1])++column;
            sort_order_=column==sort_column_ ?
                (sort_order_==Qt::AscendingOrder?Qt::DescendingOrder:Qt::AscendingOrder) :
                (column>=2?Qt::DescendingOrder:Qt::AscendingOrder);
            sort_column_=column;
            prepareRows();sortTargets();
            verticalScrollBar()->setValue(0);
            viewport()->update();e->accept();return;
        }
        const int row=rowAt(e->pos().y());
        if(row>=0)choose(targets_[row].key);
        if(e->pos().x()>=edges_[5]){
            pressed_=true;drag_x_=e->pos().x();drag_start_=start_;
            last_x_=drag_x_;motion_time_.start();
        }
        e->accept();
    }
    void mouseMoveEvent(QMouseEvent* e)override {
        if(resizing_>=0){
            if(e->buttons()&Qt::LeftButton){
                const int width=e->pos().x()+resize_offset_-edges_[resizing_];
                const int limit=std::max(minimum_[resizing_],viewport()->width()-graphLeft()+widths_[resizing_]-100);
                widths_[resizing_]=std::clamp(width,minimum_[resizing_],std::min(limit,720));
                layoutColumns();return;
            }
            resizing_=-1;
        }
        if(pressed_){
            const int dx=e->pos().x()-drag_x_;
            if(!drag_ && std::abs(dx)<QApplication::startDragDistance())return;
            drag_=true;follow_now_=false;
            viewport()->setCursor(Qt::ClosedHandCursor);
            const auto ms=motion_time_.elapsed();
            if(ms>0) {
                const double speed=(last_x_-e->pos().x())*1000./ms;
                velocity_=std::clamp(0.35*velocity_+0.65*speed,-4000.,4000.);
                last_x_=e->pos().x();motion_time_.restart();
            }
            start_=drag_start_-dx*span_/graphWidth();moved();
            return;
        }
        const auto pos=e->pos();
        if(divider(pos)>=0){
            viewport()->setCursor(Qt::SplitHCursor);
            QToolTip::showText(e->globalPos(),MonitoringWidget::tr("Drag to resize. Double-click to reset width."),viewport());
            return;
        }
        viewport()->unsetCursor();
        if(pos.y()<kHeader) {
            if(pos.x()>=edges_[3] && pos.x()<edges_[5])
                QToolTip::showText(e->globalPos(),MonitoringWidget::tr("LAN: local subnet. WAN: Internet. Received + sent in the visible range. Click to sort."),viewport());
            else if(pos.x()>=edges_[2] && pos.x()<edges_[3])
                QToolTip::showText(e->globalPos(),MonitoringWidget::tr("Input in the visible range (hh:mm:ss). Click to sort. A dash means no observations."),viewport());
            else if(pos.x()>=edges_[5])
                QToolTip::showText(e->globalPos(),navigationTip(),viewport());
            else QToolTip::hideText();
            return;
        }
        const int row=rowAt(pos.y());
        if(row<0)return;
        const auto& target=targets_[row];
        const auto it=rows_.find(target.key);
        if(it==rows_.end())return;
        const auto& data=it->second;
        if(pos.x()>=edges_[3] && pos.x()<edges_[5]){
            const auto& traffic=data.traffic;
            QString tip=MonitoringWidget::tr("No traffic breakdown in this range. Check traffic measurement in Host diagnostics.");
            if(traffic.observed_ms){
                tip=MonitoringWidget::tr("Received + sent: LAN %1, WAN %2.\nOther private subnets: %3.\nMeasured: %4.")
                    .arg(monitoringBytes(traffic.lan),monitoringBytes(traffic.wan),
                         monitoringBytes(traffic.other),monitoringDuration(traffic.observed_ms/1000));
                if(traffic.sources==3)
                    tip+=QLatin1Char('\n')+MonitoringWidget::tr("Mixed measurements: ETW and WinDivert.");
                else if(traffic.sources)
                    tip+=QLatin1Char('\n')+(traffic.sources==2?QStringLiteral("WinDivert"):QStringLiteral("ETW"));
                if(traffic.incomplete)
                    tip+=QLatin1Char('\n')+MonitoringWidget::tr("* Partial data. Only measured traffic is included.");
            }
            QToolTip::showText(e->globalPos(),tip,viewport());return;
        }
        if(pos.x()<edges_[5]) {
            QString tip=pos.x()<edges_[1]?target.name:pos.x()<edges_[2]?target.address:
                MonitoringWidget::tr("Input: %1\nObserved: %2\nIntervals with input, not a click count.")
                    .arg(activityText(data.input_ms),activityText(data.observed_ms?data.observed_ms:-1));
            if(controller_->archiveOnly(target.key))tip+=QLatin1Char('\n')+controller_->historyStatus(target.key);
            QToolTip::showText(e->globalPos(),tip,viewport());return;
        }
        const double t=start_+(pos.x()-edges_[5])*span_/graphWidth();
        QString tip=MonitoringWidget::tr("Timeline: %1").arg(clockStamp(qint64(t)));
        // A single screen pixel may cover several five-second samples.
        QStringList tools;
        const auto lo=std::max<qint64>(start()*1000,qint64(std::floor(t*1000)));
        const auto hi=std::min<qint64>(end()*1000,qint64(std::ceil((t+span_/graphWidth())*1000)));
        for(unsigned j=0;j<data.tools.size();++j)
            if(data.tools[j].duration(lo,hi)) tools << programs::family(j+1);
        if(!tools.isEmpty())tip+=QLatin1Char('\n')+
            QCoreApplication::translate("ProgramPanel","Traffic: %1. This does not confirm a session.")
                .arg(tools.join(QStringLiteral(", ")));
        for(const auto& band:data.offsets){
            const bool near_start=band.from>=start_ && band.from<start_+span_ && std::abs(x(band.from)-pos.x())<=4;
            if(!near_start && (t<band.from || t>=band.to))continue;
            const auto begin=qint64(std::llround(band.from));
            tip+=QLatin1Char('\n')+MonitoringWidget::tr("Host: %1. Offset from %2: %3.\nFirst observed: %4 on timeline, %5 on Host.")
                .arg(clockStamp((near_start?begin:qint64(t))+band.axis_delta),clockSource(band.router),
                     clockDifference(band.offset),clockStamp(begin),clockStamp(begin+band.axis_delta));
            break;
        }
        int nearby=0;
        for(const auto& marker:controller_->markers(target.key)) {
            if(marker.utc<start_ || marker.utc>start_+span_ || std::abs(x(marker.utc)-pos.x())>4)continue;
            if(marker.event.kind()==Event::CLOCK_CHANGE) {
                tip+=QLatin1Char('\n')+markerText(marker.event);
                break;
            }
            if(!nearby++)tip+=QLatin1Char('\n')+markerText(marker.event);
        }
        NetworkPlotSegment sample;
        const auto segment=std::upper_bound(data.network.cbegin(),data.network.cend(),t,
            [](double time,const NetworkPlotSegment& s){return time<s.to;});
        if(segment!=data.network.cend() && segment->from<=t)sample=*segment;
        tip+=QLatin1Char('\n')+networkTooltip(sample,threshold_);
        QToolTip::showText(e->globalPos(),tip,viewport());
    }
    void mouseReleaseEvent(QMouseEvent* e)override{
        if(e->button()!=Qt::LeftButton)return;
        if(resizing_>=0){
            QSettings().setValue(widthKey(resizing_),widths_[resizing_]);
            resizing_=-1;viewport()->unsetCursor();e->accept();return;
        }
        if(drag_ && motion_time_.elapsed()<90 && std::abs(velocity_)>60)startMotion();
        else velocity_=0;
        pressed_=drag_=false;viewport()->unsetCursor();
    }
    void wheelEvent(QWheelEvent* e)override {
        if (pressed_ || resizing_>=0) {e->accept();return;}
        const QPoint pixels=e->pixelDelta(),angles=e->angleDelta();
        const bool horizontal=std::abs(angles.x())>std::abs(angles.y()) ||
                              std::abs(pixels.x())>std::abs(pixels.y());
        const int px=horizontal?pixels.x():pixels.y();
        const double steps=px?px/90.:(horizontal?angles.x():angles.y())/120.;
        if(!steps){e->accept();return;}
        if(e->modifiers()&Qt::ControlModifier) {
            follow_now_=false;velocity_=0;
            anchor_=std::clamp((e->position().x()-edges_[5])/graphWidth(),0.,1.);
            zoom_goal_=timeline::zoomSpan(zoom_goal_>0?zoom_goal_:span_,steps,period_*86400.);
            startMotion();
        }else if(e->modifiers()&Qt::AltModifier) {
            stopMotion();
            setRowHeight(row_height_+qRound(steps*5),int(e->position().y()));
        }else if(horizontal || (e->modifiers()&Qt::ShiftModifier)) {
            follow_now_=false;zoom_goal_=0;
            // Qt may deliver Shift+wheel on either axis. Keep native horizontal scrolling unchanged.
            const double direction=(e->modifiers()&Qt::ShiftModifier)?1.:-1.;
            if(px) {
                stopMotion();start_+=direction*px*span_/graphWidth();moved();
            }else{
                const double impulse=direction*steps*graphWidth()*0.65;
                if (impulse*velocity_<0)velocity_=0;
                velocity_=std::clamp(velocity_+impulse,-6000.,6000.);
                startMotion();
            }
        }else{
            stopMotion();
            auto* bar=verticalScrollBar();
            bar->setValue(bar->value()-(px?px:qRound(steps*row_height_*3)));
        }
        e->accept();
    }
public:
    static QString navigationTip() {
        return MonitoringWidget::tr("Wheel: scroll computers. Shift+wheel: pan time (up: later, down: earlier). Ctrl+wheel: zoom time at pointer. Alt+wheel: row height. Drag to pan.");
    }
private:
    void choose(QString key) {
        selected_=key;
        if(selected)selected(key);
        viewport()->update();
    }
    int rowAt(int y)const {
        if(y<kHeader)return -1;
        const int row=(y-kHeader+verticalScrollBar()->value())/row_height_;
        return row<targets_.size()?row:-1;
    }
    int edges_[6]{},widths_[5]{},minimum_[5]{110,32,58,50,50};
    int resizing_=-1,resize_offset_=0;
    static QString widthKey(int col){return QStringLiteral("Monitoring/timeline-width/%1").arg(col);}
    void readWidths(){
        const auto fm=fontMetrics();
        int amount=0;
        for(quint64 unit=1;unit<=(1ULL<<40);unit*=1024)
            amount=std::max(amount,fm.horizontalAdvance(monitoringBytes(1024*unit-unit/10-1)+QLatin1Char('*')));
        const int traffic=std::max(amount+12,fm.horizontalAdvance(QStringLiteral("WAN"))+23);
        const int activity=std::max(fm.horizontalAdvance(MonitoringWidget::tr("Activity"))+23,
                                    fm.horizontalAdvance(QStringLiteral("888:88:88"))+12);
        const int defaults[]={184,std::max(fm.horizontalAdvance(QStringLiteral("8888"))+10,
                              fm.horizontalAdvance(QStringLiteral("ID"))+23),activity,traffic,traffic};
        QSettings settings;
        for(int i=0;i<5;++i)widths_[i]=std::clamp(settings.value(widthKey(i),defaults[i]).toInt(),minimum_[i],720);
        layoutColumns();
    }
    void layoutColumns(){
        for(int i=0;i<5;++i)edges_[i+1]=edges_[i]+widths_[i];
        if(leftChanged)leftChanged(graphLeft());
        viewport()->update();
    }
    int divider(QPoint pos)const{
        if(pos.y()>=0 && pos.y()<kHeader)
            for(int i=0;i<5;++i)if(std::abs(pos.x()-edges_[i+1])<=4)return i;
        return -1;
    }
    int graphWidth()const{return std::max(1,viewport()->width()-edges_[5]);}
    int x(double utc)const{return edges_[5]+int(std::clamp((utc-start_)*graphWidth()/span_,-32760.,32760.));}
    void startMotion(){
        if(!animation_.isActive()){motion_time_.start();animation_.start();}
    }
    void stopMotion(){
        animation_.stop();velocity_=0;zoom_goal_=0;
        pressed_=drag_=false;viewport()->unsetCursor();
    }
    void animate(){
        const double dt=std::clamp(motion_time_.restart()/1000.,.001,.1);
        if(zoom_goal_>0){
            double next=zoom_goal_+(span_-zoom_goal_)*std::exp(-dt/.055);
            if(std::abs(next-zoom_goal_)<zoom_goal_*.0005){next=zoom_goal_;stopMotion();}
            start_=timeline::zoomStart(start_,span_,next,anchor_);
            span_=next;moved();
        }else{
            const double last=start_;
            start_+=timeline::glide(velocity_,dt)*span_/graphWidth();
            velocity_*=timeline::decay(dt);
            moved();
            if(std::abs(velocity_)<8. || last==start_)stopMotion();
        }
    }
    void moved(){
        scale_dirty_=true;updateScroll();viewport()->update();
        if(rangeChanged)rangeChanged();
    }
    void prepareRows() {
        if(!scale_dirty_)return;
        double peak=0;
        for(const auto& target:targets_) {
            auto it=rows_.find(target.key);
            const auto points=controller_->points(target.key);
            // The archive can also evict a different row to stay under its byte limit.
            if(it!=rows_.end() && it->second.count!=points.size()) {
                rows_.erase(it);it=rows_.end();
            }
            if(it==rows_.end())
                it=rows_.try_emplace(target.key,points,controller_->markers(target.key)).first;
            peak=std::max(peak,it->second.measure(start(),end(),points));
        }
        max_rate_=networkPlotNiceMaximum(peak);
        if(sort_column_>=2)sortTargets();
        scale_dirty_=false;
    }
    void sortTargets() {
        QCollator collator;collator.setCaseSensitivity(Qt::CaseInsensitive);collator.setNumericMode(true);
        std::sort(targets_.begin(),targets_.end(),[&](const InventoryTarget& a,const InventoryTarget& b) {
            if(sort_column_>=3) {
                const int order=rows_.at(a.key).traffic.compare(rows_.at(b.key).traffic,
                    sort_column_==4,sort_order_==Qt::DescendingOrder);
                if(order)return order<0;
            }else if(sort_column_==2) {
                const auto order=timeline::compareInput(rows_.at(a.key).input_ms,rows_.at(b.key).input_ms,
                                                       sort_order_==Qt::DescendingOrder);
                if(order)return order<0;
            }
            const bool id=sort_column_==1;
            int order=collator.compare(id?a.address:a.name,id?b.address:b.name);
            if(!order)order=collator.compare(id?a.name:a.address,id?b.name:b.address);
            if(!order)order=QString::compare(a.key,b.key,Qt::CaseSensitive);
            return sort_column_>=2 || sort_order_==Qt::AscendingOrder?order<0:order>0;
        });
    }
    void updateScroll(){
        const double latest=std::max(double(range_from_),timeline::liveStart(QDateTime::currentSecsSinceEpoch(),span_,period_));
        start_=std::clamp(start_,double(range_from_),latest);
        setting_=true;
        verticalScrollBar()->setRange(0,std::max(0,targets_.size()*row_height_-viewport()->height()+kHeader));
        verticalScrollBar()->setPageStep(std::max(1,viewport()->height()-kHeader));
        horizontalScrollBar()->setRange(0,int(latest-range_from_));
        horizontalScrollBar()->setPageStep(int(span_));
        horizontalScrollBar()->setSingleStep(std::max(1,int(span_/20)));
        horizontalScrollBar()->setValue(int(start_-range_from_));
        setting_=false;
    }
    MonitoringController* controller_;
    QVector<InventoryTarget> targets_;
    QString selected_;
    QHash<QString,int> online_;
    std::map<QString,TimelineRow> rows_;
    QTimer animation_;
    QElapsedTimer motion_time_;
    double velocity_=0,zoom_goal_=0,anchor_=0;
    int row_height_=kDefaultRow,sort_column_=0;
    Qt::SortOrder sort_order_=Qt::AscendingOrder;
    double threshold_=10240,start_=0,span_=86400,drag_start_=0,max_rate_=1024;
    qint64 range_from_=0;
    int period_=1,drag_x_=0,last_x_=0;
    bool scale_dirty_=true,setting_=false,drag_=false,pressed_=false,follow_now_=true;
};
namespace {
class NetworkDetail final:public QWidget {
    enum Category { All, Lan, OtherPrivate, Wan };
public:
    NetworkDetail(QWidget* parent,const std::function<void()>& changed):QWidget(parent){
        setMouseTracking(true);setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Expanding);
        category_=new QComboBox(this);
        category_->addItem(MonitoringWidget::tr("All traffic"),All);
        category_->addItem(MonitoringWidget::tr("LAN (local subnet)"),Lan);
        category_->addItem(MonitoringWidget::tr("Other private subnets (VPN)"),OtherPrivate);
        category_->addItem(MonitoringWidget::tr("WAN (Internet)"),Wan);
        category_->setToolTip(MonitoringWidget::tr("Graph only. Categories show received + sent. Hatching means no measurement."));
        category_->setAccessibleName(MonitoringWidget::tr("Traffic category"));
        category_->adjustSize();category_->move(8,1);
        connect(category_,QOverload<int>::of(&QComboBox::currentIndexChanged),this,changed);
    }
    QSize minimumSizeHint()const override{return QSize(category_->width()+24,fontMetrics().height()*6);}
    QSize sizeHint()const override{return QSize(600,fontMetrics().height()*12);}
    void setThreshold(double threshold){threshold_=std::max(0.,threshold);update();}
    void setData(const QVector<MonitoringPoint>& points,qint64 from,qint64 to){
        from_=from;to_=to;segments_=networkPlotSegments(points,from,to);
        const int kind=category_->currentData().toInt();
        partial_=false;
        if(kind!=All){
            color_=kind==Lan?QColor(30,112,173):kind==OtherPrivate?QColor(118,79,172):QColor(181,91,20);
            // History stores a combined byte count per category. Use the same winning
            // point as the totals, but divide by its actual measurement time.
            for(auto& segment:segments_){
                const int index=segment.traffic_index;
                segment.rx=segment.tx=0;segment.known=false;
                if(index<0||index>=points.size())continue;
                const auto& point=points[index];
                if(!point.traffic_ms||point.traffic_ms>point.duration_ms)continue;
                const auto bytes=kind==Lan?point.lan_bytes:kind==OtherPrivate?point.private_bytes:point.wan_bytes;
                segment.known=true;segment.rx=1000.*double(bytes)/point.traffic_ms;
                partial_|=point.traffic_incomplete||point.traffic_ms<point.duration_ms;
            }
        }
        maximum_=networkPlotNiceMaximum(networkPlotMaximum(segments_));update();
    }
protected:
    void paintEvent(QPaintEvent*)override {
        QPainter p(this);p.fillRect(rect(),QColor(249,250,252));
        const QRectF plot=plotRect();const int text_height=fontMetrics().height();
        const bool all=category_->currentData().toInt()==All;
        QString caption=all?(threshold_>0?MonitoringWidget::tr("Received / sent - display filter applied"):
            MonitoringWidget::tr("Received / sent - all network traffic")):
            (threshold_>0?MonitoringWidget::tr("Received + sent - display filter applied"):MonitoringWidget::tr("Received + sent"));
        if(partial_)caption+=QStringLiteral("  ")+MonitoringWidget::tr("* Partial data. Only measured traffic is included.");
        const int left_edge=category_->geometry().right()+10;
        p.setPen(all?QColor(75,82,90):color_);
        p.drawText(QRect(left_edge,1,width()-left_edge-8,category_->height()),Qt::AlignVCenter,caption);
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
        const auto profile=networkPlotProfile(segments_,plot,from_,to_,maximum_,threshold_);
        if(all)drawNetworkPlot(p,plot,profile);
        else{
            p.save();p.setClipRect(plot,Qt::IntersectClip);p.setRenderHint(QPainter::Antialiasing);
            for(const auto& area:profile.unknown)p.fillRect(area,QBrush(QColor(184,194,207,155),Qt::BDiagPattern));
            QColor fill=color_;fill.setAlpha(100);p.fillPath(profile.rx_area,fill);
            p.setPen(QPen(color_,1));p.drawPath(profile.rx_contour);p.restore();
        }
        const double steps[]={1,2,5,10,15,30,60,120,300,600,900,1800,3600,7200,10800,21600,43200,86400,172800,604800};
        const int label_width=fontMetrics().horizontalAdvance(QStringLiteral("27.12 23:59"))+24;
        double tick=steps[sizeof(steps)/sizeof(*steps)-1];
        for(double value:steps)if((to_-from_)/value<=plot.width()/label_width){tick=value;break;}
        const auto format=tick<60?QStringLiteral("hh:mm:ss"):QStringLiteral("dd.MM hh:mm");
        p.setPen(QColor(80,88,98));
        double next_label=plot.left();
        for(double time=std::ceil(from_/tick)*tick;time<=to_;time+=tick){
            const double x=plot.left()+(time-from_)*plot.width()/double(to_-from_);
            p.setPen(QColor(220,225,232));p.drawLine(QPointF(x,plot.top()),QPointF(x,plot.bottom()));
            p.setPen(QColor(80,88,98));const double left=std::clamp(x-label_width/2.,plot.left(),std::max(plot.left(),plot.right()-label_width));
            if(left<next_label)continue;
            next_label=left+label_width;
            p.drawText(QRectF(left,plot.bottom()+3,label_width,text_height*2),Qt::AlignHCenter|Qt::AlignTop,
                QDateTime::fromSecsSinceEpoch(qint64(time)).toLocalTime().toString(format));
        }
    }
    void mouseMoveEvent(QMouseEvent* event)override {
        const auto plot=plotRect();if(!plot.contains(event->pos())||to_<=from_)return;
        const double time=from_+(event->pos().x()-plot.left())/plot.width()*(to_-from_);
        NetworkPlotSegment sample;
        const auto it=std::upper_bound(segments_.cbegin(),segments_.cend(),time,
            [](double t,const NetworkPlotSegment& s){return t<s.to;});
        if(it!=segments_.cend() && time>=it->from)sample=*it;
        QToolTip::showText(event->globalPos(),QDateTime::fromSecsSinceEpoch(qint64(time)).toLocalTime().toString(QStringLiteral("dd.MM.yyyy hh:mm:ss"))+
            QLatin1Char('\n')+networkTooltip(sample,threshold_,
                category_->currentData().toInt()==All?QString():category_->currentText()),this);
    }
private:
    QRectF plotRect()const {
        const int text_height=fontMetrics().height();
        const int left=fontMetrics().horizontalAdvance(monitoringBytes(quint64(maximum_))+QStringLiteral("/s"))+14;
        const double top=category_->height()+text_height*.5+5;
        return QRectF(left,top,std::max(1,width()-left-14),std::max(1.,height()-top-text_height*2-8));
    }
    QComboBox* category_=nullptr;QColor color_;bool partial_=false;
    QVector<NetworkPlotSegment> segments_;qint64 from_=0,to_=0;double maximum_=1024,threshold_=0;
};
}
MonitoringWidget::MonitoringWidget(MonitoringController* controller,QWidget* parent):QWidget(parent),controller_(controller) {
    auto* layout=new QVBoxLayout(this);layout->setContentsMargins(0,0,0,0);layout->setSpacing(4);
    visible_range_=new QLabel(this);
    visible_range_->setContentsMargins(6,2,6,0);
    visible_range_->setToolTip(tr("Activity and traffic totals follow this range. Partial minutes are estimated. Times use the Console clock."));
    auto* strip=new QHBoxLayout;
    strip->addWidget(visible_range_,1);
    auto* apps=new QPushButton(QCoreApplication::translate("ProgramPanel", "Network applications"),this);
    auto* tracks=new QPushButton(QCoreApplication::translate("ProgramPanel", "Application tracks"),this);
    apps->setCheckable(true);tracks->setCheckable(true);
    auto* usage_button=new QToolButton(this);
    usage_button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    usage_button->setText(tr("Application traffic"));
    usage_button->setCheckable(true);usage_button->setArrowType(Qt::RightArrow);
    strip->addWidget(usage_button);
    strip->addWidget(apps);strip->addWidget(tracks);layout->addLayout(strip);
    auto* splitter=new QSplitter(Qt::Vertical,this);timeline_=new MonitoringTimeline(controller,splitter);
    auto* lower=new QWidget(splitter);auto* lower_layout=new QVBoxLayout(lower);lower_layout->setContentsMargins(0,0,0,0);lower_layout->setSpacing(3);
    programs_=new programs::Panel(controller_,lower);
    programs_->hide();lower_layout->addWidget(programs_,1);
    auto* scroll=new QScrollArea(lower);scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    tracks_=new programs::Tracks(timeline_->graphLeft(),scroll);scroll->setWidget(tracks_);
    timeline_->leftChanged=[this](int x){tracks_->setLeft(x);};
    scroll->setMinimumHeight(62);scroll->setMaximumHeight(200);
    scroll->hide();track_box_=scroll;lower_layout->addWidget(scroll);
    connect(apps,&QPushButton::toggled,this,[this](bool on){
        programs_->setVisible(on);controller_->showCatalog((on || !track_box_->isHidden()) && isVisible());
        if(on)programs_->reloadList();
    });
    connect(tracks,&QPushButton::toggled,this,[this](bool on){
        track_box_->setVisible(on);
        controller_->showCatalog((on || !programs_->isHidden()) && isVisible());
        if(on)updateDetails();
    });
    connect(controller_,&MonitoringController::catalogChanged,this,[this](){
        if(isVisible() && !track_box_->isHidden())scheduleDetails();
    });
    auto* network_controls=new QHBoxLayout;
    auto* expand=new QToolButton(lower);expand->setText(tr("Network details"));expand->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    expand->setArrowType(Qt::RightArrow);expand->setCheckable(true);expand->setMinimumHeight(26);network_controls->addWidget(expand);
    network_controls->addSpacing(10);network_controls->addWidget(new QLabel(tr("Track threshold:"),lower));
    auto* threshold=new QComboBox(lower);threshold->addItem(tr("All traffic"),0);threshold->addItem(tr("1 KB/s"),1024);
    threshold->addItem(tr("10 KB/s"),10240);threshold->addItem(tr("100 KB/s"),102400);
    const int saved_threshold=QSettings().value(QStringLiteral("Monitoring/track-threshold"),10240).toInt();
    const int threshold_index=threshold->findData(saved_threshold);threshold->setCurrentIndex(threshold_index<0?2:threshold_index);
    threshold->setToolTip(tr("Display filter only. Reports and traffic totals include all collected data."));network_controls->addWidget(threshold);
    auto* apply_threshold=new QCheckBox(tr("Threshold on graph"),lower);
    apply_threshold->setToolTip(tr("Apply threshold to details"));
    apply_threshold->setChecked(QSettings().value(QStringLiteral("Monitoring/detail-threshold"),false).toBool());
    network_controls->addWidget(apply_threshold);
    network_controls->addStretch();
    auto* height_controls=new QHBoxLayout;
    height_controls->setSpacing(3);
    auto* height_label=new QLabel(tr("Row height:"),lower);
    height_controls->addWidget(height_label);
    auto* height_slider=new QSlider(Qt::Horizontal,lower);
    height_slider->setRange(kMinRow,kMaxRow);height_slider->setValue(timeline_->rowHeight());
    height_slider->setMinimumWidth(48);height_slider->setMaximumWidth(104);
    height_slider->setPageStep(8);
    height_label->setBuddy(height_slider);
    height_slider->setAccessibleName(tr("Row height:"));
    height_slider->setToolTip(MonitoringTimeline::navigationTip());
    auto add_step=[lower,height_controls,height_slider](const QString& text,const QString& tip,
                                                       QAbstractSlider::SliderAction action){
        auto* button=new QToolButton(lower);
        button->setText(text);
        button->setToolTip(tip);
        button->setAccessibleName(tip);
        button->setMinimumSize(26,26);
        button->setAutoRepeat(true);
        connect(button,&QToolButton::clicked,height_slider,[height_slider,action](){
            height_slider->triggerAction(action);
        });
        height_controls->addWidget(button);
        return button;
    };
    auto* smaller=add_step(QStringLiteral("−"),tr("Decrease row height"),QAbstractSlider::SliderPageStepSub);
    height_controls->addWidget(height_slider);
    auto* larger=add_step(QStringLiteral("+"),tr("Increase row height"),QAbstractSlider::SliderPageStepAdd);
    auto* reset_height=new QToolButton(lower);
    reset_height->setToolTip(tr("Reset row height to %1 px").arg(kDefaultRow));
    reset_height->setAccessibleName(reset_height->toolTip());
    reset_height->setMinimumHeight(26);
    reset_height->setText(tr("%1 px").arg(kMaxRow));
    reset_height->setMinimumWidth(reset_height->sizeHint().width());
    height_controls->addWidget(reset_height);
    network_controls->addLayout(height_controls);
    auto show_height=[smaller,larger,reset_height](int value){
        smaller->setEnabled(value>kMinRow);
        larger->setEnabled(value<kMaxRow);
        reset_height->setText(tr("%1 px").arg(value));
    };
    show_height(timeline_->rowHeight());
    connect(reset_height,&QToolButton::clicked,height_slider,[height_slider](){
        height_slider->setValue(kDefaultRow);
    });
    timeline_->rowHeightChanged=[height_slider,show_height](int value){
        const QSignalBlocker blocker(height_slider);
        height_slider->setValue(value);
        show_height(value);
        QSettings().setValue(QStringLiteral("Monitoring/row-height"),value);
    };
    connect(height_slider,&QSlider::valueChanged,this,[this](int value){timeline_->setRowHeight(value);});
    clock_button_=new QPushButton(tr("Clock changes (%1)").arg(0),lower);
    clock_button_->setCheckable(true);
    clock_button_->setToolTip(tr("Clock changes in the visible range. Pink bands show recorded intervals with a different Host clock."));
    network_controls->addWidget(clock_button_);
    lower_layout->addLayout(network_controls);
    clock_table_=new QTreeWidget(lower);
    clock_table_->setHeaderLabels({tr("Timeline (Console)"),tr("Previous Host reading"),tr("New Host reading"),tr("Change")});
    clock_table_->setRootIsDecorated(false);
    clock_table_->setUniformRowHeights(true);
    clock_table_->setAlternatingRowColors(true);
    clock_table_->setSelectionMode(QAbstractItemView::SingleSelection);
    clock_table_->header()->setSectionResizeMode(QHeaderView::Stretch);
    clock_table_->setMinimumHeight(fontMetrics().height()*5+12);
    clock_table_->setMaximumHeight(fontMetrics().height()*10+12);
    clock_table_->hide();lower_layout->addWidget(clock_table_);
    connect(clock_button_,&QPushButton::toggled,this,[this](bool on){
        clock_table_->setVisible(on);
        if(on){clock_dirty_=true;updateDetails();}
    });
    network_detail_=new NetworkDetail(lower,[this](){updateDetails();});network_detail_->hide();lower_layout->addWidget(network_detail_,1);
    usage_=new programs::UsagePanel(lower);
    usage_->hide();lower_layout->addWidget(usage_,1);
    connect(usage_button,&QToolButton::toggled,this,[this,usage_button](bool on){
        usage_button->setArrowType(on?Qt::DownArrow:Qt::RightArrow);
        usage_->setVisible(on);
        updateUsageTarget();
    });
    auto set_threshold=[this,threshold,apply_threshold](){
        const int value=threshold->currentData().toInt();timeline_->setThreshold(value);
        static_cast<NetworkDetail*>(network_detail_)->setThreshold(apply_threshold->isChecked()?value:0);
        QSettings settings;settings.setValue(QStringLiteral("Monitoring/track-threshold"),value);
        settings.setValue(QStringLiteral("Monitoring/detail-threshold"),apply_threshold->isChecked());
    };
    connect(threshold,QOverload<int>::of(&QComboBox::currentIndexChanged),this,set_threshold);
    connect(apply_threshold,&QCheckBox::toggled,this,set_threshold);set_threshold();
    connect(expand,&QToolButton::toggled,this,[this,expand](bool visible){expand->setArrowType(visible?Qt::DownArrow:Qt::RightArrow);network_detail_->setVisible(visible);if(visible)updateDetails();});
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
        auto* value=new QLabel(QStringLiteral("—"),summary);QFont font=value->font();font.setPointSize(17);font.setBold(true);value->setFont(font);value->setStyleSheet(QStringLiteral("color:#1d557b;"));
        *labels[i]=value;cell->addWidget(caption);cell->addWidget(value);values->addLayout(cell,1);}
    box->addLayout(values);events_=new QLabel(summary);events_->setWordWrap(true);box->addWidget(events_);
    meter_=new QLabel(summary);
    meter_->setTextFormat(Qt::PlainText);meter_->setWordWrap(true);
    meter_->setToolTip(tr("Latest Host sample, independent of the visible range. ETW thread CPU is included in Host CPU. WinDivert runs separately."));
    box->addWidget(meter_);
    message_=new QLabel(summary);message_->setWordWrap(true);message_->setStyleSheet(QStringLiteral("color:#975a10;"));box->addWidget(message_);
    summary->setToolTip(tr("Input intervals do not measure productivity. Network includes LAN traffic. Missing data is not inactivity. Dashed remote sessions have an unconfirmed end."));
    lower_layout->addWidget(summary);splitter->addWidget(timeline_);splitter->addWidget(lower);splitter->setStretchFactor(0,1);splitter->setStretchFactor(1,0);splitter->setSizes({550,180});layout->addWidget(splitter);
    controls_=new QWidget(this);auto* controls=new QHBoxLayout(controls_);controls->setContentsMargins(2,0,2,0);controls->setSpacing(5);
    auto* periods=new QButtonGroup(controls_);periods->setExclusive(true);
    const std::pair<QString,int> choices[]={{tr("Day"),1},{tr("Week"),7},{tr("Month"),30}};
    for(const auto& choice:choices){auto* button=new QPushButton(choice.first,controls_);button->setCheckable(true);button->setChecked(choice.second==1);button->setFixedHeight(28);periods->addButton(button,choice.second);controls->addWidget(button);connect(button,&QPushButton::clicked,this,[this,days=choice.second](){setPeriod(days);});}
    controls->addWidget(new QLabel(tr("Scale:"),controls_));zoom_=new QComboBox(controls_);zoom_->setFixedHeight(28);
    zoom_->addItem(tr("1 hour"),3600);zoom_->addItem(tr("6 hours"),21600);zoom_->addItem(tr("Day"),86400);zoom_->addItem(tr("Week"),604800);zoom_->addItem(tr("Month"),2592000);zoom_->setCurrentIndex(2);
    zoom_->setMinimumWidth(112);zoom_->setToolTip(MonitoringTimeline::navigationTip());
    controls->addWidget(zoom_);
    auto* now=new QPushButton(tr("Now"),controls_);now->setFixedHeight(28);controls->addWidget(now);
    auto* refresh=new QPushButton(tr("Refresh"),controls_);refresh->setFixedHeight(28);controls->addWidget(refresh);
    polling_button_=new QPushButton(tr("Stop"),controls_);polling_button_->setFixedHeight(28);controls->addWidget(polling_button_);
    controls->addWidget(new QLabel(tr("Every:"),controls_));
    polling_interval_=new QSpinBox(controls_);polling_interval_->setRange(1,3600);polling_interval_->setSuffix(tr(" s"));
    polling_interval_->setValue(controller_->historyIntervalSeconds());polling_interval_->setFixedHeight(28);controls->addWidget(polling_interval_);
    connect(polling_interval_,QOverload<int>::of(&QSpinBox::valueChanged),controller_,&MonitoringController::setHistoryIntervalSeconds);
    auto* journalButton=new QPushButton(tr("Connection journal"),controls_);
    journalButton->setMinimumHeight(28);
    journalButton->setStyleSheet(QStringLiteral(
        "QPushButton{background:#0b7067;color:white;font-weight:600;padding:3px 10px;border-radius:4px;}"
        "QPushButton:hover{background:#0a5d55;}"));
    controls->addWidget(journalButton);
    connect(journalButton,&QPushButton::clicked,this,[this]{
        RemoteJournal dialog(this);
        QTimer debounce;
        debounce.setSingleShot(true);
        auto fill=[&]{
            dialog.clearRows();
            const auto until=QDateTime::currentSecsSinceEpoch();
            const auto since=until-qint64(period_days_)*86400;
            for(const auto& target:targets_){
                const auto& key=target.key;
                QString name=target.name;
                if(name.isEmpty())name=target.address;
                const auto age=controller_->liveAgeSeconds(key);
                const auto report=controller_->latest(key);
                QStringList issues;
                if(age<0||age>90||!report.has_current()||!controller_->status(key).isEmpty()) {
                    issues<<tr("No recent snapshot");
                }else {
                    const auto& current=report.current();
                    dialog.current(name,current);
                    switch(current.remote_probe()){
                    case 1:issues<<tr("Detection disabled");break;
                    case 2:break;
                    case 3:issues<<tr("Some signals unavailable");break;
                    default:issues<<tr("Host needs an update");break;
                    }
                }
                if(controller_->historyGap(key))issues<<tr("History has gaps");
                const auto status=controller_->historyStatus(key);
                if(!status.isEmpty())issues<<status;
                if(!issues.isEmpty())dialog.issue(name,issues.join(QStringLiteral(" · ")));
                const auto markers=controller_->markers(key);
                for(const auto& mark:markers)if(mark.utc>=since&&mark.utc<=until)
                    dialog.eventRow(name,mark.utc,mark.event);
            }
            dialog.updateRows(targets_.size(),period_days_);
        };
        connect(&debounce,&QTimer::timeout,&dialog,fill);
        connect(controller_,&MonitoringController::resultChanged,&dialog,[&]{
            if(!debounce.isActive())debounce.start(350);
        });
        connect(controller_,&MonitoringController::monitoringDenied,&dialog,[&]{dialog.reject();});
        QTimer freshness;
        connect(&freshness,&QTimer::timeout,&dialog,fill);
        freshness.start(15000);
        dialog.reload=[&]{controller_->refresh(true);fill();};
        dialog.reload();
        dialog.exec();
    });
    auto* export_button=new QPushButton(tr("Export report"),controls_);export_button->setFixedHeight(28);
    export_button->setToolTip(tr("Export this group for the full selected day, week or month."));
    auto* export_menu=new QMenu(export_button);
    auto* export_html=export_menu->addAction(tr("HTML report"));
    auto* export_csv=export_menu->addAction(tr("Excel (CSV)"));
    export_button->setMenu(export_menu);controls->addWidget(export_button);
    connect(export_html,&QAction::triggered,this,[this](){exportReport(true);});
    connect(export_csv,&QAction::triggered,this,[this](){exportReport(false);});
    status_=new QLabel(controls_);controls->addWidget(status_);
    connect(zoom_,QOverload<int>::of(&QComboBox::activated),this,[this,periods](int index){
        const int seconds=zoom_->itemData(index).toInt();
        if(seconds>period_days_*86400){
            if(auto* button=periods->button(seconds/86400))button->click();
        }else timeline_->setSpan(seconds);
    });
    connect(now,&QPushButton::clicked,this,[this](){timeline_->jumpNow();});
    connect(refresh,&QPushButton::clicked,this,[this](){
        const bool was_running=controller_->isHistoryEnabled();setPolling(true);if(was_running)controller_->refresh(true);
    });
    connect(polling_button_,&QPushButton::clicked,this,[this](){setPolling(!controller_->isHistoryEnabled());});
    connect(controller_,&MonitoringController::pollingChanged,this,[this](){updatePollingControls();});
    // Coalesce bursts of history pages, selection changes and timeline animation.
    details_timer_=new QTimer(this);details_timer_->setSingleShot(true);
    connect(details_timer_,&QTimer::timeout,this,[this](){if(isVisible())updateDetails();});
    // Age the last live result without rebuilding the graph or polling the network.
    meter_timer_=new QTimer(this);
    connect(meter_timer_,&QTimer::timeout,this,&MonitoringWidget::updateMeter);
    connect(controller_,&MonitoringController::monitoringDenied,this,[this](const QString& key){
        if(key==selected_ && !usage_->isHidden())usage_->denyAccess();
    });
    connect(controller_,&MonitoringController::resultChanged,this,[this](const QString& key){
        if(key==selected_)clock_dirty_=true;
        const auto start=timeline_->start(),end=timeline_->end();
        timeline_->refresh(key);
        if(key==selected_ || start!=timeline_->start() || end!=timeline_->end())scheduleDetails();
    });
    connect(controller_,&MonitoringController::historyProgressChanged,this,[this](int queued,int running){
        history_queued_=queued;history_running_=running;updatePollingControls();
    });
    timeline_->selected=[this](QString key){selected_=key;updateUsageTarget();scheduleDetails();emit endpointSelected(key);};
    timeline_->activated=[this](QString key){emit connectRequested(key);};
    timeline_->rangeChanged=[this](){
        syncZoom();
        scheduleDetails();
    };
    updateDetails();updatePollingControls();
}
QWidget* MonitoringWidget::controlsWidget()const{return controls_;}
void MonitoringWidget::setTargets(QVector<InventoryTarget> targets){targets_=std::move(targets);
    programs_->setVisibleHosts(targets_);
    if(std::none_of(targets_.cbegin(),targets_.cend(),[&](const auto& target){return target.key==selected_;}))selected_.clear();
    timeline_->setTargets(targets_);timeline_->select(selected_);updateDetails();}
void MonitoringWidget::setEndpointStatus(const QString& key,int online){timeline_->setEndpointStatus(key,online);}
void MonitoringWidget::selectEndpoint(const QString& key){selected_=key;timeline_->select(key);updateUsageTarget();scheduleDetails();}
void MonitoringWidget::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);
    if(!programs_->isHidden() || !track_box_->isHidden())controller_->showCatalog(true);
    if(!programs_->isHidden())programs_->reloadList();
    setPolling(polling_requested_);updateDetails();meter_timer_->start(1000);
}
void MonitoringWidget::hideEvent(QHideEvent* event) {
    usage_->setTarget(nullptr);
    controller_->showCatalog(false);
    meter_timer_->stop();details_timer_->stop();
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
    const auto local=controller_->archiveAttentionBytes()/(1024*1024);
    archive_mib_=local;
    if(local)status_->setText(status_->text()+tr(" | Console archive: %1 MiB").arg(local));
    const auto traffic=controller_->pollTraffic();
    status_->setToolTip(controller_->archiveStatus()+(traffic.isEmpty()?QString():QLatin1Char('\n')+traffic));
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
void MonitoringWidget::syncZoom() {
    if(!zoom_)return;
    const QSignalBlocker blocker(zoom_);
    const int seconds=qRound(timeline_->span());
    int index=zoom_->findData(seconds);
    constexpr int presets=5;
    if(index<0) {
        const auto label=activityText(qint64(seconds)*1000);
        if(zoom_->count()==presets)zoom_->addItem(label,seconds);
        else {zoom_->setItemText(presets,label);zoom_->setItemData(presets,seconds);}
        index=presets;
    } else if(index<presets && zoom_->count()>presets)zoom_->removeItem(presets);
    zoom_->setCurrentIndex(index);
}

void MonitoringWidget::updateClockTable(const QString& key) {
    if(!clock_dirty_ && key==clock_key_ && clock_start_==timeline_->start() && clock_end_==timeline_->end())return;
    clock_dirty_=false;clock_key_=key;
    clock_start_=timeline_->start();clock_end_=timeline_->end();
    clock_table_->clear();
    int count=0;
    if(!key.isEmpty()){
        const auto markers=controller_->markers(key);
        for(auto it=markers.crbegin();it!=markers.crend();++it) {
            const auto& e=it->event;
            if(it->utc<clock_start_ || it->utc>=clock_end_ || e.kind()!=Event::CLOCK_CHANGE)continue;
            ++count;
            if(!clock_button_->isChecked())continue;
            auto* item=new QTreeWidgetItem(clock_table_,QStringList{
                clockStamp(it->utc),clockStamp(e.previous_clock_utc()),
                clockStamp(e.observed_clock_utc()),clockDifference(e.clock_step_seconds())});
            item->setForeground(3,QBrush(kClockColor));
        }
    }
    clock_button_->setText(tr("Clock changes (%1)").arg(count));
    clock_button_->setEnabled(!key.isEmpty());
    if(key.isEmpty())clock_button_->setChecked(false);
    else if(!count && clock_button_->isChecked()) {
        auto* item=new QTreeWidgetItem(clock_table_,QStringList{tr("No clock changes recorded in this range.")});
        item->setFirstColumnSpanned(true);
    }
}

void MonitoringWidget::scheduleDetails() {
    if(isVisible() && !details_timer_->isActive())details_timer_->start(70);
}
void MonitoringWidget::updateMeter() {
    if(details_timer_->isActive())return;
    const auto report=controller_->latest(selected_);
    if(archive_mib_!=controller_->archiveAttentionBytes()/(1024*1024))updatePollingControls();
    const auto received=controller_->receivedUtc(selected_);
    const auto age=controller_->liveAgeSeconds(selected_);
    if(selected_.isEmpty() || !report.has_current() || received<=0 || age<0) {
        meter_->clear();meter_->hide();return;
    }
    const bool stale=report.status()!=proto::system_info::MonitoringReport::SUCCESS ||
        age>qBound(5,controller_->historyIntervalSeconds()*2,60);
    auto prefix=tr("Received %1 (%2 s ago)").arg(clockStamp(received)).arg(age);
    if(stale)prefix+=tr(" (stale)");
    if(report.storage_attention_bytes())
        prefix+=tr(" | Host history: %1 MiB").arg(qulonglong(report.storage_attention_bytes()/(1024*1024)));
    meter_->setText(prefix+QStringLiteral("  |  ")+trafficMeterDisplay(report.current()));
    meter_->show();
}
void MonitoringWidget::updateUsageTarget(){
    if(!isVisible() || usage_->isHidden() || selected_.isEmpty()){
        usage_->setTarget(nullptr);return;
    }
    const auto found=std::find_if(targets_.cbegin(),targets_.cend(),[this](const auto& t){return t.key==selected_;});
    usage_->setTarget(found==targets_.cend()?nullptr:&*found);
}
void MonitoringWidget::updateDetails() {
    details_timer_->stop();
    updateUsageTarget();
    updateMeter();
    const auto start=timeline_->start(),end=timeline_->end();
    const auto seconds=end-start;
    const auto remainder=seconds%86400;
    const auto duration=seconds<86400?activityText(seconds*1000):
        remainder?tr("%1 d %2").arg(seconds/86400).arg(activityText(remainder*1000)):
                  tr("%1 d").arg(seconds/86400);
    visible_range_->setText(tr("Visible: %1    |    %2 - %3")
        .arg(duration,clockStamp(start),clockStamp(end)));
    auto* graph=static_cast<NetworkDetail*>(network_detail_);
    programs_->setSelectedHost(selected_);
    updateClockTable(selected_);
    if(!track_box_->isHidden()){
        programs_->refreshLaneNames(selected_);
        tracks_->setData(controller_->points(selected_),timeline_->start(),timeline_->end(),*programs_);
    }
    if(selected_.isEmpty()) {
        heading_->setText(tr("Select a computer"));range_->clear();events_->clear();message_->clear();message_->hide();
        for(auto* label:{input_,observed_,received_,sent_})label->setText(QStringLiteral("—"));
        graph->setData({},timeline_->start(),timeline_->end());return;
    }
    QString title=selected_;for(const auto& target:targets_)if(target.key==selected_){title=target.name;break;}heading_->setText(title);
    const auto points=controller_->points(selected_);const auto markers=controller_->markers(selected_);
    const auto total=monitoringTotals(points,markers,timeline_->start(),timeline_->end());
    const bool input_observed=total.observed_seconds>0;
    bool network_observed=false;
    for(const auto& point:points)if(point.duration_ms&&point.utc>timeline_->start()&&point.utc-point.duration_ms/1000.<timeline_->end()) {
        if(point.network_known){network_observed=true;break;}
    }
    range_->setText(QDateTime::fromSecsSinceEpoch(timeline_->start()).toLocalTime().toString(QStringLiteral("dd.MM hh:mm"))+QStringLiteral(" — ")+
        QDateTime::fromSecsSinceEpoch(timeline_->end()).toLocalTime().toString(QStringLiteral("dd.MM hh:mm")));
    input_->setText(!input_observed?QStringLiteral("—"):monitoringDuration(total.input_seconds));
    observed_->setText(!input_observed?QStringLiteral("—"):monitoringDuration(total.observed_seconds));
    received_->setText(!network_observed?QStringLiteral("—"):monitoringBytes(total.rx_bytes));sent_->setText(!network_observed?QStringLiteral("—"):monitoringBytes(total.tx_bytes));
    quint64 connections=0;for(const auto& marker:markers)if(marker.utc>=timeline_->start()&&marker.utc<timeline_->end()&&marker.event.kind()==Event::REMOTE_START)++connections;
    events_->setText(tr("Windows starts: %1    Shutdowns: %2    Logons: %3    Locks: %4    Remote connections: %5").arg(total.boots).arg(total.shutdowns).arg(total.logons).arg(total.locks).arg(connections));
    QStringList notes;
    const auto status=controller_->historyStatus(selected_);
    if (!status.isEmpty()) notes.append(status);
    int changes=0;
    const MonitoringMarker* latest=nullptr;
    for (const auto& m:markers) {
        if (m.utc<timeline_->start() || m.utc>=timeline_->end() || m.event.kind()!=Event::CLOCK_CHANGE) continue;
        ++changes;
        latest=&m;
    }
    if (latest) notes.append(tr("Clock changes: %1. Last detected at %2. %3")
        .arg(changes).arg(clockStamp(latest->utc),markerText(latest->event)));
    message_->setText(notes.join(QLatin1Char('\n')));message_->setVisible(!notes.isEmpty());
    message_->setToolTip(controller_->archiveStatus());
    if(!graph->isHidden())graph->setData(points,timeline_->start(),timeline_->end());
}
}
