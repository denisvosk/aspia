// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef QT_BASE_SHADOW_COPIES_WIDGET_H
#define QT_BASE_SHADOW_COPIES_WIDGET_H
#include "proto/shadow_copies.pb.h"
#include <QWidget>
#include <functional>
class QTreeWidget;
class QCheckBox;
class QTimeEdit;
class QPushButton;
class QLabel;
class QDoubleSpinBox;
class QComboBox;
class QProgressBar;
namespace qt_base {
class ShadowCopiesWidget final : public QWidget {
    Q_OBJECT
public:
    using Request = proto::system_info::ShadowCopiesRequest;
    using Report = proto::system_info::ShadowCopiesReport;
    using Callback = std::function<void(const Report&, const QString&)>;
    using Sender = std::function<void(const Request&, Callback)>;
    ShadowCopiesWidget(bool local, Sender sender, QWidget* parent = nullptr);
    bool mutationRunning() const { return busy_ && mutation_; }
    void refresh();
private:
    void layoutConsole();
    void layoutHost();
    void updateHost();
    void send(const Request& request);
    void receive(const Request&, const Report&, const QString&);
    void rebuild(const Report& report);
    void showVolume();
    void updateControls();
    const proto::system_info::ShadowCopyVolume* selectedVolume() const;
    const proto::system_info::ShadowCopyEntry* selectedSnapshot() const;
    Sender sender_;
    Report report_;
    bool local_ = false, busy_ = false, mutation_ = false;
    QTreeWidget* volumes_ = nullptr;
    QTreeWidget* snapshots_ = nullptr;
    QCheckBox* catch_up_ = nullptr;
    double displayed_limit_ = 0;
    QDoubleSpinBox* limit_ = nullptr;
    QComboBox* limit_unit_ = nullptr;
    QPushButton* save_limit_ = nullptr;
    QPushButton* delete_schedule_ = nullptr;
    QLabel* schedule_info_ = nullptr;
    QCheckBox* enabled_ = nullptr;
    QTimeEdit* time_ = nullptr;
    QPushButton* refresh_ = nullptr;
    QPushButton* apply_ = nullptr;
    QPushButton* create_ = nullptr;
    QPushButton* browse_ = nullptr;
    QLabel* status_ = nullptr;
    QLabel* summary_ = nullptr;
    QLabel* drive_name_ = nullptr;
    QLabel* drive_status_ = nullptr;
    QLabel* storage_ = nullptr;
    QLabel* allocated_ = nullptr;
    QProgressBar* usage_ = nullptr;
    QLabel* empty_ = nullptr;
};
}
#endif
