// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef CONSOLE_NETWORK_DIAGNOSTICS_WIDGET_H
#define CONSOLE_NETWORK_DIAGNOSTICS_WIDGET_H
#include "console/network_diagnostics_model.h"
#include <QWidget>
#include <QHash>
#include <QPointer>
#include <QQueue>
class QTreeWidget;
class QStackedWidget;
class QSplitter;
class QLabel;
class QPushButton;
class QHideEvent;
namespace console {
class NetworkDiagnosticsRequest;
class NetworkSpeedGraph;
class NetworkMapView;
class NetworkDiagnosticsWidget final : public QWidget {
    Q_OBJECT
public:
    explicit NetworkDiagnosticsWidget(QWidget* parent=nullptr);
    ~NetworkDiagnosticsWidget() final;
    QWidget* controlsWidget() const { return controls_.data(); }
    void setTargets(QVector<InventoryTarget> targets);
    void selectEndpoint(const QString& key);
    void setEndpointStatus(const QString& key,int state);
    void stop();
signals:
    void endpointSelected(const QString& key);
    void connectRequested(const QString& key);
    void updateHostRequested(const QString& key);
protected:
    void hideEvent(QHideEvent*) final;
private:
    struct Work { InventoryTarget target; proto::system_info::NetworkDiagnosticsRequest query; };
    QVector<NetworkDiagnosticEntry> entries() const;
    QString selectedKey() const;
    QString settingsScope(const InventoryTarget&,bool individual) const;
    proto::system_info::NetworkDiagnosticsRequest queryFor(const InventoryTarget&,bool test) const;
    void run(bool test,bool selectedOnly);
    void pump();
    void rebuild();
    void rebuildMap();
    void showDetails();
    void updateControls();
    void settingsDialog();
    void computerMenu(const QString& key,const QPoint& globalPosition);
    void exportReport(bool html);
    QVector<InventoryTarget> targets_;
    QHash<QString,NetworkDiagnosticReport> reports_;
    QHash<QString,QString> errors_;
    QQueue<Work> pending_;
    QPointer<NetworkDiagnosticsRequest> active_;
    QString active_key_;
    quint64 generation_=0;
    bool running_=false;
    bool active_test_=false;
    int completed_=0,total_=0;
    QPointer<QWidget> controls_;
    QTreeWidget* computers_=nullptr;
    QTreeWidget* adapters_=nullptr;
    QTreeWidget* results_=nullptr;
    QStackedWidget* views_=nullptr;
    QSplitter* splitter_=nullptr;
    NetworkMapView* map_=nullptr;
    NetworkSpeedGraph* graph_=nullptr;
    QLabel* detail_=nullptr;
    QLabel* status_=nullptr;
    QPushButton* refresh_=nullptr;
    QPushButton* test_selected_=nullptr;
    QPushButton* test_list_=nullptr;
    QPushButton* stop_=nullptr;
    QPushButton* settings_=nullptr;
};
}
#endif
