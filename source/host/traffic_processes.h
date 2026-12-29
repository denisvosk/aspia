// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef HOST_TRAFFIC_PROCESSES_H
#define HOST_TRAFFIC_PROCESSES_H
#include "host/traffic_split.h"
#include <array>
#include <cstdint>
#include <cstddef>

namespace host::traffic {
// Fixed open-address table; one ETW writer, swap with an empty table at poll time.
// Use the first packet timestamp so PID recycling never moves earlier bytes to a new EXE.
struct Transfer {
    std::uint64_t rx=0,tx=0;
    std::uint64_t sum() const noexcept {return rx+tx;}
};
struct PidTraffic {
    std::uint32_t pid=0;
    std::uint64_t first=0,rx=0,tx=0,creation=0;
    Transfer lane[Count]{};
    bool matches(std::uint64_t creation) const {
        return creation && first>=creation;
    }
};
struct PidWindow {
    std::array<PidTraffic,512> rows{};
    bool partial=false;
    void observe(std::uint32_t pid,std::uint64_t when,std::uint64_t bytes,bool send,
                 Category category=OtherPrivate) noexcept {
        if(!bytes || pid<4)return;
        const unsigned offset=(pid*2654435761u)>>23;
        for(unsigned i=0;i<32;++i){
            auto& item=rows[(offset+i)&511u];
            if(item.pid && item.pid!=pid)continue;
            if(!item.pid || when<item.first)item.first=when;
            item.pid=pid;
            (send?item.tx:item.rx)+=bytes;
            if(category<Count){
                auto& lane=item.lane[category];
                (send?lane.tx:lane.rx)+=bytes;
            }
            return;
        }
        partial=true;
    }
};
// Keep totals and attribution on exactly the same side of each window boundary.
inline void addEvent(Totals& totals,PidWindow* window,const Classified& delta,
                     std::uint32_t pid,std::uint64_t when,unsigned opcode) noexcept {
    const bool send=opcode==10 || opcode==26;
    for(unsigned i=0;i<Count;++i){
        const auto n=delta.bytes[i];
        if(!n)continue;
        totals.bytes[i]+=n;
        if(send)totals.sent[i]+=n;
        if(window)window->observe(pid,when,n,send,static_cast<Category>(i));
    }
}

// Twelve tiny buckets on the monitoring worker, no saved PID tables and
// no extra timer. Only an explicit live read needs to sum the buckets.
class MinuteNetwork {
    struct Frame {
        unsigned ms=0;
        bool incomplete=false;
        Transfer by[Count]{};
    };
    std::array<Frame,12> frames_{};
    std::size_t next_=0;
public:
    void clear()noexcept{frames_={};next_=0;}
    void push(unsigned ms,const Totals& last)noexcept{
        auto& frame=frames_[next_];
        next_=(next_+1)%frames_.size();
        frame.ms=ms;frame.incomplete=last.incomplete;
        for(unsigned i=0;i<Count;++i)
            frame.by[i]={last.bytes[i]-last.sent[i],last.sent[i]};
    }
    Frame summarize()const noexcept{
        Frame sum;
        for(const auto& frame:frames_){
            sum.ms+=frame.ms;sum.incomplete|=frame.incomplete;
            for(unsigned i=0;i<Count;++i){
                sum.by[i].rx+=frame.by[i].rx;sum.by[i].tx+=frame.by[i].tx;
            }
        }
        return sum;
    }
};

struct Rank {
    struct Winner {std::uint32_t pid=0;Transfer bytes;std::size_t index=0;};
    Winner top,receiver,sender;
    Transfer missing;
    Rank(const PidWindow& window,const Totals& totals,Category network) noexcept {
        if(network>=Count)return;
        missing={totals.bytes[network]-totals.sent[network],totals.sent[network]};
        for(std::size_t i=0;i<window.rows.size();++i){
            const auto& item=window.rows[i];
            const auto& n=item.lane[network];
            if(!item.pid || !n.sum())continue;
            missing.rx-=n.rx;missing.tx-=n.tx;
            auto beats=[&](const Winner& best,std::uint64_t value,std::uint64_t previous){
                return value>previous || (value && value==previous && item.pid<best.pid);
            };
            if(beats(top,n.sum(),top.bytes.sum()))top={item.pid,n,i};
            if(beats(receiver,n.rx,receiver.bytes.rx))receiver={item.pid,n,i};
            if(beats(sender,n.tx,sender.bytes.tx))sender={item.pid,n,i};
        }
        // PID 0 or a saturated table: don't crown a small identified process if
        // unassigned bytes could change the winner. Directions are independent.
        if(missing.sum()>=top.bytes.sum())top={};
        if(missing.rx>=receiver.bytes.rx)receiver={};
        if(missing.tx>=sender.bytes.tx)sender={};
    }
};
struct Family {
    unsigned id=0;
    bool conflict=false;
    void hint(unsigned value) {
        if(!value || conflict)return;
        if(id && id!=value){id=0;conflict=true;}
        else id=value;
    }
};
}
#endif
