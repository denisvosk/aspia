// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef HOST_METER_HISTORY_H
#define HOST_METER_HISTORY_H
#include "proto/system_info.pb.h"
#include <algorithm>
#include <cstdint>

namespace host::traffic {
// One bin per digest and family; running several copies is not several elapsed intervals.
inline void addTrack(proto::system_info::MonitoringSnapshot& sample,const std::string& digest,
                     unsigned tool,std::uint64_t rx,std::uint64_t tx,unsigned mask) {
    if((digest.empty() && !tool) || (!digest.empty() && digest.size()!=32) || tool>6 || !(mask&4095u))return;
    for(auto& t:*sample.mutable_tracks()){
        if(t.tool()!=tool || t.sha256()!=digest)continue;
        t.set_rx(t.rx()+rx);t.set_tx(t.tx()+tx);t.set_active_5s(t.active_5s()|(mask&4095u));
        return;
    }
    if(sample.tracks_size()>=32){sample.set_tracks_partial(true);return;}
    auto* t=sample.add_tracks();t->set_sha256(digest);t->set_tool(tool);
    t->set_rx(rx);t->set_tx(tx);t->set_active_5s(mask&4095u);
}

// Preserve the last state, counters for the full window and CPU mean/peak.
// An unmeasured interval must not be averaged as an idle CPU.
inline void accumulateMeter(proto::system_info::MonitoringMeter* dst,
                            const proto::system_info::MonitoringMeter& s) {
    const auto mean=[](unsigned previous,unsigned count,unsigned value,bool known){
        return known?(previous*count+value+count/2)/(count+1):previous;
    };
    dst->set_enabled(s.enabled());dst->set_active(s.active());dst->set_windivert(s.windivert());
    if(s.win_error())dst->set_win_error(s.win_error());
    dst->set_cpu_milli_percent(mean(dst->cpu_milli_percent(),dst->cpu_samples(),s.cpu_milli_percent(),s.cpu_known()));
    dst->set_host_cpu_milli_percent(mean(dst->host_cpu_milli_percent(),dst->host_cpu_samples(),
                                          s.host_cpu_milli_percent(),s.host_cpu_known()));
    dst->set_peak_cpu(std::max(dst->peak_cpu(),s.peak_cpu()));
    dst->set_host_peak_cpu(std::max(dst->host_peak_cpu(),s.host_peak_cpu()));
    dst->set_memory_kib(s.memory_kib());dst->set_host_memory_kib(s.host_memory_kib());
    dst->set_host_private_kib(s.host_private_kib());dst->set_host_handles(s.host_handles());
    dst->set_host_threads(s.host_threads());dst->set_service_elapsed_ms(s.service_elapsed_ms());
    dst->set_logical_processors(s.logical_processors());
    dst->set_tools_enabled(dst->tools_enabled()||s.tools_enabled());
    dst->set_tool_samples(dst->tool_samples()+s.tool_samples());
    dst->set_tool_partial(dst->tool_partial()+s.tool_partial());
    for(const auto& tool:s.tool_traffic()){
        proto::system_info::MonitoringToolTraffic* match=nullptr;
        for(auto& item:*dst->mutable_tool_traffic())if(item.tool()==tool.tool()){match=&item;break;}
        if(!match){*dst->add_tool_traffic()=tool;continue;}
        match->set_present_samples(match->present_samples()+tool.present_samples());
        match->set_rx_bytes(match->rx_bytes()+tool.rx_bytes());
        match->set_tx_bytes(match->tx_bytes()+tool.tx_bytes());
    }
    dst->set_samples(dst->samples()+1);
    dst->set_active_samples(dst->active_samples()+s.active_samples());
    dst->set_error_samples(dst->error_samples()+s.error_samples());
    dst->set_host_cpu_samples(dst->host_cpu_samples()+s.host_cpu_samples());
    dst->set_cpu_samples(dst->cpu_samples()+s.cpu_samples());
    dst->set_io_samples(dst->io_samples()+s.io_samples());
    dst->set_cpu_known(dst->cpu_samples()!=0);dst->set_host_cpu_known(dst->host_cpu_samples()!=0);
    dst->set_io_known(dst->io_samples()!=0);
    dst->set_events(dst->events()+s.events());
    dst->set_events_lost(dst->events_lost()+s.events_lost());
    dst->set_buffers_lost(dst->buffers_lost()+s.buffers_lost());
    dst->set_bootstraps(dst->bootstraps()+s.bootstraps());
    dst->set_host_read_bytes(dst->host_read_bytes()+s.host_read_bytes());
    dst->set_host_write_bytes(dst->host_write_bytes()+s.host_write_bytes());
    dst->set_adapter_rx_bytes(dst->adapter_rx_bytes()+s.adapter_rx_bytes());
    dst->set_adapter_tx_bytes(dst->adapter_tx_bytes()+s.adapter_tx_bytes());
}

// Construct an allowlisted sample. No sessions, names, addresses or remote events.
inline proto::system_info::MonitoringSnapshot meterSample(
    const proto::system_info::MonitoringSnapshot& s) {
    proto::system_info::MonitoringSnapshot result;
    result.set_time_utc(s.time_utc());result.set_host_time_utc(s.host_time_utc());
    result.set_router_time_utc(s.router_time_utc());result.set_duration_ms(s.duration_ms());
    result.set_uptime_ms(s.uptime_ms());result.set_cpu_known(s.cpu_known());
    result.set_cpu_permille(s.cpu_permille());result.set_cpu_peak_permille(s.cpu_peak_permille());
    result.set_ram_total(s.ram_total());result.set_ram_used(s.ram_used());
    result.set_network_known(s.network_known());
    if(s.has_traffic())*result.mutable_traffic()=s.traffic();
    if(s.has_meter())*result.mutable_meter()=s.meter();
    return result;
}
}
#endif
