// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef CONSOLE_MONITORING_CONTROLLER_H
#define CONSOLE_MONITORING_CONTROLLER_H
#include "console/inventory_report.h"
#include "console/monitoring_model.h"
#include <QObject>
#include <QHash>
#include <QPointer>
#include <QQueue>
#include <QTimer>
#include <QElapsedTimer>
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
    void showCatalog(bool on);
    void setWatch(const QStringList& rules);
    QStringList watch() const {return rules_;}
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
    QString archiveStatus() const;
    bool busy() const {return !running_.isEmpty()||!pending_.isEmpty();}
signals:
    void resultChanged(const QString& key);
    void pollingChanged();
    void progressChanged(int queued,int running);
    void historyProgressChanged(int queued,int running);
private:
    struct Entry {
        proto::system_info::MonitoringReport latest;
        QVector<MonitoringPoint> points;
        std::shared_ptr<proto::system_info::NetworkCatalog> catalog;
        quint64 track_cost=0;
        QVector<MonitoringMarker> markers;
        QString journal, error, scope, history_note;
        quint64 cursor=0;
        qint64 from=0, last_access=0;
        QElapsedTimer since_receipt;
        qint64 receipt_utc=0, projection=0;
        bool gap=false, authorized=false, history_received=false;
    };
    struct Work {
        InventoryTarget target;
        QPointer<MonitoringRequest> request;
        bool history=false;
        int pages=0,busy_retries=0;
        quint64 previous_cursor=0;
    };
    void preparePrograms(proto::system_info::MonitoringRequest& query,bool first) const;
    bool catalog_open_=false,watch_configured_=false;
    QStringList rules_;
    void pump();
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
    bool enabled_=false,history_enabled_=false,cycle_history_=false;
    int interval_seconds_=30,history_interval_seconds_=30;
    qint64 history_from_=0,last_prune_ms_=0;
};
}
#endif
