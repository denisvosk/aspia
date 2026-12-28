// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef HOST_NETWORK_RESOURCE_SNAPSHOT_H
#define HOST_NETWORK_RESOURCE_SNAPSHOT_H

#include "proto/system_info.pb.h"
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <string>
#include <utility>

namespace host {
// Called under the collector lock. One bounded continuation and one set of
// saved names, held in memory only. Neither is used as an authorization token.
class NetworkResourceSnapshot {
public:
    using Clock=std::chrono::steady_clock;
    using Owner=std::pair<std::string,std::string>; // Router operator and Host user
    using Report=proto::system_info::NetworkResourcesReport;
    using Request=proto::system_info::NetworkResourcesRequest;
    using Time=Clock::time_point;
    static constexpr auto kFilesLifetime=std::chrono::seconds(120);
    static constexpr auto kNamesLifetime=std::chrono::minutes(5);

    void reset() {
        ++generation_;
        files_=Report();names_=Report();owner_={};
    }
    void expire(Time now) {
        if(now-file_time_>=kFilesLifetime && files_.snapshot_id())files_=Report();
        if(now-name_time_>=kNamesLifetime && names_.accounts_complete())names_=Report();
    }
    // Reserve a new scan. Changing Windows session while the helper runs
    // invalidates its generation, so even late completions cannot repopulate it.
    uint64_t begin(const Owner& owner,bool force,Time now,bool* read_names) {
        expire(now);
        if(owner_!=owner || force)reset();
        owner_=owner;
        *read_names=!names_.accounts_complete() || now-name_time_>=kNamesLifetime-std::chrono::seconds(32);
        if(*read_names)names_=Report();
        return ++generation_;
    }

    Report complete(uint64_t generation,Report data,const Request& request,Time start,Time now) {
        if(generation!=generation_)return stale();
        if(data.status()!=Report::SUCCESS && data.status()!=Report::PARTIAL)return data;
        if(!data.local_handles() || data.files_size()>4096 || data.accounts_size()>512)return stale();
        if(names_.accounts_complete()) {
            if(now-name_time_>=kNamesLifetime)return stale();
            data.mutable_accounts()->CopyFrom(names_.accounts());
            data.set_accounts_available(true);
            data.set_accounts_complete(true);
            data.set_accounts_age_seconds(static_cast<uint32_t>(
                std::chrono::duration_cast<std::chrono::seconds>(now-name_time_).count()));
        } else if(data.accounts_complete()) {
            name_time_=start;
            names_.mutable_accounts()->CopyFrom(data.accounts());
            names_.set_accounts_complete(true);
        }
        files_=std::move(data);
        file_time_=now;
        if(++id_==0)++id_;
        files_.set_snapshot_id(id_);
        return page(0,request.limit());
    }

    Report next(const Owner& owner,const Request& request,Time now) {
        expire(now);
        if(owner!=owner_ || !request.snapshot_id() || request.snapshot_id()!=files_.snapshot_id() ||
           !request.cursor() || request.cursor()>=static_cast<uint32_t>(files_.files_size()))
            return stale();
        return page(request.cursor(),request.limit());
    }
    static Report stale() {
        Report r;r.set_status(Report::STALE);return r;
    }
private:
    Report page(uint32_t begin,uint32_t limit) {
        Report out;
        out.set_status(files_.status());
        out.set_snapshot_id(files_.snapshot_id());
        out.set_local_handles(files_.local_handles());
        out.set_files_available(files_.files_available());
        out.set_computer_name(files_.computer_name());
        out.set_collected_at(files_.collected_at());
        if(!begin) {
            out.set_accounts_available(files_.accounts_available());
            out.set_accounts_complete(files_.accounts_complete());
            out.set_accounts_age_seconds(files_.accounts_age_seconds());
            out.mutable_accounts()->CopyFrom(files_.accounts());
            out.mutable_notes()->CopyFrom(files_.notes());
        }
        // Leave headroom for the SystemInfo envelope, cursor and status.
        constexpr size_t budget=500*1024;
        size_t used=out.ByteSizeLong();
        auto i=begin;
        const auto count=static_cast<uint32_t>(files_.files_size());
        const auto end=(std::min)(count,begin+std::clamp(limit?limit:128u,1u,128u));
        for(;i<end;++i) {
            const auto& file=files_.files(static_cast<int>(i));
            used+=file.ByteSizeLong()+8;
            if(used>budget)break;
            *out.add_files()=file;
        }
        if(out.ByteSizeLong()>budget || (i==begin && i<count)) {
            files_=Report();
            out=Report();out.set_status(Report::UNAVAILABLE);
            return out;
        }
        out.set_next_cursor(i);out.set_more(i<count);
        if(i==count)files_=Report();
        return out;
    }
    Owner owner_;
    uint64_t id_=static_cast<uint64_t>(Clock::now().time_since_epoch().count()),generation_=0;
    Time file_time_{},name_time_{};
    Report files_,names_;
};
}
#endif
