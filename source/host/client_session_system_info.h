//
// Aspia Project
// Copyright (C) 2016-2024 Dmitry Chapyshev <dmitry@aspia.ru>
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program. If not, see <https://www.gnu.org/licenses/>.
//

#ifndef HOST_CLIENT_SESSION_SYSTEM_INFO_H
#define HOST_CLIENT_SESSION_SYSTEM_INFO_H

#include "base/macros_magic.h"
#include "host/client_session.h"
#include "host/diagnostic_collector.h"
#include "host/cleanup_service.h"
#include "host/network_resources_collector.h"
#include "host/network_diagnostics_collector.h"
#include "host/shadow_copies_collector.h"
#include <chrono>

namespace host {

class ClientSessionSystemInfo final : public ClientSession
{
public:
    ClientSessionSystemInfo(std::unique_ptr<base::TcpChannel> channel, std::shared_ptr<base::TaskRunner> runner);
    ~ClientSessionSystemInfo() final;

protected:
    // ClientSession implementation.
    void onStarted() final;
    void onReceived(uint8_t channel_id, const base::ByteArray& buffer) final;
    void onWritten(uint8_t channel_id, size_t pending) final;

private:
    void sendDiagnosticReport(proto::system_info::DiagnosticsReport report, uint32_t channel, bool completed = true);
    void onMonitoringRequest(const proto::system_info::MonitoringRequest& request);
    void onCleanupRequest(const proto::system_info::CleanupRequest& request);
    void onNetworkResourcesRequest(const proto::system_info::NetworkResourcesRequest& request);
    void onNetworkDiagnosticsRequest(const proto::system_info::NetworkDiagnosticsRequest&);
    void onHostUpdateRequest(const proto::system_info::HostUpdateRequest&);
    void onHostPreferences(const proto::system_info::HostPreferencesRequest&);
    bool preferences_inflight_ = false;
    void onShadowCopiesRequest(const proto::system_info::ShadowCopiesRequest&);
    bool network_diagnostics_inflight_ = false;
    bool host_update_inflight_ = false;
    bool shadow_copies_inflight_ = false;
    bool cleanup_inflight_ = false;
    bool network_inflight_ = false;
    bool diagnostic_inflight_ = false;
    bool monitoring_inflight_ = false;
    DiagnosticCollector diagnostics_;
    CleanupTask cleanup_;
    NetworkResourcesCollector network_resources_;
    NetworkDiagnosticsCollector network_diagnostics_;
    ShadowCopiesCollector shadow_copies_;
    std::shared_ptr<base::TaskRunner> monitor_runner_;
    std::shared_ptr<int> monitor_lifetime_ = std::make_shared<int>(0);
    std::chrono::steady_clock::time_point last_network_diagnostics_request_;
    std::chrono::steady_clock::time_point last_host_update_request_;
    std::chrono::steady_clock::time_point last_shadow_copies_request_;
    std::chrono::steady_clock::time_point last_cleanup_request_;
    std::chrono::steady_clock::time_point last_network_request_;
    std::chrono::steady_clock::time_point last_monitor_request_;
    std::chrono::steady_clock::time_point last_diagnostic_request_;
    DISALLOW_COPY_AND_ASSIGN(ClientSessionSystemInfo);
};

} // namespace host

#endif // HOST_CLIENT_SESSION_SYSTEM_INFO_H
