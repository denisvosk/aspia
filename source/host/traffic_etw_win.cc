// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#include "host/traffic_etw_win.h"
#include "build/build_config.h"
#if defined(OS_WIN)
#include "base/logging.h"
#include "base/win/windows_version.h"
#include <winsock2.h>
#include <windows.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <evntrace.h>
#include <evntcons.h>
#include <atomic>
#include <new>
#include <thread>

namespace host::traffic {
namespace {
constexpr GUID kTcp{0x9a280ac0,0xc8e0,0x11d1,{0x84,0xe2,0,0xc0,0x4f,0xb9,0x98,0xa2}};
constexpr GUID kUdp{0xbf3a50c5,0xa9c9,0x4988,{0xa0,5,0x2d,0xf0,0xb7,0xc8,0xf,0x80}};
constexpr GUID kSession{0xc8f2f25c,0x2240,0x4a88,{0xa0,0xcd,0x1d,0x36,0x70,0xb4,0xc3,0x4e}};
constexpr GUID kKernel{0x9e814aad,0x3204,0x11d2,{0x9a,0x82,0,0x60,8,0xa8,0x69,0x39}};
constexpr ULONG kSystemLoggerMode=0x02000000; // EVENT_TRACE_SYSTEM_LOGGER_MODE (Win8+)
struct Properties {
    EVENT_TRACE_PROPERTIES data{};
    WCHAR name[1024]{};
    WCHAR path[1024]{};
    Properties() {
        data.Wnode.BufferSize=sizeof(*this);
        data.LoggerNameOffset=offsetof(Properties,name);
        data.LogFileNameOffset=offsetof(Properties,path);
    }
};
Interfaces addresses(const Meter::Adapters& physical) {
    Interfaces list;
    MIB_UNICASTIPADDRESS_TABLE* table=nullptr;
    if(physical.empty() || GetUnicastIpAddressTable(AF_UNSPEC,&table)!=NO_ERROR || !table)return list;
    for(ULONG i=0;i<table->NumEntries;++i) {
        const auto& item=table->Table[i];
        if(!physical.count(item.InterfaceLuid.Value) || item.DadState!=IpDadStatePreferred)continue;
        const auto family=item.Address.si_family;
        const unsigned length=family==AF_INET?4:family==AF_INET6?16:0;
        if(!length || !item.OnLinkPrefixLength || item.OnLinkPrefixLength>length*8)continue;
        if(list.count==list.entries.size()){list.truncated=true;break;}
        auto& addr=list.entries[list.count++];
        addr.length=length;addr.prefix=item.OnLinkPrefixLength;
        if(length==4)std::memcpy(addr.ip,&item.Address.Ipv4.sin_addr,4);
        else std::memcpy(addr.ip,&item.Address.Ipv6.sin6_addr,16);
    }
    FreeMibTable(table);
    return list;
}
}

struct Meter::Session {
    const Interfaces interfaces;
    TRACEHANDLE session=0,consumer=INVALID_PROCESSTRACE_HANDLE;
    EVENT_TRACE_LOGFILEW stream{};
    std::thread worker;
    std::atomic<bool> ended{false},incomplete{false};
    std::atomic<std::uint64_t> bytes[Count]{};
    ULONG lost=0,buffers_lost=0;

    explicit Session(const Interfaces& list):interfaces(list) {}
    static void WINAPI onEvent(EVENT_RECORD* record) noexcept {
        const auto& header=record->EventHeader;
        if(!IsEqualGUID(header.ProviderId,kTcp) && !IsEqualGUID(header.ProviderId,kUdp))return;
        auto& self=*static_cast<Session*>(record->UserContext);
        Totals delta;
        observe(delta,self.interfaces,header.EventDescriptor.Version,header.EventDescriptor.Opcode,
                record->UserData,record->UserDataLength);
        if(delta.incomplete)self.incomplete.store(true,std::memory_order_relaxed);
        for(unsigned i=0;i<Count;++i)
            if(delta.bytes[i])self.bytes[i].fetch_add(delta.bytes[i],std::memory_order_relaxed);
    }
    ULONG start() {
        const bool legacy=base::win::windowsVersion()<base::win::VERSION_WIN8;
        static WCHAR named[]=L"AspiaPlus-Traffic";
        static WCHAR kernel[]=L"NT Kernel Logger";
        auto* name=legacy?kernel:named;
        Properties p;
        p.data.Wnode.Guid=legacy?kKernel:kSession;
        p.data.Wnode.Flags=WNODE_FLAG_TRACED_GUID;
        p.data.Wnode.ClientContext=1;
        p.data.LogFileNameOffset=0;
        p.data.LogFileMode=EVENT_TRACE_REAL_TIME_MODE | (legacy?0:kSystemLoggerMode);
        p.data.EnableFlags=EVENT_TRACE_FLAG_NETWORK_TCPIP;
        p.data.BufferSize=64;
        p.data.MaximumBuffers=64; // Request 4 MiB; Windows can raise this to its CPU minimum.
        p.data.FlushTimer=1;
        TRACEHANDLE owned=0;
        const ULONG status=StartTraceW(&owned,name,&p.data);
        if(status!=ERROR_SUCCESS)return status; // Never attach to or stop another controller.
        session=owned;
        stream.LoggerName=name;
        stream.ProcessTraceMode=PROCESS_TRACE_MODE_REAL_TIME | PROCESS_TRACE_MODE_EVENT_RECORD;
        stream.Context=this;
        stream.EventRecordCallback=&Session::onEvent;
        consumer=OpenTraceW(&stream);
        if(consumer==INVALID_PROCESSTRACE_HANDLE)return GetLastError();
        try {
            worker=std::thread([this]{
                SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_BELOW_NORMAL);
                TRACEHANDLE handle=consumer;
                ProcessTrace(&handle,1,nullptr,nullptr);
                ended.store(true);
            });
        } catch(...) {return ERROR_NOT_ENOUGH_MEMORY;}
        return ERROR_SUCCESS;
    }
    bool take(Totals& out) {
        if(ended.load())return false;
        Properties p;
        if(ControlTraceW(session,nullptr,&p.data,EVENT_TRACE_CONTROL_QUERY)!=ERROR_SUCCESS)return false;
        out.incomplete=incomplete.exchange(false) || interfaces.truncated ||
            lost!=p.data.EventsLost || buffers_lost!=p.data.RealTimeBuffersLost;
        lost=p.data.EventsLost;
        buffers_lost=p.data.RealTimeBuffersLost;
        for(unsigned i=0;i<Count;++i)out.bytes[i]=bytes[i].exchange(0,std::memory_order_relaxed);
        return true;
    }
    ~Session() {
        if(consumer!=INVALID_PROCESSTRACE_HANDLE)CloseTrace(consumer);
        if(session) {
            Properties p;
            ControlTraceW(session,nullptr,&p.data,EVENT_TRACE_CONTROL_STOP);
        }
        if(worker.joinable())worker.join();
    }
};

Meter::Meter()=default;
Meter::~Meter()=default;
bool Meter::sample(bool enabled,const Adapters& physical,Totals& out) {
    if(!enabled){session_.reset();retry_at_=0;return false;}
    const auto now=GetTickCount64();
    if(now<retry_at_)return false;
    auto list=addresses(physical);
    if(session_ && session_->interfaces==list) {
        if(session_->take(out))return true;
        session_.reset();retry_at_=now+60000;
        LOG(LS_ERROR)<<"Traffic trace unavailable; retry in one minute";
        return false;
    }
    session_.reset();
    if(!list.count)return false;
    std::unique_ptr<Session> next(new(std::nothrow) Session(list));
    if(!next){retry_at_=now+60000;return false;}
    const auto status=next->start();
    if(status!=ERROR_SUCCESS){
        LOG(LS_ERROR)<<"Traffic trace not started: "<<status;
        retry_at_=now+60000;
    } else session_=std::move(next);
    return false; // first interval, or adapter/prefix changed: no complete baseline
}
}
#endif
