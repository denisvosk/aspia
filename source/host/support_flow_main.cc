// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
// Optional standalone pilot. No listener or configuration channel.
#include "common/support_flow.h"
#include <windows.h>
#include <map>
#include <array>
#include <string>
#include <cstdlib>
#include <windivert.h>

namespace {
using namespace support_flow;
HANDLE output;
bool sendRecord(const Wire& w) {
    DWORD n=0;
    return WriteFile(output,&w,sizeof(w),&n,nullptr) && n==sizeof(w);
}
int failed(DWORD code) {
    Wire error{Failure}; error.error=code?code:ERROR_INVALID_DATA;
    sendRecord(error); return 1;
}
uint64_t clockMs() {
    FILETIME t;GetSystemTimeAsFileTime(&t);
    return ((uint64_t(t.dwHighDateTime)<<32)|t.dwLowDateTime)/10000-11644473600000ULL;
}
uint32_t product(DWORD pid) {
    HANDLE p=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,pid);
    if(!p)return 0;
    wchar_t path[1024];DWORD size=1024;
    const bool ok=QueryFullProcessImageNameW(p,0,path,&size)!=FALSE;
    CloseHandle(p);
    if(!ok)return 0;
    std::wstring_view base(path,size);
    base.remove_prefix(base.find_last_of(L'\\')+1);
    std::wstring name(base);
    for(auto& c:name)if(c>=L'A' && c<=L'Z')c+=L'a'-L'A';
    return support_flow::identify(name);
}
}
int main(int argc,char** argv)
{
    using namespace support_flow;
    if(argc!=3 || std::string_view(argv[1])!="--flow")return 2;
    output=reinterpret_cast<HANDLE>(uintptr_t(std::strtoull(argv[2],nullptr,10)));
    BOOL job=FALSE;
    if(GetFileType(output)!=FILE_TYPE_PIPE || !IsProcessInJob(GetCurrentProcess(),nullptr,&job) || !job)return 2;
    HANDLE h=WinDivertOpen("!loopback and (protocol == 6 or protocol == 17)",
        WINDIVERT_LAYER_FLOW,0,WINDIVERT_FLAG_SNIFF|WINDIVERT_FLAG_RECV_ONLY);
    if(h==INVALID_HANDLE_VALUE)return failed(GetLastError());
    struct CloseDriver { HANDLE h; ~CloseDriver(){WinDivertClose(h);} } closeDriver{h};
    UINT64 major=0,minor=0;
    if(!WinDivertGetParam(h,WINDIVERT_PARAM_VERSION_MAJOR,&major) ||
       !WinDivertGetParam(h,WINDIVERT_PARAM_VERSION_MINOR,&minor) ||
       major!=2 || minor!=2)return failed(ERROR_REVISION_MISMATCH);
    HANDLE pending=CreateEventW(nullptr,TRUE,FALSE,nullptr);
    if(!pending)return failed(GetLastError());
    using Key=std::array<uint64_t,13>;
    std::map<Key,Wire> live;
    uint64_t id=0, heartbeat=GetTickCount64();
    if(!sendRecord({Ready}))return 1;
    for(;;) {
        WINDIVERT_ADDRESS a{};
        OVERLAPPED op{};op.hEvent=pending;
        ResetEvent(pending);
        UINT len=sizeof(a);
        if(!WinDivertRecvEx(h,nullptr,0,nullptr,0,&a,&len,&op)) {
            const DWORD err=GetLastError();
            if(err!=ERROR_IO_PENDING)return failed(err);
            while(WaitForSingleObject(pending,3000)==WAIT_TIMEOUT) {
                if(!sendRecord({Ready}))ExitProcess(1);
                heartbeat=GetTickCount64();
            }
            DWORD received=0;
            if(!GetOverlappedResult(h,&op,&received,TRUE))return failed(GetLastError());
        }
        const auto now=GetTickCount64();
        if(now-heartbeat>=3000) {
            if(!sendRecord({Ready}))return 1;
            heartbeat=now;
        }
        if(a.Layer!=WINDIVERT_LAYER_FLOW || a.Loopback)continue;
        const auto& f=a.Flow;
        if(!f.LocalPort || !f.RemotePort || (f.Protocol!=6 && f.Protocol!=17))continue;
        // Endpoint IDs may be shared by multiple simultaneous UDP destinations.
        // Match using endpoint + addresses in memory only, never on the wire.
        Key key{f.EndpointId,f.ProcessId,f.LocalPort,f.RemotePort,f.Protocol,
                f.LocalAddr[0],f.LocalAddr[1],f.LocalAddr[2],f.LocalAddr[3],
                f.RemoteAddr[0],f.RemoteAddr[1],f.RemoteAddr[2],f.RemoteAddr[3]};
        if(a.Event==WINDIVERT_EVENT_FLOW_ESTABLISHED) {
            uint32_t bit=product(f.ProcessId);
            if(!bit)continue;
            if(live.size()>=256 || live.count(key)) {
                if(!sendRecord({Gap}))return 1;
                live.clear();
            }
            DWORD session=0;ProcessIdToSessionId(f.ProcessId,&session);
            Wire w{Open,bit,f.ProcessId,session,f.LocalPort,f.RemotePort,f.Protocol,0,++id,clockMs()};
            live.emplace(key,w);
            if(!sendRecord(w))return 1;
        } else if(a.Event==WINDIVERT_EVENT_FLOW_DELETED) {
            const auto it=live.find(key);
            if(it==live.end())continue;
            Wire w=it->second;live.erase(it);
            w.type=Close;w.utc_ms=clockMs();
            if(!sendRecord(w))return 1;
        }
    }
}
