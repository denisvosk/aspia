// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef HOST_TRAFFIC_PROCESSES_H
#define HOST_TRAFFIC_PROCESSES_H
#include <array>
#include <cstdint>
#include <cstddef>

namespace host::traffic {
// Fixed open-address table; one ETW writer, swap with an empty table at poll time.
// Use the first packet timestamp so PID recycling never moves earlier bytes to a new EXE.
struct PidTraffic {
    std::uint32_t pid=0;
    std::uint64_t first=0,rx=0,tx=0;
    bool matches(std::uint64_t creation) const {
        return creation && first>=creation;
    }
};
struct PidWindow {
    std::array<PidTraffic,512> rows{};
    bool partial=false;
    void observe(std::uint32_t pid,std::uint64_t when,std::uint64_t bytes,bool send) noexcept {
        if(!bytes || pid<=4)return;
        const unsigned offset=(pid*2654435761u)>>23;
        for(unsigned i=0;i<32;++i){
            auto& item=rows[(offset+i)&511u];
            if(item.pid && item.pid!=pid)continue;
            if(!item.pid || when<item.first)item.first=when;
            item.pid=pid;
            (send?item.tx:item.rx)+=bytes;
            return;
        }
        partial=true;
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
