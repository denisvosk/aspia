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
#include "host/traffic_tools_win.h"
#include <evntrace.h>
#include <evntcons.h>
#include <algorithm>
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
WCHAR kName[]=L"AspiaPlus-Traffic";
WCHAR kLegacyName[]=L"NT Kernel Logger";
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
// Prevent a second live controller from mistaking our session for an
// orphan. Presence of the named object is enough; no waits or lock ownership.
struct Controller {
    HANDLE handle=nullptr;
    ULONG acquire(){
        SetLastError(ERROR_SUCCESS);
        handle=CreateMutexW(nullptr,FALSE,L"Global\\AspiaPlus-Traffic-Controller");
        const auto error=GetLastError();
        if(!handle)return error;
        return error==ERROR_ALREADY_EXISTS?ERROR_ALREADY_EXISTS:ERROR_SUCCESS;
    }
    ~Controller(){if(handle)CloseHandle(handle);}
};
ULONG stop(TRACEHANDLE handle,const GUID& guid) {
    Properties p;
    p.data.Wnode.Guid=guid;
    const ULONG status=ControlTraceW(handle,nullptr,&p.data,EVENT_TRACE_CONTROL_STOP);
    if(status!=ERROR_SUCCESS && status!=ERROR_WMI_INSTANCE_NOT_FOUND)
        LOG(LS_ERROR)<<"Traffic trace stop failed: "<<status;
    return status;
}
// Only while holding our controller guard. A service crash may leave a
// system logger running. Never reclaim the shared Win7 NT Kernel Logger.
bool removeOrphan() {
    Properties p;
    if(ControlTraceW(0,kName,&p.data,EVENT_TRACE_CONTROL_QUERY)!=ERROR_SUCCESS)return false;
    const auto& data=p.data;
    if(!IsEqualGUID(data.Wnode.Guid,kSession) || !data.Wnode.HistoricalContext ||
       !(data.LogFileMode&kSystemLoggerMode) || !(data.LogFileMode&EVENT_TRACE_REAL_TIME_MODE) ||
       data.EnableFlags!=EVENT_TRACE_FLAG_NETWORK_TCPIP)return false;
    return stop(data.Wnode.HistoricalContext,kSession)==ERROR_SUCCESS;
}
std::uint64_t ticks(const FILETIME& time) {
    return (std::uint64_t(time.dwHighDateTime)<<32)|time.dwLowDateTime;
}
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
    // A reordering alone must not restart tracing or cost a sample.
    std::sort(list.entries.begin(),list.entries.begin()+list.count,
        [](const Interface& a,const Interface& b) {
            if(a.length!=b.length)return a.length<b.length;
            const int cmp=std::memcmp(a.ip,b.ip,a.length);
            return cmp?cmp<0:a.prefix<b.prefix;
        });
    return list;
}
}

struct Meter::Session {
    const Interfaces interfaces;
    const bool legacy=base::win::windowsVersion()<base::win::VERSION_WIN8;
    const GUID guid=legacy?kKernel:kSession;
    Controller controller;
    TRACEHANDLE session=0,consumer=INVALID_PROCESSTRACE_HANDLE;
    EVENT_TRACE_LOGFILEW stream{};
    std::thread worker;
    std::atomic<ULONG> ended{0};
    std::atomic<bool> incomplete{false};
    std::atomic<unsigned> events{0};
    std::uint64_t previous_cpu=0, previous_total=0;
    std::atomic<std::uint64_t> bytes[Count]{};
    ULONG lost=0,buffers_lost=0;
    // The trace consumer is single threaded. Disabling or polling exchanges a
    // fixed snapshot; never enumerate processes or allocate in the callback.
    SRWLOCK tools_lock=SRWLOCK_INIT;
    std::atomic<bool> any_tools{false};
    ToolProcesses tools;
    std::uint64_t tool_bytes[kTools][2]{};

    void updateTools(bool enabled,Totals& out) {
        ToolProcesses next;
        if(enabled)next.refresh();
        AcquireSRWLockExclusive(&tools_lock);
        const bool measured=enabled && (tools.state&kToolScan)!=0;
        if(enabled){
            out.tool_state=next.state;
            if(!measured || (tools.state&kToolPartial) || next.count!=tools.count)
                out.tool_state|=kToolPartial;
            for(unsigned i=0;i<next.count;++i)
                if(tools.find(next.entries[i].pid)!=next.entries[i].index)out.tool_state|=kToolPartial;
        }
        if(measured)std::memcpy(out.tool_bytes,tool_bytes,sizeof(tool_bytes));
        std::memset(tool_bytes,0,sizeof(tool_bytes));
        tools=next;
        any_tools.store(next.count!=0,std::memory_order_relaxed);
        ReleaseSRWLockExclusive(&tools_lock);
    }

    explicit Session(const Interfaces& list):interfaces(list) {}
    static void WINAPI onEvent(EVENT_RECORD* record) noexcept {
        const auto& header=record->EventHeader;
        if(!IsEqualGUID(header.ProviderId,kTcp) && !IsEqualGUID(header.ProviderId,kUdp))return;
        auto& self=*static_cast<Session*>(record->UserContext);
        self.events.fetch_add(1,std::memory_order_relaxed);
        Classified delta;
        const auto opcode=header.EventDescriptor.Opcode;
        const bool counted=observe(delta,self.interfaces,header.EventDescriptor.Version,opcode,
                                   record->UserData,record->UserDataLength);
        if(counted && self.any_tools.load(std::memory_order_relaxed)){
            // TCP/UDP v2 transfer events contain the originating PID in the payload.
            DWORD pid{};
            std::memcpy(&pid,record->UserData,sizeof(pid));
            AcquireSRWLockExclusive(&self.tools_lock);
            const auto tool=self.tools.find(pid);
            if(tool<kTools){
                const unsigned send=(opcode==10 || opcode==26)?1u:0u;
                self.tool_bytes[tool][send]+=delta.bytes[Lan]+delta.bytes[Wan]+delta.bytes[OtherPrivate];
            }
            ReleaseSRWLockExclusive(&self.tools_lock);
        }
        if(delta.incomplete)self.incomplete.store(true,std::memory_order_relaxed);
        for(unsigned i=0;i<Count;++i)
            if(delta.bytes[i])self.bytes[i].fetch_add(delta.bytes[i],std::memory_order_relaxed);
    }
    void sampleCpu(Stats& stats) {
        FILETIME created{},exited{},kernel{},user{},idle{},all_kernel{},all_user{};
        if(!GetThreadTimes(worker.native_handle(),&created,&exited,&kernel,&user) ||
           !GetSystemTimes(&idle,&all_kernel,&all_user)){
            previous_total=0;return;
        }
        const auto cpu=ticks(kernel)+ticks(user);
        // GetSystemTimes kernel time includes idle across the processors.
        const auto total=ticks(all_kernel)+ticks(all_user);
        if(previous_total && total>previous_total && cpu>=previous_cpu){
            const double ratio=double(cpu-previous_cpu)/double(total-previous_total);
            stats.cpu_milli_percent=unsigned(std::min(1.,ratio)*100000.+.5);
            stats.cpu_known=true;
        }
        previous_cpu=cpu;
        previous_total=total;
    }
    ULONG start(Stats& stats) {
        if(!legacy){
            const auto lock=controller.acquire();
            if(lock!=ERROR_SUCCESS)return lock;
        }
        auto* name=legacy?kLegacyName:kName;
        Properties p;
        p.data.Wnode.Guid=guid;
        p.data.Wnode.Flags=WNODE_FLAG_TRACED_GUID;
        p.data.Wnode.ClientContext=1;
        p.data.LogFileNameOffset=0;
        p.data.LogFileMode=EVENT_TRACE_REAL_TIME_MODE | (legacy?0:kSystemLoggerMode);
        p.data.EnableFlags=EVENT_TRACE_FLAG_NETWORK_TCPIP;
        p.data.BufferSize=64;
        p.data.MaximumBuffers=64; // Request 4 MiB; Windows can raise this to its CPU minimum.
        p.data.FlushTimer=1;
        TRACEHANDLE owned=0;
        const auto initial=p;
        ULONG status=StartTraceW(&owned,name,&p.data);
        if(!legacy && status==ERROR_ALREADY_EXISTS && removeOrphan()){
            p=initial;
            status=StartTraceW(&owned,name,&p.data);
        }
        if(status!=ERROR_SUCCESS)return status; // Never attach to or stop another controller.
        session=owned;
        stream.LoggerName=name;
        stream.ProcessTraceMode=PROCESS_TRACE_MODE_REAL_TIME | PROCESS_TRACE_MODE_EVENT_RECORD;
        stream.Context=this;
        stream.EventRecordCallback=&Session::onEvent;
        consumer=OpenTraceW(&stream);
        if(consumer==INVALID_PROCESSTRACE_HANDLE){
            const auto error=GetLastError();
            return error?error:ERROR_INVALID_HANDLE;
        }
        try {
            worker=std::thread([this]{
                SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_BELOW_NORMAL);
                TRACEHANDLE handle=consumer;
                const auto result=ProcessTrace(&handle,1,nullptr,nullptr);
                ended.store(result==ERROR_SUCCESS?ERROR_OPERATION_ABORTED:result);
            });
        } catch(...) {return ERROR_NOT_ENOUGH_MEMORY;}
        sampleCpu(stats);
        stats.active=true;
        stats.buffer_kib=p.data.NumberOfBuffers*p.data.BufferSize;
        return ERROR_SUCCESS;
    }
    ULONG take(Totals& out,Stats& stats) {
        if(const auto result=ended.load())return result;
        Properties p;
        p.data.Wnode.Guid=guid;
        const auto status=ControlTraceW(session,nullptr,&p.data,EVENT_TRACE_CONTROL_QUERY);
        if(status!=ERROR_SUCCESS)return status;
        if(!(p.data.EnableFlags&EVENT_TRACE_FLAG_NETWORK_TCPIP))return ERROR_NOT_READY;
        sampleCpu(stats);
        stats.active=true;
        stats.buffer_kib=p.data.NumberOfBuffers*p.data.BufferSize;
        stats.lost=p.data.EventsLost-lost;
        stats.buffers_lost=p.data.RealTimeBuffersLost-buffers_lost;
        stats.events=events.exchange(0,std::memory_order_relaxed);
        out.incomplete=incomplete.exchange(false) || interfaces.truncated ||
            stats.lost || stats.buffers_lost;
        lost=p.data.EventsLost;
        buffers_lost=p.data.RealTimeBuffersLost;
        for(unsigned i=0;i<Count;++i)out.bytes[i]=bytes[i].exchange(0,std::memory_order_relaxed);
        return ERROR_SUCCESS;
    }
    ~Session() {
        if(consumer!=INVALID_PROCESSTRACE_HANDLE)CloseTrace(consumer);
        if(session)stop(session,guid);
        if(worker.joinable())worker.join();
    }
};

Meter::Meter()=default;
Meter::~Meter()=default;
bool Meter::sample(bool enabled,const Adapters& physical,Totals& out,bool track_tools) {
    const bool first=std::exchange(first_sample_,false);
    out={};
    if(!enabled){
        stats_={};session_.reset();retry_at_=0;
        if(first && base::win::windowsVersion()>=base::win::VERSION_WIN8){
            Controller guard;
            if(guard.acquire()==ERROR_SUCCESS)removeOrphan();
        }
        return false;
    }
    const auto now=GetTickCount64();
    if(now<retry_at_)return false;
    stats_={};
    auto list=addresses(physical);
    if(session_ && session_->interfaces==list) {
        stats_.error=session_->take(out,stats_);
        if(stats_.error==ERROR_SUCCESS){
            session_->updateTools(track_tools,out);
            return true;
        }
        session_.reset();retry_at_=now+60000;
        LOG(LS_ERROR)<<"Traffic trace unavailable; retry in one minute: "<<stats_.error;
        return false;
    }
    session_.reset();
    if(!list.count){stats_.error=ERROR_NETWORK_UNREACHABLE;return false;}
    std::unique_ptr<Session> next(new(std::nothrow) Session(list));
    if(!next){stats_.error=ERROR_NOT_ENOUGH_MEMORY;retry_at_=now+60000;return false;}
    if(track_tools)next->updateTools(true,out);
    const auto status=next->start(stats_);
    stats_.error=status;
    if(status!=ERROR_SUCCESS){
        LOG(LS_ERROR)<<"Traffic trace not started: "<<status;
        retry_at_=now+60000;
    } else session_=std::move(next);
    return false; // first interval, or adapter/prefix changed: no complete baseline
}
}
#endif
