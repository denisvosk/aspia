// Aspia+ / SessionScope. SPDX-License-Identifier: GPL-3.0-or-later
#include "host/remote_activity_win.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <tlhelp32.h>
#include <wtsapi32.h>
#include <iphlpapi.h>
#include "host/traffic_identity_win.h"
#include <map>
#include <set>
#include <vector>
#include <cstring>
namespace host::activity {
namespace {
using Owners=std::map<DWORD,unsigned>;
bool processes(Owners& out,Counts& counts) {
    HANDLE snap=CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0);
    if(snap==INVALID_HANDLE_VALUE)return false;
    struct Close {HANDLE h;~Close(){CloseHandle(h);}} guard{snap};
    PROCESSENTRY32W e{};e.dwSize=sizeof(e);
    if(!Process32FirstW(snap,&e))return false;
    do{
        unsigned id=traffic::toolName(e.szExeFile);
        if(!_wcsicmp(e.szExeFile,L"tvnserver.exe"))id=TightVnc;
        if(!_wcsicmp(e.szExeFile,L"rutserv.exe")||!_wcsicmp(e.szExeFile,L"rfusclient.exe"))id=RemoteUtilities;
        if(id&&id<Size){out[e.th32ProcessID]=id;++counts[id].processes;}
    }while(Process32NextW(snap,&e));
    return GetLastError()==ERROR_NO_MORE_FILES;
}
bool local(const MIB_TCPROW_OWNER_PID& r){return (r.dwRemoteAddr&255)==127;}
bool local(const MIB_TCP6ROW_OWNER_PID& r){
    const BYTE loop[16]={0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,1};
    return !std::memcmp(r.ucRemoteAddr,loop,16);
}
template<class Table,bool tcp> bool scan(ULONG family,const Owners& owners,Counts& counts) {
    DWORD bytes=0;std::vector<unsigned char> data;
    for(int attempt=0;attempt<4;++attempt){
        auto status=tcp?GetExtendedTcpTable(data.empty()?nullptr:data.data(),&bytes,FALSE,family,TCP_TABLE_OWNER_PID_ALL,0):
                        GetExtendedUdpTable(data.empty()?nullptr:data.data(),&bytes,FALSE,family,UDP_TABLE_OWNER_PID,0);
        if(status==ERROR_INSUFFICIENT_BUFFER&&bytes&&bytes<=8u*1024u*1024u){data.resize(bytes);continue;}
        if(status==ERROR_NOT_SUPPORTED&&family==AF_INET6)return true;
        if(status!=NO_ERROR||data.size()<sizeof(DWORD))return false;
        const auto* table=reinterpret_cast<const Table*>(data.data());
        if(table->dwNumEntries>(data.size()-sizeof(DWORD))/sizeof(table->table[0]))return false;
        std::set<std::pair<DWORD,DWORD>> listeners;
        if constexpr(tcp){
            for(DWORD j=0;j<table->dwNumEntries;++j){
                const auto& r=table->table[j];
                if(r.dwState==MIB_TCP_STATE_LISTEN&&owners.count(r.dwOwningPid))
                    listeners.emplace(r.dwOwningPid,r.dwLocalPort);
            }
        }
        for(DWORD j=0;j<table->dwNumEntries;++j){
            const auto& r=table->table[j];
            const auto it=owners.find(r.dwOwningPid);if(it==owners.end())continue;
            auto& c=counts[it->second];
            if constexpr(tcp){
                if(r.dwState!=MIB_TCP_STATE_ESTAB||local(r))continue;
                ++c.tcp;
                if(listeners.count({r.dwOwningPid,r.dwLocalPort}))++c.inbound;
            }else ++c.udp;
        }
        return true;
    }
    return false;
}
struct UiCounts {
    Owners owners;
    std::uint64_t mask=knownWindows;
    static BOOL CALLBACK add(HWND hwnd,LPARAM param){
        auto& self=*reinterpret_cast<UiCounts*>(param);
        if(!IsWindowVisible(hwnd))return TRUE;
        DWORD pid=0;GetWindowThreadProcessId(hwnd,&pid);
        const auto it=self.owners.find(pid);if(it==self.owners.end())return TRUE;
        const auto step=std::uint64_t{1}<<(it->second*4);
        if((self.mask&15*step)!=15*step)self.mask+=step;
        return TRUE;
    }
};
}
std::uint64_t visibleWindows(){
    UiCounts ui;Counts unused{};
    if(!processes(ui.owners,unused))return 0;
    if(!ui.owners.empty()&&!EnumWindows(UiCounts::add,reinterpret_cast<LPARAM>(&ui)))return 0;
    return ui.mask;
}
Result observe(){
    Result result;Owners owners;
    auto& c=result.counts;
    result.network=processes(owners,c)&&(owners.empty()||
        (scan<MIB_TCPTABLE_OWNER_PID,true>(AF_INET,owners,c)&&
         scan<MIB_TCP6TABLE_OWNER_PID,true>(AF_INET6,owners,c)&&
         scan<MIB_UDPTABLE_OWNER_PID,false>(AF_INET,owners,c)&&
         scan<MIB_UDP6TABLE_OWNER_PID,false>(AF_INET6,owners,c)));
    PWTS_SESSION_INFOW sessions=nullptr;DWORD count=0;
    if(WTSEnumerateSessionsW(WTS_CURRENT_SERVER_HANDLE,0,1,&sessions,&count)){
        result.wts=true;
        for(DWORD j=0;j<count;++j){
            if(!sessions[j].SessionId||sessions[j].State!=WTSActive)continue;
            LPWSTR data=nullptr;DWORD size=0;
            if(!WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE,sessions[j].SessionId,
                     WTSClientProtocolType,&data,&size)||!data||size<sizeof(USHORT))result.wts=false;
            else if(*reinterpret_cast<USHORT*>(data)==2)++c[Rdp].processes;
            if(data)WTSFreeMemory(data);
        }
        WTSFreeMemory(sessions);
    }
    return result;
}
}
