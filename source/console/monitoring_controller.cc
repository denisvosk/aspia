// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#include "console/monitoring_controller.h"
#include "console/monitoring_request.h"
#include "console/monitoring_archive.h"
#include <QCryptographicHash>
#include <QDateTime>
#include <QSet>
#include <algorithm>
namespace console {
using Report=proto::system_info::MonitoringReport;
MonitoringController::MonitoringController(QObject* parent):QObject(parent) {
    history_from_=QDateTime::currentSecsSinceEpoch()-86400;
    connect(&refresh_timer_,&QTimer::timeout,this,[this](){refresh(history_enabled_);});
    archive_=std::make_unique<MonitoringArchive>(
        [this](const QString& scope,const Report& report,qint64 from){restore(scope,report,from);},
        [this](bool available){archive_available_=available;archive_loading_=false;
            if(pending_refresh_){const bool history=pending_history_;pending_refresh_=pending_history_=false;refresh(history);}
        });
}
MonitoringController::~MonitoringController(){stop();archive_.reset();}
void MonitoringController::setTargets(QVector<InventoryTarget> targets) {
    QSet<QString> seen;QVector<InventoryTarget> unique;
    for(auto& target:targets)if(!seen.contains(target.key)){seen.insert(target.key);unique.push_back(std::move(target));}
    bool changed=unique.size()!=targets_.size();
    if(!changed)for(int i=0;i<unique.size();++i) {
        const auto& a=unique[i];const auto& b=targets_[i];
        const bool identityChanged=a.config.username!=b.config.username ||
            a.config.password!=b.config.password || bool(a.config.router_config)!=bool(b.config.router_config) ||
            (a.config.router_config&&b.config.router_config&&
             (a.config.router_config->username!=b.config.router_config->username ||
              a.config.router_config->password!=b.config.router_config->password));
        if(identityChanged)entries_.remove(a.key);
        if(a.key!=b.key || identityChanged)changed=true;
    }
    for(const auto& target:unique) {
        const auto it=entries_.find(target.key);
        if(it!=entries_.end()&&!it->scope.isEmpty()&&it->scope!=archiveScope(target))entries_.erase(it);
    }
    if(changed)stop();
    targets_=std::move(unique);
    if(changed&&(enabled_||history_enabled_))refresh(history_enabled_);
}
void MonitoringController::setEnabled(bool enabled) {
    enabled_=enabled;
    if(enabled_){refresh_timer_.start(interval_seconds_*1000);refresh(history_enabled_);}
    else{refresh_timer_.stop();stop();}
    emit pollingChanged();
}
void MonitoringController::setIntervalSeconds(int seconds) {
    interval_seconds_=std::clamp(seconds,1,3600);
    if(enabled_)refresh_timer_.start(interval_seconds_*1000);
    emit pollingChanged();
}
void MonitoringController::setHistoryFrom(qint64 utc) {
    const qint64 now=QDateTime::currentSecsSinceEpoch();
    history_from_=std::clamp(utc,now-35*86400,now);
}
void MonitoringController::refresh(bool history) {
    if(archive_loading_){pending_refresh_=true;pending_history_=pending_history_||history;return;}
    if(busy()){pending_refresh_=true;pending_history_=pending_history_||history;return;}
    cycle_history_=history;
    for(const auto& target:targets_)pending_.enqueue(target);
    pump();
}
void MonitoringController::stop() {
    pending_refresh_=pending_history_=false;pending_.clear();
    for(const auto& work:running_)if(work->request){work->request->close();delete work->request;work->request=nullptr;}
    running_.clear();emit progressChanged(0,0);
}
Report MonitoringController::latest(const QString& key)const{const auto e=entries_.value(key);return e.authorized?e.latest:Report();}
QVector<MonitoringPoint> MonitoringController::points(const QString& key)const{const auto e=entries_.value(key);return e.authorized?e.points:QVector<MonitoringPoint>();}
QVector<MonitoringMarker> MonitoringController::markers(const QString& key)const{const auto e=entries_.value(key);return e.authorized?e.markers:QVector<MonitoringMarker>();}
QString MonitoringController::status(const QString& key)const{return entries_.value(key).error;}
bool MonitoringController::historyGap(const QString& key)const{return entries_.value(key).gap;}
bool MonitoringController::historyReceived(const QString& key)const{return entries_.value(key).history_received;}
QString MonitoringController::historyStatus(const QString& key)const {
    const auto entry=entries_.value(key);
    if(!entry.error.isEmpty())return entry.error;
    if(!entry.history_note.isEmpty())return entry.history_note;
    if(!entry.history_received)return tr("History has not been requested");
    if(entry.points.isEmpty())return tr("No recorded samples in this period");
    return QString();
}
QString MonitoringController::archiveStatus()const {
    if(archive_loading_)return tr("Loading protected local history");
    return archive_available_?tr("Local history is protected for this Windows account; retention: 35 days / 128 MiB"):
        tr("Local archive is unavailable; Host history can still be downloaded");
}
QString MonitoringController::archiveScope(const InventoryTarget& target) {
    QByteArray data=target.key.toUtf8();data.append('\0');data+=QString::fromStdU16String(target.config.username).toUtf8();
    data.append('\0');if(target.config.router_config){data+=QString::fromStdU16String(target.config.router_config->username).toUtf8();}
    return QString::fromLatin1(QCryptographicHash::hash(data,QCryptographicHash::Sha256).toHex());
}
void MonitoringController::restore(const QString& scope,const Report& report,qint64 from) {
    auto& entry=restored_[scope];const auto journal=QString::fromStdString(report.journal_id());
    if(!entry.journal.isEmpty()&&entry.journal!=journal)entry=Entry();
    entry.scope=scope;entry.authorized=true;entry.journal=journal;entry.from=entry.from?std::min(entry.from,from):from;
    entry.cursor=std::max<quint64>(entry.cursor,report.next_seq());entry.gap=entry.gap||report.gap();entry.history_received=true;
    for(const auto& record:report.records()) {
        if(record.has_sample()) {
            auto point=monitoringComputerPoint(record);
            auto it=std::lower_bound(entry.points.begin(),entry.points.end(),point.seq,[](const MonitoringPoint& p,quint64 seq){return p.seq<seq;});
            if(it==entry.points.end()||it->seq!=point.seq)entry.points.insert(it,point);
        }
        if(record.has_event()) {
            MonitoringMarker marker;marker.seq=record.seq();marker.utc=record.time_utc();marker.event=record.event();
            auto it=std::lower_bound(entry.markers.begin(),entry.markers.end(),marker.seq,[](const MonitoringMarker& p,quint64 seq){return p.seq<seq;});
            if(it==entry.markers.end()||it->seq!=marker.seq)entry.markers.insert(it,marker);
        }
    }
    trimCache();
}
QString MonitoringController::failure(Report::Status state) {
    switch(state){case Report::ACCESS_DENIED:return tr("Router administrator permission required");
    case Report::UNAVAILABLE:return tr("Monitoring is unavailable on this Host");
    case Report::BUSY:return tr("Host is busy; try the next refresh");
    default:return tr("No monitoring data");}
}
void MonitoringController::pump() {
    if(!pending_.isEmpty()&&running_.size()<2) {
        auto work=std::make_shared<Work>();work->target=pending_.dequeue();work->history=cycle_history_;
        auto& entry=entries_[work->target.key];
        const auto scope=archiveScope(work->target);
        if(entry.scope.isEmpty()) {
            auto saved=restored_.find(scope);
            if(saved!=restored_.end()){entry=std::move(saved.value());restored_.erase(saved);emit resultChanged(work->target.key);}
            entry.scope=scope;
        }
        if(work->history&&(!entry.from||history_from_<entry.from)) {
            // A wider requested range needs an explicit replay. Keep existing samples for merging.
            entry.from=history_from_;entry.cursor=0;
        }
        proto::system_info::MonitoringRequest query;
        query.set_history(work->history);query.set_journal_id(entry.journal.toStdString());
        query.set_after_seq(entry.cursor);query.set_from_utc(history_from_);query.set_limit(256);
        work->previous_cursor=entry.cursor;
        work->request=new MonitoringRequest(work->target.config,query,
            [this,work](const Report& report,const QString& error){received(work,report,error);},this);
        running_.push_back(work);work->request->begin();
        if(running_.size()<2&&!pending_.isEmpty())QTimer::singleShot(150,this,[this](){pump();});
    }
    emit progressChanged(pending_.size(),running_.size());
}
void MonitoringController::next(const std::shared_ptr<Work>& work) {
    if(!running_.contains(work)||!work->request)return;
    const auto& entry=entries_[work->target.key];
    proto::system_info::MonitoringRequest query;query.set_history(work->history);
    query.set_journal_id(entry.journal.toStdString());query.set_after_seq(entry.cursor);
    query.set_from_utc(history_from_);query.set_limit(256);work->previous_cursor=entry.cursor;
    work->request->readNext(query);
}
void MonitoringController::received(const std::shared_ptr<Work>& work,const Report& report,const QString& error) {
    if(!running_.contains(work))return;
    auto& entry=entries_[work->target.key];entry.last_access=QDateTime::currentMSecsSinceEpoch();
    if(report.status()==Report::BUSY&&error.isEmpty()&&work->busy_retries++<2) {
        QTimer::singleShot(1000,this,[this,work](){next(work);});return;
    }
    if(!error.isEmpty()||report.status()!=Report::SUCCESS) {
        entry.error=error.isEmpty()?failure(report.status()):error;
        if(report.status()==Report::ACCESS_DENIED){entry=Entry();entry.error=error.isEmpty()?failure(report.status()):error;}
        entry.latest.set_status(report.status());
        emit resultChanged(work->target.key);finish(work);return;
    }
    work->busy_retries=0;
    entry.error.clear();entry.authorized=true;entry.latest=report;entry.latest.clear_records();
    const auto journal=QString::fromStdString(report.journal_id());
    if(!journal.isEmpty()&&!entry.journal.isEmpty()&&entry.journal!=journal) {
        entry.points.clear();entry.markers.clear();entry.cursor=0;entry.gap=true;
    }
    // Temporary Host storage failure must not erase already downloaded history.
    if(!journal.isEmpty())entry.journal=journal;
    entry.gap=entry.gap||report.gap();
    if(work->history) {
        entry.history_received=true;
        entry.history_note.clear();
        const auto note=QString::fromStdString(report.note());
        if(report.journal_id().empty()) {
            entry.history_note=tr("Host cannot open its local history. Current counters are available.");
            if(note.startsWith(QStringLiteral("history.directory:")))
                entry.history_note=tr("History folder is unavailable (Windows error %1)").arg(note.mid(18));
            else if(note==QStringLiteral("history.journal"))
                entry.history_note=tr("Host cannot open the history journal");
        } else if(report.gap()) entry.history_note=tr("History contains gaps; totals include received samples only");
        for(const auto& record:report.records()) {
            if(record.has_sample()) {
                const auto point=monitoringComputerPoint(record);
                auto it=std::lower_bound(entry.points.begin(),entry.points.end(),point.seq,
                    [](const MonitoringPoint& p,quint64 seq){return p.seq<seq;});
                if(it==entry.points.end()||it->seq!=point.seq)entry.points.insert(it,point);
            }
            if(record.has_event()) {
                const auto& event=record.event();
                MonitoringMarker marker;marker.seq=record.seq();marker.utc=record.time_utc();marker.event=event;
                auto it=std::lower_bound(entry.markers.begin(),entry.markers.end(),marker.seq,
                    [](const MonitoringMarker& p,quint64 seq){return p.seq<seq;});
                if(it==entry.markers.end()||it->seq!=marker.seq)entry.markers.insert(it,marker);
            }
        }
        if(!journal.isEmpty()&&report.next_seq()<work->previous_cursor&&!report.gap()) {
            entry.error=tr("Host returned an invalid history cursor");emit resultChanged(work->target.key);finish(work);return;
        }
        if(!journal.isEmpty())entry.cursor=report.next_seq();
        if(!journal.isEmpty()&&archive_&&(report.records_size()||entry.cursor!=work->previous_cursor)) {
            if(!archive_->append(entry.scope,report,entry.from))archive_available_=false;
        }
    }
    trimCache();emit resultChanged(work->target.key);
    // Bound one sweep. Next refresh continues from the same per-Console cursor.
    if(work->history&&report.more()&&++work->pages<32&&entry.cursor>work->previous_cursor) {
        // Host allows one bounded history page per second. A 100ms next-page
        // request hit BUSY on every page and exhausted the old sweep-wide retry budget.
        QTimer::singleShot(1100,this,[this,work](){next(work);});return;
    }
    if(report.more()){entry.error=tr("More history remains; the next refresh continues downloading");emit resultChanged(work->target.key);}
    finish(work);
}
void MonitoringController::finish(const std::shared_ptr<Work>& work) {
    if(work->request){work->request->close();work->request->deleteLater();work->request=nullptr;}
    running_.removeAll(work);
    emit progressChanged(pending_.size(),running_.size());
    QTimer::singleShot(150,this,[this](){
        if(!busy()&&pending_refresh_){const bool history=pending_history_;pending_refresh_=pending_history_=false;refresh(history);}
        else pump();
    });
}
void MonitoringController::trimCache() {
    const auto cutoff=QDateTime::currentSecsSinceEpoch()-35*86400;
    auto cost=[](const Entry& e){return quint64(e.points.size())*sizeof(MonitoringPoint)+quint64(e.markers.size())*512;};
    quint64 bytes=0;
    auto prune=[&](QHash<QString,Entry>& map){for(auto it=map.begin();it!=map.end();++it) {
        auto& e=it.value();
        e.points.erase(std::remove_if(e.points.begin(),e.points.end(),[&](const MonitoringPoint& p){return p.utc<cutoff;}),e.points.end());
        e.markers.erase(std::remove_if(e.markers.begin(),e.markers.end(),[&](const MonitoringMarker& p){return p.utc<cutoff;}),e.markers.end());
        bytes+=cost(e);
    }};
    const auto now=QDateTime::currentMSecsSinceEpoch();
    if(!last_prune_ms_||now-last_prune_ms_>=60000){prune(entries_);prune(restored_);last_prune_ms_=now;}
    else {for(const auto& e:entries_)bytes+=cost(e);for(const auto& e:restored_)bytes+=cost(e);}
    while(bytes>128ULL*1024*1024) {
        Entry* oldest=nullptr;
        auto choose=[&](QHash<QString,Entry>& map){for(auto it=map.begin();it!=map.end();++it)
            if(cost(it.value())&&(!oldest||it->last_access<oldest->last_access))oldest=&it.value();};
        choose(restored_);choose(entries_);if(!oldest)break;
        const auto previous=cost(*oldest);
        if(!oldest->points.isEmpty())oldest->points.remove(0,std::max(1,oldest->points.size()/2));
        if(!oldest->markers.isEmpty())oldest->markers.remove(0,std::max(1,oldest->markers.size()/2));
        oldest->gap=true;bytes-=previous-cost(*oldest);
    }
}
}
