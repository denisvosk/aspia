// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#include "console/monitoring_controller.h"
#include "console/monitoring_request.h"
#include "common/monitor_clock.h"
#include "console/monitoring_archive.h"
#include <QCryptographicHash>
#include <QDateTime>
#include <QSet>
#include <QSettings>
#include <algorithm>
namespace console {
using Report=proto::system_info::MonitoringReport;
MonitoringController::MonitoringController(QObject* parent):QObject(parent) {
    const QSettings settings;
    const auto key=QStringLiteral("Monitoring/NetworkWatch1");
    watch_configured_=settings.contains(key);
    if(watch_configured_)rules_=settings.value(key).toStringList();
    history_from_=QDateTime::currentSecsSinceEpoch()-86400;
    connect(&refresh_timer_,&QTimer::timeout,this,[this](){if(enabled_)refresh(false);});
    connect(&history_timer_,&QTimer::timeout,this,[this](){if(history_enabled_)refresh(true);});
    archive_=std::make_unique<MonitoringArchive>(
        [this](const QString& scope,const Report& report,qint64 from){restore(scope,report,from);},
        [this](bool available){archive_available_=available;archive_loading_=false;
            continuePending();
        });
}
MonitoringController::~MonitoringController(){stop();archive_.reset();}
void MonitoringController::setTargets(QVector<InventoryTarget> targets) {
    QSet<QString> seen;QVector<InventoryTarget> unique;
    for(auto& target:targets)if(!seen.contains(target.key)){seen.insert(target.key);unique.push_back(std::move(target));}
    bool changed=unique.size()!=targets_.size();QSet<QString> invalidated;
    for(int i=0;i<unique.size();++i) {
        const auto& a=unique[i];
        const auto previous=std::find_if(targets_.cbegin(),targets_.cend(),[&a](const auto& t){return a.key==t.key;});
        bool identityChanged=previous==targets_.cend();
        if(previous!=targets_.cend()) {
            const auto& b=*previous;
            identityChanged=a.config.username!=b.config.username||a.config.password!=b.config.password||
                a.config.address_or_id!=b.config.address_or_id||a.config.port!=b.config.port||
                bool(a.config.router_config)!=bool(b.config.router_config)||
                (a.config.router_config&&b.config.router_config&&
                 (a.config.router_config->address!=b.config.router_config->address||
                  a.config.router_config->port!=b.config.router_config->port||
                  a.config.router_config->username!=b.config.router_config->username||
                  a.config.router_config->password!=b.config.router_config->password));
        }
        if(identityChanged) {
            auto cached=entries_.find(a.key);
            if(cached!=entries_.end()){cached->authorized=false;cached->catalog.reset();invalidated.insert(a.key);}
        }
        if(identityChanged||i>=targets_.size()||a.key!=targets_[i].key)changed=true;
    }
    for(const auto& target:unique) {
        const auto it=entries_.find(target.key);
        if(it!=entries_.end()&&!it->scope.isEmpty()&&it->scope!=archiveScope(target)){entries_.erase(it);invalidated.insert(target.key);}
    }
    if(changed){
        cancelAllRequests();
        for(auto it=entries_.begin();it!=entries_.end();++it)
            if(!seen.contains(it.key()))it->catalog.reset();
    }
    targets_=std::move(unique);
    for(const auto& key:invalidated)emit resultChanged(key);
    if(changed&&(enabled_||history_enabled_))refresh(history_enabled_);
}
void MonitoringController::setEnabled(bool enabled) {
    if(enabled_==enabled){if(!enabled)cancelRequests(false);return;}
    enabled_=enabled;
    if(enabled_){refresh_timer_.start(interval_seconds_*1000);refresh(false);}
    else{refresh_timer_.stop();cancelRequests(false);}
    emit pollingChanged();
}
void MonitoringController::setIntervalSeconds(int seconds) {
    interval_seconds_=std::clamp(seconds,1,3600);
    if(enabled_)refresh_timer_.start(interval_seconds_*1000);
    emit pollingChanged();
}
void MonitoringController::setHistoryEnabled(bool enabled) {
    if(history_enabled_==enabled){if(!enabled)cancelRequests(true);return;}
    history_enabled_=enabled;
    if(history_enabled_){history_timer_.start(history_interval_seconds_*1000);refresh(true);}
    else{history_timer_.stop();cancelRequests(true);}
    emit pollingChanged();
}
void MonitoringController::setHistoryIntervalSeconds(int seconds) {
    history_interval_seconds_=std::clamp(seconds,1,3600);
    if(history_enabled_)history_timer_.start(history_interval_seconds_*1000);
    emit pollingChanged();
}
void MonitoringController::setHistoryFrom(qint64 utc) {
    const qint64 now=QDateTime::currentSecsSinceEpoch();
    history_from_=std::clamp(utc,now-35*86400,now);
}
void MonitoringController::refresh(bool history) {
    if(archive_loading_||busy()) {
        if(history)pending_history_=true;else pending_live_=true;
        return;
    }
    if(history)pending_history_=false;else pending_live_=false;
    cycle_history_=history;
    for(const auto& target:targets_)pending_.enqueue(target);
    pump();
}
void MonitoringController::stop() {
    enabled_=history_enabled_=false;
    refresh_timer_.stop();history_timer_.stop();cancelAllRequests();emit pollingChanged();
}
void MonitoringController::cancelAllRequests() {
    pending_live_=pending_history_=false;pending_.clear();
    const auto cancelled=running_;running_.clear();
    for(const auto& work:cancelled)if(work->request){work->request->close();delete work->request;work->request=nullptr;}
    emitProgress();
}
void MonitoringController::cancelRequests(bool history) {
    if(history)pending_history_=false;else pending_live_=false;
    if(cycle_history_==history)pending_.clear();
    const auto previous=running_;
    for(const auto& work:previous)if(work->history==history) {
        // Remove identity before closing: a synchronous close callback or any
        // queued page/retry must fail the running_.contains(work) check.
        running_.removeAll(work);
        if(work->request){work->request->close();delete work->request;work->request=nullptr;}
        if(history) {
            auto entry=entries_.find(work->target.key);
            if(entry!=entries_.end()&&entry->latest.more()) {
                entry->history_note=tr("History download stopped; received data retained");
                emit resultChanged(work->target.key);
            }
        }
    }
    emitProgress();continuePending();
}
void MonitoringController::emitProgress() {
    emit progressChanged(pending_.size(),running_.size());
    int history_running=0;for(const auto& work:running_)if(work->history)++history_running;
    emit historyProgressChanged(cycle_history_?pending_.size():0,history_running);
}
void MonitoringController::continuePending() {
    if(archive_loading_)return;
    if(busy()){pump();return;}
    // A history response also contains current counters, but each owner keeps
    // its own timer and cancellation state. Neither mode may restart the other.
    if(pending_live_&&pending_history_) {
        // Alternate complete sweeps when both owners keep asking. A one-second
        // live timer must not starve history for a slow or large computer group.
        const bool history=!cycle_history_;
        if(history)pending_history_=false;else pending_live_=false;
        refresh(history);
    } else if(pending_live_){pending_live_=false;refresh(false);}
    else if(pending_history_){pending_history_=false;refresh(true);}
    else emitProgress();
}
Report MonitoringController::latest(const QString& key)const {
    const auto it=entries_.constFind(key);
    return it!=entries_.cend() && it->authorized ? it->latest : Report();
}
qint64 MonitoringController::liveAgeSeconds(const QString& key) const {
    const auto it=entries_.constFind(key);
    if (it==entries_.cend() || !it->authorized || !it->since_receipt.isValid()) return -1;
    return it->since_receipt.elapsed()/1000;
}
qint64 MonitoringController::receivedUtc(const QString& key) const {
    const auto it=entries_.constFind(key);
    return it!=entries_.cend() && it->authorized ? it->receipt_utc : 0;
}
QVector<MonitoringPoint> MonitoringController::points(const QString& key)const {
    const auto it=entries_.constFind(key);
    return it!=entries_.cend() && it->authorized ? it->points : QVector<MonitoringPoint>();
}
QVector<MonitoringMarker> MonitoringController::markers(const QString& key)const {
    const auto it=entries_.constFind(key);
    return it!=entries_.cend() && it->authorized ? it->markers : QVector<MonitoringMarker>();
}
QString MonitoringController::status(const QString& key)const{return entries_.value(key).error;}
bool MonitoringController::historyGap(const QString& key)const{const auto e=entries_.value(key);return e.authorized&&e.gap;}
bool MonitoringController::historyReceived(const QString& key)const{const auto e=entries_.value(key);return e.authorized&&e.history_received;}
QString MonitoringController::historyStatus(const QString& key)const {
    const auto entry=entries_.value(key);
    if(!entry.error.isEmpty())return entry.error;
    if(!entry.authorized)return tr("Permission check required to view saved history");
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
    entry.scope=scope;entry.authorized=false;entry.journal=journal;entry.from=entry.from?std::min(entry.from,from):from;
    entry.cursor=std::max<quint64>(entry.cursor,report.next_seq());entry.gap=entry.gap||report.gap();entry.history_received=true;
    for(const auto& record:report.records()) {
        if(record.has_sample()) {
            auto point=monitoringComputerPoint(record);
            auto it=std::lower_bound(entry.points.begin(),entry.points.end(),point.seq,[](const MonitoringPoint& p,quint64 seq){return p.seq<seq;});
            if(it==entry.points.end()||it->seq!=point.seq){
                    entry.points.insert(it,point);
                    entry.track_cost+=quint64(point.programs.size())*112;
                }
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
void MonitoringController::showCatalog(bool on){
    if(catalog_open_==on)return;
    catalog_open_=on;
    if(on)refresh(true);
}
const proto::system_info::NetworkCatalog* MonitoringController::catalog(const QString& key) const {
    auto it=entries_.constFind(key);
    if(it==entries_.cend() || !it->authorized)return nullptr;
    return it->catalog.get();
}
void MonitoringController::setWatch(const QStringList& rules){
    rules_=rules;watch_configured_=true;
    QSettings().setValue(QStringLiteral("Monitoring/NetworkWatch1"),rules_);
    refresh(true);
}
void MonitoringController::preparePrograms(proto::system_info::MonitoringRequest& query,bool first) const {
    query.set_want_tracks(query.history() || catalog_open_);
    if(!first)return;
    query.set_want_catalog(catalog_open_ && query.history());
    if(!watch_configured_)return;
    auto* watch=query.mutable_watch();
    for(const auto& rule:rules_){
        if(rule.size()==2 && rule[0]==QLatin1Char('F')){
            int n=rule.mid(1).toInt();
            if(n>=1 && n<=6)watch->set_families(watch->families()|(1u<<(n-1)));
        }else if(watch->sha256_size()<48 && monitoring_archive_detail::validHex(rule,64)){
            watch->add_sha256(QByteArray::fromHex(rule.toLatin1()).toStdString());
        }
    }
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
        preparePrograms(query,true);
        work->previous_cursor=entry.cursor;
        work->request=new MonitoringRequest(work->target.config,query,
            [this,work](const Report& report,const QString& error){received(work,report,error);},this);
        running_.push_back(work);work->request->begin();
        if(running_.size()<2&&!pending_.isEmpty())QTimer::singleShot(150,this,[this](){pump();});
    }
    emitProgress();
}
void MonitoringController::next(const std::shared_ptr<Work>& work) {
    if(!running_.contains(work)||!work->request)return;
    const auto& entry=entries_[work->target.key];
    proto::system_info::MonitoringRequest query;query.set_history(work->history);
    query.set_journal_id(entry.journal.toStdString());query.set_after_seq(entry.cursor);
    query.set_from_utc(history_from_);query.set_limit(256);work->previous_cursor=entry.cursor;
    preparePrograms(query,work->pages==0);
    work->request->readNext(query);
}
void MonitoringController::received(const std::shared_ptr<Work>& work,const Report& incoming,const QString& error) {
    Report report=incoming;
    if(!running_.contains(work))return;
    auto& entry=entries_[work->target.key];entry.last_access=QDateTime::currentMSecsSinceEpoch();
    if(report.status()==Report::BUSY&&error.isEmpty()&&work->busy_retries++<2) {
        QTimer::singleShot(1000,this,[this,work](){next(work);});return;
    }
    if(!error.isEmpty()||report.status()!=Report::SUCCESS) {
        entry.error=error.isEmpty()?failure(report.status()):error;
        if(report.status()==Report::ACCESS_DENIED){
            const QString scope=archiveScope(work->target);restored_.remove(scope);
            if(archive_&&!archive_->revoke(scope))archive_available_=false;
            entry=Entry();entry.scope=scope;entry.error=error.isEmpty()?failure(report.status()):error;
        }
        entry.latest.set_status(report.status());
        emit resultChanged(work->target.key);finish(work);return;
    }
    work->busy_retries=0;
    entry.error.clear();entry.authorized=true;
    // Do not refresh aged counters merely because the same snapshot was echoed.
    const auto& current=report.current();
    const auto& last=entry.latest.current();
    const bool same_run=report.journal_id()==entry.latest.journal_id() &&
        report.run_after_seq()==entry.latest.run_after_seq();
    if (current.time_utc()>0) {
        const auto now=QDateTime::currentSecsSinceEpoch();
        const bool anchored=current.host_time_utc()>0;
        const bool changed=common::monitor_clock::newReading(
            {last.host_time_utc() ? last.host_time_utc() : last.time_utc(), last.uptime_ms()},
            {anchored ? current.host_time_utc() : current.time_utc(), current.uptime_ms()});
        if (!same_run || !entry.since_receipt.isValid() || changed) {
            // One clock origin for the entire Host run. Slow replies during a
            // replay must not move later samples back over earlier ones.
            if (!anchored)
                entry.projection=0;
            else if (!same_run || !last.host_time_utc() || !entry.since_receipt.isValid())
                entry.projection=common::monitor_clock::projection(now,current.time_utc(),0);
            entry.receipt_utc=now;
            entry.since_receipt.start();
        }
        if (entry.projection) projectMonitoringRun(report,entry.projection);
    } else {
        entry.receipt_utc=0;
        entry.since_receipt.invalidate();
    }
    // Do not persist paths or PID in the Console archive or the Computers model.
    if(report.has_catalog()){
        if(!report.catalog().enabled() || (catalog_open_ && work->history && !work->pages)){
            entry.catalog=std::make_shared<proto::system_info::NetworkCatalog>();
            entry.catalog->Swap(report.mutable_catalog());
        }
        report.clear_catalog();
    }else if(catalog_open_ && work->history && !work->pages){
        entry.catalog.reset();
    }
    entry.latest=report;entry.latest.clear_records();
    const auto journal=QString::fromStdString(report.journal_id());
    if(!journal.isEmpty()&&!entry.journal.isEmpty()&&entry.journal!=journal) {
        entry.points.clear();entry.track_cost=0;entry.markers.clear();entry.cursor=0;entry.gap=true;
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
                if(it==entry.points.end()||it->seq!=point.seq){
                    entry.points.insert(it,point);
                    entry.track_cost+=quint64(point.programs.size())*112;
                }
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
    running_.removeAll(work);
    const auto request=work->request;work->request=nullptr;
    if(request){request->close();request->deleteLater();}
    emitProgress();
    QTimer::singleShot(150,this,[this](){continuePending();});
}
void MonitoringController::trimCache() {
    const auto cutoff=QDateTime::currentSecsSinceEpoch()-35*86400;
    auto cost=[](const Entry& e){return quint64(e.points.size())*sizeof(MonitoringPoint)+e.track_cost+quint64(e.markers.size())*512;};
    quint64 bytes=0;
    auto prune=[&](QHash<QString,Entry>& map){for(auto it=map.begin();it!=map.end();++it) {
        auto& e=it.value();
        e.points.erase(std::remove_if(e.points.begin(),e.points.end(),[&](const MonitoringPoint& p){
            if(p.utc>=cutoff)return false;
            e.track_cost-=quint64(p.programs.size())*112;return true;
        }),e.points.end());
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
        if(!oldest->points.isEmpty()){
            const int n=std::max(1,oldest->points.size()/2);
            for(int i=0;i<n;++i)oldest->track_cost-=quint64(oldest->points[i].programs.size())*112;
            oldest->points.remove(0,n);
        }
        if(!oldest->markers.isEmpty())oldest->markers.remove(0,std::max(1,oldest->markers.size()/2));
        oldest->gap=true;bytes-=previous-cost(*oldest);
    }
}
}
