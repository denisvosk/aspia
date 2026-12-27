// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
// Runs only inside the bounded diagnostic helper. No service-account SMB fallback.
#include "build/build_config.h"
#if defined(OS_WIN)
#include <winsock2.h>
#include <ws2tcpip.h>
#include <Windows.h>
#include <iphlpapi.h>
#include <icmpapi.h>
#include <wlanapi.h>
#include <winhttp.h>
#include <lm.h>
#include <wincred.h>
#include <wtsapi32.h>
#include <objbase.h>
#include <malloc.h>
#include "proto/network_diagnostics.pb.h"
#include "common/network_diagnostics_policy.h"
#include "common/network_resources_policy.h"
#include "host/system_settings.h"
#include "base/sys_info.h"
#include "base/strings/unicode.h"
#include <algorithm>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstring>
#include <iostream>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace host {
namespace {
using namespace proto::system_info;
namespace policy = common::network_diagnostics;
using Request = NetworkDiagnosticsRequest;
using Report = NetworkDiagnosticsReport;
using Transfer = NetworkTransferResult;
struct Handle {
    HANDLE value = INVALID_HANDLE_VALUE;
    Handle() = default;
    explicit Handle(HANDLE handle):value(handle) {}
    ~Handle(){if(valid())CloseHandle(value);}
    bool valid()const{return value&&value!=INVALID_HANDLE_VALUE;}
    Handle(const Handle&)=delete;Handle& operator=(const Handle&)=delete;
};
struct NetBuffer {LPBYTE value=nullptr;~NetBuffer(){if(value)NetApiBufferFree(value);}};
struct Impersonation {
    bool active=false;
    explicit Impersonation(HANDLE token):active(ImpersonateLoggedOnUser(token)!=FALSE){}
    ~Impersonation(){if(active&&!RevertToSelf())ExitProcess(ERROR_ACCESS_DENIED);}
};
struct HttpHandle {HINTERNET value=nullptr;explicit HttpHandle(HINTERNET h):value(h){}~HttpHandle(){if(value)WinHttpCloseHandle(value);}};
struct Winsock {bool ready=false;Winsock(){WSADATA data={};ready=WSAStartup(MAKEWORD(2,2),&data)==0;}~Winsock(){if(ready)WSACleanup();}};
uint64_t clockMs(){return GetTickCount64();}
int64_t utcNow(){return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();}
std::string utf8(const wchar_t* text,size_t bound=2048) {
    if(!text)return {};
    const size_t size=wcsnlen(text,bound+1);
    if(size>bound)return {};
    return base::utf8FromUtf16(std::u16string_view(reinterpret_cast<const char16_t*>(text),size));
}
std::wstring wide(const std::string& text) {
    const auto value=base::utf16FromUtf8(text);return std::wstring(reinterpret_cast<const wchar_t*>(value.data()),value.size());
}
std::string lower(std::string text) {
    std::transform(text.begin(),text.end(),text.begin(),[](unsigned char c){return static_cast<char>(std::tolower(c));});return text;
}
std::string addressText(const sockaddr* address) {
    if(!address||address->sa_family!=AF_INET)return {};
    wchar_t text[INET_ADDRSTRLEN]={};
    const auto& ip=reinterpret_cast<const sockaddr_in*>(address)->sin_addr;
    return InetNtopW(AF_INET,const_cast<IN_ADDR*>(&ip),text,INET_ADDRSTRLEN)?utf8(text):std::string();
}
std::string addressText(uint32_t address) {
    sockaddr_in native={};native.sin_family=AF_INET;native.sin_addr.s_addr=htonl(address);return addressText(reinterpret_cast<sockaddr*>(&native));
}
void note(Report* report,const std::string& text) {
    if(report->notes_size()<16)report->add_notes(text.substr(0,512));
}
bool validRequest(const Request& request) {
    if(request.ByteSizeLong()>policy::kMaxRequestBytes||request.file_servers_size()>int(policy::kMaxServers)||
       (request.action()!=Request::SNAPSHOT&&request.action()!=Request::RUN_TEST))return false;
    policy::Share share;
    if(!request.preferred_share().empty()&&!policy::uncShare(request.preferred_share(),&share))return false;
    for(const auto& server:request.file_servers())if(!policy::serverName(server))return false;
    return true;
}
void adapters(Report* report) {
    ULONG size=16*1024;std::vector<uint8_t> buffer(size);ULONG status=ERROR_BUFFER_OVERFLOW;
    for(unsigned attempt=0;attempt<3&&status==ERROR_BUFFER_OVERFLOW;++attempt) {
        if(size>1024*1024){note(report,"Adapter enumeration exceeded its limit");return;}
        buffer.resize(size);
        status=GetAdaptersAddresses(AF_INET,GAA_FLAG_INCLUDE_GATEWAYS,nullptr,
            reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data()),&size);
    }
    if(status!=NO_ERROR){note(report,"Network adapters unavailable");return;}
    HANDLE wlan=nullptr;DWORD wlan_version=0;WlanOpenHandle(2,nullptr,&wlan_version,&wlan);
    for(auto* row=reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data());row&&report->adapters_size()<int(policy::kMaxAdapters);row=row->Next) {
        if(row->IfType!=IF_TYPE_ETHERNET_CSMACD&&row->IfType!=IF_TYPE_IEEE80211)continue;
        auto* out=report->add_adapters();out->set_id(row->Luid.Value);out->set_name(utf8(row->FriendlyName,255));
        out->set_kind(row->IfType==IF_TYPE_IEEE80211?NetworkDiagnosticAdapter::WIFI:NetworkDiagnosticAdapter::ETHERNET);
        out->set_up(row->OperStatus==IfOperStatusUp);
        MIB_IF_ROW2 info={};info.InterfaceLuid=row->Luid;
        if(GetIfEntry2(&info)==NO_ERROR) {
            out->set_physical(info.InterfaceAndOperStatusFlags.HardwareInterface!=0);
            out->set_receive_link_bps(info.ReceiveLinkSpeed);out->set_transmit_link_bps(info.TransmitLinkSpeed);
        }
        for(auto* ip=row->FirstUnicastAddress;ip&&out->addresses_size()<8;ip=ip->Next) {
            const auto text=addressText(ip->Address.lpSockaddr);if(text.empty())continue;
            auto* address=out->add_addresses();address->set_address(text);address->set_prefix_length(ip->OnLinkPrefixLength);
        }
        for(auto* gateway=row->FirstGatewayAddress;gateway&&out->gateways_size()<4;gateway=gateway->Next) {
            const auto text=addressText(gateway->Address.lpSockaddr);uint32_t numeric=0;
            if(policy::ipv4(text,&numeric)&&policy::unicast(numeric))out->add_gateways(text);
        }
        if(wlan&&row->IfType==IF_TYPE_IEEE80211) {
            GUID guid={};DWORD bytes=0;void* connection=nullptr;WLAN_OPCODE_VALUE_TYPE type;
            if(ConvertInterfaceLuidToGuid(&row->Luid,&guid)==NO_ERROR&&
                WlanQueryInterface(wlan,&guid,wlan_intf_opcode_current_connection,nullptr,&bytes,&connection,&type)==ERROR_SUCCESS) {
                if(bytes>=sizeof(WLAN_CONNECTION_ATTRIBUTES)) {
                    const auto* value=static_cast<WLAN_CONNECTION_ATTRIBUTES*>(connection);
                    if(value->isState==wlan_interface_state_connected) {
                        out->set_signal_known(true);out->set_signal_percent((std::min)(100ul,value->wlanAssociationAttributes.wlanSignalQuality));
                        out->set_receive_link_bps(uint64_t(value->wlanAssociationAttributes.ulRxRate)*1000);
                        out->set_transmit_link_bps(uint64_t(value->wlanAssociationAttributes.ulTxRate)*1000);
                    }
                }
                if(connection)WlanFreeMemory(connection);
            }
        }
    }
    if(wlan)WlanCloseHandle(wlan,nullptr);
}
std::vector<uint32_t> resolve(const std::string& server) {
    std::vector<uint32_t> addresses;uint32_t literal=0;
    if(policy::ipv4(server,&literal)){if(policy::unicast(literal))addresses.push_back(literal);return addresses;}
    if(!policy::serverName(server))return addresses;
    ADDRINFOW hints={};hints.ai_family=AF_INET;hints.ai_socktype=SOCK_STREAM;
    PADDRINFOW results=nullptr;
    if(GetAddrInfoW(wide(server).c_str(),nullptr,&hints,&results)!=0)return addresses;
    for(auto* row=results;row&&addresses.size()<8;row=row->ai_next) {
        if(row->ai_addrlen<sizeof(sockaddr_in))continue;
        const uint32_t ip=ntohl(reinterpret_cast<sockaddr_in*>(row->ai_addr)->sin_addr.s_addr);
        if(policy::unicast(ip)&&std::find(addresses.begin(),addresses.end(),ip)==addresses.end())addresses.push_back(ip);
    }
    FreeAddrInfoW(results);return addresses;
}
const NetworkDiagnosticAdapter* localAdapter(const Report& report,uint32_t peer) {
    for(const auto& adapter:report.adapters())for(const auto& address:adapter.addresses()) {
        uint32_t local=0;if(policy::ipv4(address.address(),&local)&&peer==local)return nullptr;
    }
    for(const auto& adapter:report.adapters()) {
        if(!adapter.up()||!adapter.physical())continue;
        for(const auto& address:adapter.addresses()) {
            uint32_t local=0;
            if(policy::ipv4(address.address(),&local)&&policy::sameSubnet(local,peer,address.prefix_length()))return &adapter;
        }
    }
    return nullptr;
}
std::wstring sessionName(DWORD session) {
    wchar_t* value=nullptr;DWORD size=0;std::wstring user,domain;
    if(WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE,session,WTSUserName,&value,&size)) {
        if(value&&size<=4096)user.assign(value,wcsnlen(value,size/sizeof(wchar_t)));
        if(value)WTSFreeMemory(value);
    }
    value=nullptr;
    if(WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE,session,WTSDomainName,&value,&size)) {
        if(value&&size<=4096)domain.assign(value,wcsnlen(value,size/sizeof(wchar_t)));
        if(value)WTSFreeMemory(value);
    }
    return user.empty()?std::wstring():domain.empty()?user:domain+L"\\"+user;
}
void candidatesForSession(Report* report,const Request& request,DWORD session,const std::wstring& user,uint64_t deadline) {
    HANDLE native_token=nullptr;if(!WTSQueryUserToken(session,&native_token))return;
    Handle token(native_token);Impersonation impersonate(token.value);if(!impersonate.active)return;
    std::map<std::string,std::vector<policy::Share>> shares;
    std::set<std::string> servers;
    policy::Share preferred;
    if(policy::uncShare(request.preferred_share(),&preferred)) {
        shares[lower(preferred.server)].push_back(preferred);servers.insert(lower(preferred.server));
    }
    for(const auto& server:request.file_servers())servers.insert(lower(server));
    DWORD resume=0;
    for(unsigned page=0;page<4&&clockMs()<deadline;++page) {
        NetBuffer buffer;DWORD read=0,total=0;
        const auto status=NetUseEnum(nullptr,2,&buffer.value,64*1024,&read,&total,&resume);
        if(status!=NERR_Success&&status!=ERROR_MORE_DATA)break;
        const auto* uses=reinterpret_cast<USE_INFO_2*>(buffer.value);
        for(DWORD i=0;i<read&&servers.size()<policy::kMaxServers;++i) {
            if(uses[i].ui2_asg_type!=USE_DISKDEV)continue;
            policy::Share share;
            if(policy::uncShare(utf8(uses[i].ui2_remote),&share)) {
                const auto server=lower(share.server);servers.insert(server);
                if(shares[server].size()<8)shares[server].push_back(std::move(share));
            }
        }
        if(status!=ERROR_MORE_DATA)break;
    }
    DWORD credential_count=0;PCREDENTIALW* credentials=nullptr;
    if(CredEnumerateW(nullptr,0,&credential_count,&credentials)) {
        for(DWORD i=0;i<credential_count&&i<4096&&servers.size()<policy::kMaxServers;++i) {
            const auto* item=credentials[i];if(item->Type!=CRED_TYPE_DOMAIN_PASSWORD||!item->TargetName)continue;
            // Domain target name metadata only; never inspect a password blob.
            const auto server=common::network_resources::fileServerIdentity(utf8(item->TargetName));
            if(policy::serverName(server))servers.insert(lower(server));
        }
        CredFree(credentials);
    }
    std::vector<std::string> ordered(servers.begin(),servers.end());
    if(!preferred.server.empty()) {
        const auto first=std::find(ordered.begin(),ordered.end(),lower(preferred.server));
        if(first!=ordered.end())std::rotate(ordered.begin(),first,first+1);
    }
    unsigned visited=0;
    for(const auto& server:ordered) {
        if(clockMs()>=deadline||++visited>8||report->candidates_size()>=int(policy::kMaxCandidates))break;
        if(!preferred.server.empty()&&lower(preferred.server)!=server)continue;
        const auto ips=resolve(server);if(ips.empty())continue;
        // A multi-address host is accepted only when every advertised IPv4 is local.
        bool all_local=true;for(auto ip:ips)if(!localAdapter(*report,ip)){all_local=false;break;}
        if(!all_local)continue;
        const auto* adapter=localAdapter(*report,ips.front());if(!adapter)continue;
        auto& choices=shares[server];
        if(choices.empty()) {
            NetBuffer buffer;DWORD read=0,total=0,handle=0;
            const auto name=L"\\\\"+wide(server);
            const auto status=NetShareEnum(const_cast<LPWSTR>(name.c_str()),1,&buffer.value,32*1024,&read,&total,&handle);
            if(status==NERR_Success||status==ERROR_MORE_DATA) {
                const auto* rows=reinterpret_cast<SHARE_INFO_1*>(buffer.value);
                for(DWORD i=0;i<read&&choices.size()<8;++i) {
                    if((rows[i].shi1_type&0xffu)!=STYPE_DISKTREE)continue;
                    policy::Share share;
                    if(policy::uncShare("\\\\"+server+"\\"+utf8(rows[i].shi1_netname,255),&share))choices.push_back(std::move(share));
                }
            }
        }
        std::set<std::string> seen;
        for(const auto& share:choices) {
            if(report->candidates_size()>=int(policy::kMaxCandidates)||!seen.insert(lower(share.unc)).second)continue;
            if(!preferred.unc.empty()&&lower(share.unc)!=lower(preferred.unc))continue;
            auto* candidate=report->add_candidates();candidate->set_server(share.server);candidate->set_server_ip(addressText(ips.front()));
            candidate->set_share(share.unc);candidate->set_session_id(session);candidate->set_windows_user(utf8(user.c_str()));candidate->set_adapter_id(adapter->id());
        }
    }
}
void discoverCandidates(Report* report,const Request& request) {
    PWTS_SESSION_INFOW sessions=nullptr;DWORD count=0;
    if(!WTSEnumerateSessionsW(WTS_CURRENT_SERVER_HANDLE,0,1,&sessions,&count)) {note(report,"Windows user sessions unavailable");return;}
    const uint64_t deadline=clockMs()+15000;unsigned users=0;
    // Active sessions first; a disconnected user's valid mappings remain a fallback.
    for(unsigned pass=0;pass<2&&users<8&&report->candidates().empty();++pass)for(DWORD i=0;i<count&&users<8&&clockMs()<deadline;++i) {
        if((sessions[i].State==WTSActive)!=(pass==0))continue;
        const auto name=sessionName(sessions[i].SessionId);if(name.empty())continue;
        ++users;candidatesForSession(report,request,sessions[i].SessionId,name,deadline);
        if(!report->candidates().empty())break;
    }
    WTSFreeMemory(sessions);
    if(!users)note(report,"No logged-on Windows user; SMB testing needs that user's existing access");
    if(report->candidates().empty())note(report,"No accessible file-share candidate in the same local IPv4 subnet");
    else *report->mutable_target()=report->candidates(0);
}
void ping(const std::string& target,NetworkPingResult* result) {
    result->set_target(target);uint32_t ip=0;
    if(!policy::ipv4(target,&ip)||!policy::unicast(ip)){result->set_status(NetworkPingResult::NO_TARGET);return;}
    HANDLE handle=IcmpCreateFile();if(handle==INVALID_HANDLE_VALUE){result->set_status(NetworkPingResult::UNAVAILABLE);result->set_windows_error(GetLastError());return;}
    const char payload[]="Aspia network diagnostic";
    std::vector<uint8_t> reply(sizeof(ICMP_ECHO_REPLY)+sizeof(payload)+16);
    double sum=0,min=0,max=0;
    for(unsigned i=0;i<4;++i) {
        result->set_sent(result->sent()+1);
        const DWORD count=IcmpSendEcho(handle,htonl(ip),const_cast<char*>(payload),sizeof(payload),nullptr,reply.data(),static_cast<DWORD>(reply.size()),700);
        if(count) {
            const auto* echo=reinterpret_cast<const ICMP_ECHO_REPLY*>(reply.data());
            if(echo->Status==IP_SUCCESS){const double ms=echo->RoundTripTime;if(!result->received())min=ms;min=(std::min)(min,ms);max=(std::max)(max,ms);sum+=ms;result->set_received(result->received()+1);}
            else result->set_windows_error(echo->Status);
        } else result->set_windows_error(GetLastError());
    }
    IcmpCloseHandle(handle);
    result->set_status(result->received()?NetworkPingResult::SUCCESS:NetworkPingResult::NO_REPLY);
    if(result->received()){result->set_average_ms(sum/result->received());result->set_min_ms(min);result->set_max_ms(max);}
}
void failure(Transfer* result,DWORD error,const char* description) {
    result->set_windows_error(error);result->set_detail(description);
    result->set_status(error==ERROR_ACCESS_DENIED||error==ERROR_LOGON_FAILURE||error==ERROR_NETWORK_ACCESS_DENIED?Transfer::ACCESS_DENIED:
        error==WAIT_TIMEOUT||error==ERROR_TIMEOUT||error==ERROR_SEM_TIMEOUT||error==ERROR_WINHTTP_TIMEOUT?Transfer::TIMEOUT:Transfer::UNAVAILABLE);
}
void pattern(void* memory,size_t bytes,uint64_t offset,uint32_t seed) {
    auto* out=static_cast<uint32_t*>(memory);uint32_t state=seed^uint32_t(offset>>12)^0x9e3779b9u;if(!state)state=1;
    for(size_t i=0;i<bytes/sizeof(uint32_t);++i){state^=state<<13;state^=state>>17;state^=state<<5;out[i]=state;}
}
bool boundedIo(HANDLE file,bool writing,void* data,DWORD bytes,uint64_t offset,DWORD* error) {
    Handle event(CreateEventW(nullptr,TRUE,FALSE,nullptr));if(!event.valid()){*error=GetLastError();return false;}
    OVERLAPPED operation={};operation.hEvent=event.value;operation.Offset=DWORD(offset);operation.OffsetHigh=DWORD(offset>>32);
    DWORD transferred=0;const BOOL started=writing?WriteFile(file,data,bytes,&transferred,&operation):ReadFile(file,data,bytes,&transferred,&operation);
    if(!started&&GetLastError()!=ERROR_IO_PENDING){*error=GetLastError();return false;}
    if(!started) {
        const DWORD wait=WaitForSingleObject(event.value,5000);
        if(wait!=WAIT_OBJECT_0) {
            CancelIoEx(file,&operation);
            // Do not free an OVERLAPPED or buffer still referenced by an unresponsive driver.
            if(WaitForSingleObject(event.value,1000)!=WAIT_OBJECT_0)ExitProcess(ERROR_TIMEOUT);
            *error=wait==WAIT_TIMEOUT?ERROR_TIMEOUT:GetLastError();return false;
        }
    }
    if(!GetOverlappedResult(file,&operation,&transferred,FALSE)){*error=GetLastError();return false;}
    if(transferred!=bytes){*error=ERROR_HANDLE_EOF;return false;}
    return true;
}
bool directorySafe(HANDLE handle) {
    BY_HANDLE_FILE_INFORMATION info={};return GetFileInformationByHandle(handle,&info)&&
        (info.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY)&&!(info.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT);
}
void sample(Transfer* result,uint64_t now,uint64_t previous,uint64_t started,uint64_t bytes) {
    // Merge very short reads so fast links produce a useful time series, and
    // never discard the tail when a server fragments its HTTP responses.
    if(result->samples_size()) {
        auto* last=result->mutable_samples(result->samples_size()-1);
        if(last->duration_ms()<100||result->samples_size()>=512) {
            const auto begin=last->elapsed_ms()>=last->duration_ms()?last->elapsed_ms()-last->duration_ms():0;
            last->set_bytes(last->bytes()+bytes);last->set_elapsed_ms(now-started);
            last->set_duration_ms(static_cast<uint32_t>((std::max)(uint64_t(1),now-started-begin)));
            return;
        }
    }
    auto* point=result->add_samples();point->set_elapsed_ms(now-started);point->set_bytes(bytes);
    point->set_duration_ms(static_cast<uint32_t>((std::max)(uint64_t(1),now-previous)));
}
// Returns false only before any test payload is created, so another share of this
// same server may be considered. Existing files are never opened for writing.
bool smbTest(const NetworkDiagnosticTarget& target,Transfer* upload,Transfer* download) {
    policy::Share share;if(!policy::uncShare(target.share(),&share)){failure(upload,ERROR_INVALID_NAME,"Invalid test share");return false;}
    HANDLE native_token=nullptr;if(!WTSQueryUserToken(target.session_id(),&native_token)){failure(upload,GetLastError(),"Windows user session is unavailable");return false;}
    Handle token(native_token);Impersonation impersonate(token.value);
    if(!impersonate.active){failure(upload,GetLastError(),"Cannot use Windows user access");return false;}
    // DFS referrals can leave the selected local server/subnet even when the
    // original UNC spelling is local. Do not follow them for a LAN benchmark.
    NetBuffer share_info;
    const auto server=L"\\\\"+wide(share.server),share_name=wide(share.name);
    const DWORD share_status=NetShareGetInfo(const_cast<LPWSTR>(server.c_str()),
        const_cast<LPWSTR>(share_name.c_str()),1005,&share_info.value);
    if(share_status!=NERR_Success||!share_info.value) {
        failure(upload,share_status,"Cannot verify that the share is local to the selected server");return false;
    }
    if(reinterpret_cast<const SHARE_INFO_1005*>(share_info.value)->shi1005_flags&
        (SHI1005_FLAGS_DFS|SHI1005_FLAGS_DFS_ROOT)) {
        failure(upload,ERROR_NOT_SUPPORTED,"DFS shares are not used for a local network test");return false;
    }
    const auto root=wide(share.unc),directory=root+L"\\Aspia-NetTest";
    Handle root_handle(CreateFileW(root.c_str(),FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    if(!root_handle.valid()||!directorySafe(root_handle.value)){failure(upload,root_handle.valid()?ERROR_REPARSE_TAG_INVALID:GetLastError(),"Share root is unavailable or redirected");return false;}
    if(!CreateDirectoryW(directory.c_str(),nullptr)&&GetLastError()!=ERROR_ALREADY_EXISTS){failure(upload,GetLastError(),"Cannot create Aspia-NetTest directory");return false;}
    Handle directory_handle(CreateFileW(directory.c_str(),FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    if(!directory_handle.valid()||!directorySafe(directory_handle.value)){failure(upload,directory_handle.valid()?ERROR_REPARSE_TAG_INVALID:GetLastError(),"Test directory is unavailable or redirected");return false;}
    GUID id={};if(CoCreateGuid(&id)!=S_OK){failure(upload,ERROR_GEN_FAILURE,"Cannot create unique test identity");return false;}
    wchar_t guid[40]={};StringFromGUID2(id,guid,40);
    const auto path=directory+L"\\aspia-"+guid+L".tmp";
    Handle file(CreateFileW(path.c_str(),GENERIC_READ|GENERIC_WRITE|DELETE,0,nullptr,CREATE_NEW,
        FILE_FLAG_NO_BUFFERING|FILE_FLAG_WRITE_THROUGH|FILE_FLAG_OVERLAPPED|FILE_FLAG_DELETE_ON_CLOSE|FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    if(!file.valid()){failure(upload,GetLastError(),"Cannot create a temporary test file");return false;}
    BY_HANDLE_FILE_INFORMATION file_info={};
    if(!GetFileInformationByHandle(file.value,&file_info)||(file_info.dwFileAttributes&(FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_DIRECTORY))){failure(upload,ERROR_REPARSE_TAG_INVALID,"Unsafe temporary file");return true;}
    constexpr DWORD block=1024*1024;
    void* buffer=_aligned_malloc(block,65536);void* expected=_aligned_malloc(block,65536);
    struct Free {void* first;void* second;~Free(){_aligned_free(first);_aligned_free(second);}} free{buffer,expected};
    if(!buffer||!expected){failure(upload,ERROR_NOT_ENOUGH_MEMORY,"Test buffer unavailable");return true;}
    const uint32_t seed=GetTickCount()^GetCurrentProcessId();uint64_t started=clockMs(),previous=started,offset=0;
    while(offset<policy::kMaxLanBytes&&(offset==0||clockMs()-started<policy::kTransferMilliseconds)) {
        pattern(buffer,block,offset,seed);DWORD error=0;
        if(!boundedIo(file.value,true,buffer,block,offset,&error)){failure(upload,error,"SMB upload failed");break;}
        offset+=block;const uint64_t now=clockMs();sample(upload,now,previous,started,block);previous=now;
    }
    upload->set_bytes(offset);upload->set_elapsed_ms((std::max)(uint64_t(1),clockMs()-started));
    if(upload->status()==Transfer::NOT_RUN)upload->set_status(upload->elapsed_ms()<500?Transfer::TOO_SHORT:Transfer::SUCCESS);
    if(!offset){download->set_status(Transfer::NOT_RUN);return true;}
    const uint64_t uploaded=offset;started=clockMs();previous=started;offset=0;
    while(offset<uploaded&&(offset==0||clockMs()-started<policy::kTransferMilliseconds)) {
        DWORD error=0;if(!boundedIo(file.value,false,buffer,block,offset,&error)){failure(download,error,"SMB download failed");break;}
        pattern(expected,block,offset,seed);
        if(std::memcmp(buffer,expected,block)){failure(download,ERROR_CRC,"Test file verification failed");break;}
        offset+=block;const uint64_t now=clockMs();sample(download,now,previous,started,block);previous=now;
    }
    download->set_bytes(offset);download->set_elapsed_ms((std::max)(uint64_t(1),clockMs()-started));
    if(download->status()==Transfer::NOT_RUN)download->set_status(download->elapsed_ms()<500?Transfer::TOO_SHORT:Transfer::SUCCESS);
    return true;
}
bool internetUrl(Report* report,std::wstring* host,std::wstring* path,INTERNET_PORT* port) {
    const auto configured=SystemSettings().updateServer();
    const std::wstring base(reinterpret_cast<const wchar_t*>(configured.data()),configured.size());
    if(base.empty()||base.size()>2048||base.find_first_of(L"\r\n\t?#")!=std::wstring::npos||base.find(L'\0')!=std::wstring::npos)return false;
    URL_COMPONENTS parts={};parts.dwStructSize=sizeof(parts);parts.dwHostNameLength=DWORD(-1);parts.dwUrlPathLength=DWORD(-1);
    parts.dwUserNameLength=DWORD(-1);parts.dwPasswordLength=DWORD(-1);parts.dwExtraInfoLength=DWORD(-1);
    if(!WinHttpCrackUrl(base.c_str(),static_cast<DWORD>(base.size()),0,&parts)||parts.nScheme!=INTERNET_SCHEME_HTTPS||
        parts.dwUserNameLength||parts.dwPasswordLength||parts.dwExtraInfoLength||!parts.dwHostNameLength)return false;
    host->assign(parts.lpszHostName,parts.dwHostNameLength);*port=parts.nPort;
    const auto hostname=lower(utf8(host->c_str(),255));
    if(hostname=="update.aspia.net"||hostname=="update.aspia.net."||hostname.empty())return false;
    path->assign(parts.lpszUrlPath,parts.dwUrlPathLength);
    while(!path->empty()&&path->back()==L'/')path->pop_back();
    *path+=L"/network-test.bin";
    std::wstring url=L"https://"+*host;if(*port!=INTERNET_DEFAULT_HTTPS_PORT)url+=L":"+std::to_wstring(*port);
    url+=*path;report->set_internet_url(utf8(url.c_str(),2300));
    for(auto ip:resolve(hostname)) {
        bool local=localAdapter(*report,ip)!=nullptr;
        for(const auto& adapter:report->adapters())for(const auto& address:adapter.addresses()) {
            uint32_t own=0;if(policy::ipv4(address.address(),&own)&&own==ip)local=true;
        }
        if(local){report->set_internet_is_local(true);break;}
    }
    return true;
}
void internetDownload(Report* report,const std::wstring& host,const std::wstring& path,INTERNET_PORT port) {
    auto* result=report->mutable_internet_download();
    const uint64_t deadline=clockMs()+10000;
    HttpHandle session(WinHttpOpen(L"Aspia-Network-Diagnostics/1",WINHTTP_ACCESS_TYPE_NO_PROXY,
        WINHTTP_NO_PROXY_NAME,WINHTTP_NO_PROXY_BYPASS,0));
    if(!session.value){failure(result,GetLastError(),"HTTPS session unavailable");return;}
    WinHttpSetTimeouts(session.value,2000,2000,2000,2000);
    DWORD protocols=WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
    if(!WinHttpSetOption(session.value,WINHTTP_OPTION_SECURE_PROTOCOLS,&protocols,sizeof(protocols))) {
        failure(result,GetLastError(),"TLS 1.2 unavailable; check Windows updates");return;
    }
    HttpHandle connection(WinHttpConnect(session.value,host.c_str(),port,0));
    if(!connection.value){failure(result,GetLastError(),"Update server connection failed");return;}
    HttpHandle request(WinHttpOpenRequest(connection.value,L"GET",path.c_str(),nullptr,WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES,WINHTTP_FLAG_SECURE|WINHTTP_FLAG_REFRESH));
    if(!request.value){failure(result,GetLastError(),"HTTPS request unavailable");return;}
    DWORD disable=WINHTTP_DISABLE_REDIRECTS|WINHTTP_DISABLE_COOKIES,logon=WINHTTP_AUTOLOGON_SECURITY_LEVEL_HIGH;
    if(!WinHttpSetOption(request.value,WINHTTP_OPTION_DISABLE_FEATURE,&disable,sizeof(disable))||
       !WinHttpSetOption(request.value,WINHTTP_OPTION_AUTOLOGON_POLICY,&logon,sizeof(logon))) {
        failure(result,GetLastError(),"Cannot restrict HTTPS request");return;
    }
    const wchar_t headers[]=L"Accept-Encoding: identity\r\nCache-Control: no-cache\r\nPragma: no-cache\r\nRange: bytes=0-33554431\r\n";
    if(!WinHttpSendRequest(request.value,headers,DWORD(-1),WINHTTP_NO_REQUEST_DATA,0,0,0)) {
        failure(result,GetLastError(),"Update server download failed");return;
    }
    if(clockMs()>=deadline){failure(result,ERROR_TIMEOUT,"Update server connection timed out");return;}
    const auto remaining=static_cast<int>((std::min)(uint64_t(2000),deadline-clockMs()));
    WinHttpSetTimeouts(request.value,remaining,remaining,remaining,remaining);
    if(!WinHttpReceiveResponse(request.value,nullptr)){failure(result,GetLastError(),"Update server response failed");return;}
    DWORD status=0,size=sizeof(status);
    if(!WinHttpQueryHeaders(request.value,WINHTTP_QUERY_STATUS_CODE|WINHTTP_QUERY_FLAG_NUMBER,WINHTTP_HEADER_NAME_BY_INDEX,&status,&size,WINHTTP_NO_HEADER_INDEX)||
       (status!=200&&status!=206)) {
        failure(result,status==404?ERROR_FILE_NOT_FOUND:ERROR_INVALID_DATA,"network-test.bin is unavailable on the update server");return;
    }
    wchar_t encoding[128]={};size=sizeof(encoding);
    if(WinHttpQueryHeaders(request.value,WINHTTP_QUERY_CONTENT_ENCODING,WINHTTP_HEADER_NAME_BY_INDEX,encoding,&size,WINHTTP_NO_HEADER_INDEX)&&
       lower(utf8(encoding))!="identity"&&encoding[0]) {
        failure(result,ERROR_INVALID_DATA,"Compressed HTTP content is unsuitable for a speed test");return;
    }
    wchar_t type[256]={};size=sizeof(type);
    if(WinHttpQueryHeaders(request.value,WINHTTP_QUERY_CONTENT_TYPE,WINHTTP_HEADER_NAME_BY_INDEX,type,&size,WINHTTP_NO_HEADER_INDEX)) {
        const auto text=lower(utf8(type));
        if(text.rfind("text/",0)==0||text.find("html")!=std::string::npos||text.find("json")!=std::string::npos){failure(result,ERROR_INVALID_DATA,"Update server returned a page instead of test data");return;}
    }
    std::vector<uint8_t> buffer(64*1024);const uint64_t started=clockMs();uint64_t previous=started,bytes=0;
    while(bytes<policy::kMaxInternetBytes&&clockMs()<deadline&&(bytes==0||clockMs()-started<5000)) {
        const auto read_timeout=static_cast<int>((std::max)(uint64_t(1),(std::min)(uint64_t(2000),deadline-clockMs())));
        WinHttpSetTimeouts(request.value,read_timeout,read_timeout,read_timeout,read_timeout);
        const DWORD wanted=static_cast<DWORD>((std::min)(uint64_t(buffer.size()),policy::kMaxInternetBytes-bytes));DWORD read=0;
        if(!WinHttpReadData(request.value,buffer.data(),wanted,&read)){failure(result,GetLastError(),"Update server transfer interrupted");break;}
        if(!read)break;
        bytes+=read;const uint64_t now=clockMs();sample(result,now,previous,started,read);previous=now;
    }
    result->set_bytes(bytes);result->set_elapsed_ms((std::max)(uint64_t(1),clockMs()-started));
    if(result->status()==Transfer::NOT_RUN) {
        if(!bytes)failure(result,ERROR_HANDLE_EOF,"Update server returned no test data");
        else result->set_status(result->elapsed_ms()<500||bytes<256*1024?Transfer::TOO_SHORT:Transfer::SUCCESS);
    }
}
} // namespace
Report collectWindowsNetworkDiagnostics(const Request& request) {
    Report report;report.set_collected_at(utcNow());report.set_computer_name(base::utf8FromUtf16(base::SysInfo::computerName()));
    report.set_status(Report::UNAVAILABLE);
    if(!validRequest(request)){note(&report,"Invalid network diagnostic request");return report;}
    Winsock winsock;if(!winsock.ready){note(&report,"Windows networking unavailable");return report;}
    adapters(&report);if(report.adapters().empty())return report;
    report.set_status(Report::SUCCESS);discoverCandidates(&report,request);
    std::wstring internet_host,internet_path;INTERNET_PORT internet_port=0;
    const bool configured=internetUrl(&report,&internet_host,&internet_path,&internet_port);
    if(request.action()==Request::SNAPSHOT)return report;
    report.set_test_started_at(utcNow());
    const NetworkDiagnosticAdapter* adapter=nullptr;
    for(const auto& entry:report.adapters())if(entry.id()==report.target().adapter_id()){adapter=&entry;break;}
    if(!adapter)for(const auto& entry:report.adapters())if(entry.up()&&entry.physical()&&!entry.gateways().empty()){adapter=&entry;break;}
    ping(adapter&&!adapter->gateways().empty()?adapter->gateways(0):std::string(),report.mutable_gateway_ping());
    ping(report.target().server_ip(),report.mutable_server_ping());
    if(request.test_lan()) {
        if(report.candidates().empty()) {
            report.mutable_upload()->set_status(Transfer::NO_TARGET);report.mutable_download()->set_status(Transfer::NO_TARGET);
        } else {
            const auto chosen_server=report.target().server_ip();unsigned tried=0;
            for(const auto& candidate:report.candidates()) {
                if(candidate.server_ip()!=chosen_server||++tried>4)continue;
                *report.mutable_target()=candidate;report.mutable_upload()->Clear();report.mutable_download()->Clear();
                // Recheck resolution immediately before a mutating operation. A changed
                // or mixed-local/WAN answer is never silently accepted.
                const auto resolved=resolve(candidate.server());uint32_t expected=0;
                bool local=policy::ipv4(chosen_server,&expected)&&!resolved.empty();
                for(auto ip:resolved)if(!localAdapter(report,ip)||ip!=expected)local=false;
                if(!local){failure(report.mutable_upload(),ERROR_BAD_NETPATH,"File server address changed before the test");break;}
                if(smbTest(candidate,report.mutable_upload(),report.mutable_download()))break;
            }
        }
    }
    if(request.test_internet()) {
        if(configured)internetDownload(&report,internet_host,internet_path,internet_port);
        else {report.mutable_internet_download()->set_status(Transfer::NO_TARGET);note(&report,"A custom HTTPS update server is required for the download test");}
    }
    if(request.test_lan()&&(report.upload().status()!=Transfer::SUCCESS||report.download().status()!=Transfer::SUCCESS))report.set_status(Report::PARTIAL);
    if(request.test_internet()&&report.internet_download().status()!=Transfer::SUCCESS)report.set_status(Report::PARTIAL);
    if(report.server_ping().status()!=NetworkPingResult::SUCCESS||report.gateway_ping().status()!=NetworkPingResult::SUCCESS)report.set_status(Report::PARTIAL);
    report.set_collected_at(utcNow());
    if(report.ByteSizeLong()>policy::kMaxResponseBytes){report.Clear();report.set_collected_at(utcNow());report.set_computer_name(base::utf8FromUtf16(base::SysInfo::computerName()));report.set_status(Report::UNAVAILABLE);note(&report,"Network diagnostic response exceeded its limit");}
    return report;
}
int runWindowsNetworkDiagnosticsSelfTest() {
    // Native smoke test deliberately performs no DNS, ICMP, HTTP or SMB operations.
    Winsock winsock;if(!winsock.ready)return 1;
    Report report;adapters(&report);
    if(report.adapters_size()>int(policy::kMaxAdapters)||report.ByteSizeLong()>policy::kMaxResponseBytes)return 2;
    for(const char* path:{"C:\\Data","\\\\?\\C:\\Data","\\\\files\\C$","\\\\files\\Data\\file"}) {
        Request request;request.set_action(Request::RUN_TEST);request.set_test_lan(true);request.set_preferred_share(path);
        if(validRequest(request))return 3;
    }
    Request oversized;for(unsigned i=0;i<policy::kMaxServers+1;++i)oversized.add_file_servers("files");if(validRequest(oversized))return 4;
    std::vector<uint32_t> first(256),second(256);
    pattern(first.data(),first.size()*sizeof(uint32_t),0,17);
    pattern(second.data(),second.size()*sizeof(uint32_t),0,17);
    if(first!=second)return 5;
    pattern(second.data(),second.size()*sizeof(uint32_t),1024*1024,17);
    if(first==second)return 6;
    Transfer samples;
    for(unsigned i=1;i<=600;++i)sample(&samples,i*100,(i-1)*100,0,1024);
    uint64_t bytes=0;
    for(const auto& entry:samples.samples())bytes+=entry.bytes();
    if(bytes!=600*1024||samples.samples_size()>512||samples.samples(samples.samples_size()-1).elapsed_ms()!=60000)return 7;
    std::cout<<"network-diagnostics-native: bounded adapter snapshot and target validation passed (no network tests executed)"<<std::endl;
    return 0;
}
} // namespace host
#endif
