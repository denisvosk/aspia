// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef HOST_TRAFFIC_OWNERS_WIN_H
#define HOST_TRAFFIC_OWNERS_WIN_H
#include "host/traffic_shared.h"
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include "host/traffic_tools_win.h"
#include <bitset>
#include <map>
#include <tuple>
#include <vector>

namespace host::traffic {
// A transient hint, never evidence of a remote session. Refresh on the helper
// thread, not the Host. Only aggregate counters and family bits leave the helper.
class TrafficOwners {
    using Ip=std::array<std::uint8_t,16>;
    struct Key {
        std::uint16_t port=0,peer_port=0;
        unsigned length=0;
        Ip local{},peer{};
        bool operator<(const Key& other)const {
            return std::tie(port,peer_port,length,local,peer) <
                   std::tie(other.port,other.peer_port,other.length,other.local,other.peer);
        }
    };
    struct Owner {DWORD pid;unsigned family;bool conflict;};
    std::map<Key,Owner> tcp_,udp_;
    std::bitset<65536> tcp_ports_,udp_ports_;
    ULONGLONG next_=0;
    unsigned state_=0;
    static constexpr DWORD kTableLimit=2*1024*1024;

    void clear(){
        tcp_.clear();udp_.clear();
        tcp_ports_.reset();udp_ports_.reset();
    }
    template<class Table,bool Tcp,bool V6>
    bool read(const ToolProcesses& tools,std::vector<BYTE>& buffer) {
        constexpr ULONG af=V6?AF_INET6:AF_INET;
        DWORD status=ERROR_INSUFFICIENT_BUFFER;
        for(int retry=0;retry<3;++retry){
            DWORD size=DWORD(buffer.size());
            if constexpr(Tcp)
                status=GetExtendedTcpTable(buffer.data(),&size,FALSE,af,TCP_TABLE_OWNER_PID_CONNECTIONS,0);
            else
                status=GetExtendedUdpTable(buffer.data(),&size,FALSE,af,UDP_TABLE_OWNER_PID,0);
            if(status!=ERROR_INSUFFICIENT_BUFFER)break;
            if(!size || size>kTableLimit)return false;
            buffer.resize(size);
        }
        constexpr auto offset=offsetof(Table,table);
        if(status!=NO_ERROR || buffer.size()<offset)return false;
        const auto* data=reinterpret_cast<const Table*>(buffer.data());
        if(data->dwNumEntries>(buffer.size()-offset)/sizeof(data->table[0]))return false;
        auto& ports=Tcp?tcp_ports_:udp_ports_;
        auto& index=Tcp?tcp_:udp_;
        // Table ports and packet port fields use the same network byte order.
        // Index only relevant ports, but retain competing non-tool bindings.
        for(DWORD i=0;i<data->dwNumEntries;++i){
            const auto& r=data->table[i];
            if(tools.find(r.dwOwningPid)<kTools)ports.set(std::uint16_t(r.dwLocalPort));
        }
        for(DWORD i=0;i<data->dwNumEntries;++i){
            const auto& r=data->table[i];
            Key key;
            key.port=std::uint16_t(r.dwLocalPort);
            if(!key.port || !ports[key.port])continue;
            key.length=V6?16:4;
            if constexpr(V6)std::memcpy(key.local.data(),r.ucLocalAddr,16);
            else std::memcpy(key.local.data(),&r.dwLocalAddr,4);
            if constexpr(Tcp){
                key.peer_port=std::uint16_t(r.dwRemotePort);
                if constexpr(V6)std::memcpy(key.peer.data(),r.ucRemoteAddr,16);
                else std::memcpy(key.peer.data(),&r.dwRemoteAddr,4);
            }
            if(index.size()>=4096)return false;
            const auto pid=r.dwOwningPid;
            auto [it,added]=index.try_emplace(key,Owner{pid,tools.find(pid),false});
            if(!added && it->second.pid!=pid)it->second.conflict=true;
        }
        return true;
    }
    void partial(Shared& shared) {
        if(!(state_&kToolPartial)){
            state_|=kToolPartial;
            InterlockedOr(&shared.tool_state,LONG(kToolPartial));
        }
    }
public:
    void poll(Shared& shared) {
        if(!InterlockedCompareExchange(&shared.track_tools,0,0)){
            if(next_){clear();next_=0;state_=0;InterlockedExchange(&shared.tool_state,0);}
            return;
        }
        const auto now=GetTickCount64();
        if(now<next_)return;
        const bool baseline=!next_;
        next_=now+5000;
        clear();
        ToolProcesses tools;
        tools.refresh();
        const auto before=state_;
        state_=tools.state;
        constexpr auto mask=(1u<<kTools)-1;
        if(baseline || ((before^state_)&mask))state_|=kToolPartial;
        if((state_&kToolScan) && (state_&mask)){
            try{
                std::vector<BYTE> scratch(16384);
                if(!read<MIB_TCPTABLE_OWNER_PID,true,false>(tools,scratch) ||
                   !read<MIB_TCP6TABLE_OWNER_PID,true,true>(tools,scratch) ||
                   !read<MIB_UDPTABLE_OWNER_PID,false,false>(tools,scratch) ||
                   !read<MIB_UDP6TABLE_OWNER_PID,false,true>(tools,scratch)){
                    clear();state_|=kToolPartial;
                }
            }catch(...){clear();state_|=kToolPartial;}
        }
        if(InterlockedCompareExchange(&shared.track_tools,0,0))
            InterlockedExchange(&shared.tool_state,LONG(state_));
        else {clear();next_=0;state_=0;}
    }
    void account(Shared& shared,bool tcp,bool outbound,const void* transport,
                 const std::uint8_t* src,const std::uint8_t* dst,unsigned length,UINT bytes) {
        const auto& index=tcp?tcp_:udp_;
        if(index.empty())return;
        // Both headers begin with source and destination ports. A batch may
        // start at any byte alignment, so do not dereference typed headers.
        std::uint16_t ports[2];
        std::memcpy(ports,transport,sizeof(ports));
        Key key;
        key.port=ports[outbound?0:1];
        if(!(tcp?tcp_ports_:udp_ports_)[key.port])return;
        key.length=length;
        std::memcpy(key.local.data(),outbound?src:dst,length);
        if(tcp){
            key.peer_port=ports[outbound?1:0];
            std::memcpy(key.peer.data(),outbound?dst:src,length);
        }
        auto found=index.find(key);
        if(!tcp){
            key.local={};
            const auto any=index.find(key);
            if(found==index.end())found=any;
            else if(any!=index.end() && (found->second.pid!=any->second.pid || any->second.conflict)){
                partial(shared);return;
            }
            // The OS does not reveal IPV6_V6ONLY here. A competing dual-stack
            // wildcard might also own a v4 datagram; do not guess.
            if(length==4 && found!=index.end()){
                key.length=16;
                const auto other=index.find(key);
                if(other!=index.end() && (other->second.pid!=found->second.pid || other->second.conflict)){
                    partial(shared);return;
                }
            }
        }
        if(found==index.end() || found->second.conflict){partial(shared);return;}
        const auto tool=found->second.family;
        if(tool<kTools)
            InterlockedExchangeAdd64(&shared.tool_bytes[tool][outbound?1:0],LONG64(bytes));
    }
};
} // namespace host::traffic
#endif
