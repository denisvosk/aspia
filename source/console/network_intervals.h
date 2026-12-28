// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef CONSOLE_NETWORK_INTERVALS_H
#define CONSOLE_NETWORK_INTERVALS_H

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <set>
#include <utility>
#include <vector>

namespace console {
// Negative index means a gap. A newer explicit unknown also masks older data.
// Keep plots and byte totals on the same non-overlapping time axis.
template<class Points,class Visit>
void visitNetworkIntervals(const Points& points,double from,double to,Visit visit) {
    if(to<=from)return;
    struct Edge {double time;int index;bool start;};
    std::vector<Edge> edges;
    bool ordered=true;
    for(int i=0;i<int(points.size());++i) {
        const auto& p=points[i];
        if(!p.duration_ms || p.utc<=0)continue;
        const double left=std::max(from,p.utc-p.duration_ms/1000.),right=std::min(to,double(p.utc));
        if(right<=left)continue;
        if(!edges.empty() && left<edges.back().time)ordered=false;
        edges.push_back({left,i,true});
        edges.push_back({right,i,false});
    }
    double previous=from;
    auto advance=[&](double time,int index) {
        if(time>previous)visit(previous,time,index);
        previous=time;
    };
    if(ordered) {
        // Most timelines need neither sorting nor an active set.
        for(const auto& edge:edges)advance(edge.time,edge.start?-1:edge.index);
    } else {
        std::sort(edges.begin(),edges.end(),[](const auto& a,const auto& b){return a.time<b.time;});
        std::set<std::pair<std::uint64_t,int>> active;
        for(const auto& edge:edges) {
            advance(edge.time,active.empty()?-1:active.rbegin()->second);
            const auto id=std::make_pair(std::uint64_t(points[edge.index].seq),edge.index);
            if(edge.start)active.insert(id);else active.erase(id);
        }
    }
    advance(to,-1);
}

template<class Point>
std::uint64_t networkOffsetMs(double time,const Point& p) {
    return std::uint64_t(std::clamp<std::int64_t>(
        std::llround((time-p.utc)*1000.)+p.duration_ms,0,p.duration_ms));
}

// Difference of cumulative quotas conserves bytes across arbitrary cuts.
// The remainder product fits in 64 bits because duration is at most 32 bits.
inline std::uint64_t networkQuota(std::uint64_t bytes,std::uint64_t offset,std::uint32_t duration) {
    return bytes/duration*offset+(bytes%duration)*offset/duration;
}
} // namespace console
#endif
