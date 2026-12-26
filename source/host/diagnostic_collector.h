// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef HOST_DIAGNOSTIC_COLLECTOR_H
#define HOST_DIAGNOSTIC_COLLECTOR_H
#include "proto/system_info.pb.h"
#include <atomic>
#include <functional>
#include <memory>
#include <thread>
namespace base { class TaskRunner; }
namespace host {
int runDiagnosticCollectorProcess();
class DiagnosticCollector {
public:
    explicit DiagnosticCollector(std::shared_ptr<base::TaskRunner> runner);
    ~DiagnosticCollector();
    bool collect(const proto::system_info::DiagnosticsRequest& request,
                 std::function<void(proto::system_info::DiagnosticsReport)> callback);
private:
    struct State;
    std::shared_ptr<State> state_;
    std::thread worker_;
};
} // namespace host
#endif
