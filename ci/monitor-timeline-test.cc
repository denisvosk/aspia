// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#include "console/timeline_view.h"
#include "host/traffic_split.h"
#include "host/program_usage.h"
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
    require(liveStart(1800000000,604800.,7)==1800000000-604800,"whole week");
    struct Amount {
        std::int64_t utc;
        unsigned duration_ms,traffic_ms;
        std::uint64_t lan_bytes,wan_bytes,private_bytes;
        bool traffic_incomplete;
        bool windivert=false;
    };
    const Amount record{60,60000,60000,50001,4009,222,false};
    Traffic left,right,missing,zero;
    left.add(record,0,17.4);right.add(record,17.4,60);
    require(left.lan+right.lan==50001 && left.wan+right.wan==4009 &&
            left.other+right.other==222 && left.observed_ms==17400,"split traffic allocation");
    Traffic mixed=left;
    mixed.add(Amount{120,60000,60000,0,0,0,false,true},60,120);
    require(left.sources==1 && mixed.sources==3 && missing.sources==0,"mixed counter sources");
    zero.add(Amount{60,60000,60000,0,0,0,false},0,60);
    require(zero.compare(missing,true,false)<0 && zero.compare(missing,false,true)<0 &&
            left.compare(right,true,true)>0,"unknown sorts after observed zero");
    require(right.compare(left,false,false)>0 && left.compare(right,false,false)<0,"LAN ordering");
    {
        using namespace host::traffic;
        Interfaces local;
        local.entries[0]={{192,168,84,20},4,24};
        local.count=1;
        Totals totals;
        // v2 packet prefix: PID, size, destination, source.
        std::uint8_t packet[]={1,0,0,0,0,4,0,0,192,168,84,20,192,168,84,4};
        observe(totals,local,2,11,packet,sizeof(packet));
        std::swap_ranges(packet+8,packet+12,packet+12);
        observe(totals,local,2,10,packet,sizeof(packet));
        packet[10]=85;observe(totals,local,2,10,packet,sizeof(packet));
        local.entries[0].prefix=23;observe(totals,local,2,10,packet,sizeof(packet));
        packet[8]=8;observe(totals,local,2,10,packet,sizeof(packet));
        observe(totals,local,2,14,packet,sizeof(packet)); // retransmit
        packet[12]=127;observe(totals,local,2,10,packet,sizeof(packet)); // unknown interface
        require(totals.bytes[Lan]==3072 && totals.bytes[OtherPrivate]==1024 &&
                totals.bytes[Wan]==1024 && !totals.incomplete,"network order, both directions, masks");
        local.entries[1]={{0x20,1,1},16,64};local.count=2;
        std::uint8_t v6[40]={1,0,0,0,17,0,0,0,0x20,1,1};
        v6[24]=0x20;v6[25]=1;v6[26]=2;
        observe(totals,local,2,27,v6,sizeof(v6));
        require(totals.bytes[Wan]==1041,"IPv6 receive");
        Totals comparison;
        observeAddresses(comparison,local,v6+8,v6+24,16,17);
        observeAddresses(comparison,local,v6+8,v6+8,16,100);
        require(comparison.bytes[Wan]==17 && comparison.bytes[Lan]==0,"WinDivert IPv6 parity and loopback");
        observeAddresses(comparison,local,nullptr,v6+24,16,17);
        require(comparison.incomplete,"ignore invalid addresses");
        observe(totals,local,2,27,v6,39);
        require(totals.incomplete && totals.bytes[Wan]==1041,"short ETW record");
    }
    {
        using namespace host::traffic;
        Totals totals;
        PidWindow pids;
        auto event=[&](unsigned pid,Category lane,unsigned opcode,unsigned bytes){
            Classified delta;delta.bytes[lane]=bytes;
            addEvent(totals,&pids,delta,pid,200,opcode);
        };
        event(44,Wan,11,101);event(44,Wan,10,5);
        event(55,Wan,26,70);event(55,Wan,27,51);
        event(44,OtherPrivate,10,21);event(44,OtherPrivate,11,70);
        event(4,Lan,10,350);event(0,Lan,11,700);
        const Rank wan(pids,totals,Wan),lan(pids,totals,Lan),other(pids,totals,OtherPrivate);
        require(wan.top.pid==55 && wan.receiver.pid==44 && wan.sender.pid==55 &&
                wan.sender.bytes.tx==70 && wan.receiver.bytes.rx==101,"rank WAN independently of private VPN traffic");
        require(other.top.pid==44 && other.top.bytes.tx==21 && other.top.bytes.rx==70,"bidirectional private subnet");
        require(!lan.top.pid && !lan.receiver.pid && lan.sender.pid==4,"unknown receiver never attributed to System");
        MinuteNetwork rolling_rate;
        for(unsigned n=1;n<=13;++n){
            Totals tick;
            tick.sent[Wan]=tick.bytes[Wan]=n==13?240:30;
            rolling_rate.push(5000,tick);
        }
        const auto mean=rolling_rate.summarize();
        require(mean.ms==60000 && mean.by[Wan].tx==570,"minute trend includes only last twelve samples");
        rolling_rate.push(5000,Totals{});
        require(rolling_rate.summarize().by[Wan].tx==540,"no fabricated traffic for the idle sample");
        rolling_rate.clear();
        rolling_rate.push(4900,totals);
        const auto resumed=rolling_rate.summarize();
        require(resumed.ms==4900 && resumed.by[Wan].tx==75 && resumed.by[OtherPrivate].rx==70,
                "no old peaks after a pause or interface change");
        UsageDay today;
        RecentUsage recent;
        {
            UsageInterval slot(today,totals,5000,&recent.begin(60000));
            for(const auto& row:pids.rows){
                if(!row.pid)continue;
                require(row.matches(100) && !row.matches(210),"ignore recycled PID");
                slot.add(row.pid==4?"System":"browser.exe",row);
            }
        }
        const auto& browser=today.apps.at("browser.exe");
        require(browser.by[Wan].rx==152 && browser.by[Wan].tx==75 &&
                browser.by[OtherPrivate].tx==21 && browser.by[OtherPrivate].rx==70 &&
                today.unknown.by[Lan].rx==700 && today.apps.at("System").by[Lan].tx==350,
                "same EXE on two PIDs and unassigned traffic");
        const auto latest=recent.summarize(359999);
        require(latest.observed_ms==5000 && latest.unknown.total()==700 &&
                latest.apps.at("browser.exe").total()==browser.total(),"recent traffic with idle gap");
        require(!recent.summarize(360000).observed_ms && recent.summarize(360000).apps.empty(),"expire after sleep");
        for(unsigned n=1;n<=90;++n){
            auto& tick=recent.begin(360000+n*5000);
            tick.observed_ms=5000;
            tick.apps["example.exe"].by[Wan].tx=n;
        }
        auto rolling=recent.summarize(810000);
        require(rolling.observed_ms==300000 && rolling.apps.at("example.exe").by[Wan].tx==3630,"last 60 intervals");
        recent.clear();require(!recent.summarize(810000).observed_ms,"clear recent on opt-out");
        UsageDay yesterday;yesterday.observed_ms=30000;
        UsageBytes small;small.by[Wan]={1,2};
        for(unsigned n=0;n<300;++n)yesterday.charge(std::to_string(n)+".exe",small);
        yesterday.charge("browser.exe",browser);
        require(yesterday.apps.size()==256 && yesterday.other.total()==45*3,"daily tail retained");
        UsageSummary result;result.merge(yesterday);result.merge(today);result.limit();
        require(result.observed_days==2 && result.observed_ms==35000 &&
                result.apps.at("browser.exe").total()==2*browser.total(),"aggregate days before clipping");
        auto accounted=result.unknown.total()+result.other.total();
        for(const auto& row:result.apps)accounted+=row.second.total();
        require(result.apps.size()==256 && accounted==300*3+1050+2*browser.total(),
                "all six totals conserved across both caps");
    }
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
