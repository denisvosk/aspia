// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef HOST_SHADOW_COPIES_COLLECTOR_H
#define HOST_SHADOW_COPIES_COLLECTOR_H
#include "proto/shadow_copies.pb.h"
#include <functional>
#include <memory>
#include <thread>
namespace base { class TaskRunner; }
namespace host {
int runShadowCopiesCollectorProcess();
int runScheduledShadowCopyCreate();
int runShadowCopiesSelfTest(); // Pure validation; never invokes VSS or changes tasks/files.
class ShadowCopiesCollector {
public:
    explicit ShadowCopiesCollector(std::shared_ptr<base::TaskRunner> runner);
    ~ShadowCopiesCollector();
    bool collect(const proto::system_info::ShadowCopiesRequest& request,
        std::function<void(proto::system_info::ShadowCopiesReport)> callback);
private:
    struct State;
    std::shared_ptr<State> state_;
    std::thread worker_;
};
}
#endif
