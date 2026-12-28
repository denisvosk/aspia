// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef CONSOLE_NETWORK_PLOT_H
#define CONSOLE_NETWORK_PLOT_H
#include "console/monitoring_model.h"
#include "console/network_intervals.h"
#include <QPainter>
#include <QPainterPath>
#include <algorithm>
#include <cmath>

namespace console {
struct NetworkPlotSegment {
    double from=0,to=0,rx=0,tx=0;
    bool known=false;
    int traffic_index=-1; // Same winning sample for bytes and graph, even on overlaps.
};
// Samples are constant-rate intervals, not point estimates to interpolate.
// On overlaps the newest sequence wins, including an explicit unknown sample.
inline QVector<NetworkPlotSegment> networkPlotSegments(
    const QVector<MonitoringPoint>& points,double from,double to) {
    QVector<NetworkPlotSegment> result;
    visitNetworkIntervals(points,from,to,[&](double a,double b,int index) {
        NetworkPlotSegment s;s.from=a;s.to=b;
        if(index>=0) {const auto& p=points[index];s.known=p.network_known;
            if(p.traffic_ms)s.traffic_index=index;
            if(s.known){s.rx=1000.*double(p.rx_bytes)/p.duration_ms;s.tx=1000.*double(p.tx_bytes)/p.duration_ms;}}
        if(!result.isEmpty()&&result.back().to==s.from&&result.back().known==s.known&&
            result.back().traffic_index==s.traffic_index&&result.back().rx==s.rx&&result.back().tx==s.tx)result.back().to=s.to;
        else result.push_back(s);
    });
    return result;
}
inline double networkPlotNiceMaximum(double value) {
    if(!std::isfinite(value)||value<=0)return 1024.;
    double unit=1,scaled=value;
    while(scaled>=1024&&unit<1099511627776.){scaled/=1024;unit*=1024;}
    const double power=std::pow(10.,std::floor(std::log10(scaled))),fraction=scaled/power;
    const double rounded=(fraction<=1?1:fraction<=2?2:fraction<=5?5:10)*power;
    return (scaled<1024?std::min(1024.,rounded):rounded)*unit;
}
inline double networkPlotMaximum(const QVector<NetworkPlotSegment>& segments) {
    double maximum=0;for(const auto& segment:segments)if(segment.known)
        maximum=std::max({maximum,segment.rx,segment.tx});
    return maximum;
}
struct NetworkPlotProfile {
    QPainterPath rx_area,rx_contour,tx_contour;
    QVector<QRectF> unknown;
};
inline NetworkPlotProfile networkPlotProfile(const QVector<NetworkPlotSegment>& segments,
    const QRectF& plot,double from,double to,double maximum,double threshold) {
    NetworkPlotProfile result;
    if(to<=from||maximum<=0||plot.width()<=0||plot.height()<=0)return result;
    auto x=[&](double time){return plot.left()+std::clamp((time-from)/(to-from),0.,1.)*plot.width();};
    // The row cache covers the whole journal. Only walk segments in the viewport.
    const auto first=std::upper_bound(segments.cbegin(),segments.cend(),from,
        [](double time,const NetworkPlotSegment& s){return time<s.to;});
    const auto last=std::lower_bound(first,segments.cend(),to,
        [](const NetworkPlotSegment& s,double time){return s.from<time;});
    for(auto it=first;it!=last;++it)if(!it->known)
        result.unknown.push_back(QRectF(x(it->from),plot.top(),x(it->to)-x(it->from),plot.height()));
    auto contour=[&](bool receive,QPainterPath& line,QPainterPath* area){
        bool open=false;double previous=from,last_x=0;
        auto finish=[&](){if(open&&area){area->lineTo(last_x,plot.bottom());area->closeSubpath();}open=false;};
        for(auto it=first;it!=last;++it){
            const auto& s=*it;
            const double rate=receive?s.rx:s.tx;
            if(!s.known||rate<=0||rate<threshold){finish();continue;}
            const double left=x(s.from),right=x(s.to),y=plot.bottom()-std::clamp(rate/maximum,0.,1.)*plot.height();
            if(right<=left)continue;
            if(open&&s.from!=previous)finish();
            if(!open){line.moveTo(left,y);if(area){area->moveTo(left,plot.bottom());area->lineTo(left,y);}open=true;}
            else {line.lineTo(left,y);if(area)area->lineTo(left,y);}
            line.lineTo(right,y);if(area)area->lineTo(right,y);last_x=right;previous=s.to;
        }
        finish();
    };
    contour(true,result.rx_contour,&result.rx_area);contour(false,result.tx_contour,nullptr);
    return result;
}
inline void drawNetworkPlot(QPainter& painter,const QRectF& plot,const NetworkPlotProfile& profile) {
    painter.save();painter.setClipRect(plot,Qt::IntersectClip);painter.setRenderHint(QPainter::Antialiasing);
    for(const auto& area:profile.unknown)painter.fillRect(area,QBrush(QColor(220,225,231,100),Qt::BDiagPattern));
    painter.fillPath(profile.rx_area,QColor(229,145,35,160));
    painter.setPen(QPen(QColor(205,129,28),1));painter.drawPath(profile.rx_contour);
    painter.setPen(QPen(QColor(145,75,15),1));painter.drawPath(profile.tx_contour);
    painter.restore();
}
} // namespace console
#endif
