// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#include "console/network_plot.h"
#include "console/timeline_view.h"
#include <gtest/gtest.h>
namespace console {
namespace {
MonitoringPoint sample(quint64 seq,qint64 end,quint64 rx,bool known=true){
    MonitoringPoint p;p.seq=seq;p.utc=end;p.duration_ms=10000;p.rx_bytes=rx*10;p.network_known=known;return p;
}
TEST(NetworkPlot,TrafficUsesOnlyTheWinningVisibleSampleEvenAtIdenticalAdapterRates){
    auto first=sample(1,20,300),second=sample(2,25,300);
    first.traffic_ms=second.traffic_ms=10000;
    first.lan_bytes=1000;second.wan_bytes=400;
    const QVector<MonitoringPoint> points{first,second,second};
    const auto segments=networkPlotSegments(points,12,23);
    timeline::Traffic amounts;
    for(const auto& part:segments) {
        ASSERT_GE(part.traffic_index,0);
        amounts.add(points[part.traffic_index],part.from,part.to);
    }
    EXPECT_EQ(amounts.lan,300);
    EXPECT_EQ(amounts.wan,320);
    EXPECT_EQ(amounts.observed_ms,11000);
}
TEST(NetworkPlot,ZeroAndSubthresholdTrafficPaintNoBaseline){
    const auto zero=networkPlotSegments({sample(1,20,0)},10,20);
    const auto p=networkPlotProfile(zero,QRectF(0,0,100,20),10,20,100000,0);
    EXPECT_TRUE(p.rx_area.isEmpty());EXPECT_TRUE(p.rx_contour.isEmpty());EXPECT_TRUE(p.tx_contour.isEmpty());EXPECT_TRUE(p.unknown.isEmpty());
    const auto low=networkPlotSegments({sample(1,20,500)},10,20);
    const auto hidden=networkPlotProfile(low,QRectF(0,0,100,20),10,20,100000,10240);
    EXPECT_TRUE(hidden.rx_area.isEmpty());EXPECT_TRUE(hidden.rx_contour.isEmpty());
    EXPECT_DOUBLE_EQ(low[0].rx,500); // Filtering does not rewrite collected values.
    EXPECT_FALSE(networkPlotProfile(low,QRectF(0,0,100,20),10,20,100000,0).rx_area.isEmpty());
}
TEST(NetworkPlot,ZeroMissingAndFilteredIntervalsBreakContours){
    const auto segments=networkPlotSegments({sample(1,20,20000),sample(2,30,0),sample(3,40,20000),
        sample(4,50,1000),sample(5,70,20000)},10,70);
    const auto p=networkPlotProfile(segments,QRectF(0,0,600,20),10,70,40000,10240);
    EXPECT_TRUE(p.rx_area.contains(QPointF(50,15)));
    EXPECT_FALSE(p.rx_area.contains(QPointF(150,15))); // Observed zero.
    EXPECT_FALSE(p.rx_area.contains(QPointF(350,15))); // Filtered sample.
    EXPECT_FALSE(p.rx_area.contains(QPointF(450,15))); // Missing sample.
    ASSERT_EQ(p.unknown.size(),1);EXPECT_DOUBLE_EQ(p.unknown[0].left(),400);EXPECT_DOUBLE_EQ(p.unknown[0].width(),100);
    int starts=0;for(int i=0;i<p.rx_contour.elementCount();++i)if(p.rx_contour.elementAt(i).isMoveTo())++starts;
    EXPECT_EQ(starts,3);
}
TEST(NetworkPlot,UsesLinearHeightAndNiceSharedScale){
    const auto p=networkPlotProfile({{0,1,25000,0,true},{1,2,50000,0,true}},QRectF(0,0,200,100),0,2,100000,0);
    EXPECT_DOUBLE_EQ(p.rx_contour.elementAt(0).y,75);
    EXPECT_DOUBLE_EQ(p.rx_contour.elementAt(2).y,50);
    EXPECT_DOUBLE_EQ(networkPlotNiceMaximum(12000),20480);EXPECT_DOUBLE_EQ(networkPlotNiceMaximum(21000),51200);
    EXPECT_DOUBLE_EQ(networkPlotNiceMaximum(60000),102400);
}
TEST(NetworkPlot,NewestUnknownSampleWinsOverlapAndEdgesAreClipped){
    auto old=sample(1,30,5000);old.duration_ms=20000;
    const auto segments=networkPlotSegments({old,sample(2,25,0,false)},12,28);
    ASSERT_EQ(segments.size(),3);EXPECT_TRUE(segments[0].known);EXPECT_FALSE(segments[1].known);EXPECT_TRUE(segments[2].known);
    EXPECT_DOUBLE_EQ(segments.front().from,12);EXPECT_DOUBLE_EQ(segments.back().to,28);
    EXPECT_DOUBLE_EQ(segments[1].from,15);EXPECT_DOUBLE_EQ(segments[1].to,25);
}
}
}
