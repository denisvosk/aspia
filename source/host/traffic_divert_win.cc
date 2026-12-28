// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#include "build/build_config.h"
#if defined(OS_WIN)
#include "host/traffic_etw_win.h"
#include "host/traffic_shared.h"
#include "base/logging.h"
#include "base/win/windows_version.h"
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <psapi.h>
#include <shlobj.h>
#include <algorithm>
#include <new>
#include <string>
#include <vector>

namespace host::traffic {
namespace {
struct Handle {
    HANDLE value=nullptr;
    ~Handle(){if(value)CloseHandle(value);}
};
bool under(const std::wstring& dir,REFKNOWNFOLDERID id) {
    PWSTR root=nullptr;
    bool match=false;
    if(SUCCEEDED(SHGetKnownFolderPath(id,0,nullptr,&root)) && root && root[0]) {
        const auto n=wcslen(root);
        match=dir.size()>n && dir[n]==L'\\' && !_wcsnicmp(dir.c_str(),root,n);
    }
    CoTaskMemFree(root);
    return match;
}
DWORD regularFile(const std::wstring& path) {
    // Reject links even on parent directories.
    for(auto pos=path.find(L'\\',3);;pos=path.find(L'\\',pos+1)){
        const auto flags=GetFileAttributesW(path.substr(0,pos).c_str());
        if(flags==INVALID_FILE_ATTRIBUTES)return GetLastError();
        if(flags&FILE_ATTRIBUTE_REPARSE_POINT)return ERROR_ACCESS_DENIED;
        if(pos==std::wstring::npos)return (flags&FILE_ATTRIBUTE_DIRECTORY)?ERROR_DIRECTORY:ERROR_SUCCESS;
        if(!(flags&FILE_ATTRIBUTE_DIRECTORY))return ERROR_DIRECTORY;
    }
}
DWORD workerDirectory(std::wstring& dir) {
    wchar_t module[MAX_PATH]{},canonical[MAX_PATH]{};
    const DWORD n=GetModuleFileNameW(nullptr,module,MAX_PATH);
    if(!n || n>=MAX_PATH)return ERROR_BAD_PATHNAME;
    const DWORD len=GetFullPathNameW(module,MAX_PATH,canonical,nullptr);
    if(len<4 || len>=MAX_PATH || canonical[1]!=L':' || canonical[2]!=L'\\')return ERROR_BAD_PATHNAME;
    dir.assign(canonical,len);
    dir.resize(dir.find_last_of(L'\\')+1);
    if(GetDriveTypeW(dir.substr(0,3).c_str())!=DRIVE_FIXED ||
       !(under(dir,FOLDERID_ProgramFiles) || under(dir,FOLDERID_ProgramFilesX64) ||
         under(dir,FOLDERID_ProgramFilesX86)))return ERROR_ACCESS_DENIED;
    dir+=L"network\\";
    for(const auto* file:{L"aspia-network.exe",L"WinDivert.dll",L"WinDivert64.sys"})
        if(const auto error=regularFile(dir+file))return error;
    return ERROR_SUCCESS;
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
    Shared* shared=nullptr;
    Handle process{},job{};
    ULONGLONG started=0;
    std::uint64_t previous_cpu=0,previous_total=0;
    bool measured=false,tracking=false;
    explicit Session(const Interfaces& list):interfaces(list){}
    ~Session(){
        // Dropping the sole job handle terminates just this helper, even on
        // service failure. Its view keeps the mapping alive until it exits.
        if(shared)UnmapViewOfFile(shared);
    }
    void sampleCost(Stats& stats) {
        PROCESS_MEMORY_COUNTERS memory{};
        if(GetProcessMemoryInfo(process.value,&memory,sizeof(memory)))
            stats.buffer_kib=unsigned(memory.WorkingSetSize/1024);
        FILETIME created{},exited{},kernel{},user{},idle{},all_kernel{},all_user{};
        if(!GetProcessTimes(process.value,&created,&exited,&kernel,&user) ||
           !GetSystemTimes(&idle,&all_kernel,&all_user)){
            previous_total=0;return;
        }
        const auto cpu=ticks(kernel)+ticks(user);
        const auto total=ticks(all_kernel)+ticks(all_user);
        if(previous_total && total>previous_total && cpu>=previous_cpu){
            const double ratio=double(cpu-previous_cpu)/double(total-previous_total);
            stats.cpu_milli_percent=unsigned(std::min(1.,ratio)*100000.+.5);
            stats.cpu_known=true;
        }
        previous_cpu=cpu;
        previous_total=total;
    }
    void setTracking(bool enabled) {
        if(tracking==enabled)return;
        // A toggle starts a new accounting window. Never attribute pending
        // bytes from an earlier interval to the new configuration.
        InterlockedExchange(&shared->track_tools,0);
        InterlockedExchange(&shared->tool_state,0);
        for(auto& pair:shared->tool_bytes)
            for(auto& counter:pair)InterlockedExchange64(&counter,0);
        if(enabled)InterlockedExchange(&shared->track_tools,1);
        tracking=enabled;
    }
    DWORD start(Stats& stats,bool track_tools) {
        if(base::win::windowsVersion()<base::win::VERSION_WIN10)return ERROR_OLD_WIN_VERSION;
        std::wstring dir;
        if(const auto error=workerDirectory(dir))return error;
        const std::wstring exe=dir+L"aspia-network.exe";

        job.value=CreateJobObjectW(nullptr,nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags=JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE |
                                               JOB_OBJECT_LIMIT_ACTIVE_PROCESS;
        limits.BasicLimitInformation.ActiveProcessLimit=1;
        if(!job.value || !SetInformationJobObject(job.value,JobObjectExtendedLimitInformation,
                                                  &limits,sizeof(limits)))return GetLastError();
        Handle mapping{CreateFileMappingW(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,0,sizeof(Shared),nullptr)};
        if(!mapping.value)return GetLastError();
        void* view=MapViewOfFile(mapping.value,FILE_MAP_WRITE,0,0,sizeof(Shared));
        if(!view)return GetLastError();
        shared=new(view) Shared{};
        shared->interfaces=interfaces;
        setTracking(track_tools);

        STARTUPINFOEXW si{};
        si.StartupInfo.cb=sizeof(si);
        SIZE_T size=0;
        InitializeProcThreadAttributeList(nullptr,1,0,&size);
        if(!size)return ERROR_NOT_SUPPORTED;
        std::vector<BYTE> storage(size);
        si.lpAttributeList=reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
        if(!InitializeProcThreadAttributeList(si.lpAttributeList,1,0,&size))return GetLastError();
        struct List {
            LPPROC_THREAD_ATTRIBUTE_LIST p;
            ~List(){DeleteProcThreadAttributeList(p);}
        } list{si.lpAttributeList};
        // Pass a single unnamed section with map access only. No inherited
        // job, service handles, standard streams, sockets or command channel.
        Handle child{};
        if(!DuplicateHandle(GetCurrentProcess(),mapping.value,GetCurrentProcess(),&child.value,
                            FILE_MAP_READ|FILE_MAP_WRITE,TRUE,0))return GetLastError();
        if(!UpdateProcThreadAttribute(list.p,0,PROC_THREAD_ATTRIBUTE_HANDLE_LIST,&child.value,
                                      sizeof(child.value),nullptr,nullptr))return GetLastError();
        std::wstring command=L"\""+exe+L"\" --traffic "+std::to_wstring(reinterpret_cast<std::uintptr_t>(child.value));
        PROCESS_INFORMATION pi{};
        if(!CreateProcessW(exe.c_str(),command.data(),nullptr,nullptr,TRUE,
            EXTENDED_STARTUPINFO_PRESENT|CREATE_SUSPENDED|CREATE_NO_WINDOW|BELOW_NORMAL_PRIORITY_CLASS,
            nullptr,dir.c_str(),&si.StartupInfo,&pi))return GetLastError();
        Handle thread{pi.hThread};
        process.value=pi.hProcess;
        if(!AssignProcessToJobObject(job.value,process.value) || ResumeThread(thread.value)==DWORD(-1)){
            const DWORD error=GetLastError();
            TerminateProcess(process.value,1);
            return error;
        }
        started=GetTickCount64();
        sampleCost(stats);
        return ERROR_SUCCESS; // startup is asynchronous; no assumed healthy sample
    }
    DWORD take(Totals& out,Stats& stats,bool track_tools) {
        const bool include_tools=tracking && track_tools;
        setTracking(track_tools);
        const DWORD wait=WaitForSingleObject(process.value,0);
        if(wait==WAIT_FAILED)return GetLastError();
        if(const auto error=InterlockedCompareExchange(&shared->error,0,0))return DWORD(error);
        if(wait!=WAIT_TIMEOUT)return ERROR_BROKEN_PIPE;
        sampleCost(stats);
        if(!InterlockedCompareExchange(&shared->ready,0,0))
            return GetTickCount64()-started>15000?ERROR_TIMEOUT:ERROR_SUCCESS;
        const DWORD heartbeat=DWORD(InterlockedCompareExchange(&shared->heartbeat,0,0));
        if(GetTickCount()-heartbeat>15000)return ERROR_TIMEOUT; // wrap-safe DWORD subtraction
        stats.active=true;
        stats.events=unsigned(InterlockedExchange(&shared->events,0));
        // The helper became ready partway through its first interval.
        out.incomplete=InterlockedExchange(&shared->incomplete,0)!=0 || !measured || interfaces.truncated;
        for(unsigned i=0;i<Count;++i)
            out.bytes[i]=std::uint64_t(InterlockedExchange64(&shared->bytes[i],0));
        if(include_tools){
            out.tool_state=unsigned(InterlockedCompareExchange(&shared->tool_state,0,0));
            for(unsigned i=0;i<kTools;++i)
                for(unsigned j=0;j<2;++j)
                    out.tool_bytes[i][j]=std::uint64_t(InterlockedExchange64(&shared->tool_bytes[i][j],0));
        }
        measured=true;
        return ERROR_SUCCESS;
    }
};

Meter::Meter()=default;
Meter::~Meter()=default;
bool Meter::sample(bool enabled,const Adapters& physical,Totals& out,bool track_tools) {
    out={};
    if(!enabled){session_.reset();retry_at_=0;stats_={};return false;}
    const auto now=GetTickCount64();
    if(now<retry_at_)return false;
    stats_={};
    const auto list=addresses(physical);
    if(session_ && session_->interfaces==list){
        stats_.error=session_->take(out,stats_,track_tools);
        if(!stats_.error)return stats_.active;
        session_.reset();
    }else{
        session_.reset();
        if(!list.count){stats_.error=ERROR_NETWORK_UNREACHABLE;return false;}
        try{
            auto next=std::make_unique<Session>(list);
            stats_.error=next->start(stats_,track_tools);
            if(!stats_.error){session_=std::move(next);return false;}
        }catch(...){stats_.error=ERROR_NOT_ENOUGH_MEMORY;}
    }
    retry_at_=now+60000;
    LOG(LS_ERROR)<<"Traffic helper unavailable; retry in one minute: "<<stats_.error;
    return false;
}
} // namespace host::traffic
#endif
