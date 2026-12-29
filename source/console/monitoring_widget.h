// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef CONSOLE_MONITORING_WIDGET_H
#define CONSOLE_MONITORING_WIDGET_H
#include "console/inventory_report.h"
#include <QWidget>
#include <QPointer>

class QComboBox;
class QSpinBox;
class QPushButton;
class QLabel;
class QTimer;
class QTreeWidget;
class QShowEvent;
class QHideEvent;
namespace console {
class MonitoringController;
class MonitoringTimeline;
namespace programs { class Panel; class Tracks; class UsagePanel; }
class MonitoringWidget final : public QWidget {
    Q_OBJECT
public:
    explicit MonitoringWidget(MonitoringController*,QWidget* parent=nullptr);
    QWidget* controlsWidget() const;
    void setTargets(QVector<InventoryTarget>);
    void selectEndpoint(const QString& key);
    void setEndpointStatus(const QString& key,int online);
signals:
    void endpointSelected(const QString& key);
    void connectRequested(const QString& key);
protected:
    void showEvent(QShowEvent*) final;
    void hideEvent(QHideEvent*) final;
private:
    void scheduleDetails();
    void updateMeter();
    void updateDetails();
    void updateUsageTarget();
    void updateClockTable(const QString& key);
    void syncZoom();
    void exportReport(bool html);
    void setPolling(bool enabled);
    void updatePollingControls();
    void setPeriod(int days);
    MonitoringController* controller_;
    MonitoringTimeline* timeline_;
    programs::Panel* programs_=nullptr;
    programs::Tracks* tracks_=nullptr;
    programs::UsagePanel* usage_=nullptr;
    QWidget* track_box_=nullptr;
    QWidget* network_detail_=nullptr;
    QTreeWidget* clock_table_=nullptr;
    QPushButton* clock_button_=nullptr;
    QString clock_key_;
    qint64 clock_start_=0,clock_end_=0;
    bool clock_dirty_=true;
    QLabel* visible_range_=nullptr;
    QLabel* meter_=nullptr;
    QTimer *details_timer_=nullptr,*meter_timer_=nullptr;
    QLabel *heading_=nullptr,*range_=nullptr,*input_=nullptr,*observed_=nullptr,*received_=nullptr,*sent_=nullptr,*events_=nullptr,*message_=nullptr;
    QPointer<QWidget> controls_;
    QPointer<QComboBox> period_,zoom_;
    QPointer<QLabel> status_;
    quint64 archive_mib_=0;
    QPointer<QPushButton> polling_button_;
    QPointer<QSpinBox> polling_interval_;
    QVector<InventoryTarget> targets_;
    QString selected_;
    int period_days_=1,history_queued_=0,history_running_=0;
    bool polling_requested_=true;
};
}
#endif
