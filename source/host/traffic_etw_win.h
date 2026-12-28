// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef HOST_TRAFFIC_ETW_WIN_H
#define HOST_TRAFFIC_ETW_WIN_H
#include "host/traffic_split.h"
#include "host/traffic_processes.h"
#include <map>
#include <memory>
#include <utility>
namespace host::traffic {
// Current sampling interval, never a lifetime total. CPU is the consumer
// thread's share of machine capacity, in thousandths of one percent.
struct Stats {
    bool active=false, cpu_known=false;
    unsigned cpu_milli_percent=0, buffer_kib=0, lost=0, error=0, events=0, buffers_lost=0;
};
class Meter final {
public:
    static constexpr bool kWinDivert=false;
    using Adapters=std::map<std::uint64_t,std::pair<std::uint64_t,std::uint64_t>>;
    Meter();
    ~Meter();
    // Called on the monitoring worker, once per physical adapter sample.
    bool sample(bool enabled,const Adapters& physical,Totals& out,PidWindow* processes=nullptr);
    const Stats& stats()const {return stats_;}
private:
    struct Session;
    Stats stats_;
    bool first_sample_=true;
    std::unique_ptr<Session> session_;
    std::uint64_t retry_at_=0;
};
}
#endif
