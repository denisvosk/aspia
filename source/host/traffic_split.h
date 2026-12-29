// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef HOST_TRAFFIC_SPLIT_H
#define HOST_TRAFFIC_SPLIT_H
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace host::traffic {
enum Category { Lan, Wan, OtherPrivate, Count };
constexpr unsigned kTools=6;
constexpr unsigned kToolScan=1u<<16, kToolPartial=1u<<17;
struct Classified {
    std::uint64_t bytes[Count]{};
    bool incomplete=false;
};
struct Totals:Classified {
    std::uint64_t sent[Count]{}; // same interval as bytes; RX is bytes - sent
    unsigned tool_state=0; // low bits = process present at the most recent poll
    std::uint64_t tool_bytes[kTools][2]{}; // receive, transmit
};
struct Interface {
    std::uint8_t ip[16]{};
    unsigned length=0, prefix=0;
};
struct Interfaces {
    std::array<Interface,64> entries{};
    std::size_t count=0;
    bool truncated=false;

    bool operator==(const Interfaces& other)const {
        if(count!=other.count || truncated!=other.truncated)return false;
        for(std::size_t i=0;i<count;++i) {
            const auto& a=entries[i];const auto& b=other.entries[i];
            if(a.prefix!=b.prefix || a.length!=b.length || std::memcmp(a.ip,b.ip,a.length))return false;
        }
        return true;
    }
};
inline bool samePrefix(const Interface& local,const std::uint8_t* remote) {
    const auto full=local.prefix/8, bits=local.prefix%8;
    if(!local.prefix || local.prefix>local.length*8 || std::memcmp(local.ip,remote,full))return false;
    return !bits || ((local.ip[full]^remote[full])>>(8-bits))==0;
}
inline Category classify(const Interface& local,const std::uint8_t* ip) {
    if(samePrefix(local,ip))return Lan;
    if(local.length==4) {
        if(ip[0]==10 || (ip[0]==192 && ip[1]==168) ||
           (ip[0]==172 && (ip[1]&0xf0)==16))return OtherPrivate;
        if(!ip[0] || ip[0]==127 || ip[0]>=224 || (ip[0]==169 && ip[1]==254) ||
           (ip[0]==100 && (ip[1]&0xc0)==64) || (ip[0]==198 && (ip[1]&0xfe)==18) ||
           (ip[0]==192 && ip[1]==0 && (ip[2]==0 || ip[2]==2)) ||
           (ip[0]==198 && ip[1]==51 && ip[2]==100) ||
           (ip[0]==203 && ip[1]==0 && ip[2]==113))return Count;
        return Wan;
    }
    if((ip[0]&0xfe)==0xfc)return OtherPrivate;
    if((ip[0]&0xe0)!=0x20 || (ip[0]==0x20 && ip[1]==1 && ip[2]==0xd && ip[3]==0xb8))return Count;
    return Wan;
}

// Addresses are consumed in-place. Keep the same classifier in both builds.
inline bool observeAddresses(Classified& totals,const Interfaces& interfaces,const std::uint8_t* dest,
                             const std::uint8_t* src,unsigned len,std::uint32_t bytes) {
    if(!dest || !src || (len!=4 && len!=16)){totals.incomplete=true;return false;}
    const Interface* local=nullptr;
    const std::uint8_t* remote=nullptr;
    for(std::size_t i=0;i<interfaces.count;++i) {
        const auto& addr=interfaces.entries[i];
        if(addr.length!=len)continue;
        if(!std::memcmp(addr.ip,dest,len)) {
            if(remote==dest || !std::memcmp(addr.ip,src,len))return false; // same machine
            local=&addr;remote=src;
        } else if(!std::memcmp(addr.ip,src,len)) {
            if(remote==src)return false;
            local=&addr;remote=dest;
        }
    }
    if(!local)return false; // loopback or virtual adapter; never count a tunnel twice
    const auto category=classify(*local,remote);
    if(category==Count)return false;
    totals.bytes[category]+=bytes;
    return true;
}

// Both classic TcpIp and UdpIp v2 send/receive records start with PID,
// size (native uint32), destination and source (network order). The aggregate
// classifier ignores all identifiers. A separate opt-in uses the event PID.
inline bool observe(Classified& totals,const Interfaces& interfaces,unsigned version,
                    unsigned opcode,const void* payload,std::size_t size) {
    const unsigned len=(opcode==10 || opcode==11)?4:(opcode==26 || opcode==27)?16:0;
    if(!len)return false; // Exclude connect, close, retransmit and TCP copy events.
    if(version!=2 || !payload || size<8+2*len){totals.incomplete=true;return false;}
    const auto* dest=static_cast<const std::uint8_t*>(payload)+8;
    const auto* src=dest+len;
    std::uint32_t bytes;
    std::memcpy(&bytes,dest-4,sizeof(bytes));
    return observeAddresses(totals,interfaces,dest,src,len,bytes);
}
}
#endif
