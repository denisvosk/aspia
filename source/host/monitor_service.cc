// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#include "host/monitor_service.h"
#include "host/remote_activity_win.h"
#include "host/meter_history.h"
#include "proto/common.pb.h"
#include "base/logging.h"
#include "base/version.h"
#include "build/build_config.h"
#include "common/monitor_journal.h"
#include "common/monitor_clock.h"
#include "base/crypto/os_crypt.h"
#include "base/files/base_paths.h"
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QFile>
#include <iostream>
#include <algorithm>
#include <chrono>
#include <limits>
#include <memory>
#include <vector>
#if defined(OS_WIN)
#include "base/win/session_info.h"
#include "host/monitor_storage_win.h"
#include "host/traffic_etw_win.h"
#include "host/traffic_tools_win.h"
#include "host/usage_storage.h"
#include <optional>
#include "proto/router_peer.pb.h"
#include <Windows.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <psapi.h>
#include <tlhelp32.h>
#include <netioapi.h>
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
uint64_t fileTicks(FILETIME t){return (uint64_t(t.dwHighDateTime)<<32)|t.dwLowDateTime;}

// WTS supplies all three FILETIMEs in one query, scoped to this Windows session.
// Never use the service's own GetLastInputInfo (it would measure session 0).
constexpr std::optional<uint64_t> wtsIdleMs(int64_t logon, int64_t last_input, int64_t current,
                                           uint64_t uptime_ms) {
    if (logon <= 0 || last_input < logon || last_input > current)
        return std::nullopt;
    const auto idle = static_cast<uint64_t>(current - last_input) / 10000;
    if (idle > uptime_ms) return std::nullopt;
    return idle;
}

struct Counters {
    uint64_t idle=0,kernel=0,user=0;
    bool cpu=false,io=false;
    uint64_t read_bytes=0,write_bytes=0,thread_tick=0;
    DWORD threads=0;
    uint64_t host_cpu=0,host_total=0;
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
        FILETIME creation{},exit_time{},process_kernel{},process_user{};
        if(GetProcessTimes(GetCurrentProcess(),&creation,&exit_time,&process_kernel,&process_user)){
            const auto used=fileTicks(process_kernel)+fileTicks(process_user);
            if(previous.host_total && k+u>previous.host_total && used>=previous.host_cpu){
                const double ratio=double(used-previous.host_cpu)/double(k+u-previous.host_total);
                out.mutable_meter()->set_host_cpu_known(true);
                out.mutable_meter()->set_host_cpu_milli_percent(uint32_t(std::min(1.,ratio)*100000.+.5));
            }
            previous.host_total=k+u;previous.host_cpu=used;
        }else previous.host_total=0;
        previous.idle=i;previous.kernel=k;previous.user=u;previous.cpu=true;
    }else{previous.cpu=false;previous.host_total=0;}
    auto* meter=out.mutable_meter();
    PROCESS_MEMORY_COUNTERS_EX process{};
    if(GetProcessMemoryInfo(GetCurrentProcess(),reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&process),sizeof(process))){
        meter->set_host_memory_kib(uint32_t(process.WorkingSetSize/1024));
        meter->set_host_private_kib(uint32_t(process.PrivateUsage/1024));
    }
    DWORD handles=0;
    if(GetProcessHandleCount(GetCurrentProcess(),&handles))meter->set_host_handles(handles);
    IO_COUNTERS io{};
    if(GetProcessIoCounters(GetCurrentProcess(),&io)){
        if(previous.io && io.ReadTransferCount>=previous.read_bytes && io.WriteTransferCount>=previous.write_bytes){
            meter->set_io_known(true);
            meter->set_host_read_bytes(io.ReadTransferCount-previous.read_bytes);
            meter->set_host_write_bytes(io.WriteTransferCount-previous.write_bytes);
        }
        previous.io=true;previous.read_bytes=io.ReadTransferCount;previous.write_bytes=io.WriteTransferCount;
    }else previous.io=false;
    // Windows 7 has no GetProcessThreadCount. Read only this service's count once per minute.
    if(!previous.thread_tick || out.uptime_ms()-previous.thread_tick>=60000){
        previous.thread_tick=out.uptime_ms();previous.threads=0;
        HANDLE processes=CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0);
        if(processes!=INVALID_HANDLE_VALUE){
            PROCESSENTRY32W entry{};entry.dwSize=sizeof(entry);
            const auto pid=GetCurrentProcessId();
            if(Process32FirstW(processes,&entry))do{
                if(entry.th32ProcessID==pid){previous.threads=entry.cntThreads;break;}
            }while(Process32NextW(processes,&entry));
            CloseHandle(processes);
        }
    }
    meter->set_host_threads(previous.threads);
    SYSTEM_INFO machine{};GetNativeSystemInfo(&machine);
    meter->set_logical_processors(machine.dwNumberOfProcessors);
    MEMORYSTATUSEX memory{};memory.dwLength=sizeof(memory);
    if(GlobalMemoryStatusEx(&memory)){out.set_ram_total(memory.ullTotalPhys);out.set_ram_used(memory.ullTotalPhys-memory.ullAvailPhys);}
    PMIB_IF_TABLE2 table=nullptr;std::map<uint64_t,std::pair<uint64_t,uint64_t>> network;
    if(GetIfTable2(&table)==NO_ERROR && table) {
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
            meter->set_adapter_rx_bytes(meter->adapter_rx_bytes()+item->rx_bytes());
            meter->set_adapter_tx_bytes(meter->adapter_tx_bytes()+item->tx_bytes());
            item->set_rx_peak_bps(item->rx_bytes()*1000/elapsed);item->set_tx_peak_bps(item->tx_bytes()*1000/elapsed);
        }
        FreeMibTable(table);
    }
    out.set_network_known(out.network_size()>0);
    previous.network=std::move(network);
    PWTS_SESSION_INFOW sessions=nullptr;DWORD count=0;
    if(WTSEnumerateSessionsW(WTS_CURRENT_SERVER_HANDLE,0,1,&sessions,&count)) {
        for(DWORD j=0;j<count && out.sessions_size()<32;++j) {
            if(sessions[j].SessionId==0 || sessions[j].State==WTSListen || sessions[j].State==WTSDown)continue;
            base::win::SessionInfo info(sessions[j].SessionId);
            if (!info.isValid() || info.sessionId() != sessions[j].SessionId) continue;
            auto* item = out.add_sessions();
            item->set_session_id(info.sessionId());
            item->set_user_name(info.userName());
            using State = base::win::SessionInfo::ConnectState;
            if (item->user_name().empty()) {
                item->set_desktop_state(proto::HostStatus::DESKTOP_SIGNED_OUT);
            } else if (info.connectState() == State::DISCONNECTED) {
                item->set_desktop_state(proto::HostStatus::DESKTOP_DISCONNECTED);
            } else if (info.connectState() == State::ACTIVE) {
                if (info.isLockStateKnown())
                    item->set_desktop_state(info.isUserLocked() ? proto::HostStatus::DESKTOP_LOCKED :
                                                                  proto::HostStatus::DESKTOP_UNLOCKED);
                // A service update while locked can leave the UI absent until unlock.
                // A fresh per-session agent observation takes precedence below.
                if (auto wts_idle = wtsIdleMs(info.logonTime(), info.lastInputTime(),
                                             info.currentTime(), out.uptime_ms())) {
                    item->set_idle_ms(*wts_idle);
                    item->set_input_known(true);
                    item->set_input_from_wts(true);
                }
            }
        }
        WTSFreeMemory(sessions);
    }
    return out;
}
#endif
void accumulate(Snapshot& minute,const Snapshot& now,unsigned slot) {
    minute.set_host_time_utc(now.host_time_utc());
    minute.set_router_time_utc(now.router_time_utc());
    minute.set_time_utc(now.time_utc());minute.set_duration_ms(minute.duration_ms()+now.duration_ms());
    minute.set_ram_total(now.ram_total());minute.set_ram_used(now.ram_used());minute.set_uptime_ms(now.uptime_ms());
    minute.set_cpu_peak_permille(std::max(minute.cpu_peak_permille(),now.cpu_permille()));
    minute.set_network_known(minute.network_known()||now.network_known());
    if(now.tracks_partial())minute.set_tracks_partial(true);
    for(const auto& track:now.tracks())
        traffic::addTrack(minute,track.sha256(),track.tool(),track.rx(),track.tx(),1u<<slot);
    if(now.has_meter())traffic::accumulateMeter(minute.mutable_meter(),now.meter());
    if(now.has_traffic()){
        const auto& src=now.traffic();auto* dst=minute.mutable_traffic();
        dst->set_windivert(src.windivert());
        dst->set_lan_bytes(dst->lan_bytes()+src.lan_bytes());
        dst->set_wan_bytes(dst->wan_bytes()+src.wan_bytes());
        dst->set_private_bytes(dst->private_bytes()+src.private_bytes());
        dst->set_observed_ms(dst->observed_ms()+src.observed_ms());
        dst->set_incomplete(dst->incomplete()||src.incomplete());
    }
    for(const auto& session:now.sessions()) {
        proto::system_info::MonitoringSession* dest=nullptr;
        for(auto& candidate:*minute.mutable_sessions())if(candidate.session_id()==session.session_id()){dest=&candidate;break;}
        if(!dest)dest=minute.add_sessions();
        const auto observed=dest->observed_5s(),input=dest->input_5s();*dest=session;
        // WTS can update less often than our sampling interval. Do not turn
        // a coarse fallback into measured input or inactivity in history.
        if (dest->input_from_wts()) {
            dest->clear_input_from_wts();
            dest->clear_input_known();
            dest->clear_idle_ms();
        }
        dest->set_observed_5s(observed | (dest->input_known()?(1U<<slot):0));
        dest->set_input_5s(input | (dest->input_known() && dest->idle_ms()<5000?(1U<<slot):0));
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
void MonitorService::observeRouterTime(int64_t utc) {
#if defined(OS_WIN)
    std::lock_guard<std::mutex> lock(mutex_);
    router_time_=utc;
    router_tick_=GetTickCount64();
#else
    (void)utc;
#endif
}
common::monitor_clock::Reading MonitorService::routerClock() {
    std::lock_guard<std::mutex> lock(mutex_);
    return {router_time_,router_tick_};
}
int64_t MonitorService::routerTimeAt(uint64_t uptime_ms) {
    return common::monitor_clock::referenceAt(routerClock(),uptime_ms);
}
void MonitorService::stampDiagnosticTime(proto::system_info::DiagnosticsReport& report) {
#if defined(OS_WIN)
    report.set_host_time_utc(QDateTime::currentSecsSinceEpoch());
    report.set_router_time_utc(routerTimeAt(GetTickCount64()));
#else
    (void)report;
#endif
}
void MonitorService::observeInput(uint32_t session,bool known,uint64_t idle,uint64_t windows){
    std::lock_guard<std::mutex>lock(mutex_);if(stopping_)return;
    const auto now=Clock::now();
    for(auto i=inputs_.begin();i!=inputs_.end();)if(now-i->second.received>std::chrono::minutes(1))i=inputs_.erase(i);else ++i;
    if(inputs_.size()>=64 && inputs_.find(session)==inputs_.end())return;
    inputs_[session]={known,idle,now,windows};
}
void MonitorService::sessionEvent(uint32_t kind,uint32_t session){
    if(kind>Event::SHUTDOWN)return;
    Record record;record.set_time_utc(QDateTime::currentSecsSinceEpoch());record.mutable_event()->set_kind(static_cast<Event::Kind>(kind));record.mutable_event()->set_session_id(session);
    std::lock_guard<std::mutex>lock(mutex_);
    if (kind == Event::LOGON || kind == Event::LOGOFF) inputs_.erase(session);
    if(stopping_||events_.size()>=256)return;
    events_.push_back(std::move(record));wake_.notify_one();
}
void MonitorService::recordRemote(const proto::SessionAuditRecord& source,uint32_t session_id){
    if(source.session_type()!=proto::SESSION_TYPE_DESKTOP_MANAGE && source.session_type()!=proto::SESSION_TYPE_DESKTOP_VIEW && source.session_type()!=proto::SESSION_TYPE_FILE_TRANSFER)return;
    Record record;record.set_time_utc(QDateTime::currentSecsSinceEpoch());auto* event=record.mutable_event();
    event->set_kind(source.state()==proto::SessionAuditRecord::ACTIVE?Event::REMOTE_START:Event::REMOTE_END);
    event->set_session_id(session_id);
    event->set_aspia_mode(source.session_type());
    event->set_connection_id(source.event_id());event->set_router_role(source.router_identity_verified()?source.router_operator_role():proto::ROUTER_OPERATOR_UNKNOWN);
    event->set_duration_s(source.duration_seconds());event->set_exact_end(source.state()==proto::SessionAuditRecord::FINISHED);
    // No audit grants, addresses, credentials or client-supplied names are persisted here.
    std::lock_guard<std::mutex>lock(mutex_);if(stopping_)return;
    if(source.state()==proto::SessionAuditRecord::ACTIVE) {
        if(active_remote_.count(source.event_id()))return;
        if(active_remote_.size()<128) {
            auto& active=active_remote_[source.event_id()];active.set_connection_id(source.event_id());
            active.set_aspia_mode(source.session_type());
            active.set_session_id(session_id);active.set_router_role(event->router_role());active.set_started_at(source.started_at());
        }
    }else active_remote_.erase(source.event_id());
    if(events_.size()<256)events_.push_back(std::move(record));wake_.notify_one();
}
void MonitorService::run(){
#if defined(OS_WIN)
    SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_BELOW_NORMAL);
    constexpr quint64 folder_budget=common::MonitorJournal::kBudgetBytes;
    // Leave room between journal writes for 30 x 64 KiB usage slots, a
    // temporary replacement slot, the watch selection and its replacement.
    constexpr quint64 writer_reserve=2ULL*1024*1024;
    std::filesystem::path folder,program_data;
    std::unique_ptr<common::MonitorJournal> journal;
    struct Guards {
        std::vector<HANDLE> values;
        void clear(){for(auto h:values)if(h!=INVALID_HANDLE_VALUE)CloseHandle(h);values.clear();}
        ~Guards(){clear();}
    } guards;
    namespace mc = common::monitor_clock;
    mc::Timeline timeline({QDateTime::currentSecsSinceEpoch(), GetTickCount64()});
    QString run_journal;
    quint64 run_after = 0;
    QString storage_note;
    bool storage_failed=false;
    auto reopenStorage=[&]() {
        journal.reset();guards.clear();
        if(!base::BasePaths::commonAppData(&program_data)) {
            storage_note=QStringLiteral("history.directory:%1").arg(GetLastError());return;
        }
        folder=program_data/L"AspiaMonitoring";
        const HANDLE directory=monitoring_storage::openDirectory(program_data,folder,&guards.values);
        if(directory==INVALID_HANDLE_VALUE) {
            const DWORD error=GetLastError();
            storage_note=QStringLiteral("history.directory:%1").arg(error);
            LOG(LS_ERROR)<<"Monitoring history directory unavailable: "<<error;
            guards.clear();return;
        }
        guards.values.push_back(directory);
        journal=std::make_unique<common::MonitorJournal>(QString::fromStdWString(folder.wstring()),protect,unprotect,
            folder_budget,mc::kHostRetentionDays,writer_reserve);
        if(!journal->open()) {
            storage_note=QStringLiteral("history.journal");journal.reset();
            LOG(LS_ERROR)<<"Monitoring journal could not be opened";return;
        }
        if (run_journal != journal->identity()) {
            run_journal = journal->identity();
            run_after = journal->newest();
        }
        storage_note.clear();
    };
    reopenStorage();
    auto storage_retry=Clock::now()+std::chrono::minutes(1);
    auto write=[&](Record record){
        if (record.has_sample()) {
            record.set_host_time_utc(record.sample().host_time_utc());
        } else {
            record.set_host_time_utc(record.time_utc());
            record.set_time_utc(timeline.at(GetTickCount64()));
        }
        if(!journal || !journal->append(record.time_utc(),QByteArray::fromStdString(record.SerializeAsString()))) {
            storage_failed=true;
            if(storage_note.isEmpty())storage_note=QStringLiteral("history.write");
        }
    };
    auto event=[&](Event::Kind kind){Record r;r.set_time_utc(QDateTime::currentSecsSinceEpoch());r.mutable_event()->set_kind(kind);write(std::move(r));};
    event(Event::HOST_START);
    // Boot is recorded only when observed near OS startup; service restart is not an OS reboot.
    if(GetTickCount64()<120000)event(Event::BOOT);
    traffic::Meter traffic_meter;
    traffic::ProgramCatalog programs;
    traffic::UsageStorage usage(protect,unprotect);
    traffic::RecentUsage recent;
    traffic::MinuteNetwork live_window;
    traffic::Totals bytes;
    traffic::PidWindow processes;
    bool live_ready=false,live_catalog=false;
    traffic::ProgramWatch stored_watch;
    auto watchFile=[&]() -> QString {
        if(guards.values.empty())return {};
        return QString::fromStdWString((folder/L"program-watch.dat").wstring());
    };
    std::deque<Snapshot> meter_samples;
    const auto service_start=GetTickCount64();
    bool was_active=false;
    Counters counters;Snapshot current,minute;unsigned sample_slots=0,cpu_count=0;uint64_t cpu_sum=0;
    auto last=Clock::now(),next=last;
    // Only actual Windows session events establish a lock-state timestamp. Service
    // startup or first polling observation must never be presented as an unlock.
    std::map<uint32_t,std::pair<uint32_t,qint64>> state_changes;
    activity::Observer remote_probe;
    std::map<std::string,qint64> remote_starts;
    while(true) {
        std::deque<Record> events;std::deque<Query> queries;std::map<uint32_t,Input> inputs;std::map<std::string,proto::system_info::MonitoringRemote> remote;
        bool exiting=false;
        {
            std::unique_lock<std::mutex>lock(mutex_);
            wake_.wait_until(lock,next,[this]{return stopping_||!queries_.empty()||!events_.empty();});
            events.swap(events_);queries.swap(queries_);inputs=inputs_;remote=active_remote_;
            exiting=stopping_;
        }
        for(auto& r:events) {
            const auto& e=r.event();
            const auto at = timeline.at(GetTickCount64());
            if (e.kind()==Event::REMOTE_START && remote_starts.size()<128)
                remote_starts.emplace(e.connection_id(),at);
            if (e.kind()==Event::REMOTE_END) remote_starts.erase(e.connection_id());
            if(e.kind()==Event::LOCK)state_changes[e.session_id()]={proto::HostStatus::DESKTOP_LOCKED,at};
            else if(e.kind()==Event::UNLOCK)state_changes[e.session_id()]={proto::HostStatus::DESKTOP_UNLOCKED,at};
            else if(e.kind()==Event::LOGOFF)state_changes[e.session_id()]={proto::HostStatus::DESKTOP_SIGNED_OUT,at};
            else if(e.kind()==Event::LOGON)state_changes.erase(e.session_id());
            write(std::move(r));
        }
        if(exiting)break;
        if(Clock::now()>=storage_retry && (!journal || !storage_note.isEmpty())) {
            // A transient startup/storage failure must not disable history until a
            // service restart. Reopen existing protected segments, never discard them.
            reopenStorage();storage_retry=Clock::now()+std::chrono::minutes(1);
        }
        usage.setDirectory(guards.values.empty()?QString():QString::fromStdWString(folder.wstring()));
        traffic::Watch restored_watch;
        if(stored_watch.load(watchFile(),unprotect,restored_watch))
            programs.selectWatch(restored_watch);
        if(Clock::now()>=next){
            const auto now=Clock::now();const auto elapsed=std::chrono::duration_cast<std::chrono::milliseconds>(now-last).count();last=now;next=now+std::chrono::seconds(5);
            // Sleep/provider stall creates a visible gap, not hours of fabricated observations.
            const bool stalled=elapsed>7500;
            if(stalled){minute.Clear();sample_slots=0;cpu_count=0;cpu_sum=0;counters={};}
            const auto calendar_day=traffic::UsageStorage::date(timeline.at(GetTickCount64()));
            usage.expire(calendar_day);
            current=sampleNative(counters,stalled?0:uint32_t(std::clamp<int64_t>(elapsed,0,7500)));
            // Place observations by elapsed time, not number of callbacks. A delayed
            // worker must leave missing slots rather than shift a whole minute's input.
            const unsigned elapsed_slot=std::clamp<unsigned>(
                (minute.duration_ms()+current.duration_ms()+2500)/5000,1,12)-1;
            live_ready=false;
            const auto flags=traffic_enabled_.load();
            const bool enabled=(flags&1u)!=0, tools=(flags&2u)!=0;
            const bool catalog=(flags&4u)!=0;
            programs.configure(tools,catalog);
            if(!catalog)recent.clear();else recent.trim(current.uptime_ms());
            if(traffic_meter.sample(enabled && !stalled,counters.network,bytes,(tools||catalog)?&processes:nullptr) &&
               current.duration_ms()){
                auto* split=current.mutable_traffic();
                split->set_windivert(traffic::Meter::kWinDivert);
                split->set_lan_bytes(bytes.bytes[traffic::Lan]);
                split->set_wan_bytes(bytes.bytes[traffic::Wan]);
                split->set_private_bytes(bytes.bytes[traffic::OtherPrivate]);
                split->set_observed_ms(current.duration_ms());
                split->set_incomplete(bytes.incomplete);
                try {
                    live_window.push(current.duration_ms(),bytes);
                    std::optional<traffic::UsageInterval> interval;
                    if(catalog){
                        const auto date=traffic::UsageStorage::date(timeline.at(current.uptime_ms()));
                        interval.emplace(usage.beginDay(date,current.uptime_ms()),bytes,current.duration_ms(),
                                         &recent.begin(current.uptime_ms()));
                    }
                    programs.consume(processes,bytes,current,minute,elapsed_slot,interval?&*interval:nullptr);
                    live_ready=true;live_catalog=catalog;
                } catch(...) {
                    live_window.clear();
                    current.set_tracks_partial(true);
                    bytes.tool_state|=traffic::kToolPartial;
                }
            }else live_window.clear();
            const auto& stats=traffic_meter.stats();
            auto* meter=current.mutable_meter();
            meter->set_tools_enabled(tools);
            if(tools && current.has_traffic()){
                meter->set_tool_samples((bytes.tool_state&traffic::kToolScan)!=0);
                meter->set_tool_partial(!(bytes.tool_state&traffic::kToolScan) ||
                    (bytes.tool_state&traffic::kToolPartial) || bytes.incomplete);
                for(unsigned i=0;i<traffic::kTools;++i){
                    const bool found=(bytes.tool_state&(1u<<i))!=0;
                    if(!found && !bytes.tool_bytes[i][0] && !bytes.tool_bytes[i][1])continue;
                    auto* tool=meter->add_tool_traffic();
                    tool->set_tool(i+1);tool->set_present_samples(found);
                    tool->set_rx_bytes(bytes.tool_bytes[i][0]);tool->set_tx_bytes(bytes.tool_bytes[i][1]);
                }
            }
            meter->set_enabled(enabled);meter->set_active(stats.active);
            meter->set_windivert(traffic::Meter::kWinDivert);
            meter->set_cpu_known(stats.cpu_known);meter->set_cpu_milli_percent(stats.cpu_milli_percent);
            meter->set_memory_kib(stats.buffer_kib);meter->set_events(stats.events);
            meter->set_events_lost(stats.lost);meter->set_buffers_lost(stats.buffers_lost);
            meter->set_win_error(stats.error);
            meter->set_service_elapsed_ms(current.uptime_ms()-service_start);
            meter->set_bootstraps(stats.active && !was_active);
            was_active=stats.active;
            meter->set_samples(1);meter->set_active_samples(stats.active);
            meter->set_host_cpu_samples(meter->host_cpu_known());meter->set_cpu_samples(stats.cpu_known);
            meter->set_io_samples(meter->io_known());meter->set_error_samples(stats.error!=0);
            meter->set_peak_cpu(stats.cpu_milli_percent);
            meter->set_host_peak_cpu(meter->host_cpu_milli_percent());
            const auto step = timeline.observe({current.time_utc(), current.uptime_ms()});
            current.set_host_time_utc(current.time_utc());
            current.set_time_utc(timeline.at(current.uptime_ms()));
            current.set_router_time_utc(routerTimeAt(current.uptime_ms()));
            if (step.seconds) {
                Record change;
                change.set_time_utc(step.after);
                auto* e = change.mutable_event();
                e->set_kind(Event::CLOCK_CHANGE);
                e->set_previous_clock_utc(step.before);
                e->set_observed_clock_utc(step.after);
                e->set_clock_step_seconds(step.seconds);
                write(std::move(change));
            }
            const bool journal_enabled=remoteJournalEnabled();
            activity::Result observations;
            if(journal_enabled) {
                try { observations=activity::observe(); }
                catch(...) { observations={}; }
                for(const auto& entry:inputs) {
                    const auto& input=entry.second;
                    if(now-input.received>=std::chrono::seconds(12) ||
                       !(input.windows&activity::knownWindows))continue;
                    for(unsigned id=1;id<activity::Rdp;++id) {
                        auto& count=observations.counts[id];
                        count.windowsKnown=true;
                        count.windows+=unsigned((input.windows>>(id*4))&15u);
                    }
                }
            }
            current.set_remote_probe(!journal_enabled?1:
                observations.network&&observations.wts&&observations.counts[1].windowsKnown?2:3);
            auto describe=[](proto::system_info::RemoteObservation* out,unsigned id,
                             activity::Span span,int64_t until) {
                out->set_tool(id);
                out->set_hints(span.hints);
                out->set_age_seconds(uint32_t(std::clamp<int64_t>(until-span.start,0,UINT32_MAX)));
            };
            remote_probe.sample(current.time_utc(),observations.counts,observations.network,
                observations.wts,stalled,[&](unsigned id,activity::Span span,int64_t end,bool gap){
                    Record rec;
                    rec.set_time_utc(current.host_time_utc());
                    auto* e=rec.mutable_event();
                    e->set_kind(gap?Event::TOOL_GAP:end?Event::TOOL_END:Event::TOOL_START);
                    describe(e->mutable_observation(),id,span,end?end:current.time_utc());
                    write(std::move(rec));
                });
            for(unsigned id=1;id<activity::Size;++id) {
                const auto& span=remote_probe.active(id);
                if(span.start)describe(current.add_remote_observations(),id,span,current.time_utc());
            }
            for (auto it=remote_starts.begin(); it!=remote_starts.end();) {
                if (!remote.count(it->first)) it=remote_starts.erase(it);
                else ++it;
            }
            for (const auto& entry:remote) {
                const auto start=remote_starts.find(entry.first);
                if (start==remote_starts.end()) continue;
                auto* active=current.add_active_remote();
                *active=entry.second;
                active->set_started_at(start->second);
            }
            for(auto& s:*current.mutable_sessions()) {
                const auto changed=state_changes.find(s.session_id());
                if(changed!=state_changes.end()) {
                    if(changed->second.first==s.desktop_state())s.set_state_changed_at(changed->second.second);
                    else state_changes.erase(changed);
                }
                if (s.desktop_state() == proto::HostStatus::DESKTOP_SIGNED_OUT ||
                    s.desktop_state() == proto::HostStatus::DESKTOP_DISCONNECTED) continue;
                const auto i=inputs.find(s.session_id());
                if(i!=inputs.end() && now-i->second.received<std::chrono::seconds(12) && i->second.known){
                    s.clear_input_from_wts();
                    s.set_input_known(true);s.set_idle_ms(i->second.idle+uint64_t(std::max<int64_t>(0,std::chrono::duration_cast<std::chrono::milliseconds>(now-i->second.received).count())));
                }
            }
            for(auto it=state_changes.begin();it!=state_changes.end();) {
                const bool present=std::any_of(current.sessions().begin(),current.sessions().end(),
                    [&](const proto::system_info::MonitoringSession& session){return session.session_id()==it->first;});
                if(!present)it=state_changes.erase(it);else ++it;
            }
            meter_samples.emplace_back(traffic::meterSample(current));
            if(meter_samples.size()>360)meter_samples.pop_front();
            if(current.duration_ms()){
                accumulate(minute,current,elapsed_slot);++sample_slots;
                if(current.cpu_known()){cpu_sum+=current.cpu_permille();++cpu_count;}
            }
            if(minute.duration_ms()>=60000 || sample_slots>=12){
                minute.set_cpu_known(cpu_count!=0);if(cpu_count)minute.set_cpu_permille(uint32_t(cpu_sum/cpu_count));
                Record r;r.set_time_utc(minute.time_utc());*r.mutable_sample()=minute;write(std::move(r));minute.Clear();sample_slots=0;cpu_sum=0;cpu_count=0;
            }
        }
        for(auto& query:queries){
            Report report;report.set_status(Report::SUCCESS);
            const auto days=query.request.program_days();
            if(days || query.request.program_recent()){
                if(query.request.program_recent()?days!=0:(days!=1 && days!=7 && days!=traffic::UsageDay::kDays))
                    report.set_status(Report::UNAVAILABLE);
                else if(!(traffic_enabled_.load()&4u))report.mutable_program_usage()->set_enabled(false);
                else{
                    try{
                        const auto date=traffic::UsageStorage::date(timeline.at(GetTickCount64()));
                        *report.mutable_program_usage()=query.request.program_recent()?
                            traffic::UsageStorage::recent(recent.summarize(GetTickCount64())):usage.summarize(date,days);
                    }catch(...){report.Clear();report.set_status(Report::UNAVAILABLE);}
                }
                if(query.callback)query.callback(std::move(report));
                continue;
            }
            *report.mutable_current()=current;report.set_target_session_id(query.session);
            if(current.time_utc()>0)
                report.mutable_current()->set_router_time_utc(routerTimeAt(current.uptime_ms()));
            if(query.request.meter_log()){
                // This is a separate, restricted report: do not send the regular
                // session list, event log, adapter names or raw journal entries.
                auto latest=traffic::meterSample(report.current());
                report.Clear();
                report.set_status(Report::SUCCESS);
                *report.mutable_current()=std::move(latest);
                report.set_meter_host_version(QString::fromStdU16String(
                    base::Version::kCurrentFullVersion.toString(4)).toStdString());
                // Copy the last budget check from the journal writer; no
                // directory walk, extra RPC or storage fields on live polls.
                if(journal){
                    const auto disk=journal->diskUsage();
                    if(disk.valid){
                        auto* storage=report.mutable_storage();
                        storage->set_total_bytes(disk.total);
                        storage->set_history_bytes(disk.history);
                        storage->set_daily_bytes(disk.daily);
                        storage->set_history_days(mc::kHostRetentionDays);
                        storage->set_daily_days(traffic::UsageDay::kDays);
                        storage->set_budget_bytes(folder_budget);
                        storage->set_cleanup_issue(usage.cleanupIssue());
                        storage->set_attention_bytes(common::MonitorJournal::kAttentionBytes);
                        const auto window=journal->historyWindow(timeline.at(GetTickCount64()));
                        storage->set_oldest_utc(window.oldest);
                        storage->set_newest_utc(window.newest);
                        storage->set_history_24h_bytes(window.day_bytes);
                        storage->set_partial_24h(window.incomplete || storage_failed);
                    }
                }
                report.set_meter_storage_ok(journal && journal->healthy() && !storage_failed);
                report.set_gap(!report.meter_storage_ok());
                for(const auto& item:meter_samples)*report.add_meter_samples()=item;
                if(journal){
                    const quint64 end=journal->newest();
                    const auto from=timeline.at(GetTickCount64())-3*3600;
                    // Bound decryption work even if there is a flood of events.
                    const auto page=journal->read(end>256?end-256:0,from,256,240*1024);
                    report.set_next_seq(page.next);
                    report.set_gap(report.gap() || page.gap || page.more ||
                        (page.records.size()==256 && page.records.front().utc>from+90));
                    for(const auto& item:page.records){
                        Record raw;
                        if(!raw.ParseFromArray(item.payload.constData(),item.payload.size())){
                            report.set_gap(true);continue;
                        }
                        if(!raw.has_sample() || !raw.sample().has_meter())continue;
                        auto* entry=report.add_records();
                        entry->set_seq(item.seq);entry->set_time_utc(item.utc);
                        *entry->mutable_sample()=traffic::meterSample(raw.sample());
                    }
                }
                // Leave space for the SystemInfo envelope and future fields.
                constexpr size_t budget=240*1024;
                if(report.ByteSizeLong()>budget){
                    report.set_gap(true);
                    while(report.records_size() && report.ByteSizeLong()>budget)
                        report.mutable_records()->DeleteSubrange(0,std::min(16,report.records_size()));
                    while(report.meter_samples_size() && report.ByteSizeLong()>budget)
                        report.mutable_meter_samples()->DeleteSubrange(0,std::min(16,report.meter_samples_size()));
                }
                if(query.callback)query.callback(std::move(report));
                continue;
            }
            const auto mode=traffic_enabled_.load();
            programs.configure((mode&2u)!=0,(mode&4u)!=0);
            if(query.request.want_live_network() && (mode&1u) && current.has_traffic() && live_ready){
                // No process lookups or sampling on request. Only rank the last
                // completed interval, and respect policy changes since capture.
                programs.prepareLive(*report.mutable_live_network(),processes,bytes,live_window,
                                     live_catalog && (mode&4u));
            }
            const bool show_tracks=query.request.want_tracks() && (mode&6u);
            auto filter_tracks=[&](Snapshot* snapshot){
                if(!show_tracks){
                    snapshot->clear_tracks();snapshot->clear_tracks_partial();
                }else if(!(mode&4u)){
                    auto* tracks=snapshot->mutable_tracks();
                    for(int i=tracks->size()-1;i>=0;--i)
                        if(!tracks->Get(i).tool())tracks->DeleteSubrange(i,1);
                        else tracks->Mutable(i)->clear_sha256();
                }
            };
            filter_tracks(report.mutable_current());
            const bool save_watch=(mode&4u) && query.request.has_watch() &&
                query.request.watch().persist() &&
                stored_watch.save(watchFile(),protect,query.request.watch());
            programs.respond(query.request,report,(mode&4u)!=0,save_watch);
            if(storage_failed){report.set_gap(true);report.set_note("Some local history could not be written; gaps are not inactivity");}
            if(!storage_note.isEmpty())report.set_note(storage_note.toStdString());
            if(journal){
                const auto disk=journal->diskUsage();
                if(disk.valid && disk.total>=common::MonitorJournal::kAttentionBytes)
                    report.set_storage_attention_bytes(disk.total);
                report.set_run_after_seq(run_after);
                report.set_journal_id(journal->identity().toStdString());report.set_oldest_seq(journal->oldest());
                if(query.request.history()){
                    auto after=query.request.after_seq();
                    const bool same=query.request.journal_id()==report.journal_id() && after<=journal->newest();
                    if(!same){report.set_gap(report.gap()||after!=0);after=0;}
                    const qint64 now=timeline.at(GetTickCount64());
                    const qint64 from=std::max<qint64>(query.request.from_utc(),now-mc::kRetention);
                    const qint64 window=std::min<qint64>(query.request.lookback_seconds(),mc::kRetention);
                    auto page=journal->read(after,from,std::clamp<unsigned>(query.request.limit(),1,256),
                                            report.has_catalog()?160*1024:224*1024,run_after,window ? now-window : 0,
                                            same?query.request.cached_first_seq():0,
                                            same?query.request.cached_last_seq():0);
                    report.set_next_seq(page.next);report.set_more(page.more);report.set_gap(report.gap()||page.gap);
                    for(auto& item:page.records){Record r;if(!r.ParseFromArray(item.payload.constData(),item.payload.size())){report.set_gap(true);continue;}r.set_seq(item.seq);r.set_time_utc(item.utc);if(r.has_sample()){
                            auto* sample=r.mutable_sample();
                            sample->clear_meter();
                            filter_tracks(sample);
                        }
                        *report.add_records()=std::move(r);}
                }
            }else{if(report.note().empty())report.set_note("history.journal");if(query.request.history())report.set_gap(true);}
            if(query.callback)query.callback(std::move(report));
        }
    }
    // A Host stop ends our observation, not necessarily the remote session.
    for(unsigned id=1;id<activity::Size;++id) {
        const auto& span=remote_probe.active(id);
        if(!span.start)continue;
        Record rec;
        rec.set_time_utc(QDateTime::currentSecsSinceEpoch());
        auto* e=rec.mutable_event();
        e->set_kind(Event::TOOL_GAP);
        e->mutable_observation()->set_tool(id);
        e->mutable_observation()->set_hints(span.hints);
        e->mutable_observation()->set_age_seconds(
            uint32_t(std::clamp<int64_t>(current.time_utc()-span.start,0,UINT32_MAX)));
        write(std::move(rec));
    }
    if(sample_slots){minute.set_cpu_known(cpu_count!=0);if(cpu_count)minute.set_cpu_permille(uint32_t(cpu_sum/cpu_count));Record r;r.set_time_utc(minute.time_utc());*r.mutable_sample()=minute;write(std::move(r));}
    usage.flush();
    event(Event::HOST_STOP);journal.reset();
#endif
}
int runMonitoringSelfTest() {
#if defined(OS_WIN)
    const auto fail=[](int code,const char* stage) {
        std::cerr << "Native monitoring test failed: " << stage << " (code " << code << ")" << std::endl;
        return code;
    };
    try {
        std::filesystem::path program_data;
        if (!base::BasePaths::commonAppData(&program_data) || !monitoring_storage::selfTest(program_data))
            return fail(10,"protected directory probe");
        // Exercise the exact production composition: protected/pinned ProgramData
        // directory + QSaveFile state + segment append/read. Separate directory and
        // temporary-journal tests cannot detect interactions between these layers.
        const auto pinned_path=program_data/(L"AspiaMonitoring-Journal-Test-"+
            std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(GetTickCount64()));
        if(GetFileAttributesW(pinned_path.c_str())!=INVALID_FILE_ATTRIBUTES)return fail(11,"unique pinned journal path");
        struct ProbeDirectory {
            std::filesystem::path path;std::vector<HANDLE> handles;
            ~ProbeDirectory(){for(auto h:handles)CloseHandle(h);if(!path.empty())QDir(QString::fromStdWString(path.wstring())).removeRecursively();}
        } probe{{},{}};
        const HANDLE pinned=monitoring_storage::openDirectory(program_data,pinned_path,&probe.handles);
        if(pinned==INVALID_HANDLE_VALUE)return fail(12,"pin production-style journal directory");
        probe.handles.push_back(pinned);probe.path=pinned_path;
        {
            const QString path=QString::fromStdWString((pinned_path/L"program-watch.dat").wstring());
            traffic::ProgramWatch writer,restart,cleared;
            traffic::Watch selected,loaded,empty;
            selected.set_persist(true);selected.set_families(1);
            selected.add_name_keys(std::string(32,'a'));selected.add_sha256(std::string(32,'b'));
            if(!writer.save(path,protect,selected) || !restart.load(path,unprotect,loaded) ||
               loaded.SerializeAsString()!=selected.SerializeAsString())
                return fail(16,"restore protected application selection");
            selected.add_sha256("bad");
            if(restart.save(path,protect,selected))return fail(17,"invalid selector accepted");
            empty.set_persist(true);
            if(!restart.save(path,protect,empty) || !cleared.load(path,unprotect,loaded) ||
               !loaded.persist() || loaded.families() || loaded.name_keys_size() || loaded.sha256_size())
                return fail(18,"clear application selection across service restart");
        }
        {
            const auto directory=QString::fromStdWString(pinned_path.wstring());
            traffic::UsageStorage writer(protect,unprotect),reader(protect,unprotect);
            writer.setDirectory(directory);reader.setDirectory(directory);
            auto& day=writer.beginDay(2458000,1000);
            day.observed_ms=5000;
            day.apps["test.exe"].by[traffic::OtherPrivate]={11,22};
            writer.flush();
            auto& next=reader.beginDay(2458000,2000);
            next.apps["test.exe"].by[traffic::Wan]={33,44};
            reader.beginDay(2458001,3000).observed_ms=5000;
            const auto week=reader.summarize(2458001,7);
            if(week.storage_issue() || week.observed_days()!=2 || week.observed_ms()!=10000 ||
               week.apps_size()!=1 || week.apps(0).private_rx()!=11 || week.apps(0).wan_tx()!=44)
                return fail(19,"per-application day rollover and restart");
            if(reader.summarize(2458001,1).apps_size() || reader.summarize(2458030,30).apps_size())
                return fail(20,"expired usage leaked into another day");
            reader.flush();
            const QString first=directory+QStringLiteral("/usage-%1.dat").arg(2458000%traffic::UsageDay::kDays);
            const QString second=directory+QStringLiteral("/usage-%1.dat").arg(2458001%traffic::UsageDay::kDays);
            traffic::UsageStorage paused(protect,unprotect);
            paused.setDirectory(directory);
            paused.expire(2458029);
            if(!QFileInfo::exists(first))return fail(21,"premature daily expiry");
            paused.expire(2458030);
            if(paused.cleanupIssue() || QFileInfo::exists(first) || !QFileInfo::exists(second))
                return fail(22,"expire only the obsolete usage slot");
            paused.expire(2458095);
            if(paused.cleanupIssue() || QFileInfo::exists(second))
                return fail(23,"prune after suspended collection");
        }
        {
            common::MonitorJournal protected_journal(QString::fromStdWString(pinned_path.wstring()),protect,unprotect);
            if(!protected_journal.open())
                return fail(13,"open journal inside pinned directory");
            if(!protected_journal.append(QDateTime::currentSecsSinceEpoch(),QByteArray("pinned")))
                return fail(15,"append journal inside pinned directory");
            const auto page=protected_journal.read(0,0);
            if(page.records.size()!=1||page.records.front().payload!=QByteArray("pinned"))
                return fail(14,"read journal inside pinned directory");
        }
        {
            constexpr int64_t login = 134000000000000000LL;
            constexpr int64_t second = 10000000;
            if (wtsIdleMs(login, login + 10 * second, login + 70 * second, 80000) != 60000u ||
                wtsIdleMs(login, login, login, 80000) != 0u ||
                wtsIdleMs(login, 0, login, 80000) ||
                wtsIdleMs(login, login - second, login, 80000) ||
                wtsIdleMs(login, login + second, login, 80000) ||
                wtsIdleMs(login, login, login + 90 * second, 80000))
                return fail(24,"session idle timestamps");

            Snapshot interval, live;
            auto* session = live.add_sessions();
            session->set_session_id(3);
            session->set_input_known(true);
            session->set_idle_ms(1500);
            accumulate(interval,live,0);
            session->set_input_from_wts(true);
            accumulate(interval,live,1);
            const auto& saved = interval.sessions(0);
            if (saved.observed_5s() != 1 || saved.input_5s() != 1 || saved.input_known() ||
                saved.input_from_wts() || saved.idle_ms() || !session->input_known())
                return fail(25,"live WTS estimate must not alter observed history");
        }
        Counters counters; sampleNative(counters,0); Sleep(150);
        const auto sample=sampleNative(counters,150);
        if(!sample.cpu_known() || !sample.ram_total() || sample.cpu_permille()>1000 || sample.ram_used()>sample.ram_total())return fail(2,"native CPU/RAM counters");
        QTemporaryDir directory; if(!directory.isValid())return fail(3,"temporary journal directory");
        quint64 first=0,second=0;
        const QByteArray marker("AspiaProtectedMonitoringNativeSmoke-opaque-content");
        QString identity;
        {
            common::MonitorJournal journal(directory.path(),protect,unprotect);
            if(!journal.open() || !journal.append(1700000000,marker,&first))return fail(4,"create protected journal record");
            identity=journal.identity();
            const auto a=journal.read(0,0),b=journal.read(0,0);
            if(a.records.size()!=1 || b.records.size()!=1 || a.records[0].payload!=marker || a.next!=b.next)return fail(5,"independent journal readers");
            for(const auto& name:QDir(directory.path()).entryList({QStringLiteral("*.amj")},QDir::Files)) {
                QFile file(directory.path()+QLatin1Char('/')+name);if(!file.open(QIODevice::ReadOnly)||file.readAll().contains(marker))return fail(6,"protected journal file");
            }
        }
        {
            common::MonitorJournal journal(directory.path(),protect,unprotect);
            if(!journal.open() || journal.identity()!=identity || !journal.append(1700000001,marker,&second) || second<=first)return fail(7,"journal restart");
            const auto page=journal.read(first,0);if(page.records.size()!=1 || page.records[0].payload!=marker)return fail(8,"read record after restart");
        }
        std::cout << "Native monitoring counters, DPAPI history, restart and independent readers passed." << std::endl;
        return 0;
    } catch(...) {return fail(9,"unexpected exception");}
#else
    return 1;
#endif
}

}
