// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef CONSOLE_MONITORING_CONTROLLER_H
#define CONSOLE_MONITORING_CONTROLLER_H
#include "console/inventory_report.h"
#include "console/monitoring_model.h"
#include <QObject>
#include <QHash>
#include <QMap>
#include <memory>
#include <QPointer>
#include <QQueue>
#include <QTimer>
#include <QElapsedTimer>
namespace base { struct TransferTotals; }
namespace console {
class MonitoringRequest;
class MonitoringArchive;
class MonitoringController final : public QObject {
    Q_OBJECT
public:
    explicit MonitoringController(QObject* parent=nullptr);
    ~MonitoringController() final;
    void setTargets(QVector<InventoryTarget> targets);
    void setEnabled(bool enabled);
    bool isEnabled() const {return enabled_;}
    void setIntervalSeconds(int seconds);
    int intervalSeconds() const {return interval_seconds_;}
    void setHistoryFrom(qint64 utc);
    void setHistoryEnabled(bool enabled);
    bool isHistoryEnabled() const {return history_enabled_;}
    void setHistoryIntervalSeconds(int seconds);
    int historyIntervalSeconds() const {return history_interval_seconds_;}
    void refresh(bool history=false);
    void setProgramDirectory(QVector<InventoryTarget> directory, const QString& book);
    void programEndpointStatus(const QString& key,int online);
    void refreshCatalog();
    void showCatalog(bool on);
    struct ProgramHost {
        QString key,name;
        bool applied=false,stale=false;
        QString group,address;
        bool denied=false;
    };
    QVector<ProgramHost> programHosts() const;
    int programsPending() const;
    bool setWatch(QStringList rules);
    QStringList watch() const {return rules_;}
    bool hasWatch() const {return watch_configured_;}
    const proto::system_info::NetworkCatalog* catalog(const QString& key) const;
    void stop();
    proto::system_info::MonitoringReport latest(const QString& key) const;
    qint64 liveAgeSeconds(const QString& key) const;
    qint64 receivedUtc(const QString& key) const;
    QVector<MonitoringPoint> points(const QString& key) const;
    QVector<MonitoringMarker> markers(const QString& key) const;
    QString status(const QString& key) const;
    bool historyGap(const QString& key) const;
    QString historyStatus(const QString& key) const;
    bool historyReceived(const QString& key) const;
    bool archiveOnly(const QString& key) const;
    QString archiveStatus() const;
    QString pollTraffic() const;
    quint64 archiveAttentionBytes() const;
    bool busy() const {return !running_.isEmpty()||!pending_.isEmpty();}
signals:
    void resultChanged(const QString& key);
    void pollingChanged();
    void catalogChanged();
    void monitoringDenied(const QString& key);
    void watchChanged();
    void progressChanged(int queued,int running);
    void historyProgressChanged(int queued,int running);
private:
    struct Entry {
        proto::system_info::MonitoringReport latest;
        QVector<MonitoringPoint> points;
        quint64 track_cost=0;
        QVector<MonitoringMarker> markers;
        QString journal, error, scope, history_note;
        quint64 cursor=0,cached_first=0,cached_last=0;
        void widen(qint64 utc);
        void advance(quint64 seq);
        qint64 from=0, last_access=0;
        QElapsedTimer since_receipt;
        qint64 receipt_utc=0, projection=0;
        bool gap=false, authorized=false, history_received=false;
        bool saved_access=false,credentials_changed=false;
        bool canReadHistory() const { return authorized || saved_access; }
        bool hasData() const { return !points.isEmpty() || !markers.isEmpty(); }
    };
    struct Work {
        InventoryTarget target;
        QPointer<MonitoringRequest> request;
        bool history=false;
        int pages=0,busy_retries=0;
        quint64 previous_cursor=0;
    };
    struct ProgramEntry {
        InventoryTarget target;
        std::shared_ptr<proto::system_info::NetworkCatalog> snapshot;
        bool applied=false,stale=false,denied=false;
    };
    struct ProgramPoll {
        QPointer<MonitoringRequest> request;
        quint64 serial=0;
    };
    QMap<QString,ProgramEntry> directory_;
    QQueue<QString> program_queue_;
    QHash<QString,ProgramPoll> program_requests_;
    QTimer program_timer_;
    quint64 program_serial_=0;
    bool program_refresh_due_=false;
    QString watch_key_;
    bool catalog_open_=false,watch_configured_=false;
    QStringList rules_;
    void pollPrograms(bool snapshot);
    void pumpPrograms();
    void cancelPrograms();
    void revokeProgram(const InventoryTarget& target);
    void updateProgramTimer();
    void prepareArchive();
    void cancelArchiveCheck();
    quint64 archive_check_id_=0;
    QElapsedTimer archive_check_age_;
    void pump();
    void updateLiveTimer();
    void resetPollTraffic();
    proto::system_info::MonitoringRequest makeQuery(const std::shared_ptr<Work>&,const Entry&) const;
    void emitProgress();
    void continuePending();
    void cancelRequests(bool history);
    void cancelAllRequests();
    void next(const std::shared_ptr<Work>& work);
    void received(const std::shared_ptr<Work>& work,const proto::system_info::MonitoringReport&,const QString&);
    void finish(const std::shared_ptr<Work>& work);
    void trimCache();
    void restore(const QString& scope,const proto::system_info::MonitoringReport&,qint64 from);
    static QString archiveScope(const InventoryTarget&);
    static QString failure(proto::system_info::MonitoringReport::Status);
    QVector<InventoryTarget> targets_;
    QHash<QString,Entry> entries_,restored_;
    std::unique_ptr<MonitoringArchive> archive_;
    bool archive_loading_=true,archive_available_=false,pending_live_=false,pending_history_=false;
    QQueue<InventoryTarget> pending_;
    QVector<std::shared_ptr<Work>> running_;
    QTimer refresh_timer_,history_timer_;
    std::shared_ptr<base::TransferTotals> poll_totals_;
    QElapsedTimer poll_clock_;
    quint64 poll_count_=0;
    bool enabled_=false,history_enabled_=false,cycle_history_=false;
    int interval_seconds_=30,history_interval_seconds_=30;
    qint64 history_from_=0,last_prune_ms_=0;
};
}
#endif
