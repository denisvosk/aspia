// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef HOST_TRAFFIC_ETW_WIN_H
#define HOST_TRAFFIC_ETW_WIN_H
#include "host/traffic_split.h"
#include <map>
#include <memory>
#include <utility>
namespace host::traffic {
class Meter final {
public:
    using Adapters=std::map<std::uint64_t,std::pair<std::uint64_t,std::uint64_t>>;
    Meter();
    ~Meter();
    // Called on the monitoring worker, once per physical adapter sample.
    bool sample(bool enabled,const Adapters& physical,Totals& out);
private:
    struct Session;
    std::unique_ptr<Session> session_;
    std::uint64_t retry_at_=0;
};
}
#endif
