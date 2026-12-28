// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#include "build/build_config.h"
#if defined(OS_WIN)
// The Windows SDK declares MIB_TCP6TABLE_OWNER_PID only when ws2ipdef.h
// (via ws2tcpip.h) precedes the first inclusion of IP Helper's TCP tables.
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include "host/support_guard.h"
#include "base/logging.h"
#include "base/win/session_info.h"
#include <tlhelp32.h>
#include <shlobj.h>
#include <wtsapi32.h>
#include <initguid.h>
#include <fwpmu.h>
#include <QByteArray>
#include <QUuid>
#include <QOperatingSystemVersion>
#include <algorithm>
#include <vector>
#include <set>

namespace host::support {
namespace {
constexpr wchar_t keyName[] = L"SOFTWARE\\AspiaPlus\\RemoteSupport";
struct Handle {
    HANDLE value;
    ~Handle() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
};
}
State settings()
{
    State state;
    BYTE data[18]{};
    DWORD size = sizeof(data);
    HKEY key = nullptr;
    auto error = RegOpenKeyExW(HKEY_LOCAL_MACHINE,keyName,0,KEY_QUERY_VALUE|KEY_WOW64_64KEY,&key);
    if (!error) {
        error = RegGetValueW(key,nullptr,L"Policy",RRF_RT_REG_BINARY,nullptr,data,&size);
        RegCloseKey(key);
    }
    if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
        state.set_revision(std::string(16, 0)); // local initialization only
    } else if (error != ERROR_SUCCESS || size != sizeof(data) || (data[0] & ~all) || (data[1] & ~15U) ||
               ((data[1] & 4) && !(data[0] & all))) {
        state.set_settings_error(true);
    } else {
        state.set_revision(data + 2, 16);
        state.set_enabled(data[1] & 1);
        state.set_manageable(data[1] & 2);
        state.set_filter_enabled(data[1] & 4);
        state.set_flow_enabled(data[1] & 8);
        state.set_block_mask(data[0] & all);
    }
    return state;
}

bool save(const Change& change, bool local, bool allow_console, bool flow)
{
    Handle mutex{CreateMutexW(nullptr, FALSE, L"Global\\AspiaPlus.SupportPolicy.v1")};
    if (!mutex.value) return false;
    const auto wait = WaitForSingleObject(mutex.value, 0);
    if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED) return false;
    struct Unlock { HANDLE mutex; ~Unlock(){ ReleaseMutex(mutex); } } unlock{mutex.value};
    const auto old = settings();
    if (!validChange(old,change,local)) return false;
    const bool managed = local ? allow_console : old.manageable();
    QByteArray data(1,char(change.block_mask()));
    data.append(char((change.enabled()?1:0) | (managed?2:0) | (change.filter_enabled()?4:0) |
                     ((local?flow:old.flow_enabled())?8:0)));
    data.append(QUuid::createUuid().toRfc4122());
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE,keyName,0,nullptr,0,
                        KEY_SET_VALUE | KEY_WOW64_64KEY,nullptr,&key,nullptr)) return false;
    auto error = RegSetValueExW(key,L"Policy",0,REG_BINARY,
                                reinterpret_cast<const BYTE*>(data.constData()),DWORD(data.size()));
    RegCloseKey(key);
    if (!error) LOG(LS_INFO) << "Support policy saved: local=" << local << ", flags=" << int(data[0]);
    return error == ERROR_SUCCESS;
}

namespace {
std::wstring folder(REFKNOWNFOLDERID id)
{
    PWSTR path = nullptr;
    std::wstring out;
    if (SUCCEEDED(SHGetKnownFolderPath(id,0,nullptr,&path)) && path &&
        path[0] && path[1]==L':' && path[2]==L'\\') out = path;
    CoTaskMemFree(path);
    return out;
}
bool regular(const std::wstring& path)
{
    if (path.size()<4 || path[1]!=L':') return false;
    for (auto pos=path.find(L'\\',3);;pos=path.find(L'\\',pos+1)) {
        auto flags = GetFileAttributesW(path.substr(0,pos).c_str());
        if (flags==INVALID_FILE_ATTRIBUTES || (flags & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
        if (pos==std::wstring::npos) return !(flags & FILE_ATTRIBUTE_DIRECTORY);
    }
}
const std::set<std::wstring>& programRoots()
{
    static const std::set<std::wstring> roots{folder(FOLDERID_ProgramFiles),
        folder(FOLDERID_ProgramFilesX86),folder(FOLDERID_ProgramFilesX64)};
    return roots;
}

// Pilot child. The administrator installs the helper alongside Host under
// Program Files. One inherited pipe, no network listener, no general IPC.
struct FlowWorker {
    Handle job{}, process{}, input{};
    bool ready=false;
    DWORD lastError=0;
    ULONGLONG heartbeat=0, retry=0;
    void stop() {
        for(auto* h:{&job,&process,&input}) if(h->value) {
            CloseHandle(h->value);h->value=nullptr;
        }
        ready=false;retry=0;lastError=0;
    }
    DWORD start() {
        if(QOperatingSystemVersion::current()<QOperatingSystemVersion::Windows10)
            return ERROR_OLD_WIN_VERSION;
        wchar_t buf[MAX_PATH]{};
        DWORD n=GetModuleFileNameW(nullptr,buf,MAX_PATH);
        if(!n || n>=MAX_PATH)return ERROR_BAD_PATHNAME;
        std::wstring dir(buf,n);
        dir.resize(dir.find_last_of(L'\\')+1);
        bool trusted=false;
        for(auto& root:programRoots()) if(!root.empty() && dir.size()>root.size() &&
           dir[root.size()]==L'\\' && !_wcsnicmp(dir.c_str(),root.c_str(),root.size()))trusted=true;
        if(!trusted)return ERROR_ACCESS_DENIED;
        dir+=L"network\\";
        const auto exe=dir+L"aspia-network.exe";
        BOOL wow=FALSE;
        if(!IsWow64Process(GetCurrentProcess(),&wow))return GetLastError();
        if(!regular(exe) || !regular(dir+L"WinDivert.dll") ||
           !regular(dir+((sizeof(void*)==8 || wow)?L"WinDivert64.sys":L"WinDivert32.sys")))
            return ERROR_FILE_NOT_FOUND;

        job.value=CreateJobObjectW(nullptr,nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION lim{};
        lim.BasicLimitInformation.LimitFlags=JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if(!job.value || !SetInformationJobObject(job.value,JobObjectExtendedLimitInformation,&lim,sizeof(lim)))
            return GetLastError();
        Handle writer{};
        SECURITY_ATTRIBUTES attr{sizeof(SECURITY_ATTRIBUTES),nullptr,TRUE};
        if(!CreatePipe(&input.value,&writer.value,&attr,65536) ||
           !SetHandleInformation(input.value,HANDLE_FLAG_INHERIT,0))return GetLastError();
        STARTUPINFOEXW si{};si.StartupInfo.cb=sizeof(si);
        SIZE_T size=0;
        InitializeProcThreadAttributeList(nullptr,1,0,&size);
        if(!size)return ERROR_NOT_SUPPORTED;
        std::vector<BYTE> storage(size);
        si.lpAttributeList=reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
        if(!InitializeProcThreadAttributeList(si.lpAttributeList,1,0,&size))return GetLastError();
        struct List { LPPROC_THREAD_ATTRIBUTE_LIST p; ~List(){DeleteProcThreadAttributeList(p);} } list{si.lpAttributeList};
        if(!UpdateProcThreadAttribute(list.p,0,PROC_THREAD_ATTRIBUTE_HANDLE_LIST,&writer.value,
                                      sizeof(HANDLE),nullptr,nullptr))return GetLastError();
        std::wstring command=L"\""+exe+L"\" --flow "+std::to_wstring(reinterpret_cast<uintptr_t>(writer.value));
        PROCESS_INFORMATION pi{};
        if(!CreateProcessW(exe.c_str(),command.data(),nullptr,nullptr,TRUE,
            EXTENDED_STARTUPINFO_PRESENT|CREATE_SUSPENDED|CREATE_NO_WINDOW,
            nullptr,dir.c_str(),&si.StartupInfo,&pi))return GetLastError();
        Handle thread{pi.hThread};
        process.value=pi.hProcess;
        if(!AssignProcessToJobObject(job.value,pi.hProcess) || ResumeThread(pi.hThread)==DWORD(-1)) {
            DWORD error=GetLastError();TerminateProcess(pi.hProcess,1);return error;
        }
        heartbeat=GetTickCount64();
        return ERROR_SUCCESS;
    }
    DWORD read(const Guard::Sink& sink) {
        using namespace support_flow;
        for(int i=0;i<128;++i) {
            DWORD bytes=0;
            if(!PeekNamedPipe(input.value,nullptr,0,nullptr,&bytes,nullptr))return GetLastError();
            if(bytes<sizeof(Wire)) {
                if(WaitForSingleObject(process.value,0)!=WAIT_TIMEOUT)return ERROR_BROKEN_PIPE;
                return GetTickCount64()-heartbeat>15000?ERROR_TIMEOUT:0;
            }
            Wire w;
            if(!ReadFile(input.value,&w,sizeof(w),&bytes,nullptr) || bytes!=sizeof(w))return ERROR_READ_FAULT;
            if(w.type==Failure)return w.error?w.error:ERROR_INVALID_DATA;
            if(w.type==Ready){ready=true;heartbeat=GetTickCount64();continue;}
            if(w.type==Gap)return ERROR_MORE_DATA;
            if(!ready || !valid(w,QDateTime::currentMSecsSinceEpoch()))return ERROR_INVALID_DATA;
            Event e;
            e.set_kind(w.type==Open?Event::SUPPORT_TCP_SEEN:Event::SUPPORT_TCP_GONE);
            e.set_session_id(w.session);
            auto* s=e.mutable_support();
            s->set_product(productForBit(w.product));s->set_pid(w.pid);
            s->set_local_port(w.local);s->set_port(w.remote);
            s->set_flow_id(w.id);s->set_flow_utc_ms(w.utc_ms);s->set_udp(w.protocol==17);
            sink(e);
        }
        return ERROR_MORE_DATA; // bounded per poll, never stall the journal
    }
    void poll(State& state,const Guard::Sink& sink) {
        if(!state.enabled() || !state.flow_enabled()){stop();return;}
        if(GetTickCount64()>=retry) {
            auto error=process.value?read(sink):start();
            if(error) {
                if(ready){Event e;e.set_kind(Event::SUPPORT_GAP);sink(e);}
                stop();lastError=error;retry=GetTickCount64()+60000;
            }
        }
        state.set_flow_ready(ready);
        state.set_flow_error(lastError);
    }
};

// Dynamic WFP session. Only exact installed application IDs, never a global
// port, endpoint, user-supplied path, service group, or default firewall rule.
struct Filters {
    HANDLE engine = nullptr;
    unsigned applied = 0;
    std::set<std::wstring> active;
    std::vector<UINT64> ids;
    ~Filters() { close(); }
    void close() {
        if (engine) FwpmEngineClose0(engine);
        engine = nullptr; applied = 0; active.clear(); ids.clear();
    }
    DWORD install(const std::wstring& path)
    {
        FWP_BYTE_BLOB* id = nullptr;
        auto error = FwpmGetAppIdFromFileName0(path.c_str(), &id);
        if (error) return error;
        FWPM_FILTER_CONDITION0 match{};
        match.fieldKey = FWPM_CONDITION_ALE_APP_ID;
        match.matchType = FWP_MATCH_EQUAL;
        match.conditionValue.type = FWP_BYTE_BLOB_TYPE;
        match.conditionValue.byteBlob = id;
        for (const auto* layer : {&FWPM_LAYER_ALE_AUTH_CONNECT_V4,&FWPM_LAYER_ALE_AUTH_CONNECT_V6,
                                  &FWPM_LAYER_ALE_AUTH_RECV_ACCEPT_V4,&FWPM_LAYER_ALE_AUTH_RECV_ACCEPT_V6}) {
            FWPM_FILTER0 rule{};
            wchar_t name[] = L"Aspia+ remote support application restriction";
            rule.displayData.name = name;
            rule.layerKey = *layer;
            rule.subLayerKey = FWPM_SUBLAYER_UNIVERSAL;
            rule.action.type = FWP_ACTION_BLOCK;
            rule.weight.type = FWP_EMPTY;
            rule.numFilterConditions = 1;
            rule.filterCondition = &match;
            UINT64 filter = 0;
            error = FwpmFilterAdd0(engine,&rule,nullptr,&filter);
            if (error) break;
            ids.push_back(filter);
        }
        FwpmFreeMemory0(reinterpret_cast<void**>(&id));
        return error;
    }
    unsigned installed=0;
    DWORD update(unsigned wanted,bool monitor)
    {
        installed=0;
        if (!wanted && !monitor) { close(); return 0; }
        static const std::pair<unsigned,const wchar_t*> known[] = {
            {1,L"\\AnyDesk\\AnyDesk.exe"}, {2,L"\\RustDesk\\rustdesk.exe"},
            {4,L"\\TeamViewer\\TeamViewer.exe"}, {4,L"\\TeamViewer\\TeamViewer_Service.exe"},
            {8,L"\\RuDesktop\\rudesktop.exe"}, {32,L"\\RuDesk\\RuDesk.exe"},
            {16,L"\\SkbKontur\\Kontur.Dostup\\Kontur.Dostup.Abonent.exe"},
            {16,L"\\SkbKontur\\Kontur.Dostup\\kontur.dostup.session.host.exe"},
            {16,L"\\SkbKontur\\Kontur.Dostup\\kontur.dostup.gui.host.exe"}};
        unsigned found = 0;
        std::set<std::wstring> paths;
        for (auto& root : programRoots()) if (!root.empty()) {
            for (const auto& app : known) if (regular(root+app.second)) {
                installed |= app.first;
                if (!(wanted & app.first)) continue;
                found |= app.first;
                paths.insert(root+app.second);
            }
        }
        if (paths.empty()) { close(); return wanted ? ERROR_FILE_NOT_FOUND : 0; }
        if (active == paths && engine) {
            FWPM_FILTER0* filter = nullptr;
            const auto code = FwpmFilterGetById0(engine,ids.front(),&filter);
            if (!code) {
                FwpmFreeMemory0(reinterpret_cast<void**>(&filter));
                return found==wanted ? 0 : ERROR_FILE_NOT_FOUND;
            }
        }
        close();
        FWPM_SESSION0 session{};
        session.flags = FWPM_SESSION_FLAG_DYNAMIC;
        session.txnWaitTimeoutInMSec = 350;
        auto error = FwpmEngineOpen0(nullptr,RPC_C_AUTHN_WINNT,nullptr,&session,&engine);
        if (error) return error;
        error = FwpmTransactionBegin0(engine,0);
        if (!error) {
            for (auto& path : paths) if ((error=install(path))) break;
            if (error) FwpmTransactionAbort0(engine);
            else error=FwpmTransactionCommit0(engine);
        }
        if (error) { close(); return error; }
        active=std::move(paths); applied=found;
        return found==wanted ? 0 : ERROR_FILE_NOT_FOUND;
    }
};

template<class Table>
bool tcp(ULONG family, const std::map<DWORD,Obs::Product>& products, Snapshot& current)
{
    DWORD size = 0;
    std::vector<BYTE> bytes;
    for (int attempt=0;attempt<3;++attempt) {
        auto error = GetExtendedTcpTable(bytes.empty()?nullptr:bytes.data(),&size,FALSE,family,
                                         TCP_TABLE_OWNER_PID_CONNECTIONS,0);
        if (error == ERROR_INSUFFICIENT_BUFFER && size && size <= 8*1024*1024) {
            bytes.resize(size); continue;
        }
        if (error || bytes.size()<sizeof(DWORD)) return false;
        auto* table = reinterpret_cast<Table*>(bytes.data());
        for (DWORD i=0;i<table->dwNumEntries;++i) {
            auto& row=table->table[i];
            const auto pid=row.dwOwningPid;
            const auto app=products.find(pid);
            if (row.dwState!=MIB_TCP_STATE_ESTAB || app==products.end()) continue;
            DWORD session=0;
            if (!ProcessIdToSessionId(pid,&session)) continue;
            const unsigned local=ntohs(static_cast<u_short>(row.dwLocalPort));
            const unsigned port=ntohs(static_cast<u_short>(row.dwRemotePort));
            auto& o=current[{app->second,pid,session,{},local,port}];
            o.set_product(app->second);o.set_pid(pid);o.set_local_port(local);o.set_port(port);
            if (current.size()>128) return false;
        }
        return true;
    }
    return false;
}

bool collect(Snapshot& current, State& state)
{
    Handle snapshot{CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0)};
    if (snapshot.value==INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W entry{};
    entry.dwSize=sizeof(entry);
    if (!Process32FirstW(snapshot.value,&entry)) return false;
    std::map<DWORD,Obs::Product> products;
    do {
        auto app=identify(QString::fromWCharArray(entry.szExeFile));
        if (app!=Obs::OTHER) products[entry.th32ProcessID]=app;
        if (products.size()>64) return false;
    } while (Process32NextW(snapshot.value,&entry));
    if (GetLastError()!=ERROR_NO_MORE_FILES) return false;
    for(const auto& item:products) state.set_running_mask(state.running_mask() | productBit(item.second));
    if (!products.empty() &&
        (!tcp<MIB_TCPTABLE_OWNER_PID>(AF_INET,products,current) ||
         !tcp<MIB_TCP6TABLE_OWNER_PID>(AF_INET6,products,current))) return false;
    for (const auto& pair:current) state.set_tcp_mask(state.tcp_mask()|productBit(pair.second.product()));

    PWTS_SESSION_INFOW sessions=nullptr;
    DWORD count=0;
    if(!WTSEnumerateSessionsW(WTS_CURRENT_SERVER_HANDLE,0,1,&sessions,&count))return false;
    bool ok=true;
    for(DWORD j=0;j<count;++j) {
        const auto id=sessions[j].SessionId;
        if(!id || sessions[j].State!=WTSActive)continue;
        LPWSTR p=nullptr;
        DWORD size=0;
        if(!WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE,id,WTSClientProtocolType,&p,&size)) {
            ok=false;continue;
        }
        const bool rdp=size>=sizeof(USHORT)&&p&&*reinterpret_cast<USHORT*>(p)==2;
        WTSFreeMemory(p);
        if(!rdp)continue;
        base::win::SessionInfo session(id);
        if(!session.isValid() || session.userName().empty()) {ok=false;continue;}
        auto& o=current[{Obs::RDP,0,id,session.userName(),0,0}];
        o.set_product(Obs::RDP);o.set_account(session.userName());
        if (state.active_rdp_accounts_size()<32)
            state.add_active_rdp_accounts(session.userName());
        else ok=false;
    }
    WTSFreeMemory(sessions);
    return ok;
}

// Follow only fixed product logs from the point the feature is enabled.
// No replay of earlier sessions on restart; rotation/overrun are marked gaps.
struct Tail {
    Obs::Product product;
    std::wstring path;
    bool started=false;
    UINT64 file=0, offset=0;
    QByteArray partial;
    Tail(Obs::Product product, std::wstring path):product(product),path(std::move(path)){}
    bool poll(const Guard::Sink& sink, unsigned& available)
    {
        if (!regular(path)) {
            const bool lost=file!=0;
            started=true;file=offset=0;partial.clear();
            return !lost;
        }
        Handle handle{CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE|
            FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr)};
        if (handle.value==INVALID_HANDLE_VALUE) return false;
        BY_HANDLE_FILE_INFORMATION info{};
        if (!GetFileInformationByHandle(handle.value,&info) ||
            info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_DIRECTORY)) return false;
        available |= product==Obs::ANYDESK ? 1 : 4;
        const UINT64 identity=(UINT64(info.nFileIndexHigh)<<32)|info.nFileIndexLow;
        const UINT64 size=(UINT64(info.nFileSizeHigh)<<32)|info.nFileSizeLow;
        if(!started) { offset=size; file=identity; started=true; return true; }
        bool ok=true;
        if((file && file!=identity) || size<offset) {offset=0; partial.clear();ok=false;}
        file=identity;
        if (size-offset>32768) {offset=size;partial.clear();return false;}
        if (size==offset)return ok;
        LARGE_INTEGER pos{};pos.QuadPart=LONGLONG(offset);
        if (!SetFilePointerEx(handle.value,pos,nullptr,FILE_BEGIN))return false;
        QByteArray bytes(int(size-offset),0);
        DWORD read=0;
        if (!ReadFile(handle.value,bytes.data(),DWORD(bytes.size()),&read,nullptr))return false;
        offset+=read;
        partial+=bytes.left(int(read));
        auto lines=partial.split('\n');
        partial=lines.takeLast();
        if (partial.size()>1024) {partial.clear();ok=false;}
        int accepted=0;
        for(const auto& line : lines) {
            if (line.trimmed().isEmpty()) continue;
            const auto e=incoming(product,line);
            if (e.kind()==Event::UNKNOWN) {ok=false;continue;}
            if (++accepted>32) return false;
            sink(e);
        }
        return ok;
    }
};
}

struct Guard::Impl {
    State state;
    FlowWorker flow;
    Filters filters;
    std::vector<Tail> logs;
    Transitions transitions;
    bool hadGap=false;
    unsigned tick=0;
    void sample(const Sink& sink) {
        auto next=settings();
        const bool changed=next.revision()!=state.revision();
        if (changed && !state.revision().empty()) {
            Event e;e.set_kind(Event::SUPPORT_POLICY);sink(e);
        }
        if (changed || tick++%6==0) {
            next.set_filter_error(filters.update(next.filter_enabled()?next.block_mask():0,next.enabled()));
        } else next.set_filter_error(state.filter_error());
        next.set_installed_mask(filters.installed);
        next.set_applied_mask(filters.applied);
        state=next;
        flow.poll(state,sink);
        if (!next.enabled()) {logs.clear();transitions={};hadGap=false;return;}
        if (logs.empty()) {
            auto data=folder(FOLDERID_ProgramData);
            if(!data.empty())logs.emplace_back(Obs::ANYDESK,data+L"\\AnyDesk\\connection_trace.txt");
            for(const auto& root:programRoots()) if(!root.empty())
                logs.emplace_back(Obs::TEAMVIEWER,root+L"\\TeamViewer\\Connections_incoming.txt");
        }
        Snapshot current;
        bool complete=collect(current,state);
        // Preserve the live TCP status in both modes. Once FLOW is ready, only
        // new driver events are journalled for these programs, not a second poll.
        if (state.flow_ready()) {
            for(auto it=current.begin();it!=current.end();) {
                if(it->second.product()!=Obs::RDP)it=current.erase(it);
                else ++it;
            }
            transitions.discardTcp();
        }
        transitions.update(std::move(current),complete,sink);
        unsigned available=0;
        bool gap=false;
        for(auto& log:logs) if(!log.poll(sink,available))gap=true;
        state.set_log_mask(available);
        if(gap && !hadGap) {Event e;e.set_kind(Event::SUPPORT_GAP);sink(e);}
        hadGap=gap;
        state.set_incomplete(!complete||gap);
    }
};
Guard::Guard():impl_(std::make_unique<Impl>()){}
Guard::~Guard()=default;
void Guard::poll(const Sink& sink)
{
    try { impl_->sample(sink); }
    catch (...) {
        impl_->flow.stop();
        impl_->filters.close();
        impl_->state.Clear();
        impl_->state.set_settings_error(true);
    }
}
State Guard::status() const { return impl_->state; }
} // namespace host::support
#endif
