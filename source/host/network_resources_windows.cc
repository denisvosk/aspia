// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
// Local Windows metadata only. Runs in a disposable 30-second helper.
#include "build/build_config.h"
#if defined(OS_WIN)
#include "proto/system_info.pb.h"
#include "base/strings/unicode.h"
#include "common/network_resources_policy.h"
#include <Windows.h>
#include <lm.h>
#include <shellapi.h>
#include <wbemidl.h>
#include <wrl/client.h>
#include "base/win/scoped_com_initializer.h"
#include <wtsapi32.h>
#include <wincred.h>
#include <algorithm>
#include <chrono>
#include <cwctype>
#include <map>
#include <memory>
#include <atomic>
#include <mutex>
#include <thread>
#include <set>
#include <string>
#include <vector>

namespace host {
namespace {
using namespace proto::system_info;
constexpr size_t kMaxFiles=4096, kMaxClients=128, kMaxAccounts=512;
constexpr size_t kMaxText=2048;
struct NetBuffer {LPBYTE p=nullptr; ~NetBuffer(){if(p)NetApiBufferFree(p);}};
struct Handle {HANDLE p=nullptr;~Handle(){if(p&&p!=INVALID_HANDLE_VALUE)CloseHandle(p);}};
struct Impersonation {bool active=false;~Impersonation(){if(active&&!RevertToSelf())ExitProcess(ERROR_ACCESS_DENIED);}};
std::string utf8(const wchar_t* p) {
    if(!p)return {};
    const size_t size=wcsnlen(p,kMaxText+1);
    if(size>kMaxText)return {};
    auto text=base::utf8FromUtf16(std::u16string_view(reinterpret_cast<const char16_t*>(p),size));
    return text.size()<=kMaxText?text:std::string();
}
std::wstring wide(const std::string& text) {
    const auto value=base::utf16FromUtf8(text);
    return std::wstring(reinterpret_cast<const wchar_t*>(value.data()),value.size());
}
std::wstring clientName(std::wstring value) {
    while(!value.empty()&&value.front()==L'\\')value.erase(value.begin());
    std::transform(value.begin(),value.end(),value.begin(),towlower);
    return value;
}
void markPartial(NetworkResourcesReport* report,const char* note) {
    report->set_status(NetworkResourcesReport::PARTIAL); report->add_notes(note);
}
// A disposable helper inspects local file handles. No SMB server enumeration,
// no file content reads and no closing handles owned by applications.
struct NativeHandleEntry {
    PVOID object; ULONG_PTR pid, handle; ULONG access;
    USHORT trace, type; ULONG attributes, reserved;
};
struct NativeHandles { ULONG_PTR count, reserved; NativeHandleEntry entries[1]; };
struct NativeString { USHORT length, maximum; PWSTR buffer; };
using QuerySystem = LONG (NTAPI*)(ULONG, PVOID, ULONG, PULONG);
using QueryObject = LONG (NTAPI*)(HANDLE, ULONG, PVOID, ULONG, PULONG);
struct FileScan {
    std::mutex mutex;
    std::vector<NetworkOpenFile> files;
    std::atomic_bool stop{false}, done{false};
    bool available=false, partial=false;
};
std::string networkPath(std::wstring path) {
    if(path.rfind(L"\\\\?\\UNC\\",0)==0)path=L"\\\\"+path.substr(8);
    else if(path.rfind(L"\\Device\\Mup\\",0)==0)path=L"\\\\"+path.substr(12);
    else if(path.rfind(L"\\Device\\LanmanRedirector\\",0)==0) {
        path=path.substr(25);
        if(!path.empty()&&path[0]==L';') {const auto slash=path.find(L'\\');if(slash==std::wstring::npos)return {};path=path.substr(slash+1);}
        path=L"\\\\"+path;
    }
    const auto value=utf8(path.c_str());
    return common::network_resources::uncServer(value).empty()?std::string():value;
}
std::string processUser(HANDLE process) {
    Handle token;if(!OpenProcessToken(process,TOKEN_QUERY,&token.p))return {};
    DWORD size=0;GetTokenInformation(token.p,TokenUser,nullptr,0,&size);
    if(!size||size>65536)return {};
    std::vector<BYTE> bytes(size);if(!GetTokenInformation(token.p,TokenUser,bytes.data(),size,&size))return {};
    wchar_t user[512]{},domain[512]{};DWORD u=512,d=512;SID_NAME_USE kind{};
    if(!LookupAccountSidW(nullptr,reinterpret_cast<TOKEN_USER*>(bytes.data())->User.Sid,user,&u,domain,&d,&kind))return {};
    return utf8((std::wstring(domain)+L"\\"+user).c_str());
}
// Local WMI only. A missing provider (e.g. SMB on Windows 7) is not evidence
// that the desktop login authenticated the connection.
struct LocalString {
    BSTR value;
    explicit LocalString(const wchar_t* text):value(SysAllocString(text)){}
    ~LocalString(){SysFreeString(value);}
};
std::wstring field(IWbemClassObject* row,const wchar_t* name) {
    VARIANT value; VariantInit(&value);
    std::wstring out;
    if(SUCCEEDED(row->Get(name,0,&value,nullptr,nullptr)) && value.vt==VT_BSTR && value.bstrVal &&
       SysStringLen(value.bstrVal)<=4096)
        out.assign(value.bstrVal,SysStringLen(value.bstrVal));
    VariantClear(&value);
    return out.find(L'\0')==std::wstring::npos?out:std::wstring();
}
template<typename Visit>
bool localQuery(const wchar_t* space,const std::wstring& query,Visit visit) {
    using Microsoft::WRL::ComPtr;
    ComPtr<IWbemLocator> locator;
    ComPtr<IWbemServices> service;
    ComPtr<IEnumWbemClassObject> results;
    LocalString ns(space),lang(L"WQL"),sql(query.c_str());
    if(!ns.value||!lang.value||!sql.value||
       FAILED(CoCreateInstance(CLSID_WbemLocator,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(locator.GetAddressOf())))||
       FAILED(locator->ConnectServer(ns.value,nullptr,nullptr,nullptr,0,nullptr,nullptr,service.GetAddressOf()))||
       FAILED(CoSetProxyBlanket(service.Get(),RPC_C_AUTHN_WINNT,RPC_C_AUTHZ_NONE,nullptr,
                RPC_C_AUTHN_LEVEL_CALL,RPC_C_IMP_LEVEL_IMPERSONATE,nullptr,EOAC_NONE))||
       FAILED(service->ExecQuery(lang.value,sql.value,WBEM_FLAG_FORWARD_ONLY|WBEM_FLAG_RETURN_IMMEDIATELY,
                nullptr,results.GetAddressOf())))return false;
    for(size_t i=0;i<=kMaxAccounts;++i) {
        ComPtr<IWbemClassObject> row;ULONG fetched=0;
        const HRESULT hr=results->Next(500,1,row.GetAddressOf(),&fetched);
        if(FAILED(hr)||hr==WBEM_S_TIMEDOUT)return false;
        if(!fetched)return hr==WBEM_S_FALSE;
        if(!row||i==kMaxAccounts)return false;
        visit(row.Get());
    }
    return false;
}
bool sameText(const std::wstring& a,const std::wstring& b) {
    return CompareStringOrdinal(a.c_str(),-1,b.c_str(),-1,TRUE)==CSTR_EQUAL;
}
std::string launchDocument(const std::wstring& command) {
    if(command.empty())return {};
    int count=0;
    auto args=CommandLineToArgvW(command.c_str(),&count);
    if(!args)return {};
    const std::string path=count==2?utf8(args[1]):std::string();
    LocalFree(args);
    return common::network_resources::documentArgument(path)?path:std::string();
}
bool classicNotepad(const wchar_t* executable) {
    wchar_t windows[MAX_PATH]{};
    const UINT n=GetWindowsDirectoryW(windows,MAX_PATH);
    if(!n||n>=MAX_PATH)return false;
    for(auto suffix:{L"\\notepad.exe",L"\\System32\\notepad.exe",L"\\SysWOW64\\notepad.exe"})
        if(sameText(executable,std::wstring(windows)+suffix))return true;
    return false;
}
void scanLocalFiles(const std::shared_ptr<FileScan>& scan,const std::string& computer) {
    struct Done {std::shared_ptr<FileScan> scan;~Done(){scan->done=true;}} done{scan};
    try {
        const auto library=GetModuleHandleW(L"ntdll.dll");
        const auto query=reinterpret_cast<QuerySystem>(GetProcAddress(library,"NtQuerySystemInformation"));
        const auto object_query=reinterpret_cast<QueryObject>(GetProcAddress(library,"NtQueryObject"));
        if(!query||!object_query)return;
        Handle token;
        if(OpenProcessToken(GetCurrentProcess(),TOKEN_ADJUST_PRIVILEGES|TOKEN_QUERY,&token.p)) {
            TOKEN_PRIVILEGES privileges{};privileges.PrivilegeCount=1;
            if(LookupPrivilegeValueW(nullptr,SE_DEBUG_NAME,&privileges.Privileges[0].Luid)) {
                privileges.Privileges[0].Attributes=SE_PRIVILEGE_ENABLED;
                AdjustTokenPrivileges(token.p,FALSE,&privileges,0,nullptr,nullptr);
            }
        }
        Handle reference;reference.p=CreateFileW(L"NUL",0,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,0,nullptr);
        if(reference.p==INVALID_HANDLE_VALUE)return;
        std::vector<BYTE> bytes(1024*1024); ULONG needed=0; LONG status=0;
        for(unsigned tries=0;tries<8;++tries) {
            status=query(64,bytes.data(),static_cast<ULONG>(bytes.size()),&needed);
            if(status>=0)break;
            if(static_cast<ULONG>(status)!=0xc0000004 || needed>64*1024*1024)return;
            bytes.resize((std::max)(bytes.size()*2,size_t(needed)+65536));
            if(bytes.size()>64*1024*1024)return;
        }
        if(status<0||bytes.size()<offsetof(NativeHandles,entries))return;
        const auto* handles=reinterpret_cast<const NativeHandles*>(bytes.data());
        if(handles->count>(bytes.size()-offsetof(NativeHandles,entries))/sizeof(NativeHandleEntry))return;
        USHORT file_type=0;
        for(size_t i=0;i<handles->count;++i)if(handles->entries[i].pid==GetCurrentProcessId()&&
            handles->entries[i].handle==reinterpret_cast<ULONG_PTR>(reference.p)){file_type=handles->entries[i].type;break;}
        if(!file_type)return;
        {std::lock_guard<std::mutex> lock(scan->mutex);scan->available=true;}
        std::map<DWORD,std::vector<const NativeHandleEntry*>> processes;
        for(size_t i=0;i<handles->count;++i) {
            const auto& row=handles->entries[i];
            if(row.type==file_type&&row.pid>4&&row.pid<=MAXDWORD&&row.pid!=GetCurrentProcessId())processes[static_cast<DWORD>(row.pid)].push_back(&row);
        }
        base::win::ScopedCOMInitializer com(base::win::ScopedCOMInitializer::kMTA);
        unsigned launch_queries=0;
        size_t examined=0;
        for(const auto& group:processes) {
            if(scan->stop)break;
            Handle process;process.p=OpenProcess(PROCESS_DUP_HANDLE|PROCESS_QUERY_LIMITED_INFORMATION,FALSE,group.first);
            if(!process.p){std::lock_guard<std::mutex> lock(scan->mutex);scan->partial=true;continue;}
            wchar_t executable[2048]{};DWORD length=2048;std::string program;
            if(QueryFullProcessImageNameW(process.p,0,executable,&length)) {
                const auto* name=wcsrchr(executable,L'\\');program=utf8(name?name+1:executable);
            }
            const auto owner=processUser(process.p);DWORD session=0;ProcessIdToSessionId(group.first,&session);
            const auto first=scan->files.size();
            bool saw_file=false;
            for(const auto* row:group.second) {
                if(scan->stop)return;
                if(++examined>100000){std::lock_guard<std::mutex> lock(scan->mutex);scan->partial=true;return;}
                Handle copy;
                if(!DuplicateHandle(process.p,reinterpret_cast<HANDLE>(row->handle),GetCurrentProcess(),&copy.p,0,FALSE,DUPLICATE_SAME_ACCESS))continue;
                if(GetFileType(copy.p)!=FILE_TYPE_DISK)continue;
                // ObjectNameInformation queries the opened name, not file contents.
                // Some drivers can block here: only this disposable worker is affected.
                std::vector<BYTE> name_buffer(8192);ULONG name_size=0;
                LONG result=object_query(copy.p,1,name_buffer.data(),static_cast<ULONG>(name_buffer.size()),&name_size);
                if(result<0&&name_size>name_buffer.size()&&name_size<=65536){name_buffer.resize(name_size);result=object_query(copy.p,1,name_buffer.data(),name_size,&name_size);}
                if(result<0||name_buffer.size()<sizeof(NativeString))continue;
                const auto* name=reinterpret_cast<const NativeString*>(name_buffer.data());
                const auto begin=reinterpret_cast<uintptr_t>(name_buffer.data()), ptr=reinterpret_cast<uintptr_t>(name->buffer);
                if(!name->length||name->length%2||ptr<begin||ptr>begin+name_buffer.size()||name->length>begin+name_buffer.size()-ptr)continue;
                const auto path=networkPath(std::wstring(name->buffer,name->length/sizeof(wchar_t)));
                if(path.empty())continue;
                NetworkOpenFile file;file.set_backend(3);file.set_id((uint64_t(group.first)<<32)^uint64_t(row->handle));
                file.set_path(path);file.set_client(computer);file.set_client_known(true);file.set_user(owner);
                file.set_process_id(group.first);file.set_process_name(program);file.set_session_id(session);
                file.set_server(common::network_resources::uncServer(path));
                // Only classify an existing handle. Never reopen the path or
                // infer a document from a process's working directory.
                FILE_STANDARD_INFO info{};
                if(GetFileInformationByHandleEx(copy.p,FileStandardInfo,&info,sizeof(info)))
                    file.set_object_kind(info.Directory?NetworkOpenFile::FOLDER:NetworkOpenFile::REGULAR_FILE);
                if(file.object_kind()==NetworkOpenFile::REGULAR_FILE)saw_file=true;
                std::lock_guard<std::mutex> lock(scan->mutex);
                if(scan->files.size()>=kMaxFiles){scan->partial=true;return;}
                scan->files.push_back(std::move(file));
            }
            // Classic Notepad often retains just its working directory. Do not
            // send arguments or infer a filename from an arbitrary window title.
            if(saw_file||first==scan->files.size()||scan->stop||!com.isSucceeded()||
               launch_queries>=8||_stricmp(program.c_str(),"notepad.exe")||!classicNotepad(executable))continue;
            ++launch_queries;
            std::string document;
            if(!localQuery(L"ROOT\\CIMV2",
                L"SELECT CommandLine FROM Win32_Process WHERE Name='notepad.exe' AND ProcessId="+std::to_wstring(group.first),
                [&](IWbemClassObject* row){document=launchDocument(field(row,L"CommandLine"));})||document.empty())continue;
            DWORD exit_code=0;
            if(!GetExitCodeProcess(process.p,&exit_code)||exit_code!=STILL_ACTIVE)continue;
            const auto parent=wide(document.substr(0,document.rfind('\\')));
            std::lock_guard<std::mutex> lock(scan->mutex);
            if(scan->stop)return;
            for(size_t i=first;i<scan->files.size();++i) {
                auto& f=scan->files[i];
                if(f.object_kind()!=NetworkOpenFile::FOLDER)continue;
                auto directory=wide(f.path());
                if(!directory.empty()&&directory.back()==L'\\')directory.pop_back();
                if(sameText(directory,parent)){f.set_launch_path(document);break;}
            }
        }
    } catch(...) {std::lock_guard<std::mutex> lock(scan->mutex);scan->partial=true;}
}
void collectFiles(NetworkResourcesReport* report,const NetworkResourcesRequest& request) {
    const auto scan=std::make_shared<FileScan>();
    std::thread worker(scanLocalFiles,scan,report->computer_name());
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(15);
    while(!scan->done&&std::chrono::steady_clock::now()<deadline)Sleep(20);
    scan->stop=true;
    if(scan->done)worker.join();else worker.detach(); // Shared state outlives a blocked worker; helper exit ends it.
    std::lock_guard<std::mutex> lock(scan->mutex);
    report->set_files_available(scan->available);report->set_local_handles(true);
    if(!scan->done||scan->partial||!scan->available)markPartial(report,"Local handle scan incomplete: protected processes, driver timeout or scan limit");
    std::sort(scan->files.begin(),scan->files.end(),[](const auto& a,const auto& b){return a.id()<b.id();});
    const size_t begin=(std::min)(size_t(request.cursor()),scan->files.size());
    // A paged scan stays in the service. Only a bounded slice goes on the wire.
    const size_t end=request.page_snapshot()?scan->files.size():(std::min)(begin+std::clamp<size_t>(request.limit()?request.limit():128,1,128),scan->files.size());
    size_t bytes=report->ByteSizeLong();
    for(size_t i=begin;i<end;++i) {
        bytes+=scan->files[i].ByteSizeLong()+8;
        if(request.page_snapshot() && bytes>4*1024*1024) {
            markPartial(report,"Local network snapshot size limit reached");break;
        }
        *report->add_files()=std::move(scan->files[i]);
    }
    const size_t next=begin+report->files_size();
    report->set_next_cursor(static_cast<uint32_t>(next));
    report->set_more(!request.page_snapshot() && next<scan->files.size());
    report->add_notes("Local open network handles, including folders. A document can remain visible after its application closes the handle. Network account attribution is separate.");
}
std::wstring sessionText(DWORD session,WTS_INFO_CLASS type) {
    wchar_t* text=nullptr;DWORD bytes=0;
    if(!WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE,session,type,&text,&bytes))return {};
    std::wstring value;
    if(text&&bytes<=4096)value.assign(text,wcsnlen(text,bytes/sizeof(wchar_t)));
    if(text)WTSFreeMemory(text);
    return value;
}
void addAccount(NetworkResourcesReport* report,const std::wstring& server,const std::wstring& share,
                const std::wstring& user,const std::wstring& windows_user,DWORD session,NetworkAccount::State state) {
    if(report->accounts_size()>=int(kMaxAccounts))return;
    auto server_text=utf8(server.c_str()), user_text=utf8(user.c_str());
    if(server_text.empty()||user_text.empty())return;
    auto* a=report->add_accounts(); a->set_server(server_text);a->set_share(utf8(share.c_str()));
    a->set_network_user(user_text);a->set_windows_user(utf8(windows_user.c_str()));
    a->set_session_id(session);a->set_state(state);
}
void userAccounts(NetworkResourcesReport* report,DWORD session,const std::wstring& windows_user,
                  std::set<std::string> file_servers,bool saved_only) {
    Handle token;
    if(!WTSQueryUserToken(session,&token.p)) {
        markPartial(report,"A Windows user session could not be inspected; saved accounts are not a complete inventory");return;
    }
    Impersonation scope;
    if(!(scope.active=ImpersonateLoggedOnUser(token.p))) {
        markPartial(report,"Cannot inspect network accounts in the Windows user's context");return;
    }
    if(!saved_only) {
        DWORD resume=0;bool uses_complete=false,uses_failed=false;
        for(unsigned page=0;page<16&&report->accounts_size()<int(kMaxAccounts);++page) {
            NetBuffer buffer;DWORD read=0,total=0;
            const auto status=NetUseEnum(nullptr,2,&buffer.p,64*1024,&read,&total,&resume);
            if(status!=NERR_Success&&status!=ERROR_MORE_DATA) {
                markPartial(report,"Connected network mappings unavailable for one Windows session");uses_failed=true;break;
            }
            auto* rows=reinterpret_cast<USE_INFO_2*>(buffer.p);
            for(DWORD i=0;i<read&&report->accounts_size()<int(kMaxAccounts);++i) {
                const auto& row=rows[i];if(!row.ui2_remote||row.ui2_asg_type!=USE_DISKDEV)continue;
                std::wstring remote=row.ui2_remote;
                if(remote.rfind(L"\\\\",0)!=0)continue;
                const auto slash=remote.find(L'\\',2);
                std::wstring server=remote.substr(2,slash==std::wstring::npos?slash:slash-2);
                const auto evidence=common::network_resources::fileServerIdentity(utf8(server.c_str()));
                if(!evidence.empty())file_servers.insert(evidence);
                if(row.ui2_status!=USE_OK)continue;
                std::wstring user=row.ui2_username?row.ui2_username:L"";
                if(row.ui2_domainname&&*row.ui2_domainname&&!user.empty()&&user.find(L'\\')==std::wstring::npos)user=std::wstring(row.ui2_domainname)+L"\\"+user;
                // A missing API account is unknown, never assumed to be the desktop user.
                if(user.empty()||sameText(user,windows_user)||
                   (!report->computer_name().empty() && sameText(user.substr(0,user.find(L'\\')),wide(report->computer_name()))))
                    user=L"(unknown)";
                addAccount(report,server,slash==std::wstring::npos?L"":remote.substr(slash+1),user,windows_user,session,NetworkAccount::CONNECTED);
            }
            report->set_accounts_available(true);
            if(status==NERR_Success){uses_complete=true;break;}
            if(!read){markPartial(report,"Network mapping enumeration incomplete");uses_failed=true;break;}
        }
        if(!uses_complete&&!uses_failed)markPartial(report,"Network mapping list reached the enumeration limit");
    }
    // Only domain credentials can represent Windows file-server authentication.
    // Password blobs are never accessed, copied, logged, transmitted or persisted.
    DWORD count=0;PCREDENTIALW* credentials=nullptr;
    if(CredEnumerateW(nullptr,0,&count,&credentials)) {
        for(DWORD i=0;i<count&&i<4096&&report->accounts_size()<int(kMaxAccounts);++i) {
            const auto* c=credentials[i];
            if(c->Type!=CRED_TYPE_DOMAIN_PASSWORD||!c->TargetName||!c->UserName)continue;
            const auto identity=common::network_resources::fileServerIdentity(utf8(c->TargetName));
            if(identity.empty())continue;
            const auto target=wide(identity);
            addAccount(report,target,L"",c->UserName,windows_user,session,NetworkAccount::SAVED);
        }
        CredFree(credentials); report->set_accounts_available(true);
        if(count>4096)markPartial(report,"Saved-account metadata reached the enumeration limit");
    } else if(GetLastError()==ERROR_NOT_FOUND)report->set_accounts_available(true);
    else markPartial(report,"Saved network-account metadata unavailable for one Windows session");

}
void resolveConnections(NetworkResourcesReport* report) {
    // NetUseEnum can return the logon identity rather than the SMB credential.
    // Replace it only with an unambiguous match from the local SMB client.
    struct Connection {std::wstring server,share,owner,login;};
    std::vector<Connection> rows;
    base::win::ScopedCOMInitializer com(base::win::ScopedCOMInitializer::kMTA);
    if(!com.isSucceeded()||!localQuery(L"ROOT\\Microsoft\\Windows\\SMB",
       L"SELECT ServerName,ShareName,UserName,Credential FROM MSFT_SmbConnection",
       [&](IWbemClassObject* row){
            rows.push_back({field(row,L"ServerName"),field(row,L"ShareName"),
                            field(row,L"UserName"),field(row,L"Credential")});
       }))return;
    for(auto& a:*report->mutable_accounts()) {
        if(a.state()!=NetworkAccount::CONNECTED||a.share().empty()||a.windows_user().empty())continue;
        std::wstring login;
        for(const auto& row:rows) {
            if(!sameText(row.server,wide(a.server()))||!sameText(row.share,wide(a.share()))||
               !sameText(row.owner,wide(a.windows_user())))continue;
            if(row.login.empty()||(!login.empty()&&!sameText(login,row.login))){login.clear();break;}
            login=row.login;
        }
        const auto value=utf8(login.c_str());
        if(!value.empty()){a.set_network_user(value);a.set_smb_verified(true);}
    }
}
void collectAccounts(NetworkResourcesReport* report,const NetworkResourcesRequest& request) {
    std::set<std::string> servers;
    for(const auto& server:request.file_servers()){const auto value=common::network_resources::fileServerIdentity(server);if(!value.empty())servers.insert(value);}
    PWTS_SESSION_INFOW sessions=nullptr;DWORD count=0;
    if(!WTSEnumerateSessionsW(WTS_CURRENT_SERVER_HANDLE,0,1,&sessions,&count)) {
        markPartial(report,"Windows user sessions unavailable");return;
    }
    unsigned users=0;
    for(DWORD i=0;i<count&&users<32;++i) {
        const auto id=sessions[i].SessionId;
        auto user=sessionText(id,WTSUserName); if(user.empty())continue;
        const auto domain=sessionText(id,WTSDomainName);if(!domain.empty())user=domain+L"\\"+user;
        ++users;userAccounts(report,id,user,servers,request.page_snapshot());
    }
    WTSFreeMemory(sessions);
    // The current Console only maps saved names. Avoid the SMB WMI query
    // and do not cache connection identities as if they were saved names.
    if(!request.page_snapshot() && report->accounts_size())resolveConnections(report);
    if(!users)report->add_notes("No logged-on Windows user: saved user credentials cannot be enumerated");
    if(users>=32||report->accounts_size()>=int(kMaxAccounts))markPartial(report,"Network-account list reached its bounded limit");
    report->add_notes("Saved Windows file-server account names from logged-on sessions; passwords are never collected. Saved accounts do not prove an active connection.");
}

}
bool networkResourcesPathSelfTest() {
    return launchDocument(L"notepad.exe \\\\files\\share\\folder\\one.log")=="\\\\files\\share\\folder\\one.log" &&
        launchDocument(L"notepad.exe \"\\\\files\\share\\folder\\one two.log\"")=="\\\\files\\share\\folder\\one two.log" &&
        launchDocument(L"notepad.exe /p \\\\files\\share\\one.log").empty() &&
        networkPath(L"\\Device\\Mup\\server2008\\share\\report.docx") == "\\\\server2008\\share\\report.docx" &&
        networkPath(L"\\Device\\LanmanRedirector\\;Z:0000000000001234\\server2008\\share\\x") == "\\\\server2008\\share\\x" &&
        networkPath(L"\\Device\\HarddiskVolume2\\Users\\x").empty() &&
        networkPath(L"\\Device\\Mup\\server2008\\IPC$\\pipe").empty();
}
proto::system_info::NetworkResourcesReport collectWindowsNetworkResources(const proto::system_info::NetworkResourcesRequest& request) {
    NetworkResourcesReport result;result.set_status(NetworkResourcesReport::SUCCESS);
    result.set_collected_at(std::chrono::system_clock::to_time_t(std::chrono::system_clock::now()));
    wchar_t name[MAX_COMPUTERNAME_LENGTH+1]{};DWORD count=MAX_COMPUTERNAME_LENGTH+1;
    if(GetComputerNameW(name,&count))result.set_computer_name(utf8(name));
    if(request.file_servers_size()>64){result.set_status(NetworkResourcesReport::UNAVAILABLE);return result;}
    for(const auto& server:request.file_servers())if(server.size()>255){result.set_status(NetworkResourcesReport::UNAVAILABLE);return result;}
    if(request.action()==NetworkResourcesRequest::CLOSE_FILE)result.set_status(NetworkResourcesReport::STALE); // Retired operation: never close an application/server handle.
    else if(request.action()==NetworkResourcesRequest::SNAPSHOT&&request.cursor()<=kMaxFiles) {
        if(!request.cursor() && (!request.page_snapshot() || request.refresh_accounts())) {
            collectAccounts(&result,request);
            if(request.page_snapshot()) {
                result.set_accounts_complete(result.accounts_available() && result.status()==NetworkResourcesReport::SUCCESS);
            }
        }
        collectFiles(&result,request);
    } else result.set_status(NetworkResourcesReport::UNAVAILABLE);
    if(result.ByteSizeLong()>(request.page_snapshot()?4*1024*1024+4096:512*1024)) {result.clear_accounts();result.clear_files();result.set_more(false);
        result.set_status(NetworkResourcesReport::UNAVAILABLE);result.add_notes("Response exceeded the bounded size");}
    return result;
}
}

#endif // OS_WIN
