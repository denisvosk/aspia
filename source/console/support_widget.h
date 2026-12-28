// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "console/monitoring_controller.h"
#include <QWidget>
#include <QSet>
class QTableWidget;
class QLabel;
class QComboBox;
class QShowEvent;
class QHideEvent;
namespace console {
class SupportWidget final : public QWidget {
    Q_OBJECT
public:
    explicit SupportWidget(MonitoringController*, QWidget*);
    void setTargets(const QVector<InventoryTarget>&);
    void selectEndpoint(const QString&);
    QWidget* controlsWidget() const { return controls_; }
    static QString tooltip(const proto::system_info::MonitoringEvent&);
    static QString describe(const proto::system_info::MonitoringEvent&);
protected:
    void showEvent(QShowEvent*) override;
    void hideEvent(QHideEvent*) override;
private:
    void refresh();
    void updateRow(int);
    void updateLog();
    void change(int row,int column);
    qint64 from() const;
    MonitoringController* controller_;
    QWidget* controls_;
    QTableWidget *grid_, *journal_;
    QLabel *details_,*result_;
    QComboBox* period_;
    QVector<InventoryTarget> targets_;
    QHash<QString,MonitoringRequest*> pending_;
    QSet<QString> writing_;
    QHash<QString,QString> replies_;
};
}
