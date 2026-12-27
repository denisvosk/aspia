// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
// Local Windows metadata only. Runs in a disposable 30-second helper.
#include "build/build_config.h"
#if defined(OS_WIN)
#include "proto/system_info.pb.h"
#include "base/strings/unicode.h"
#include "common/network_resources_policy.h"
#include <Windows.h>
#include <lm.h>
#include <wtsapi32.h>
#include <wincred.h>
#include <algorithm>
#include <chrono>
#include <cwctype>
#include <map>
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
NetworkOpenFile convert(const FILE_INFO_3& row) {
    NetworkOpenFile file;
    file.set_id(row.fi3_id);file.set_backend(2);
    file.set_path(utf8(row.fi3_pathname));file.set_user(utf8(row.fi3_username));
    file.set_locks(row.fi3_num_locks);
    return file;
}
bool same(const NetworkOpenFile& a,const NetworkOpenFile& b) {
    return a.id()&&a.id()==b.id()&&a.backend()==b.backend()&&a.path()==b.path()&&a.user()==b.user();
}
// user_name supports a \\client qualifier on Windows 7/Server 2008 R2 and later.
// Never infer the originating computer solely from its account name.
bool enumerateFiles(const wchar_t* client,std::vector<NetworkOpenFile>* files,DWORD* error=nullptr) {
    DWORD_PTR resume=0;bool complete=true;
    if(error)*error=NERR_Success;
    for(unsigned page=0;page<64;++page) {
        NetBuffer buffer;DWORD count=0,total=0;
        auto status=NetFileEnum(nullptr,nullptr,const_cast<wchar_t*>(client),3,&buffer.p,
            64*1024,&count,&total,&resume);
        if(status!=NERR_Success&&status!=ERROR_MORE_DATA){if(error)*error=status;return false;}
        const auto* rows=reinterpret_cast<const FILE_INFO_3*>(buffer.p);
        for(DWORD i=0;i<count;++i) {
            if(files->size()>=kMaxFiles){if(error)*error=ERROR_MORE_DATA;return false;}
            auto file=convert(rows[i]);
            if(file.path().empty()||file.user().empty()||!file.id()){complete=false;continue;}
            // NetFileEnum also returns IPC pipes/devices: this feature shows filesystem handles only.
            if(common::network_resources::localFilesystemPath(file.path()))files->push_back(std::move(file));
        }
        if(status==NERR_Success){if(!complete&&error)*error=ERROR_INVALID_DATA;return complete;}
        if(!count){if(error)*error=ERROR_INVALID_DATA;return false;}
    }
    if(error)*error=ERROR_MORE_DATA;return false;
}
bool enumerateClients(std::set<std::wstring>* clients) {
    DWORD resume=0;
    for(unsigned page=0;page<16;++page) {
        NetBuffer buffer;DWORD count=0,total=0;
        auto status=NetSessionEnum(nullptr,nullptr,nullptr,10,&buffer.p,64*1024,&count,&total,&resume);
        if(status!=NERR_Success&&status!=ERROR_MORE_DATA)return false;
        auto* rows=reinterpret_cast<SESSION_INFO_10*>(buffer.p);
        for(DWORD i=0;i<count;++i) {
            if(!rows[i].sesi10_cname||wcsnlen(rows[i].sesi10_cname,512)>511)continue;
            clients->insert(clientName(rows[i].sesi10_cname));
            if(clients->size()>kMaxClients)return false;
        }
        if(status==NERR_Success)return true;
        if(!count)return false;
    }
    return false;
}
void markPartial(NetworkResourcesReport* report,const char* note) {
    report->set_status(NetworkResourcesReport::PARTIAL); report->add_notes(note);
}
void collectFiles(NetworkResourcesReport* report,const NetworkResourcesRequest& request) {
    std::vector<NetworkOpenFile> all;
    const bool files_complete=enumerateFiles(nullptr,&all);
    report->set_files_available(files_complete||!all.empty());
    if(!files_complete)markPartial(report,"Open-file enumeration unavailable or limited to 4096 handles");
    std::set<std::wstring> clients;
    const bool clients_complete=enumerateClients(&clients);
    if(!clients_complete)markPartial(report,"Client attribution incomplete; unresolved files cannot be closed remotely");
    std::map<uint64_t,std::vector<size_t>> indices;
    for(size_t i=0;i<all.size();++i)indices[all[i].id()].push_back(i);
    std::set<uint64_t> ambiguous;
    size_t visited=0;
    for(const auto& client:clients) {
        if(++visited>kMaxClients)break;
        std::vector<NetworkOpenFile> matched;
        const auto qualifier=L"\\\\"+client;
        if(!enumerateFiles(qualifier.c_str(),&matched))
            markPartial(report,"Some client file lists were unavailable or truncated");
        for(const auto& file:matched) {
            const auto found=indices.find(file.id()); if(found==indices.end())continue;
            for(auto index:found->second) {
                auto& target=all[index];if(!same(target,file))continue;
                const auto name=utf8(client.c_str());
                if(target.client_known()&&target.client()!=name)ambiguous.insert(target.id());
                target.set_client(name);target.set_client_known(!name.empty());
            }
        }
    }
    for(auto& file:all)if(ambiguous.count(file.id())){file.clear_client();file.set_client_known(false);}
    std::sort(all.begin(),all.end(),[](const auto& a,const auto& b){return a.id()<b.id();});
    const size_t begin=(std::min)(size_t(request.cursor()),all.size());
    const size_t limit=std::clamp<size_t>(request.limit()?request.limit():128,1,128);
    const size_t end=(std::min)(begin+limit,all.size());
    for(size_t i=begin;i<end;++i)*report->add_files()=all[i];
    report->set_next_cursor(static_cast<uint32_t>(end));report->set_more(end<all.size());
    if(request.cursor())report->add_notes("Live list: files may change between pages; refresh for current state");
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
                  std::set<std::string> file_servers) {
    Handle token;
    if(!WTSQueryUserToken(session,&token.p)) {
        markPartial(report,"A Windows user session could not be inspected; saved accounts are not a complete inventory");return;
    }
    Impersonation scope;
    if(!(scope.active=ImpersonateLoggedOnUser(token.p))) {
        markPartial(report,"Cannot inspect network accounts in the Windows user's context");return;
    }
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
            if(row.ui2_domainname&&*row.ui2_domainname&&!user.empty())user=std::wstring(row.ui2_domainname)+L"\\"+user;
            // A missing API account is unknown, never assumed to be the desktop user.
            if(user.empty())user=L"(unknown)";
            addAccount(report,server,slash==std::wstring::npos?L"":remote.substr(slash+1),user,windows_user,session,NetworkAccount::CONNECTED);
        }
        report->set_accounts_available(true);
        if(status==NERR_Success){uses_complete=true;break;}
        if(!read){markPartial(report,"Network mapping enumeration incomplete");uses_failed=true;break;}
    }
    if(!uses_complete&&!uses_failed)markPartial(report,"Network mapping list reached the enumeration limit");
    // Only domain credentials can represent Windows file-server authentication.
    // Password blobs are never accessed, copied, logged, transmitted or persisted.
    DWORD count=0;PCREDENTIALW* credentials=nullptr;
    if(CredEnumerateW(nullptr,0,&count,&credentials)) {
        for(DWORD i=0;i<count&&i<4096&&report->accounts_size()<int(kMaxAccounts);++i) {
            const auto* c=credentials[i];
            if(c->Type!=CRED_TYPE_DOMAIN_PASSWORD||!c->TargetName||!c->UserName)continue;
            const auto identity=common::network_resources::fileServerIdentity(utf8(c->TargetName));
            if(identity.empty()||!file_servers.count(identity))continue;
            const auto target=wide(identity);
            addAccount(report,target,L"",c->UserName,windows_user,session,NetworkAccount::SAVED);
        }
        CredFree(credentials); report->set_accounts_available(true);
        if(count>4096)markPartial(report,"Saved-account metadata reached the enumeration limit");
    } else if(GetLastError()==ERROR_NOT_FOUND)report->set_accounts_available(true);
    else markPartial(report,"Saved network-account metadata unavailable for one Windows session");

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
        ++users;userAccounts(report,id,user,servers);
    }
    WTSFreeMemory(sessions);
    if(!users)report->add_notes("No logged-on Windows user: saved user credentials cannot be enumerated");
    if(users>=32||report->accounts_size()>=int(kMaxAccounts))markPartial(report,"Network-account list reached its bounded limit");
    report->add_notes("Saved accounts are limited to selected file servers or known disk-share mappings; implicit SSO, DFS and WebDAV connections may not be listed");
}
void closeFile(NetworkResourcesReport* report,const NetworkOpenFile& expected) {
    report->set_status(NetworkResourcesReport::STALE);
    if(expected.backend()!=2||!expected.id()||expected.id()>MAXDWORD||!expected.client_known()||
       !common::network_resources::localFilesystemPath(expected.path())||expected.user().empty()||
       expected.user().size()>kMaxText||expected.client().empty()||expected.client().size()>255||
       expected.client().find_first_of("\\/\r\n\0",0,5)!=std::string::npos)return;
    NetBuffer buffer;
    const DWORD id=static_cast<DWORD>(expected.id());
    auto read_status=NetFileGetInfo(nullptr,id,3,&buffer.p);
    const auto failureStatus=[](DWORD status){return status==ERROR_ACCESS_DENIED?NetworkResourcesReport::ACCESS_DENIED:
        (status==NERR_FileIdNotFound||status==ERROR_FILE_NOT_FOUND)?NetworkResourcesReport::STALE:NetworkResourcesReport::UNAVAILABLE;};
    if(read_status!=NERR_Success){report->set_status(failureStatus(read_status));return;}
    const auto actual=convert(*reinterpret_cast<const FILE_INFO_3*>(buffer.p));
    if(!same(actual,expected))return;
    const auto qualifier=L"\\\\"+wide(expected.client());
    std::vector<NetworkOpenFile> current;
    DWORD enum_error=0;
    if(!enumerateFiles(qualifier.c_str(),&current,&enum_error)){report->set_status(failureStatus(enum_error));return;}
    const auto found=std::find_if(current.begin(),current.end(),[&](const auto& file){return same(file,expected);});
    if(found==current.end())return;
    // Re-read immediately before close: enumerating a client's handles can take time.
    // NetFileClose has no atomic compare-and-close operation, so never auto-retry.
    NetBuffer fresh;
    read_status=NetFileGetInfo(nullptr,id,3,&fresh.p);
    if(read_status!=NERR_Success){report->set_status(failureStatus(read_status));return;}
    if(!same(convert(*reinterpret_cast<const FILE_INFO_3*>(fresh.p)),expected))return;
    const auto status=NetFileClose(nullptr,id);
    report->set_status(status==NERR_Success?NetworkResourcesReport::SUCCESS:failureStatus(status));
    report->add_notes(status==NERR_Success?"Selected SMB file handle closed; the application was not terminated":
        "Windows could not close the selected file handle");
}
}
proto::system_info::NetworkResourcesReport collectWindowsNetworkResources(const proto::system_info::NetworkResourcesRequest& request) {
    NetworkResourcesReport result;result.set_status(NetworkResourcesReport::SUCCESS);
    result.set_collected_at(std::chrono::system_clock::to_time_t(std::chrono::system_clock::now()));
    wchar_t name[MAX_COMPUTERNAME_LENGTH+1]{};DWORD count=MAX_COMPUTERNAME_LENGTH+1;
    if(GetComputerNameW(name,&count))result.set_computer_name(utf8(name));
    if(request.file_servers_size()>64){result.set_status(NetworkResourcesReport::UNAVAILABLE);return result;}
    for(const auto& server:request.file_servers())if(server.size()>255){result.set_status(NetworkResourcesReport::UNAVAILABLE);return result;}
    if(request.action()==NetworkResourcesRequest::CLOSE_FILE)closeFile(&result,request.close_file());
    else if(request.action()==NetworkResourcesRequest::SNAPSHOT&&request.cursor()<=kMaxFiles) {
        collectFiles(&result,request);if(!request.cursor())collectAccounts(&result,request);
    } else result.set_status(NetworkResourcesReport::UNAVAILABLE);
    if(result.ByteSizeLong()>512*1024) {result.clear_accounts();result.clear_files();result.set_more(false);
        result.set_status(NetworkResourcesReport::UNAVAILABLE);result.add_notes("Response exceeded the bounded size");}
    return result;
}
}

#endif // OS_WIN
