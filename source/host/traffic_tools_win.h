// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef HOST_TRAFFIC_TOOLS_WIN_H
#define HOST_TRAFFIC_TOOLS_WIN_H
#include "common/program_name.h"
#include "host/traffic_split.h"
#include "host/traffic_identity_win.h"
#include "host/meter_history.h"
#include "host/program_watch.h"
#include "host/program_usage.h"
#include <memory>
#include <set>

namespace host::traffic {
class ProgramCatalog final {
    using Id=ImageResolver::Id;
    struct Row {
        proto::system_info::NetworkExecutable image;
        Family family;
        std::string name_key,usage_name;
        bool waiting=false,ready=false;
        std::uint64_t early_rx=0,early_tx=0;
        unsigned early_mask=0;
        void resetEarly(){early_rx=early_tx=0;early_mask=0;}
    };
    std::map<Id,Row> records_;
    std::unique_ptr<ImageResolver> resolver_;
    std::set<std::string> watch_,names_;
    std::uint64_t until_=0;
    unsigned families_=0,unresolved_=0;
    bool partial_=false,enabled_=false,tools_=false,persistent_=false;

    static std::wstring imageName(HANDLE process,DWORD flags) {
        wchar_t buffer[1024];
        DWORD size=1024;
        if(!QueryFullProcessImageNameW(process,flags,buffer,&size) || !size)return {};
        return std::wstring(buffer,size);
    }
    static std::string utf8(const std::wstring& s) {
        char buf[1536];
        int n=WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,s.data(),int(s.size()),buf,sizeof(buf),nullptr,nullptr);
        return n>0 ? std::string(buf,size_t(n)) : std::string();
    }
    static unsigned category(const std::wstring& path,const wchar_t* name){
        if(!_wcsicmp(name,L"BackgroundDownload.exe"))return 2;
        wchar_t root[MAX_PATH];
        const UINT n=GetWindowsDirectoryW(root,MAX_PATH);
        if(n && n<MAX_PATH && path.size()>n && path[n]==L'\\' && !_wcsnicmp(path.c_str(),root,n))return 1;
        return 0;
    }
    Row* resolve(const PidTraffic& sample) {
        LocalFile process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,sample.pid));
        FILETIME start{},end{},kernel{},user{};
        if(!process.handle || !GetProcessTimes(process.handle,&start,&end,&kernel,&user) ||
           !sample.matches(fileStamp(start)))return nullptr;
        Id key{sample.pid,fileStamp(start)};
        auto it=records_.find(key);
        if(it==records_.end()){
            const auto path=imageName(process.handle,0);
            const auto encoded=utf8(path);
            if(encoded.empty())return nullptr;
            if(records_.size()>=384){
                auto oldest=std::min_element(records_.begin(),records_.end(),[](const auto& a,const auto& b){
                    return a.second.image.last_seen_ms()<b.second.image.last_seen_ms();
                });
                records_.erase(oldest);partial_=true;
            }
            it=records_.try_emplace(key).first;
            auto& r=it->second;
            const auto* name=std::wcsrchr(path.c_str(),L'\\');
            name=name?name+1:path.c_str();
            r.image.set_pid(sample.pid);r.image.set_creation(key.second);r.image.set_path(encoded);
            r.family.hint(toolName(name));
            const auto base=QString::fromWCharArray(name);
            if(enabled_ && common::program_name::valid(base))
                r.usage_name=base.toCaseFolded().toStdString();
            r.image.set_tool(r.family.id);r.image.set_kind(category(path,name));
        }
        auto& r=it->second;
        if(!r.waiting && !r.ready){
            if(!resolver_)resolver_=std::make_unique<ImageResolver>();
            r.waiting=resolver_->submit({key.first,key.second,imageName(process.handle,PROCESS_NAME_NATIVE),enabled_});
            if(!r.waiting)partial_=true;
        }
        return &r;
    }
    bool selected(const Row& row)const {
        if(!enabled_)return false;
        const auto& image=row.image;
        const unsigned family=image.tool();
        const bool match=family && (families_&(1u<<(family-1)));
        // The separate six-tool diagnostic counters do not select timeline lanes.
        return match ||
               (!image.sha256().empty() && (watch_.count(image.sha256()) ||
                (!family && image.kind()!=3 && names_.count(row.name_key))));
    }
    void resetEarly(){
        for(auto& item:records_)item.second.resetEarly();
    }
    void collect() {
        if(!resolver_)return;
        for(auto& result:resolver_->results()){
            auto it=records_.find(result.first);
            if(it==records_.end())continue;
            auto& r=it->second;
            r.ready=true;r.waiting=false;
            r.family.hint(result.second.family.id);
            if(result.second.family.conflict || r.family.conflict){
                r.image.set_kind(3);r.image.set_tool(0);
            }else r.image.set_tool(r.family.id);
            r.image.set_sha256(result.second.digest);r.image.set_version(result.second.version);
            if(enabled_ && !result.second.digest.empty()){
                QString name=QString::fromStdWString(result.second.original_exe);
                if(common::program_name::valid(name))r.image.set_original_exe(name.toStdString());
                else name=QString::fromStdString(r.image.path()).section(QLatin1Char('\\'),-1);
                r.name_key=common::program_name::key(name).toStdString();
            }
        }
    }
public:
    bool selectWatch(const Watch& w) {
        if(!validWatch(w) || (persistent_ && !w.persist()))return false;
        const std::set<std::string> next(w.sha256().begin(),w.sha256().end());
        const std::set<std::string> names(w.name_keys().begin(),w.name_keys().end());
        if(w.families()!=families_ || next!=watch_ || names!=names_)resetEarly();
        names_=names;watch_=next;families_=w.families();persistent_=w.persist();
        until_=persistent_?0:GetTickCount64()+24ull*3600*1000;
        return true;
    }
    // Local disable pauses selected tracks, including while the independent JSON option is on.
    void configure(bool tools,bool enabled) {
        if(tools==tools_ && enabled==enabled_)return;
        resolver_.reset();records_.clear();
        if(!persistent_){watch_.clear();names_.clear();families_=0;until_=0;}
        unresolved_=0;partial_=false;tools_=tools;enabled_=enabled;
    }
    // The only process metadata in live responses is the winning PID and its
    // validated basename. Reuse this interval's existing catalog resolution.
    void prepareLive(proto::system_info::LiveNetwork& live,const PidWindow& window,
                     const Totals& totals,const MinuteNetwork& recent,bool catalog) const {
        const auto mean=recent.summarize();
        live.set_processes(catalog);
        live.set_mean_ms(mean.ms);
        live.set_mean_incomplete(mean.incomplete);
        for(auto network:{Lan,Wan,OtherPrivate}){
            auto* lane=network==Lan?live.mutable_lan():network==Wan?live.mutable_wan():live.mutable_other();
            lane->set_mean_rx(mean.by[network].rx);
            lane->set_mean_tx(mean.by[network].tx);
            lane->set_tx(totals.sent[network]);
            lane->set_rx(totals.bytes[network]-totals.sent[network]);
            if(!catalog || !totals.bytes[network])continue;
            const Rank rank(window,totals,network);
            lane->set_partial(rank.missing.sum()!=0);
            auto copy=[&](proto::system_info::NetworkLeader* to,const Rank::Winner& from){
                const auto& item=window.rows[from.index];
                if(item.creation){
                    const auto it=records_.find(Id{item.pid,item.creation});
                    if(it!=records_.end())to->set_exe(it->second.usage_name);
                }
                to->set_pid(from.pid);
                to->set_rx(from.bytes.rx);to->set_tx(from.bytes.tx);
            };
            if(rank.top.pid)copy(lane->mutable_top(),rank.top);
            if(rank.receiver.pid)copy(lane->mutable_receiver(),rank.receiver);
            if(rank.sender.pid)copy(lane->mutable_sender(),rank.sender);
        }
    }

    void consume(PidWindow& window,Totals& totals,proto::system_info::MonitoringSnapshot& current,
                 proto::system_info::MonitoringSnapshot& minute,unsigned slot,
                 UsageInterval* usage) {
        if(!tools_ && !enabled_)return;
        collect();
        const auto now=GetTickCount64();
        if(until_ && now>=until_){watch_.clear();names_.clear();families_=0;until_=0;resetEarly();}
        // Never move cold-cache traffic into a later slot or a different minute.
        for(auto& item:records_){
            auto& r=item.second;
            if(!minute.duration_ms())r.resetEarly();
            if(!r.ready || !r.early_mask)continue;
            if(selected(r))
                addTrack(minute,r.image.sha256(),r.image.tool(),r.early_rx,r.early_tx,r.early_mask);
            r.resetEarly();
        }
        bool partial=window.partial || totals.incomplete;
        totals.tool_state=kToolScan;
        for(auto& traffic:window.rows){
            if(traffic.pid<=4){
                if(traffic.pid==4 && usage){
                    usage->add("System",traffic);
                }
                continue; // System isn't an executable in the catalog.
            }
            auto* row=resolve(traffic);
            if(!row){
                partial=true;
                if(unresolved_<0xffffffffu)++unresolved_;
                continue;
            }
            auto& image=row->image;
            if(usage)usage->add(row->usage_name,traffic);
            if(enabled_)traffic.creation=image.creation();
            image.set_last_seen_ms(now);
            image.set_rx(image.rx()+traffic.rx);image.set_tx(image.tx()+traffic.tx);
            const auto family=image.tool();
            const unsigned mask=family ? 1u<<(family-1) : 0u;
            if(!row->ready)partial=true;
            if(tools_ && family){
                totals.tool_state|=mask;
                totals.tool_bytes[family-1][0]+=traffic.rx;
                totals.tool_bytes[family-1][1]+=traffic.tx;
            }
            if(!row->ready){
                row->early_rx+=traffic.rx;row->early_tx+=traffic.tx;row->early_mask|=1u<<slot;
            }else if(selected(*row)){
                addTrack(current,enabled_?image.sha256():std::string(),family,traffic.rx,traffic.tx,1);
            }
        }
        if(partial){
            totals.tool_state|=kToolPartial;
            current.set_tracks_partial(true);
        }
        partial_|=window.partial;
    }

    void respond(const proto::system_info::MonitoringRequest& request,
                 proto::system_info::MonitoringReport& report,bool allowed,bool saved) {
        if(!request.want_catalog() && !request.has_watch())return;
        auto* out=report.mutable_catalog();
        out->set_supports_name_keys(true);
        if(!allowed || !enabled_)return;
        out->set_enabled(true);
        if(request.has_watch()){
            const auto& w=request.watch();
            if((!w.persist() || saved) && selectWatch(w)){
                out->set_watch_applied(true);
                out->set_watch_saved(saved && w.persist());
            }
        }
        if(!request.want_catalog())return;
        collect();
        out->set_partial(partial_);out->set_unresolved(unresolved_);
        std::vector<const proto::system_info::NetworkExecutable*> sorted;
        for(const auto& item:records_){
            if(!item.second.ready)out->set_pending(out->pending()+1);
            sorted.push_back(&item.second.image);
        }
        std::sort(sorted.begin(),sorted.end(),[](const auto* a,const auto* b){
            if(bool(a->tool())!=bool(b->tool()))return bool(a->tool());
            return a->last_seen_ms()>b->last_seen_ms();
        });
        size_t budget=60*1024;
        for(const auto* image:sorted){
            const size_t cost=image->ByteSizeLong()+8;
            if(cost>budget){out->set_partial(true);break;}
            *out->add_images()=*image;budget-=cost;
        }
    }
};
}
#endif
