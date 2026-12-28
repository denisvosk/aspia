// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#include "common/monitor_clock.h"
#include <iostream>

int main() {
    using namespace common::monitor_clock;
    const auto require = [](bool ok,const char* why) { if (!ok) {std::cerr<<why<<'\n'; throw 1;} };
    constexpr std::int64_t start=1800000000, days=3*86400;
    require(!newReading({start,5000},{start,5000}),"cached response");
    require(newReading({start,5000},{start-days,10000}),"fresh reading despite wrong date");
    require(newReading({start,5000},{start,10000}),"advancing uptime");
    require(!newReading({start,5000},{0,10000}),"missing time");
    require(referenceAt({start,10000},5000)==start-5,"map cached sample to router reference");
    require(referenceAt({start,10000},40000)==start+30,"reference follows elapsed time");
    require(!referenceAt({0,10000},15000),"old Router");
    require(!referenceAt({start,100000},0),"previous boot");
    require(!referenceAt({start,0},300001),"expired reference");
    Timeline t({start,5000});
    require(!t.observe({start+5,10000}).seconds,"normal sample");
    const auto back=t.observe({start+10-days,15000});
    require(back.before==start+5 && back.after==start+10-days && back.seconds==-days,"wall rewind");
    require(t.at(15000)==start+10,"timeline rewind");
    require(!t.observe({start+70-days,75000}).seconds,"repeated alarm on steady clock");
    const auto forward=t.observe({start+75,80000});
    require(forward.seconds==days && t.at(80000)==start+75,"forward correction");
    require(!t.observe({start+3675,3680000}).seconds,"one hour asleep");
    require(!t.observe({start+3681,3685000}).seconds,"one second drift");
    require(!warning(300)&&!warning(-300)&&warning(-301)&&warning(301),"warning threshold");
    Timeline off({start-days,2000});
    const auto shift=projection(start+10,off.at(12000),0);
    require(shift==days && shifted(off.at(12000),shift)==start+10,"wrong date on first poll");
    require(projection(start+13,off.at(12000),shift)==shift,"stable across pages");
    require(!shifted(0,shift),"unknown timestamp");
    require(!projection(start+5,start,0),"ordinary latency");
    require(!projection(start,start,shift),"a different run");
    require(!off.observe({start-days+86400,86402000}).seconds,"full day at constant skew");
    require(off.observe({start-days+86435,86407000}).seconds==30,"step threshold");
    std::cout<<"Monitor clock tests passed\n";
}
