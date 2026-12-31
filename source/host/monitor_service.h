// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef HOST_MONITOR_SERVICE_H
#define HOST_MONITOR_SERVICE_H
#include "common/monitor_clock.h"
#include "proto/system_info.pb.h"
#include "proto/session_audit.pb.h"
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <thread>
namespace host {
int runMonitoringSelfTest();
// One process-wide, bounded worker. Native counters/storage never run on the network/UI thread.
class MonitorService final {
public:
    using Report = proto::system_info::MonitoringReport;
    using Request = proto::system_info::MonitoringRequest;
    using Callback = std::function<void(Report)>;
    static MonitorService& instance();
    void start();
    void setRemoteJournalEnabled(bool enabled) { remote_enabled_.store(enabled); }
    bool remoteJournalEnabled() const { return remote_enabled_.load(); }
    void setTrafficSplit(bool enabled, bool tools = false, bool catalog = false) {
        traffic_enabled_.store(enabled ? (1u | (tools ? 2u : 0u) | (catalog ? 4u : 0u)) : 0u);
    }
    void stop();
    bool request(Request request, uint32_t session_id, Callback callback);
    void observeRouterTime(int64_t utc);
    common::monitor_clock::Reading routerClock();
    int64_t routerTimeAt(uint64_t uptime_ms);
    void stampDiagnosticTime(proto::system_info::DiagnosticsReport& report);
    void observeInput(uint32_t session_id, bool known, uint64_t idle_ms, uint64_t windows = 0);
    void sessionEvent(uint32_t kind, uint32_t session_id);
    void recordRemote(const proto::SessionAuditRecord& record, uint32_t session_id);
private:
    MonitorService() = default;
    ~MonitorService();
    void run();
    struct Input { bool known=false; uint64_t idle=0; std::chrono::steady_clock::time_point received; uint64_t windows=0; };
    struct Query { Request request; uint32_t session; Callback callback; };
    std::atomic<bool> remote_enabled_{false};
    std::atomic<unsigned> traffic_enabled_{0}; // configured before start: 1 traffic, 2 tool tracks, 4 admin catalog
    std::mutex mutex_;
    std::condition_variable wake_;
    bool stopping_=true;
    int64_t router_time_=0;
    uint64_t router_tick_=0;
    std::thread thread_;
    std::map<uint32_t,Input> inputs_;
    std::map<std::string,proto::system_info::MonitoringRemote> active_remote_;
    std::deque<proto::system_info::MonitoringRecord> events_;
    std::deque<Query> queries_;
};
}
#endif
