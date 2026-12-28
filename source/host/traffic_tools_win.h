// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef HOST_TRAFFIC_TOOLS_WIN_H
#define HOST_TRAFFIC_TOOLS_WIN_H
#include "host/traffic_split.h"
#include "host/traffic_identity_win.h"
#include "host/meter_history.h"
#include <memory>
#include <set>

namespace host::traffic {
class ProgramCatalog final {
    using Id=ImageResolver::Id;
    struct Row {
        proto::system_info::NetworkExecutable image;
        Family family;
        bool waiting=false,ready=false;
        std::uint64_t early_rx=0,early_tx=0;
        unsigned early_mask=0;
        void resetEarly(){early_rx=early_tx=0;early_mask=0;}
    };
    std::map<Id,Row> records_;
    std::unique_ptr<ImageResolver> resolver_;
    std::set<std::string> watch_;
    std::uint64_t until_=0;
    unsigned families_=0,unresolved_=0;
    bool partial_=false,enabled_=false,tools_=false;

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
    bool selected(const proto::system_info::NetworkExecutable& image)const {
        const unsigned family=image.tool();
        const bool match=family && (families_&(1u<<(family-1)));
        return (family && tools_ && !until_) || match ||
               (!image.sha256().empty() && watch_.count(image.sha256()));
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
        }
    }
public:
    // A local mode change invalidates queued hashes, identities and the previous subscription.
    void configure(bool tools,bool enabled) {
        if(tools==tools_ && enabled==enabled_)return;
        resolver_.reset();records_.clear();watch_.clear();
        families_=unresolved_=0;until_=0;partial_=false;tools_=tools;enabled_=enabled;
    }
    void consume(const PidWindow& window,Totals& totals,proto::system_info::MonitoringSnapshot& current,
                 proto::system_info::MonitoringSnapshot& minute,unsigned slot) {
        if(!tools_ && !enabled_)return;
        collect();
        const auto now=GetTickCount64();
        if(until_ && now>=until_){watch_.clear();families_=0;until_=0;resetEarly();}
        // Never move cold-cache traffic into a later slot or a different minute.
        for(auto& item:records_){
            auto& r=item.second;
            if(!minute.duration_ms())r.resetEarly();
            if(!r.ready || !r.early_mask)continue;
            if(selected(r.image))
                addTrack(minute,r.image.sha256(),r.image.tool(),r.early_rx,r.early_tx,r.early_mask);
            r.resetEarly();
        }
        bool partial=window.partial || totals.incomplete;
        totals.tool_state=kToolScan;
        for(const auto& traffic:window.rows){
            if(!traffic.pid)continue;
            auto* row=resolve(traffic);
            if(!row){
                partial=true;
                if(unresolved_<0xffffffffu)++unresolved_;
                continue;
            }
            auto& image=row->image;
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
            }else if(selected(image)){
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
                 proto::system_info::MonitoringReport& report,bool allowed) {
        if(!request.want_catalog() && !request.has_watch())return;
        auto* out=report.mutable_catalog();
        if(!allowed || !enabled_)return;
        out->set_enabled(true);
        if(request.has_watch()){
            const auto& w=request.watch();
            if(w.sha256_size()<=48 && w.families()<=63 &&
               std::all_of(w.sha256().begin(),w.sha256().end(),[](const auto& hash){return hash.size()==32;})){
                const std::set<std::string> next(w.sha256().begin(),w.sha256().end());
                if(!until_ || w.families()!=families_ || next!=watch_)resetEarly();
                watch_=next;
                families_=w.families();until_=GetTickCount64()+24ull*3600*1000;
                out->set_watch_applied(true);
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
