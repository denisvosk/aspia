// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef HOST_UPDATE_CONTROL_H
#define HOST_UPDATE_CONTROL_H
#include "proto/system_info.pb.h"
#include <functional>
#include <memory>
#include <mutex>
namespace base { class TaskRunner; }
namespace host {
// Serializes update commands onto the service's owning thread. No URL, package path or
// command line is accepted from a remote peer. Authorization is performed by the session.
class UpdateControl final {
public:
    using Request = proto::system_info::HostUpdateRequest;
    using Report = proto::system_info::HostUpdateReport;
    using Handler = std::function<Report(const Request&)>;
    using Callback = std::function<void(Report)>;
    static UpdateControl& instance();
    void attach(std::shared_ptr<base::TaskRunner>, std::weak_ptr<int> lifetime, Handler);
    void detach();
    void request(Request, std::shared_ptr<base::TaskRunner> reply_runner, Callback);
private:
    std::mutex mutex_;
    std::shared_ptr<base::TaskRunner> runner_;
    std::weak_ptr<int> lifetime_;
    Handler handler_;
};
}
#endif
