// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef HOST_NETWORK_DIAGNOSTICS_COLLECTOR_H
#define HOST_NETWORK_DIAGNOSTICS_COLLECTOR_H
#include "proto/network_diagnostics.pb.h"
#include <atomic>
#include <functional>
#include <memory>
#include <thread>
namespace base { class TaskRunner; }
namespace host {
int runNetworkDiagnosticsCollectorProcess();
int runNetworkDiagnosticsSelfTest();
class NetworkDiagnosticsCollector {
public:
    explicit NetworkDiagnosticsCollector(std::shared_ptr<base::TaskRunner> runner);
    ~NetworkDiagnosticsCollector();
    bool collect(const proto::system_info::NetworkDiagnosticsRequest& request,
        std::function<void(proto::system_info::NetworkDiagnosticsReport)> callback);
private:
    struct State;
    std::shared_ptr<State> state_;
    std::thread worker_;
};
}
#endif
