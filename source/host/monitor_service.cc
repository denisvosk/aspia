// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#include "host/monitor_service.h"
#include "proto/common.pb.h"
#include "base/logging.h"
#include "build/build_config.h"
#include "common/monitor_journal.h"
#include "base/crypto/os_crypt.h"
#include "base/files/base_paths.h"
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QUuid>
#include <QFile>
#include <iostream>
#include <algorithm>
#include <chrono>
#include <limits>
#include <memory>
#include <vector>
#if defined(OS_WIN)
#include "base/win/session_info.h"
#include "proto/router_peer.pb.h"
#include <Windows.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <netioapi.h>
#include <sddl.h>
#include <aclapi.h>
#include <wtsapi32.h>
#endif
namespace host {
namespace {
using Snapshot=proto::system_info::MonitoringSnapshot;
using Record=proto::system_info::MonitoringRecord;
using Event=proto::system_info::MonitoringEvent;
using Clock=std::chrono::steady_clock;
QByteArray protect(const QByteArray& data) {
    std::string out;
    return base::OSCrypt::encryptString(std::string_view(data.constData(),size_t(data.size())),&out)?QByteArray::fromStdString(out):QByteArray();
}
QByteArray unprotect(const QByteArray& data) {
    std::string out;
    return base::OSCrypt::decryptString(std::string_view(data.constData(),size_t(data.size())),&out)?QByteArray::fromStdString(out):QByteArray();
}
#if defined(OS_WIN)
struct MonitoringHandle {
    HANDLE value = INVALID_HANDLE_VALUE;
    ~MonitoringHandle() { if (value != INVALID_HANDLE_VALUE) CloseHandle(value); }
};
struct MonitoringSecurity {
    PSECURITY_DESCRIPTOR value = nullptr;
    ~MonitoringSecurity() { if (value) LocalFree(value); }
};

bool monitoringPathMatches(HANDLE handle, const std::filesystem::path& path)
{
    wchar_t actual[32768]{};
    const DWORD length = GetFinalPathNameByHandleW(handle, actual, 32768,
        FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (!length || length >= 32768) return false;
    const std::wstring expected = L"\\\\?\\" + path.lexically_normal().native();
    return CompareStringOrdinal(actual, -1, expected.c_str(), -1, TRUE) == CSTR_EQUAL;
}

// Never take ownership of a user-precreated object. A protected DACL is checked as
// well as the owner: restricting just the parent cannot repair protected child ACLs.
bool trustedMonitoringOwner(HANDLE handle, bool* private_acl, bool allow_installer_owner = false)
{
    *private_acl = false;
    PSID owner = nullptr;
    PACL dacl = nullptr;
    MonitoringSecurity security;
    if (GetSecurityInfo(handle, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
        &owner, nullptr, &dacl, nullptr, &security.value) != ERROR_SUCCESS || !owner) return false;
    bool trusted = IsWellKnownSid(owner, WinLocalSystemSid) || IsWellKnownSid(owner, WinBuiltinAdministratorsSid);
    if (!trusted && allow_installer_owner)
    {
        // System roots can legitimately be owned by Windows Modules Installer. Resolve
        // its local service SID instead of accepting arbitrary user/service owners.
        BYTE sid[SECURITY_MAX_SID_SIZE]{};
        wchar_t domain[256]{};
        DWORD sid_bytes = sizeof(sid), domain_chars = 256;
        SID_NAME_USE use{};
        trusted = LookupAccountNameW(nullptr, L"NT SERVICE\\TrustedInstaller", sid, &sid_bytes,
            domain, &domain_chars, &use) && EqualSid(owner, sid);
    }
    if (!trusted) return false;
    SECURITY_DESCRIPTOR_CONTROL control = 0;
    DWORD revision = 0;
    if (!dacl || !GetSecurityDescriptorControl(security.value, &control, &revision) ||
        !(control & SE_DACL_PROTECTED)) return true;
    bool system = false, administrators = false;
    for (DWORD i = 0; i < dacl->AceCount; ++i)
    {
        void* raw = nullptr;
        if (!GetAce(dacl, i, &raw)) return true;
        const auto* header = static_cast<const ACE_HEADER*>(raw);
        if (header->AceType != ACCESS_ALLOWED_ACE_TYPE) return true;
        const auto* ace = static_cast<const ACCESS_ALLOWED_ACE*>(raw);
        PSID sid = const_cast<DWORD*>(&ace->SidStart);
        if ((ace->Mask & FILE_ALL_ACCESS) != FILE_ALL_ACCESS || (header->AceFlags & INHERIT_ONLY_ACE)) return true;
        if (IsWellKnownSid(sid, WinLocalSystemSid)) system = true;
        else if (IsWellKnownSid(sid, WinBuiltinAdministratorsSid)) administrators = true;
        else return true;
    }
    *private_acl = system && administrators;
    return true;
}

bool secureMonitoringFile(const std::filesystem::path& path, PACL dacl)
{
    MonitoringHandle file{CreateFileW(path.c_str(), READ_CONTROL | FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr)};
    BY_HANDLE_FILE_INFORMATION info{};
    bool private_acl = false;
    if (file.value == INVALID_HANDLE_VALUE || !GetFileInformationByHandle(file.value, &info) ||
        info.nNumberOfLinks != 1 ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
        !monitoringPathMatches(file.value, path) || !trustedMonitoringOwner(file.value, &private_acl)) return false;
    if (private_acl) return true;
    // A formerly permissive file may still have an untrusted open reader/writer. Obtain
    // an exclusive handle before repairing its ACL so that handle cannot observe new data.
    CloseHandle(file.value);
    file.value = CreateFileW(path.c_str(), READ_CONTROL | WRITE_DAC | FILE_READ_ATTRIBUTES,
        0, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file.value == INVALID_HANDLE_VALUE || !GetFileInformationByHandle(file.value, &info) ||
        info.nNumberOfLinks != 1 ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
        !monitoringPathMatches(file.value, path) || !trustedMonitoringOwner(file.value, &private_acl)) return false;
    if (SetSecurityInfo(file.value, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
        nullptr, nullptr, dacl, nullptr) != ERROR_SUCCESS) return false;
    return trustedMonitoringOwner(file.value, &private_acl) && private_acl;
}

// Pin all ancestors and the final directory. Only SYSTEM/Admin-owned existing objects
// may be reused; each child must be an ordinary single-link file with a private DACL.
HANDLE secureDirectory(const std::filesystem::path& path, std::vector<HANDLE>* ancestors)
{
    std::filesystem::path program_data;
    if (!base::BasePaths::commonAppData(&program_data) ||
        path.parent_path().lexically_normal() != program_data.lexically_normal()) return INVALID_HANDLE_VALUE;
    const auto drive = path.root_name().native();
    if (!path.is_absolute() || drive.size() != 2 || drive[1] != L':' ||
        GetDriveTypeW(path.root_path().c_str()) != DRIVE_FIXED) return INVALID_HANDLE_VALUE;
    std::filesystem::path parent = path.root_path();
    const auto relative = path.parent_path().lexically_relative(parent);
    std::vector<std::filesystem::path> paths{parent};
    for (const auto& part : relative) { parent /= part; paths.push_back(parent); }
    for (const auto& component : paths)
    {
        MonitoringHandle handle{CreateFileW(component.c_str(), READ_CONTROL | FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE,
            nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr)};
        BY_HANDLE_FILE_INFORMATION info{};
        bool private_acl = false;
        if (handle.value == INVALID_HANDLE_VALUE || !GetFileInformationByHandle(handle.value, &info) ||
            !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
            !monitoringPathMatches(handle.value, component) ||
            !trustedMonitoringOwner(handle.value, &private_acl, true)) return INVALID_HANDLE_VALUE;
        ancestors->push_back(handle.value); handle.value = INVALID_HANDLE_VALUE;
    }
    MonitoringSecurity security;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
        L"O:BAG:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)", SDDL_REVISION_1, &security.value, nullptr)) return INVALID_HANDLE_VALUE;
    SECURITY_ATTRIBUTES attributes{sizeof(attributes), security.value, FALSE};
    if (!CreateDirectoryW(path.c_str(), &attributes) && GetLastError() != ERROR_ALREADY_EXISTS) return INVALID_HANDLE_VALUE;
    MonitoringHandle directory{CreateFileW(path.c_str(), READ_CONTROL | WRITE_DAC | FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr)};
    BY_HANDLE_FILE_INFORMATION info{};
    bool private_acl = false;
    BOOL present = FALSE, defaulted = FALSE;
    PACL dacl = nullptr;
    if (directory.value == INVALID_HANDLE_VALUE || !GetFileInformationByHandle(directory.value, &info) ||
        !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
        !monitoringPathMatches(directory.value, path) || !trustedMonitoringOwner(directory.value, &private_acl) ||
        !GetSecurityDescriptorDacl(security.value, &present, &dacl, &defaulted) || !present || !dacl)
        return INVALID_HANDLE_VALUE;
    if (SetSecurityInfo(directory.value, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
        nullptr, nullptr, dacl, nullptr) != ERROR_SUCCESS ||
        !trustedMonitoringOwner(directory.value, &private_acl) || !private_acl) return INVALID_HANDLE_VALUE;
    WIN32_FIND_DATAW entry{};
    HANDLE raw = FindFirstFileExW((path / L"*").c_str(), FindExInfoBasic, &entry, FindExSearchNameMatch, nullptr, 0);
    if (raw == INVALID_HANDLE_VALUE)
    {
        if (GetLastError() != ERROR_FILE_NOT_FOUND) return INVALID_HANDLE_VALUE;
    }
    else
    {
        struct Search { HANDLE value; ~Search() { FindClose(value); } } search{raw};
        unsigned entries = 0;
        do
        {
            const std::wstring name(entry.cFileName);
            if (name == L"." || name == L"..") continue;
            if (++entries > 512 || name.find_first_of(L"\\/:") != std::wstring::npos ||
                (entry.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
                !secureMonitoringFile(path / name, dacl)) return INVALID_HANDLE_VALUE;
        } while (FindNextFileW(search.value, &entry));
        if (GetLastError() != ERROR_NO_MORE_FILES) return INVALID_HANDLE_VALUE;
    }
    const HANDLE result = directory.value;
    directory.value = INVALID_HANDLE_VALUE;
    return result;
}
// The native release probe only creates unique private siblings of production data.
// It exercises real Windows ownership/sharing behavior without changing production ACLs.
bool monitoringDirectorySelfTest()
{
    std::filesystem::path program_data;
    if (!base::BasePaths::commonAppData(&program_data)) return false;
    const auto name = L"AspiaMonitoring-Test-" + QUuid::createUuid().toString(QUuid::WithoutBraces).toStdWString();
    const auto good = program_data / name;
    const auto untrusted = program_data / (name + L"-owner");
    const auto child = good / L"state.test";
    const auto alias = good / L"alias.test";
    if (GetFileAttributesW(good.c_str()) != INVALID_FILE_ATTRIBUTES ||
        GetFileAttributesW(untrusted.c_str()) != INVALID_FILE_ATTRIBUTES) return false;
    struct RemoveProbe {
        std::filesystem::path good, untrusted, child, alias;
        ~RemoveProbe() {
            DeleteFileW(alias.c_str()); DeleteFileW(child.c_str());
            RemoveDirectoryW(good.c_str()); RemoveDirectoryW(untrusted.c_str());
        }
    } remove{good, untrusted, child, alias};
    auto secure = [](const std::filesystem::path& path) {
        struct Ancestors { std::vector<HANDLE> handles; ~Ancestors() {for(auto h : handles) CloseHandle(h);} } ancestors;
        MonitoringHandle directory{secureDirectory(path, &ancestors.handles)};
        return directory.value != INVALID_HANDLE_VALUE;
    };
    if (!secure(good)) return false;
    MonitoringSecurity permissive;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
        L"O:BAG:BAD:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;GR;;;WD)", SDDL_REVISION_1, &permissive.value, nullptr)) return false;
    SECURITY_ATTRIBUTES attributes{sizeof(attributes), permissive.value, FALSE};
    {
        MonitoringHandle file{CreateFileW(child.c_str(), GENERIC_WRITE, 0, &attributes,
            CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr)};
        if (file.value == INVALID_HANDLE_VALUE) return false;
        DWORD written = 0;
        if (!WriteFile(file.value, "probe", 5, &written, nullptr) || written != 5) return false;
    }
    {
        MonitoringHandle reader{CreateFileW(child.c_str(), GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr)};
        if (reader.value == INVALID_HANDLE_VALUE || secure(good)) return false;
    }
    if (!secure(good)) return false;
    {
        MonitoringHandle file{CreateFileW(child.c_str(), READ_CONTROL, FILE_SHARE_READ,
            nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr)};
        bool private_acl = false;
        if (file.value == INVALID_HANDLE_VALUE || !trustedMonitoringOwner(file.value, &private_acl) || !private_acl) return false;
    }
    if (!CreateHardLinkW(alias.c_str(), child.c_str(), nullptr) || secure(good)) return false;
    if (!DeleteFileW(alias.c_str()) || !secure(good)) return false;

    // Assign the current individual user as owner only when creating the negative
    // fixture. Existing production objects are never taken over by the service.
    MonitoringHandle token;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token.value)) return false;
    DWORD needed = 0;
    GetTokenInformation(token.value, TokenUser, nullptr, 0, &needed);
    if (!needed || needed > 65536) return false;
    std::vector<BYTE> user(needed);
    if (!GetTokenInformation(token.value, TokenUser, user.data(), needed, &needed)) return false;
    const auto* token_user = reinterpret_cast<const TOKEN_USER*>(user.data());
    if (IsWellKnownSid(token_user->User.Sid, WinLocalSystemSid)) return true; // CI normally runs as an elevated user.
    LPWSTR user_sid = nullptr;
    if (!ConvertSidToStringSidW(token_user->User.Sid, &user_sid)) return false;
    const std::wstring descriptor = L"O:" + std::wstring(user_sid) + L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)";
    LocalFree(user_sid);
    MonitoringSecurity owned;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(descriptor.c_str(), SDDL_REVISION_1, &owned.value, nullptr)) return false;
    SECURITY_ATTRIBUTES owner_attributes{sizeof(owner_attributes), owned.value, FALSE};
    if (!CreateDirectoryW(untrusted.c_str(), &owner_attributes) || secure(untrusted)) return false;
    return true;
}
uint64_t fileTicks(FILETIME t){return (uint64_t(t.dwHighDateTime)<<32)|t.dwLowDateTime;}
struct Counters {
    uint64_t idle=0,kernel=0,user=0;
    bool cpu=false;
    std::map<uint64_t,std::pair<uint64_t,uint64_t>> network;
};
Snapshot sampleNative(Counters& previous, uint32_t elapsed) {
    Snapshot out;out.set_time_utc(QDateTime::currentSecsSinceEpoch());out.set_duration_ms(elapsed);out.set_uptime_ms(GetTickCount64());
    FILETIME idle{},kernel{},user{};
    if(GetSystemTimes(&idle,&kernel,&user)) {
        const auto i=fileTicks(idle),k=fileTicks(kernel),u=fileTicks(user);
        if(previous.cpu && k>=previous.kernel && u>=previous.user && i>=previous.idle) {
            const auto total=k-previous.kernel+u-previous.user, waiting=i-previous.idle;
            if(total && waiting<=total) {out.set_cpu_known(true);out.set_cpu_permille(uint32_t((total-waiting)*1000/total));out.set_cpu_peak_permille(out.cpu_permille());}
        }
        previous.idle=i;previous.kernel=k;previous.user=u;previous.cpu=true;
    }
    MEMORYSTATUSEX memory{};memory.dwLength=sizeof(memory);
    if(GlobalMemoryStatusEx(&memory)){out.set_ram_total(memory.ullTotalPhys);out.set_ram_used(memory.ullTotalPhys-memory.ullAvailPhys);}
    PMIB_IF_TABLE2 table=nullptr;std::map<uint64_t,std::pair<uint64_t,uint64_t>> network;
    if(GetIfTable2(&table)==NO_ERROR && table) {
        out.set_network_known(!previous.network.empty());
        for(ULONG j=0;j<table->NumEntries && out.network_size()<32;++j) {
            const auto& row=table->Table[j];
            // Physical connected Ethernet/Wi-Fi only: avoid VPN/virtual double counting.
            if(row.OperStatus!=IfOperStatusUp || !row.InterfaceAndOperStatusFlags.HardwareInterface ||
               (row.Type!=IF_TYPE_ETHERNET_CSMACD && row.Type!=IF_TYPE_IEEE80211))continue;
            const auto id=row.InterfaceLuid.Value;network[id]={row.InOctets,row.OutOctets};
            auto old=previous.network.find(id);
            if(old==previous.network.end() || row.InOctets<old->second.first || row.OutOctets<old->second.second || !elapsed)continue;
            auto* item=out.add_network();item->set_adapter(id);
            item->set_name(QString::fromWCharArray(row.Alias).toUtf8().toStdString());
            item->set_rx_bytes(row.InOctets-old->second.first);item->set_tx_bytes(row.OutOctets-old->second.second);
            item->set_rx_peak_bps(item->rx_bytes()*1000/elapsed);item->set_tx_peak_bps(item->tx_bytes()*1000/elapsed);
        }
        FreeMibTable(table);
    }
    previous.network=std::move(network);
    PWTS_SESSION_INFOW sessions=nullptr;DWORD count=0;
    if(WTSEnumerateSessionsW(WTS_CURRENT_SERVER_HANDLE,0,1,&sessions,&count)) {
        for(DWORD j=0;j<count && out.sessions_size()<32;++j) {
            if(sessions[j].SessionId==0 || sessions[j].State==WTSListen || sessions[j].State==WTSDown)continue;
            base::win::SessionInfo info(sessions[j].SessionId);if(!info.isValid())continue;
            auto* item=out.add_sessions();item->set_session_id(sessions[j].SessionId);item->set_user_name(info.userName());
            if(info.userName().empty())item->set_desktop_state(proto::HostStatus::DESKTOP_SIGNED_OUT);
            else if(info.connectState()==base::win::SessionInfo::ConnectState::DISCONNECTED)item->set_desktop_state(proto::HostStatus::DESKTOP_DISCONNECTED);
            else if(info.connectState()==base::win::SessionInfo::ConnectState::ACTIVE && info.isLockStateKnown())
                item->set_desktop_state(info.isUserLocked()?proto::HostStatus::DESKTOP_LOCKED:proto::HostStatus::DESKTOP_UNLOCKED);
        }
        WTSFreeMemory(sessions);
    }
    return out;
}
#endif
void accumulate(Snapshot& minute,const Snapshot& now,unsigned slot) {
    minute.set_time_utc(now.time_utc());minute.set_duration_ms(minute.duration_ms()+now.duration_ms());
    minute.set_ram_total(now.ram_total());minute.set_ram_used(now.ram_used());minute.set_uptime_ms(now.uptime_ms());
    minute.set_cpu_peak_permille(std::max(minute.cpu_peak_permille(),now.cpu_permille()));
    minute.set_network_known(minute.network_known()||now.network_known());
    for(const auto& session:now.sessions()) {
        proto::system_info::MonitoringSession* dest=nullptr;
        for(auto& candidate:*minute.mutable_sessions())if(candidate.session_id()==session.session_id()){dest=&candidate;break;}
        if(!dest)dest=minute.add_sessions();
        const auto observed=dest->observed_5s(),input=dest->input_5s();*dest=session;
        dest->set_observed_5s(observed | (session.input_known()?(1U<<slot):0));
        dest->set_input_5s(input | (session.input_known() && session.idle_ms()<5000?(1U<<slot):0));
    }
    for(const auto& item:now.network()) {
        proto::system_info::MonitoringNetwork* dest=nullptr;
        for(auto& candidate:*minute.mutable_network())if(candidate.adapter()==item.adapter()){dest=&candidate;break;}
        if(!dest){dest=minute.add_network();dest->set_adapter(item.adapter());dest->set_name(item.name());}
        dest->set_rx_bytes(dest->rx_bytes()+item.rx_bytes());dest->set_tx_bytes(dest->tx_bytes()+item.tx_bytes());
        dest->set_rx_peak_bps(std::max(dest->rx_peak_bps(),item.rx_peak_bps()));dest->set_tx_peak_bps(std::max(dest->tx_peak_bps(),item.tx_peak_bps()));
    }
}
}
MonitorService& MonitorService::instance(){static MonitorService service;return service;}
MonitorService::~MonitorService(){stop();}
void MonitorService::start(){std::lock_guard<std::mutex>lock(mutex_);if(!stopping_ || thread_.joinable())return;stopping_=false;
    try { thread_=std::thread([this]{
        try { run(); } catch (...) {
            std::deque<Query> pending;
            {std::lock_guard<std::mutex> lock(mutex_);stopping_=true;pending.swap(queries_);}
            LOG(LS_ERROR) << "Monitoring worker stopped; remote access remains available";
            for(auto& query:pending)if(query.callback){Report r;r.set_status(Report::UNAVAILABLE);r.set_note("Monitoring worker stopped after an internal error");query.callback(std::move(r));}
        }
    }); } catch (...) { stopping_=true;LOG(LS_ERROR) << "Could not start monitoring worker"; }
}
void MonitorService::stop(){ {std::lock_guard<std::mutex>lock(mutex_);stopping_=true;}wake_.notify_all();if(thread_.joinable())thread_.join();}
bool MonitorService::request(Request request,uint32_t session,Callback callback){
    std::lock_guard<std::mutex>lock(mutex_);if(stopping_||queries_.size()>=4)return false;
    queries_.push_back({std::move(request),session,std::move(callback)});wake_.notify_one();return true;
}
void MonitorService::observeInput(uint32_t session,bool known,uint64_t idle){
    std::lock_guard<std::mutex>lock(mutex_);if(stopping_)return;
    const auto now=Clock::now();
    for(auto i=inputs_.begin();i!=inputs_.end();)if(now-i->second.received>std::chrono::minutes(1))i=inputs_.erase(i);else ++i;
    if(inputs_.size()>=64 && inputs_.find(session)==inputs_.end())return;
    inputs_[session]={known,idle,now};
}
void MonitorService::sessionEvent(uint32_t kind,uint32_t session){
    if(kind>Event::BOOT)return;
    Record record;record.set_time_utc(QDateTime::currentSecsSinceEpoch());record.mutable_event()->set_kind(static_cast<Event::Kind>(kind));record.mutable_event()->set_session_id(session);
    std::lock_guard<std::mutex>lock(mutex_);if(stopping_||events_.size()>=256)return;events_.push_back(std::move(record));wake_.notify_one();
}
void MonitorService::recordRemote(const proto::SessionAuditRecord& source,uint32_t session_id){
    if(source.session_type()!=proto::SESSION_TYPE_DESKTOP_MANAGE && source.session_type()!=proto::SESSION_TYPE_DESKTOP_VIEW && source.session_type()!=proto::SESSION_TYPE_FILE_TRANSFER)return;
    Record record;record.set_time_utc(QDateTime::currentSecsSinceEpoch());auto* event=record.mutable_event();
    event->set_kind(source.state()==proto::SessionAuditRecord::ACTIVE?Event::REMOTE_START:Event::REMOTE_END);
    event->set_session_id(session_id);
    event->set_connection_id(source.event_id());event->set_router_role(source.router_identity_verified()?source.router_operator_role():proto::ROUTER_OPERATOR_UNKNOWN);
    event->set_duration_s(source.duration_seconds());event->set_exact_end(source.state()==proto::SessionAuditRecord::FINISHED);
    // No audit grants, addresses, credentials or client-supplied names are persisted here.
    std::lock_guard<std::mutex>lock(mutex_);if(stopping_)return;
    if(source.state()==proto::SessionAuditRecord::ACTIVE) {
        if(active_remote_.count(source.event_id()))return;
        if(active_remote_.size()<128) {
            auto& active=active_remote_[source.event_id()];active.set_connection_id(source.event_id());
            active.set_session_id(session_id);active.set_router_role(event->router_role());active.set_started_at(source.started_at());
        }
    }else active_remote_.erase(source.event_id());
    if(events_.size()<256)events_.push_back(std::move(record));wake_.notify_one();
}
void MonitorService::run(){
#if defined(OS_WIN)
    SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_BELOW_NORMAL);
    std::filesystem::path folder;std::unique_ptr<common::MonitorJournal> journal;HANDLE directory=INVALID_HANDLE_VALUE;
    struct Guards {std::vector<HANDLE> values;~Guards(){for(auto h:values)if(h!=INVALID_HANDLE_VALUE)CloseHandle(h);}} guards;
    if(base::BasePaths::commonAppData(&folder)) {
        folder/=L"AspiaMonitoring";directory=secureDirectory(folder,&guards.values);
        if(directory!=INVALID_HANDLE_VALUE)guards.values.push_back(directory);
        if(directory!=INVALID_HANDLE_VALUE){journal=std::make_unique<common::MonitorJournal>(QString::fromStdWString(folder.wstring()),protect,unprotect);if(!journal->open())journal.reset();}
    }
    bool storage_failed=false;
    auto write=[&](Record record){if(!journal || !journal->append(record.time_utc(),QByteArray::fromStdString(record.SerializeAsString())))storage_failed=true;};
    auto event=[&](Event::Kind kind){Record r;r.set_time_utc(QDateTime::currentSecsSinceEpoch());r.mutable_event()->set_kind(kind);write(std::move(r));};
    event(Event::HOST_START);
    // Boot is recorded only when observed near OS startup; service restart is not an OS reboot.
    if(GetTickCount64()<120000)event(Event::BOOT);
    Counters counters;Snapshot current,minute;unsigned sample_slots=0,cpu_count=0;uint64_t cpu_sum=0;
    auto last=Clock::now(),next=last;
    while(true) {
        std::deque<Record> events;std::deque<Query> queries;std::map<uint32_t,Input> inputs;std::map<std::string,proto::system_info::MonitoringRemote> remote;
        bool exiting=false;
        {
            std::unique_lock<std::mutex>lock(mutex_);
            wake_.wait_until(lock,next,[this]{return stopping_||!queries_.empty()||!events_.empty();});
            events.swap(events_);queries.swap(queries_);inputs=inputs_;remote=active_remote_;
            exiting=stopping_;
        }
        for(auto& r:events)write(std::move(r));
        if(exiting)break;
        if(Clock::now()>=next){
            const auto now=Clock::now();const auto elapsed=std::chrono::duration_cast<std::chrono::milliseconds>(now-last).count();last=now;next=now+std::chrono::seconds(5);
            // Sleep/provider stall creates a visible gap, not hours of fabricated observations.
            const bool stalled=elapsed>7500;
            if(stalled){minute.Clear();sample_slots=0;cpu_count=0;cpu_sum=0;counters={};}
            current=sampleNative(counters,stalled?0:uint32_t(std::clamp<int64_t>(elapsed,0,7500)));
            for(const auto& entry:remote)*current.add_active_remote()=entry.second;
            for(auto& s:*current.mutable_sessions()) {
                const auto i=inputs.find(s.session_id());
                if(i!=inputs.end() && now-i->second.received<std::chrono::seconds(12) && i->second.known){
                    s.set_input_known(true);s.set_idle_ms(i->second.idle+uint64_t(std::max<int64_t>(0,std::chrono::duration_cast<std::chrono::milliseconds>(now-i->second.received).count())));
                }
            }
            if(current.duration_ms()){
                // Place observations by elapsed time, not number of callbacks. A delayed
                // worker must leave missing slots rather than shift a whole minute's input.
                const unsigned elapsed_slot=std::clamp<unsigned>(
                    (minute.duration_ms()+current.duration_ms()+2500)/5000,1,12)-1;
                accumulate(minute,current,elapsed_slot);++sample_slots;
                if(current.cpu_known()){cpu_sum+=current.cpu_permille();++cpu_count;}
            }
            if(minute.duration_ms()>=60000 || sample_slots>=12){
                minute.set_cpu_known(cpu_count!=0);if(cpu_count)minute.set_cpu_permille(uint32_t(cpu_sum/cpu_count));
                Record r;r.set_time_utc(minute.time_utc());*r.mutable_sample()=minute;write(std::move(r));minute.Clear();sample_slots=0;cpu_sum=0;cpu_count=0;
            }
        }
        for(auto& query:queries){
            Report report;report.set_status(Report::SUCCESS);*report.mutable_current()=current;report.set_target_session_id(query.session);
            if(storage_failed){report.set_gap(true);report.set_note("Some local history could not be written; gaps are not inactivity");}
            if(journal){
                report.set_journal_id(journal->identity().toStdString());report.set_oldest_seq(journal->oldest());
                if(query.request.history()){
                    auto after=query.request.after_seq();
                    if(query.request.journal_id()!=report.journal_id() || after>journal->newest()){report.set_gap(report.gap()||after!=0);after=0;}
                    const qint64 from=std::max<qint64>(query.request.from_utc(),QDateTime::currentSecsSinceEpoch()-35LL*86400);
                    auto page=journal->read(after,from,std::clamp<unsigned>(query.request.limit(),1,256),240*1024);
                    report.set_next_seq(page.next);report.set_more(page.more);report.set_gap(report.gap()||page.gap);
                    for(auto& item:page.records){Record r;if(!r.ParseFromArray(item.payload.constData(),item.payload.size())){report.set_gap(true);continue;}r.set_seq(item.seq);r.set_time_utc(item.utc);*report.add_records()=std::move(r);}
                }
            }else{report.set_note("Local protected history is unavailable; current counters only");if(query.request.history())report.set_gap(true);}
            if(query.callback)query.callback(std::move(report));
        }
    }
    if(sample_slots){minute.set_cpu_known(cpu_count!=0);if(cpu_count)minute.set_cpu_permille(uint32_t(cpu_sum/cpu_count));Record r;r.set_time_utc(minute.time_utc());*r.mutable_sample()=minute;write(std::move(r));}
    event(Event::HOST_STOP);journal.reset();
#endif
}
int runMonitoringSelfTest() {
#if defined(OS_WIN)
    try {
        if (!monitoringDirectorySelfTest()) return 10;
        Counters counters; sampleNative(counters,0); Sleep(150);
        const auto sample=sampleNative(counters,150);
        if(!sample.cpu_known() || !sample.ram_total() || sample.cpu_permille()>1000 || sample.ram_used()>sample.ram_total())return 2;
        QTemporaryDir directory; if(!directory.isValid())return 3;
        quint64 first=0,second=0;
        const QByteArray marker("AspiaProtectedMonitoringNativeSmoke-opaque-content");
        QString identity;
        {
            common::MonitorJournal journal(directory.path(),protect,unprotect);
            if(!journal.open() || !journal.append(1700000000,marker,&first))return 4;
            identity=journal.identity();
            const auto a=journal.read(0,0),b=journal.read(0,0);
            if(a.records.size()!=1 || b.records.size()!=1 || a.records[0].payload!=marker || a.next!=b.next)return 5;
            for(const auto& name:QDir(directory.path()).entryList({QStringLiteral("*.amj")},QDir::Files)) {
                QFile file(directory.path()+QLatin1Char('/')+name);if(!file.open(QIODevice::ReadOnly)||file.readAll().contains(marker))return 6;
            }
        }
        {
            common::MonitorJournal journal(directory.path(),protect,unprotect);
            if(!journal.open() || journal.identity()!=identity || !journal.append(1700000001,marker,&second) || second<=first)return 7;
            const auto page=journal.read(first,0);if(page.records.size()!=1 || page.records[0].payload!=marker)return 8;
        }
        std::cout << "Native monitoring counters, DPAPI history, restart and independent readers passed." << std::endl;
        return 0;
    } catch(...) {return 9;}
#else
    return 1;
#endif
}

}
