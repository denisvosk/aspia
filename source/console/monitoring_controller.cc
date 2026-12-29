// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#include "console/monitoring_controller.h"
#include "console/monitoring_request.h"
#include "common/monitor_clock.h"
#include "common/monitor_journal.h"
#include "console/monitoring_archive.h"
#include <QCryptographicHash>
#include <QDateTime>
#include <QSet>
#include <QSettings>
#include "console/program_pool.h"
#include <algorithm>
namespace console {
using Report=proto::system_info::MonitoringReport;
MonitoringController::MonitoringController(QObject* parent):QObject(parent) {
    connect(&program_timer_,&QTimer::timeout,this,[this](){
        if(!programsPending())pollPrograms(catalog_open_);
    });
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
            if(cached!=entries_.end()){
                cached->authorized=false;cached->saved_access=false;
                if(previous!=targets_.cend())cached->credentials_changed=true;
                invalidated.insert(a.key);
            }
        }
        if(identityChanged||i>=targets_.size()||a.key!=targets_[i].key)changed=true;
    }
    for(const auto& target:unique) {
        const auto it=entries_.find(target.key);
        if(it!=entries_.end()&&!it->scope.isEmpty()&&it->scope!=archiveScope(target)){entries_.erase(it);invalidated.insert(target.key);}
    }
    if(changed){
        for(auto it=entries_.begin();it!=entries_.end();++it)if(it->saved_access){
            it->saved_access=false;invalidated.insert(it.key());
        }
        cancelArchiveCheck();
        cancelAllRequests();
        // Channels closed on the I/O thread may still publish their final
        // counters. Never charge the next group for these late completions.
        resetPollTraffic();
    }
    targets_=std::move(unique);
    for(const auto& key:invalidated)emit resultChanged(key);
    if(changed&&(enabled_||history_enabled_))refresh(history_enabled_);
}
void MonitoringController::updateLiveTimer() {
    // Every history response carries current counters. When Statistics is
    // already as fast or faster, its timer can serve both consumers. The
    // live toggle, manual requests and individual cancellation stay separate.
    if(!enabled_ || (history_enabled_ && history_interval_seconds_<=interval_seconds_))
        refresh_timer_.stop();
    else if(!refresh_timer_.isActive() || refresh_timer_.interval()!=interval_seconds_*1000)
        refresh_timer_.start(interval_seconds_*1000);
}
void MonitoringController::setEnabled(bool enabled) {
    if(enabled_==enabled){if(!enabled)cancelRequests(false);return;}
    if(enabled && !history_enabled_)resetPollTraffic();
    enabled_=enabled;
    updateLiveTimer();
    if(enabled_)refresh(false);
    else cancelRequests(false);
    emit pollingChanged();
}
void MonitoringController::setIntervalSeconds(int seconds) {
    if(enabled_ && seconds!=interval_seconds_)resetPollTraffic();
    interval_seconds_=std::clamp(seconds,1,3600);
    updateLiveTimer();
    emit pollingChanged();
}
void MonitoringController::setHistoryEnabled(bool enabled) {
    if(history_enabled_==enabled){if(!enabled)cancelRequests(true);return;}
    if(enabled && !enabled_)resetPollTraffic();
    history_enabled_=enabled;
    updateLiveTimer();
    if(history_enabled_){history_timer_.start(history_interval_seconds_*1000);refresh(true);}
    else{history_timer_.stop();cancelArchiveCheck();cancelRequests(true);}
    emit pollingChanged();
}
void MonitoringController::setHistoryIntervalSeconds(int seconds) {
    if(history_enabled_ && seconds!=history_interval_seconds_)resetPollTraffic();
    history_interval_seconds_=std::clamp(seconds,1,3600);
    if(history_enabled_)history_timer_.start(history_interval_seconds_*1000);
    updateLiveTimer();
    emit pollingChanged();
}
void MonitoringController::setHistoryFrom(qint64 utc) {
    const qint64 now=QDateTime::currentSecsSinceEpoch();
    history_from_=std::clamp(utc,now-35*86400,now);
}
void MonitoringController::refresh(bool history) {
    // A long Computers sweep must not block opening already saved timelines.
    if(history && !archive_loading_)prepareArchive();
    if(archive_loading_||busy()) {
        if(history)pending_history_=true;else pending_live_=true;
        return;
    }
    if(history)pending_history_=false;else pending_live_=false;
    cycle_history_=history;
    for(const auto& target:targets_)pending_.enqueue(target);
    pump();
}
void MonitoringController::cancelArchiveCheck(){
    ++archive_check_id_;archive_check_age_.invalidate();
    if(archive_)archive_->cancelCheck();
}
void MonitoringController::prepareArchive(){
    if(!archive_ || !archive_available_)return;
    const client::RouterConfig* router=nullptr;
    QHash<QString,QString> pending;
    // Attach every matching scope before the two-slot network queue runs.
    // An unreachable PC near the end must not delay the rest of the chart.
    for(const auto& target:targets_){
        const auto scope=archiveScope(target);
        auto& e=entries_[target.key];
        if(e.scope.isEmpty()){
            auto saved=restored_.find(scope);
            if(saved!=restored_.end()){e=std::move(saved.value());restored_.erase(saved);}
            e.scope=scope;
        }
        const auto& cfg=target.config.router_config;
        if(!cfg || !cfg->isValid() || !target.host_id || target.config.username.empty() ||
           e.scope!=scope || e.authorized || e.credentials_changed || !e.hasData())continue;
        if(!router)router=&*cfg;
        if(router->address==cfg->address && router->port==cfg->port &&
           router->username==cfg->username && router->password==cfg->password)
            pending.insert(target.key,scope);
    }
    if(!router || (archive_check_age_.isValid() && archive_check_age_.elapsed()<60000))return;
    if(!poll_totals_){
        poll_totals_=std::make_shared<base::TransferTotals>();poll_clock_.start();
    }
    archive_check_age_.start();
    const auto id=++archive_check_id_;
    archive_->checkReader(*router,poll_totals_,[this,id,pending](bool granted){
        if(id!=archive_check_id_)return;
        if(granted)archive_check_age_.start();
        for(auto it=pending.cbegin();it!=pending.cend();++it){
            if(id!=archive_check_id_)return;
            auto e=entries_.find(it.key());
            if(e==entries_.end() || e->scope!=it.value() || e->credentials_changed ||
               e->authorized || !e->hasData())continue;
            if(e->saved_access!=granted){
                e->saved_access=granted;emit resultChanged(it.key());
            }
        }
    });
}
void MonitoringController::stop() {
    enabled_=history_enabled_=false;
    cancelArchiveCheck();
    program_timer_.stop();cancelPrograms();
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
    // A faster live timer or a manual request can still leave both modes
    // pending. Neither mode may restart the other after cancellation.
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
    return it!=entries_.cend() && it->canReadHistory() ? it->points : QVector<MonitoringPoint>();
}
QVector<MonitoringMarker> MonitoringController::markers(const QString& key)const {
    const auto it=entries_.constFind(key);
    return it!=entries_.cend() && it->canReadHistory() ? it->markers : QVector<MonitoringMarker>();
}
QString MonitoringController::status(const QString& key)const{return entries_.value(key).error;}
bool MonitoringController::historyGap(const QString& key)const{const auto e=entries_.value(key);return e.canReadHistory()&&e.gap;}
bool MonitoringController::historyReceived(const QString& key)const{const auto e=entries_.value(key);return e.canReadHistory()&&e.history_received;}
bool MonitoringController::archiveOnly(const QString& key)const {
    const auto it=entries_.constFind(key);
    return it!=entries_.cend() && it->canReadHistory() && it->hasData() &&
        (!it->authorized || !it->error.isEmpty() || !it->history_note.isEmpty());
}
QString MonitoringController::historyStatus(const QString& key)const {
    const auto entry=entries_.value(key);
    if(archiveOnly(key)){
        const auto last=std::max<qint64>(entry.points.isEmpty()?0:entry.points.last().utc,
                                        entry.markers.isEmpty()?0:entry.markers.last().utc);
        auto text=tr("Saved history through %1").arg(
            QDateTime::fromSecsSinceEpoch(last).toString(QStringLiteral("dd.MM.yyyy HH:mm:ss")));
        const auto detail=entry.error.isEmpty()?entry.history_note:entry.error;
        return detail.isEmpty()?text:text+QStringLiteral(" · ")+detail;
    }
    if(!entry.error.isEmpty())return entry.error;
    if(!entry.authorized){
        if(archive_loading_)return tr("Loading protected local history");
        if(!entry.hasData())return tr("No saved history");
        return tr("Permission check required to view saved history");
    }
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
quint64 MonitoringController::archiveAttentionBytes()const {
    const auto bytes=archive_available_ && archive_ ? archive_->diskBytes() : 0;
    return bytes>=common::MonitorJournal::kAttentionBytes ? bytes : 0;
}
QString MonitoringController::archiveScope(const InventoryTarget& target) {
    QByteArray data=target.key.toUtf8();data.append('\0');data+=QString::fromStdU16String(target.config.username).toUtf8();
    data.append('\0');if(target.config.router_config){data+=QString::fromStdU16String(target.config.router_config->username).toUtf8();}
    return QString::fromLatin1(QCryptographicHash::hash(data,QCryptographicHash::Sha256).toHex());
}
void MonitoringController::Entry::widen(qint64 utc) {
    if(from && utc>=from)return;
    if(!gap && cursor && !cached_last && hasData()){
        // Extend backwards without requesting the known suffix a second
        // time. Keep that suffix across cancellation or another expansion.
        const quint64 first=points.isEmpty()?markers.first().seq:
            markers.isEmpty()?points.first().seq:std::min<quint64>(points.first().seq,markers.first().seq);
        if(first && first<=cursor){cached_first=first;cached_last=cursor;}
    }
    from=utc;cursor=0;
}
void MonitoringController::Entry::advance(quint64 seq) {
    cursor=seq;
    if(gap || cursor>=cached_last)cached_first=cached_last=0;
}
void MonitoringController::restore(const QString& scope,const Report& report,qint64 from) {
    auto& entry=restored_[scope];const auto journal=QString::fromStdString(report.journal_id());
    if(!entry.journal.isEmpty()&&entry.journal!=journal)entry=Entry();
    entry.scope=scope;entry.authorized=false;entry.journal=journal;
    entry.gap=entry.gap||report.gap();entry.widen(from);
    entry.advance(std::max<quint64>(entry.cursor,report.next_seq()));entry.history_received=true;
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
void MonitoringController::setProgramDirectory(QVector<InventoryTarget> targets,const QString& book) {
    const QString watch_key=programs::watchKey(book,targets);
    const bool changed_book=watch_key_!=watch_key;
    bool changed=changed_book;
    QMap<QString,ProgramEntry> next;
    for(auto& target:targets){
        const auto key=target.key;
        if(key.isEmpty() || next.contains(key))continue;
        auto old=directory_.constFind(key);
        auto& entry=next[key];
        if(!changed_book && old!=directory_.cend() && programs::sameAccess(target.config,old->target.config)){
            entry=old.value();
            if(target.online_state<0)target.online_state=old->target.online_state;
        }else changed=true;
        entry.target=std::move(target);
    }
    changed|=next.size()!=directory_.size();
    if(changed)cancelPrograms();
    directory_.swap(next);
    if(changed_book){
        watch_key_=watch_key;
        const QSettings settings;
        watch_configured_=!watch_key_.isEmpty() && settings.contains(watch_key_);
        rules_=watch_configured_?settings.value(watch_key_).toStringList():QStringList();
        proto::system_info::NetworkWatch check;
        if(!programs::encodeRules(rules_,&check)){rules_.clear();watch_configured_=false;}
        emit watchChanged();
    }
    if(changed){
        updateProgramTimer();
        if(catalog_open_ || watch_configured_)pollPrograms(catalog_open_);
    }
    emit catalogChanged();
}
void MonitoringController::programEndpointStatus(const QString& key,int online){
    auto it=directory_.find(key);
    if(it==directory_.end() || it->target.online_state==online)return;
    const int previous=it->target.online_state;
    it->target.online_state=online;
    if(!online){
        it->stale=true;it->applied=false;
        emit catalogChanged();
    }else if(online==1 && (previous==0 || it->stale) && program_timer_.isActive() &&
             !program_requests_.contains(key) && !program_queue_.contains(key)){
        program_queue_.enqueue(key);
        pumpPrograms();
    }
}
void MonitoringController::updateProgramTimer(){
    if(directory_.isEmpty() || (!catalog_open_ && !watch_configured_)){program_timer_.stop();return;}
    program_timer_.start(300000);
}
void MonitoringController::showCatalog(bool on){
    if(catalog_open_==on)return;
    catalog_open_=on;updateProgramTimer();
    if(on)refreshCatalog();
    else if(!watch_configured_)cancelPrograms();
}
void MonitoringController::refreshCatalog(){
    if(programsPending()){program_refresh_due_=true;return;}
    pollPrograms(true);
}
int MonitoringController::programsPending()const{return program_queue_.size()+program_requests_.size();}
QVector<MonitoringController::ProgramHost> MonitoringController::programHosts()const{
    QVector<ProgramHost> out;
    for(const auto& entry:directory_)
        out.append(ProgramHost{entry.target.key,entry.target.name,entry.applied,entry.stale,
                               entry.target.group,entry.target.address,entry.denied});
    return out;
}
const proto::system_info::NetworkCatalog* MonitoringController::catalog(const QString& key)const{
    auto it=directory_.constFind(key);
    return it==directory_.cend()?nullptr:it->snapshot.get();
}
bool MonitoringController::setWatch(QStringList rules){
    rules.removeDuplicates();rules.sort();
    proto::system_info::NetworkWatch check;
    if(directory_.isEmpty() || !programs::encodeRules(rules,&check))return false;
    if(!watch_key_.isEmpty()){
        QSettings settings;
        settings.setValue(watch_key_,rules);settings.sync();
        if(settings.status()!=QSettings::NoError)return false;
    }
    cancelPrograms();
    rules_=std::move(rules);watch_configured_=true;
    for(auto& entry:directory_)entry.applied=false;
    emit watchChanged();updateProgramTimer();pollPrograms(true);
    return true;
}
void MonitoringController::cancelPrograms(){
    const auto old=program_requests_;
    program_requests_.clear();program_queue_.clear();program_refresh_due_=false;
    for(const auto& poll:old)if(poll.request){poll.request->close();poll.request->deleteLater();}
}
void MonitoringController::revokeProgram(const InventoryTarget& target){
    auto it=directory_.find(target.key);
    if(it==directory_.end() || !programs::sameAccess(it->target.config,target.config))return;
    it->snapshot.reset();it->applied=false;it->stale=true;
    const auto poll=program_requests_.take(target.key);
    if(poll.request){poll.request->close();poll.request->deleteLater();}
    program_queue_.removeAll(target.key);
    emit catalogChanged();
    QTimer::singleShot(0,this,[this](){pumpPrograms();});
}
void MonitoringController::pollPrograms(bool snapshot){
    if(programsPending() || (!snapshot && !watch_configured_))return;
    // A non-visible group's presence flag can be stale. Retry unconfirmed
    // machines even without an online notification from the current group.
    for(const auto& entry:directory_)
        if(snapshot || !entry.applied)program_queue_.enqueue(entry.target.key);
    pumpPrograms();
}
void MonitoringController::pumpPrograms(){
    // Separate small requests so history pagination and group changes do not
    // restart a book-wide sweep. No simultaneous catalog requests for one PC.
    while(!program_queue_.isEmpty() && program_requests_.size()<2){
        const auto key=program_queue_.dequeue();
        auto entry=directory_.find(key);
        if(entry==directory_.end() || program_requests_.contains(key))continue;
        const bool known=entry->snapshot && entry->snapshot->supports_name_keys();
        const bool send=watch_configured_ && known && !entry->applied;
        // Applying rules only needs an acknowledgement; don't request a
        // second copy of the full inventory after a capability probe.
        const bool fetch=!send;
        proto::system_info::MonitoringRequest query;
        query.set_want_catalog(fetch);
        if(send && !programs::encodeRules(rules_,query.mutable_watch()))continue;
        const auto serial=++program_serial_;
        auto* request=new MonitoringRequest(entry->target.config,query,
            [this,key,serial,fetch,send](const Report& report,const QString& error){
                auto active=program_requests_.find(key);
                if(active==program_requests_.end() || active->serial!=serial)return;
                auto request=active->request;
                program_requests_.erase(active);
                if(request){request->close();request->deleteLater();}
                auto it=directory_.find(key);
                if(it==directory_.end())return;
                const bool ok=error.isEmpty() && report.status()==Report::SUCCESS;
                if(!ok || !report.has_catalog() || !report.catalog().enabled() ||
                   !report.catalog().supports_name_keys())it->applied=false;
                it->stale=!ok;
                it->denied=report.status()==Report::ACCESS_DENIED;
                if(it->denied){
                    it->snapshot.reset();
                    emit monitoringDenied(key);
                    // A denied catalog read also invalidates previously cached statistics.
                    const auto scope=archiveScope(it->target);
                    restored_.remove(scope);
                    if(archive_ && !archive_->revoke(scope))archive_available_=false;
                    auto current=entries_.find(key);
                    if(current!=entries_.end() && current->scope==scope){
                        current.value()=Entry();current->scope=scope;
                        current->error=error.isEmpty()?failure(report.status()):error;
                        current->latest.set_status(report.status());
                        emit resultChanged(key);
                    }
                }else if(ok){
                    if(!report.has_catalog())it->snapshot.reset();
                    else{
                        const auto& cat=report.catalog();
                        if(fetch || !cat.enabled()){
                            auto fresh=std::make_shared<proto::system_info::NetworkCatalog>(cat);
                            if(it->snapshot)programs::remember(*fresh,*it->snapshot);
                            it->snapshot=std::move(fresh);
                        }
                        if(send)it->applied=cat.supports_name_keys() && cat.enabled() &&
                            cat.watch_applied() && cat.watch_saved();
                        if(!send && watch_configured_ && !it->applied && cat.enabled() && cat.supports_name_keys())
                            program_queue_.prepend(key);
                    }
                }
                emit catalogChanged();
                QTimer::singleShot(150,this,[this](){pumpPrograms();});
            },this);
        program_requests_.insert(key,ProgramPoll{request,serial});
        request->begin();
    }
    if(!programsPending() && program_refresh_due_){
        program_refresh_due_=false;
        if(catalog_open_)pollPrograms(true);
    }
    emit catalogChanged();
}

void MonitoringController::resetPollTraffic(){
    poll_totals_.reset();poll_count_=0;poll_clock_.invalidate();
}
QString MonitoringController::pollTraffic() const {
    if(!poll_totals_ || !poll_clock_.isValid())return {};
    const auto rx=poll_totals_->rx.load(std::memory_order_relaxed);
    const auto tx=poll_totals_->tx.load(std::memory_order_relaxed);
    return tr("Group polling: %1 attempts over %2 s. Received %3 KiB, sent %4 KiB.")
        .arg(poll_count_).arg(poll_clock_.elapsed()/1000)
        .arg(rx/1024.0,0,'f',1).arg(tx/1024.0,0,'f',1)+QLatin1Char('\n')+
        tr("Completed Console channels for Computers and Statistics, including sign-in. Excludes TCP/IP overhead and other tools.");
}
proto::system_info::MonitoringRequest MonitoringController::makeQuery(
        const std::shared_ptr<Work>& work,const Entry& entry) const {
    proto::system_info::MonitoringRequest query;
    if(work->history){
        query.set_history(true);query.set_want_tracks(true);
        query.set_journal_id(entry.journal.toStdString());query.set_after_seq(entry.cursor);
        // The visible range is not a new lower bound on catch-up after an outage.
        query.set_from_utc(std::max<qint64>(entry.from,QDateTime::currentSecsSinceEpoch()-35*86400));
        query.set_limit(256);
        if(!entry.gap && entry.cached_last){
            query.set_cached_first_seq(entry.cached_first);
            query.set_cached_last_seq(entry.cached_last);
        }
    }
    query.set_want_live_network(enabled_ || !work->history);
    work->previous_cursor=entry.cursor;
    return query;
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
        if(work->history)entry.widen(history_from_);
        if(!poll_totals_){
            poll_totals_=std::make_shared<base::TransferTotals>();poll_clock_.start();
        }
        ++poll_count_;
        work->request=new MonitoringRequest(work->target.config,makeQuery(work,entry),
            [this,work](const Report& report,const QString& error){received(work,report,error);},this,poll_totals_);
        running_.push_back(work);work->request->begin();
        if(running_.size()<2&&!pending_.isEmpty())QTimer::singleShot(150,this,[this](){pump();});
    }
    emitProgress();
}
void MonitoringController::next(const std::shared_ptr<Work>& work) {
    if(!running_.contains(work)||!work->request)return;
    const auto& entry=entries_[work->target.key];
    work->request->readNext(makeQuery(work,entry));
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
            revokeProgram(work->target);
            emit monitoringDenied(work->target.key);
            const QString scope=archiveScope(work->target);restored_.remove(scope);
            if(archive_&&!archive_->revoke(scope))archive_available_=false;
            entry=Entry();entry.scope=scope;entry.error=error.isEmpty()?failure(report.status()):error;
        }
        entry.latest.set_status(report.status());
        emit resultChanged(work->target.key);finish(work);return;
    }
    work->busy_retries=0;
    entry.error.clear();entry.authorized=true;entry.saved_access=false;entry.credentials_changed=false;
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
    // The live model retains only the current leaders, never the full catalog.
    report.clear_catalog();
    entry.latest=report;entry.latest.clear_records();
    report.clear_live_network(); // No PID or basename in the archive queue.
    report.clear_storage_attention_bytes();
    report.clear_storage();
    const auto journal=QString::fromStdString(report.journal_id());
    if(!journal.isEmpty()&&!entry.journal.isEmpty()&&entry.journal!=journal) {
        entry.points.clear();entry.track_cost=0;entry.markers.clear();entry.gap=true;entry.advance(0);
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
        if(!journal.isEmpty())entry.advance(report.next_seq());
        // After an enqueue failure, do not persist a later cursor across the
        // missing page. A new Console can resume at the last durable cursor.
        if(!journal.isEmpty()&&archive_available_&&archive_&&
           (report.records_size()||entry.cursor!=work->previous_cursor)) {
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
