// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef HOST_PROGRAM_USAGE_H
#define HOST_PROGRAM_USAGE_H
#include "host/traffic_processes.h"
#include <algorithm>
#include <deque>
#include <map>
#include <string>
#include <vector>

namespace host::traffic {
struct UsageBytes {
    Transfer by[Count]{};
    void add(const UsageBytes& delta) {
        for(unsigned i=0;i<Count;++i){
            by[i].rx+=delta.by[i].rx;
            by[i].tx+=delta.by[i].tx;
        }
    }
    std::uint64_t total() const {
        return by[Lan].sum()+by[Wan].sum()+by[OtherPrivate].sum();
    }
};

// One worker, one active day. Only case-folded executable basenames are retained.
struct UsageDay {
    static constexpr unsigned kApps=256,kNameBytes=112,kDays=30;
    std::map<std::string,UsageBytes> apps;
    UsageBytes other,unknown;
    std::uint64_t observed_ms=0;
    bool partial=false;

    void charge(const std::string& name,const UsageBytes& bytes,unsigned limit=kApps) {
        if(name.empty() || name.size()>kNameBytes){unknown.add(bytes);return;}
        if(apps.size()<limit || apps.count(name)){apps[name].add(bytes);return;}
        // Preserve the tail in Other; a new heavy transfer may displace a small row.
        auto least=std::min_element(apps.begin(),apps.end(),[](const auto& a,const auto& b){
            return a.second.total()<b.second.total();
        });
        if(least->second.total()>=bytes.total()){other.add(bytes);return;}
        other.add(least->second);
        apps.erase(least);
        apps.emplace(name,bytes);
    }
};

// Subtract only resolved traffic. Closed/recycled PIDs, table saturation and
// unavailable names go to Unknown, never to the last observed executable.
class UsageInterval {
    UsageDay& day_;
    UsageDay* recent_;
    UsageBytes remaining_;
public:
    UsageInterval(UsageDay& day,const Totals& totals,unsigned ms,UsageDay* recent=nullptr)
        :day_(day),recent_(recent) {
        if(recent_){recent_->observed_ms=ms;recent_->partial=totals.incomplete;}
        day_.observed_ms+=ms;
        day_.partial|=totals.incomplete;
        for(unsigned i=0;i<Count;++i)
            remaining_.by[i]={totals.bytes[i]-totals.sent[i],totals.sent[i]};
    }
    UsageInterval(const UsageInterval&)=delete;
    ~UsageInterval(){
        day_.unknown.add(remaining_);
        if(recent_)recent_->unknown.add(remaining_);
    }
    void add(const std::string& name,const PidTraffic& row) {
        if(name.empty())return;
        UsageBytes delta;
        for(unsigned i=0;i<Count;++i){
            delta.by[i]=row.lane[i];
            if(delta.by[i].rx>remaining_.by[i].rx || delta.by[i].tx>remaining_.by[i].tx){
                day_.partial=true;if(recent_)recent_->partial=true;return;
            }
        }
        day_.charge(name,delta);
        if(recent_)recent_->charge(name,delta,64);
        for(unsigned i=0;i<Count;++i){
            remaining_.by[i].rx-=delta.by[i].rx;
            remaining_.by[i].tx-=delta.by[i].tx;
        }
    }
};

// Reduce at query time so a program active on several days gets its full share.
// Map size is bounded by kDays * kApps, and only the largest kApps go on the wire.
struct UsageSummary : UsageDay {
    unsigned observed_days=0;
    void merge(const UsageDay& day) {
        if(day.observed_ms)++observed_days;
        observed_ms+=day.observed_ms;
        partial|=day.partial;
        unknown.add(day.unknown);other.add(day.other);
        for(const auto& item:day.apps)apps[item.first].add(item.second);
    }
    void limit() {
        if(apps.size()<=kApps)return;
        std::vector<decltype(apps)::iterator> order;
        for(auto it=apps.begin();it!=apps.end();++it)order.push_back(it);
        std::sort(order.begin(),order.end(),[](auto a,auto b){
            if(a->second.total()!=b->second.total())return a->second.total()>b->second.total();
            return a->first<b->first;
        });
        for(auto i=order.begin()+kApps;i!=order.end();++i){
            other.add((*i)->second);
            apps.erase(*i);
        }
    }
};

// Only completed ETW intervals, no disk writes. Use uptime rather than wall
// time: sleep and absence of events must not keep an old burst on screen.
class RecentUsage {
    struct Frame {std::uint64_t end;UsageDay data;};
    std::deque<Frame> frames_;
public:
    void trim(std::uint64_t now){
        while(!frames_.empty() && (now<frames_.front().end || now-frames_.front().end>=300000))
            frames_.pop_front();
    }
    void clear(){frames_.clear();}
    UsageDay& begin(std::uint64_t now){
        trim(now);
        if(frames_.size()>=64)frames_.pop_front();
        frames_.push_back({now,{}});
        return frames_.back().data;
    }
    UsageSummary summarize(std::uint64_t now){
        trim(now);
        UsageSummary result;
        for(const auto& frame:frames_)result.merge(frame.data);
        result.observed_days=0;
        result.limit();return result;
    }
};
}
#endif
