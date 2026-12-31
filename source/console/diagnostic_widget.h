// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef CONSOLE_DIAGNOSTIC_WIDGET_H
#define CONSOLE_DIAGNOSTIC_WIDGET_H
#include "console/inventory_report.h"
#include <QWidget>
#include <QHash>
#include <QJsonArray>
#include <QPointer>
#include <QQueue>
#include <QTimer>
class QTreeWidget;
class QPlainTextEdit;
class QSpinBox;
class QPushButton;
class QCheckBox;
class QLabel;
class QLineEdit;
class QComboBox;
class QTabWidget;
namespace console {
class DiagnosticRequest;
class ShadowCopiesPane;
class CleanupRequest;
class MonitoringRequest;
class DiagnosticWidget final : public QWidget {
    Q_OBJECT
public:
    explicit DiagnosticWidget(QWidget* parent = nullptr, const QString& bookScope = {});
    ~DiagnosticWidget() final;
    QWidget* controlsWidget() const { return controls_widget_; }
    void setTargets(QVector<InventoryTarget> targets);
    bool showShadowCopies(const QString& key);
    void selectEndpoint(const QString& key);
    void setEndpointStatus(const QString& key, int online);
    void pause();
    QJsonObject result(const QString& key) const { return results_.value(key); }
signals:
    void resultChanged(const QString& key);
    void endpointSelected(const QString& key);
    void connectRequested(const QString& key);
    void updateHostRequested(const QString& key);
    void refreshRequested();
private:
    struct Work {
        InventoryTarget target;
        QQueue<proto::system_info::DiagnosticsRequest> requests;
        QJsonArray pages;
        QStringList failures;
        int bytes = 0, page_count = 0, busy_retries = 0;
        bool history = false;
        QPointer<DiagnosticRequest> request;
    };
    void collect(bool selected_only);
    void exportPrograms(bool selectedOnly);
    void pumpPrograms();
    void programResult(const InventoryTarget&, const proto::system_info::Applications&, QString error);
    bool writePrograms() const;
    QPushButton* programs_button_ = nullptr;
    QString programs_path_;
    QJsonArray programs_rows_;
    void computerContextMenu(const QPoint& point);
    void requestCleanup(const InventoryTarget& target);
    QString selectedLogKey() const;
    void exportHostLog(const QString& key);
    void stop();
    void pump();
    void requestNext(const std::shared_ptr<Work>& work);
    void finish(const std::shared_ptr<Work>& work);
    QJsonObject displayResult(const QString& key) const;
    void rebuild();
    void syncShadows();
    void fitProtectionDetails();
    void showDetails();
    void showEventDetails();
    void exportReport(bool html);
    QString markPrefix_;
    QVector<InventoryTarget> targets_;
    std::optional<client::RouterConfig> router_auth_;
    bool router_auth_initialized_ = false;
    QHash<QString, QJsonObject> results_;
    QHash<QString, client::Config> result_auth_;
    QHash<QString, int> result_sizes_;
    qint64 cache_bytes_ = 0;
    QQueue<InventoryTarget> pending_;
    QVector<std::shared_ptr<Work>> running_;
    bool collecting_ = false;
    bool history_mode_ = false;
    int days_value_ = 7;
    qint64 received_bytes_ = 0;
    QTimer refresh_;
    QWidget* controls_widget_ = nullptr;
    QTreeWidget* computers_ = nullptr;
    QTreeWidget* events_ = nullptr;
    QPlainTextEdit* details_ = nullptr;
    QPlainTextEdit* xml_ = nullptr;
    QPlainTextEdit* collection_details_ = nullptr;
    QTreeWidget* checks_ = nullptr;
    QTabWidget* detail_tabs_ = nullptr;
    ShadowCopiesPane* shadows_ = nullptr;
    QTreeWidget* protection_ = nullptr;
    QHash<QString, int> online_;
    QSet<QString> cleanup_running_;
    QHash<QString, QString> cleanup_results_;
    QLabel* explanation_ = nullptr;
    QLabel* coverage_ = nullptr;
    QCheckBox* grouped_ = nullptr;
    QCheckBox* show_xml_ = nullptr;
    QComboBox* source_filter_ = nullptr;
    QComboBox* level_filter_ = nullptr;
    QLineEdit* search_ = nullptr;
    QSpinBox* days_ = nullptr;
    QSpinBox* interval_ = nullptr;
    QCheckBox* automatic_ = nullptr;
    QCheckBox* history_ = nullptr;
    QPushButton* group_button_ = nullptr;
    QPushButton* selected_button_ = nullptr;
    QPushButton* stop_button_ = nullptr;
    QPushButton* log_button_ = nullptr;
    MonitoringRequest* log_request_ = nullptr;
    quint64 log_epoch_ = 0;
    QLabel* status_ = nullptr;
};
}
#endif
