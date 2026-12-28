// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef HOST_NETWORK_RESOURCES_COLLECTOR_H
#define HOST_NETWORK_RESOURCES_COLLECTOR_H
#include "proto/system_info.pb.h"
#include <atomic>
#include <functional>
#include <memory>
#include <thread>
#include <string>
namespace base { class TaskRunner; }
namespace host {
int runNetworkResourcesCollectorProcess();
int runNetworkResourcesSelfTest();
class NetworkResourcesCollector {
public:
    explicit NetworkResourcesCollector(std::shared_ptr<base::TaskRunner> runner);
    ~NetworkResourcesCollector();
    static void invalidateSnapshots();
    bool collect(std::string router_operator, std::string host_user,
                 const proto::system_info::NetworkResourcesRequest& request,
                 std::function<void(proto::system_info::NetworkResourcesReport)> callback);
private:
    struct State;
    std::shared_ptr<State> state_;
    std::thread worker_;
};
} // namespace host
#endif
