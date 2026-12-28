// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef CONSOLE_TIMELINE_VIEW_H
#define CONSOLE_TIMELINE_VIEW_H

#include "common/monitor_clock.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <utility>
#include <vector>

namespace console::timeline {

// Reserve a right margin only when zoomed in. A whole week must include
// the first 6h43m that would otherwise be replaced by future time.
inline double liveStart(std::int64_t now,double span,int days) {
    const auto spare=std::max(0.,days*86400.-span);
    return now-span+std::min(span,spare)*.04;
}

// Use the same non-overlapping intervals as the network graph. A partial
// interval gets the difference of two cumulative allocations so adjoining
// viewports conserve the entire sample, including the last byte.
struct Traffic {
    std::uint64_t lan=0,wan=0,other=0,observed_ms=0;
    bool incomplete=false;
    unsigned sources=0;
    template<class Point>
    void add(const Point& p,double from,double to) {
        if(!p.duration_ms || !p.traffic_ms || to<=from)return;
        const auto sum=[](std::uint64_t& dst,std::uint64_t n){
            dst+=std::min(n,UINT64_MAX-dst);
        };
        if(from<=p.utc-p.duration_ms/1000. && to>=p.utc){
            sum(lan,p.lan_bytes);sum(wan,p.wan_bytes);sum(other,p.private_bytes);
            observed_ms+=p.traffic_ms;
            incomplete|=p.traffic_incomplete; sources|=p.windivert?2u:1u;
            return;
        }
        const auto bound=[&](double time){
            return std::uint64_t(std::clamp<std::int64_t>(
                std::llround((time-p.utc)*1000.)+p.duration_ms,0,p.duration_ms));
        };
        const auto left=bound(from),right=bound(to);
        if(right<=left)return;
        const auto part=[&](std::uint64_t bytes){
            if(right-left==p.duration_ms)return bytes;
            const auto quota=[&](std::uint64_t t){
                return bytes/p.duration_ms*t+(bytes%p.duration_ms)*t/p.duration_ms;
            };
            return quota(right)-quota(left);
        };
        sum(lan,part(p.lan_bytes));sum(wan,part(p.wan_bytes));sum(other,part(p.private_bytes));
        observed_ms+=part(p.traffic_ms);
        incomplete|=p.traffic_incomplete; sources|=p.windivert?2u:1u;
    }
    int compare(const Traffic& b,bool internet,bool descending) const {
        if(!observed_ms || !b.observed_ms)return (observed_ms!=0)==(b.observed_ms!=0)?0:observed_ms?-1:1;
        const auto x=internet?wan:lan,y=internet?b.wan:b.lan;
        return x==y?0:(x>y)==descending?-1:1;
    }
};

// Time at the pointer stays fixed until the viewport reaches a history boundary.
inline double zoomSpan(double span,double steps,double limit) {
    return std::clamp(span*std::exp(-0.18*steps),60.,limit);
}
inline double zoomStart(double start,double span,double next,double ratio) {
    return start+(span-next)*std::clamp(ratio,0.,1.);
}
inline double decay(double seconds) {
    return std::exp(-seconds/0.16);
}
inline double glide(double speed,double seconds) {
    return speed*0.16*(1.-decay(seconds));
}

// A union, not the sum of records: adjacent samples can slightly overlap
// after rounding and older Hosts may have recorded the same minute twice.
struct Band {
    std::int64_t from, to, cumulative;
};
class Bands {
public:
    void add(std::int64_t from,std::int64_t to) {
        if (to<=from) return;
        if (!values_.empty() && from<values_.back().from) ordered_=false;
        if (ordered_ && !values_.empty() && from<=values_.back().to) {
            values_.back().to=std::max(values_.back().to,to);
        } else values_.push_back({from,to,0});
    }
    void finish() {
        if (!ordered_) {
            auto pending=std::move(values_);
            values_.clear();
            ordered_=true;
            std::sort(pending.begin(),pending.end(),[](auto a,auto b){return a.from<b.from;});
            for (const auto& b:pending) add(b.from,b.to);
        }
        std::int64_t total=0;
        for (auto& b:values_) {
            total+=b.to-b.from;
            b.cumulative=total;
        }
    }
    std::int64_t duration(std::int64_t from,std::int64_t to) const {
        return to>from ? through(to)-through(from) : 0;
    }
    template<class Draw> void visible(std::int64_t from,std::int64_t to,Draw draw) const {
        for(auto it=first(from);it!=values_.end() && it->from<to;++it)
            draw(std::max(it->from,from),std::min(it->to,to));
    }
private:
    std::vector<Band>::const_iterator first(std::int64_t t) const {
        return std::upper_bound(values_.begin(),values_.end(),t,
            [](auto time,const Band& b){return time<b.to;});
    }
    std::int64_t through(std::int64_t t) const {
        auto it=first(t);
        if (it==values_.end()) return values_.empty()?0:values_.back().cumulative;
        return it->cumulative-(it->to-std::max(it->from,t));
    }
    bool ordered_=true;
    std::vector<Band> values_;
};

struct Activity {
    Bands observed,input;
    template<class Points> explicit Activity(const Points& points) {
        for (const auto& p:points) {
            if (!p.observed || !p.duration_ms || !common::monitor_clock::valid(p.utc)) continue;
            const std::int64_t end=p.utc*1000,begin=end-p.duration_ms;
            for (int bit=0;bit<12;++bit) {
                if (!(p.observed & (1u<<bit))) continue;
                const auto a=begin+bit*5000,b=std::min(end,a+5000);
                if (a>=b) break;
                observed.add(a,b);
                if (p.input & (1u<<bit)) input.add(a,b);
            }
        }
        observed.finish();
        input.finish();
    }
};

// Missing samples sort below real measurements in either direction.
inline int compareInput(std::int64_t a,std::int64_t b,bool descending) {
    if (a==b) return 0;
    if (a<0 || b<0) return a<0?1:-1;
    return (a>b)==descending?-1:1;
}

struct ClockStep { std::int64_t utc,after,delta; };
struct ClockBand {
    double from,to;
    std::int64_t offset; // Host minus the available reference.
    std::int64_t axis_delta; // Host minus the common Console timeline.
    bool router;
};

// A minute record contains the final clock reading. Split backwards at any
// changes within it. Never color unobserved holes, even across a restart.
template<class Points>
std::vector<ClockBand> clockBands(const Points& points,std::vector<ClockStep> steps) {
    std::stable_sort(steps.begin(),steps.end(),[](const auto& a,const auto& b){return a.utc<b.utc;});
    std::vector<ClockBand> result;
    for (const auto& p:points) {
        if (!p.duration_ms || !common::monitor_clock::valid(p.utc) ||
            !common::monitor_clock::valid(p.host_utc)) continue;
        const double from=p.utc-p.duration_ms/1000.;
        double end=double(p.utc);
        const bool router=common::monitor_clock::valid(p.router_utc);
        const std::int64_t reference_delta=router?p.router_utc-p.utc:0;
        std::int64_t axis_delta=p.host_utc-p.utc;
        auto add=[&](double left,double right) {
            const auto offset=axis_delta-reference_delta;
            if (right>left && std::abs(offset)>=common::monitor_clock::kStepSeconds)
                result.push_back({left,right,offset,axis_delta,router});
        };
        auto it=std::upper_bound(steps.begin(),steps.end(),p.utc,
            [](auto utc,const ClockStep& s){return utc<s.utc;});
        while(it!=steps.begin()) {
            const auto& step=*--it;
            if (step.utc<=from) break;
            add(double(step.utc),end);
            end=double(step.utc);
            axis_delta=step.after-step.utc-step.delta;
        }
        add(from,end);
    }
    std::sort(result.begin(),result.end(),[](auto a,auto b){return a.from<b.from;});
    std::size_t count=0;
    for (const auto b:result) {
        // Timestamps have whole-second resolution, durations are milliseconds.
        if (count && b.from<=result[count-1].to+1. && b.router==result[count-1].router &&
            std::abs(b.offset-result[count-1].offset)<=1 &&
            std::abs(b.axis_delta-result[count-1].axis_delta)<=1)
            result[count-1].to=std::max(result[count-1].to,b.to);
        else result[count++]=b;
    }
    result.resize(count);
    return result;
}
} // namespace console::timeline
#endif
