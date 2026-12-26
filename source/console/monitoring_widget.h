// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef CONSOLE_MONITORING_WIDGET_H
#define CONSOLE_MONITORING_WIDGET_H
#include "console/inventory_report.h"
#include <QWidget>
#include <QPointer>
class QPlainTextEdit;
class QComboBox;
class QLabel;
class QShowEvent;
class QHideEvent;
namespace console {
class MonitoringController;
class MonitoringTimeline;
class MonitoringWidget final : public QWidget {
    Q_OBJECT
public:
    explicit MonitoringWidget(MonitoringController*,QWidget* parent=nullptr);
    QWidget* controlsWidget() const;
    void setTargets(QVector<InventoryTarget>);
    void selectEndpoint(const QString& key);
signals:
    void endpointSelected(const QString& key);
protected:
    void showEvent(QShowEvent*) final;
    void hideEvent(QHideEvent*) final;
private:
    void updateDetails();
    void setPeriod(int days);
    MonitoringController* controller_;
    MonitoringTimeline* timeline_;
    QPlainTextEdit* details_;
    QPointer<QWidget> controls_;
    QPointer<QComboBox> period_,zoom_;
    QPointer<QLabel> status_;
    QVector<InventoryTarget> targets_;
    QString selected_;
    int period_days_=1;
};
}
#endif
