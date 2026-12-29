// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef HOST_USAGE_STORAGE_H
#define HOST_USAGE_STORAGE_H
#include "host/program_usage.h"
#include "common/program_name.h"
#include "proto/system_info.pb.h"
#include <algorithm>
#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>

namespace host::traffic {
// Fixed ring below the pinned monitoring directory. Only the current day is
// resident. No I/O in the ETW callback or on a routine Console poll.
class UsageStorage {
    using Usage=proto::system_info::ProgramUsage;
    using Amount=proto::system_info::ProgramAmount;
    using Protect=QByteArray(*)(const QByteArray&);
    static constexpr int kCap=64*1024;
    Protect protect_,unprotect_;
    UsageDay today_;
    QString folder_;
    int day_=0,checked_day_=0;
    bool cleanup_issue_=false;
    bool dirty_=false,failed_=false,read_failed_=false;
    std::uint64_t next_write_=0;
    QString path(int day) const {
        return folder_+QStringLiteral("/usage-%1.dat").arg(day%UsageDay::kDays);
    }
    static void put(Amount* a,const UsageBytes& n) {
        a->set_lan_rx(n.by[Lan].rx);a->set_lan_tx(n.by[Lan].tx);
        a->set_wan_rx(n.by[Wan].rx);a->set_wan_tx(n.by[Wan].tx);
        a->set_private_rx(n.by[OtherPrivate].rx);a->set_private_tx(n.by[OtherPrivate].tx);
    }
    static UsageBytes get(const Amount& a) {
        UsageBytes n;
        n.by[Lan]={a.lan_rx(),a.lan_tx()};n.by[Wan]={a.wan_rx(),a.wan_tx()};
        n.by[OtherPrivate]={a.private_rx(),a.private_tx()};
        return n;
    }
    static Usage pack(const UsageDay& data,int date,unsigned days,unsigned observed) {
        Usage u;
        u.set_enabled(true);u.set_days(days);u.set_through_day(date);
        u.set_observed_ms(data.observed_ms);u.set_observed_days(observed);u.set_partial(data.partial);
        for(const auto& item:data.apps){
            auto* row=u.add_apps();row->set_exe(item.first);put(row,item.second);
        }
        if(data.other.total())put(u.mutable_other(),data.other);
        if(data.unknown.total())put(u.mutable_unknown(),data.unknown);
        return u;
    }
    bool readSlot(int date,Usage& u) const {
        if(folder_.isEmpty())return false;
        const auto name=path(date);
        const QFileInfo info(name);
        if(info.isSymLink())return false;
        if(!info.exists())return true;
        QFile in(name);
        if(!info.isFile() || info.size()>kCap || !in.open(QIODevice::ReadOnly))return false;
        auto raw=unprotect_(in.read(kCap));
        if(!raw.startsWith("APD1") || raw.size()>kCap ||
           !u.ParseFromArray(raw.constData()+4,raw.size()-4) || u.days()!=1 ||
           u.apps_size()>int(UsageDay::kApps) || u.through_day()<=0)return false;
        return unsigned(u.through_day())%UsageDay::kDays==unsigned(date)%UsageDay::kDays;
    }
    bool read(int date,UsageDay& data) const {
        Usage u;
        if(!readSlot(date,u))return false;
        if(u.through_day()!=date)return true; // absent or previous ring generation
        UsageDay fresh;
        for(const auto& row:u.apps()){
            if(row.exe().size()>UsageDay::kNameBytes ||
               (row.exe()!="System" && !common::program_name::valid(QString::fromStdString(row.exe()))))return false;
            fresh.apps[row.exe()]=get(row);
        }
        fresh.unknown=get(u.unknown());fresh.other=get(u.other());
        fresh.observed_ms=u.observed_ms();fresh.partial=u.partial();
        data=std::move(fresh);
        return true;
    }
    bool write() const {
        if(folder_.isEmpty() || read_failed_)return false;
        const auto file=path(day_);
        if(QFileInfo(file).isSymLink())return false;
        const auto raw=pack(today_,day_,1,1).SerializeAsString();
        const auto payload=protect_(QByteArray("APD1",4)+QByteArray::fromStdString(raw));
        if(payload.isEmpty() || payload.size()>kCap)return false;
        QSaveFile out(file);
        return out.open(QIODevice::WriteOnly) && out.write(payload)==payload.size() && out.commit();
    }
public:
    UsageStorage(Protect protect,Protect unprotect):protect_(protect),unprotect_(unprotect){}
    void setDirectory(const QString& folder) {
        if(folder==folder_)return;
        folder_=folder;checked_day_=0;
        if(!folder_.isEmpty() && day_ && read_failed_){
            UsageDay saved;
            if(read(day_,saved)){
                for(const auto& item:today_.apps)saved.charge(item.first,item.second);
                saved.other.add(today_.other);saved.unknown.add(today_.unknown);
                saved.observed_ms+=today_.observed_ms;saved.partial|=today_.partial;
                today_=std::move(saved);read_failed_=false;
            }
        }
    }
    // Called on the monitoring worker, even with collection disabled. A ring
    // limits space but overwrites no slots during days without activity.
    void expire(int today) {
        if(folder_.isEmpty() || today<=int(UsageDay::kDays) || today<=checked_day_)return;
        const int cutoff=today-int(UsageDay::kDays);
        if(day_ && day_<=cutoff){
            // Do not flush an expired, unsaved day on shutdown or resume.
            today_={};day_=0;dirty_=failed_=read_failed_=false;
        }
        // Check the whole ring once on opening or after an error, then only
        // slots crossing the boundary. Never remove an unverified file.
        const int first=cleanup_issue_ || !checked_day_ ? today-int(UsageDay::kDays)+1 :
            std::max(checked_day_+1,today-int(UsageDay::kDays)+1);
        cleanup_issue_=false;
        for(int day=first;day<=today;++day){
            Usage saved;
            if(!readSlot(day,saved)){cleanup_issue_=true;continue;}
            if(saved.through_day()>0 && saved.through_day()<=cutoff &&
               !QFile::remove(path(day)))cleanup_issue_=true;
        }
        checked_day_=today;
    }
    bool cleanupIssue() const { return cleanup_issue_; }
    void flush() {
        if(!dirty_)return;
        failed_=!write();
        dirty_=failed_;
    }
    static int date(qint64 utc) {
        return int(QDateTime::fromSecsSinceEpoch(utc).date().toJulianDay());
    }
    UsageDay& beginDay(int date,std::uint64_t uptime) {
        if(date!=day_){
            flush();
            today_={};day_=date;
            read_failed_=!read(date,today_);
            next_write_=uptime+300000;
        }else if(dirty_ && uptime>=next_write_){
            flush();next_write_=uptime+300000;
        }
        dirty_=true;
        return today_;
    }
    static Usage recent(const UsageSummary& summary) {
        auto reply=pack(summary,0,0,0);
        reply.set_recent(true);return reply;
    }
    Usage summarize(int date,unsigned days) const {
        if(days!=1 && days!=7 && days!=UsageDay::kDays)return {};
        bool issue=failed_ || read_failed_ || cleanup_issue_ || folder_.isEmpty();
        UsageSummary result;
        for(int i=0;i<int(days);++i){
            if(date-i==day_){result.merge(today_);continue;}
            UsageDay older;
            if(!read(date-i,older))issue=true;
            else result.merge(older);
        }
        result.limit();
        auto reply=pack(result,date,days,result.observed_days);
        reply.set_storage_issue(issue);
        return reply;
    }
};
}
#endif
