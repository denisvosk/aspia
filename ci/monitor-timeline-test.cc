// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#include "console/timeline_view.h"
#include <iostream>
#include <random>
#include <stdexcept>

namespace {
struct Point {
    std::int64_t utc,host_utc;
    unsigned duration_ms,observed,input;
    std::int64_t router_utc=0;
};
void require(bool ok,const char* why) {
    if (!ok) throw std::runtime_error(why);
}
}

int main() {
    using namespace console::timeline;
    const auto full=std::vector<Point>{{120,120,60000,0xfff,0x801}};
    Activity sample(full);
    require(sample.observed.duration(63000,118000)==55000,"edge observation");
    require(sample.input.duration(63000,118000)==5000,"edge activity");
    require(!sample.input.duration(65000,115000),"inactive interval");
    require(!sample.observed.duration(120000,150000),"absent interval");
    require(compareInput(0,-1,false)<0 && compareInput(0,-1,true)<0,"unknown sort");
    require(compareInput(5000,10000,true)>0 && compareInput(5000,10000,false)<0,"numeric sort");

    // Out-of-sequence legacy samples, retransmits and fractional overlaps.
    std::mt19937 rng(418);
    std::vector<Point> points;
    std::vector<int> input(600000),observed(600000);
    for (int i=0;i<50;++i) {
        const Point p{std::int64_t(60+rng()%540),0,unsigned(rng()%60000+1),
                      unsigned(rng()%4096),unsigned(rng()%4096)};
        points.push_back(p);
        if(i%5==1)points.push_back(p);
        for(unsigned j=0;j<p.duration_ms;++j){
            const auto idx=p.utc*1000-p.duration_ms+j;
            const auto bit=1u<<(j/5000);
            if(p.observed&bit)observed[idx]=1;
            if(p.observed&p.input&bit)input[idx]=1;
        }
    }
    const Activity history(points);
    for(int i=0;i<100;++i) {
        const auto from=rng()%600000,to=from+rng()%(600000-from);
        require(history.input.duration(from,to)==std::count(input.begin()+from,input.begin()+to,1),"union of input");
        require(history.observed.duration(from,to)==std::count(observed.begin()+from,observed.begin()+to,1),"union of observed slots");
        std::int64_t pixels=0;
        history.input.visible(from,to,[&](auto a,auto b){pixels+=b-a;});
        require(pixels==history.input.duration(from,to),"drawn intervals match count");
    }
    constexpr std::int64_t origin=1800000000,back=259200;
    points={{origin+60,origin+60-back,60000,1,1},
            {origin+180,origin+180,60000,1,1},
            {origin+240,0,60000,1,1}};
    const auto skew=clockBands(points,{{origin+135,origin+135,back},{origin+25,origin+25-back,-back}});
    require(skew.size()==2 && skew[0].from==origin+25 && skew[0].to==origin+60 &&
            skew[1].from==origin+120 && skew[1].to==origin+135 && skew[1].offset==-back,
            "rollback, gap and return within samples");
    require(clockBands(full,{}).empty(),"healthy clock");
    const auto routed=clockBands(std::vector<Point>{{origin,origin,60000,1,1,origin+back}},{});
    require(routed.size()==1 && routed[0].offset==-back && routed[0].axis_delta==0 && routed[0].router,
            "compare to Router even if Console is skewed too");
    require(clockBands(std::vector<Point>{{origin,origin-back,60000,1,1,origin-back}},{}).empty(),
            "clock follows Router, not operator machine");
    auto span=3600.;
    const double ratio=.73,start=origin,anchor=start+ratio*span;
    auto zoomed=zoomSpan(span,.25,86400);
    require(zoomed<span && zoomed>span*.9,"fine zoom");
    require(std::abs(zoomStart(start,span,zoomed,ratio)+ratio*zoomed-anchor)<1e-6,"pointer anchor");
    require(zoomSpan(span,100,86400)==60 && zoomSpan(span,-100,86400)==86400,"limits");
    require(std::abs(glide(123.,.1)+glide(123.*decay(.1),.1)-glide(123.,.2))<1e-9,"frame-independent inertia");
    std::cout<<"Timeline tests passed\n";
}
