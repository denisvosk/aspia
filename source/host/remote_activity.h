// Aspia+ / SessionScope. SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <cstdint>
#include <algorithm>
namespace host::activity {
// 1..6 share the network meter's family numbers. Values are part of the wire format.
enum Tool : unsigned { AnyDesk=1, RustDesk, TeamViewer, RuDesktop, Kontur, RuDesk,
                       TightVnc, RemoteUtilities, Rdp, Size };
enum Hint : unsigned { Tcp=1, Process=2, Window=4, Listener=8, Wts=16, Udp=32 };
struct Count {
    unsigned processes=0, tcp=0, inbound=0, windows=0, udp=0;
    bool windowsKnown=false;
};
using Counts=std::array<Count,Size>;
struct Span { std::int64_t start=0; unsigned hints=0; };
class Observer final {
    struct Track {
        Count base{};
        bool ready=false;
        unsigned trial=0, misses=0;
        std::int64_t since=0,last=0;
        Span active;
    };
    std::array<Track,Size> tracks_{};
public:
    // The slot represents a product, not an operator. Never promote generic
    // input, a UDP binding, an idle process or a password prompt to a login.
    template<class Change>
    void sample(std::int64_t now,const Counts& counts,bool network,bool wts,bool gap,Change change) {
        for(unsigned id=1;id<Size;++id){
            auto& t=tracks_[id];const auto& c=counts[id];
            bool known=id==Rdp?wts:network;
            if(!known||gap){
                if(t.active.start)change(id,t.active,t.last,true);
                t=Track{};
                if(!known)continue;
            }
            if(id==Rdp){
                if(c.processes&&!t.active.start){
                    t.active={now,Wts};change(id,t.active,0,false);
                }else if(!c.processes&&t.active.start){
                    change(id,t.active,now,false);t=Track{};
                }
                t.last=now;continue;
            }
            if(!t.ready||!t.base.processes){t.base=c;t.ready=true;t.last=now;continue;}
            const bool server=id==TightVnc||id==RemoteUtilities;
            const bool more=c.processes>t.base.processes;
            const bool visible=c.windowsKnown&&t.base.windowsKnown&&c.windows>t.base.windows;
            const bool extraUdp=id==RustDesk&&c.udp>t.base.udp;
            // A retained listener and a status popup are common after closing RU.
            const bool channel=server?c.inbound>t.base.inbound:c.tcp>t.base.tcp||extraUdp;
            const bool stronger=server?(more||visible):id==RuDesk?visible&&more:
                                  extraUdp&&c.tcp<=t.base.tcp?visible&&more:more||visible;
            if(t.active.start){
                // Stop when the extra path is gone, even if a notification
                // remains. A recovered path within one poll keeps the interval.
                const bool lostWindow=id==RuDesk&&c.windowsKnown&&t.base.windowsKnown&&!visible;
                const bool lostProcess=(t.active.hints&Process)&&!more&&!visible;
                if(!c.processes||!channel||lostWindow||lostProcess){
                    if(!c.processes||++t.misses>=2){
                        change(id,t.active,t.last,false);
                        t=Track{};t.ready=true;t.base=c;
                    }
                    continue;
                }
                t.misses=0;t.last=now;continue;
            }
            if(!c.processes){
                t=Track{};t.ready=true;t.base=c;continue;
            }
            if(!t.base.windowsKnown&&c.windowsKnown){
                t.base.windows=c.windows;t.base.windowsKnown=true;
            }
            if(!channel||!stronger){
                t.trial=0;
                // Keep the earlier baseline for up to two scans if the network
                // and visible UI change in adjacent polls.
                if(!(channel||more||visible)||(!server&&now-t.last>=15)||
                   (server&&!channel&&now-t.last>=15)){
                    t.base=c;t.last=now;
                }
                continue;
            }
            if(!t.trial)t.since=now;
            if(++t.trial<2)continue;
            unsigned h=server?Tcp|Listener:(c.tcp>t.base.tcp?unsigned(Tcp):0u);
            if(more)h|=Process;
            if(visible)h|=Window;
            if(extraUdp)h|=Udp;
            t.active={t.since,h};t.last=now;
            change(id,t.active,0,false);
        }
    }
    const Span& active(unsigned tool) const {return tracks_[tool].active;}
};
} // namespace host::activity
