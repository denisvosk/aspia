// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef HOST_UI_DISK_REVIEW_WINDOW_H
#define HOST_UI_DISK_REVIEW_WINDOW_H
#include "host/disk_cleanup.h"
#include <QCoreApplication>
#include <QDialog>
class QComboBox;
class QLabel;
class QListWidget;
class QProgressBar;
class QPushButton;
class QScrollArea;
class QVBoxLayout;
namespace host {
using Locations = std::map<std::wstring, std::vector<std::wstring>>;

class DiskReviewWindow final : public QDialog {
    Q_DECLARE_TR_FUNCTIONS(host::DiskCleanup)
public:
    DiskReviewWindow(QWidget* owner, bool reminders);
    static QString bytes(uint64_t n);
    static QString label(disk_review::Kind kind);
    static QString spaceText(const disk_review::Volume& volume);
    static Locations locations(const disk_review::Group& group);
    std::function<void()> rescan;
    std::function<void(disk_review::Volume)> selectDrive;
    std::function<void()> reloadDrives;
    void setDrives(std::vector<disk_review::Volume> drives);
    void unavailable(wchar_t letter);
    std::function<void(const Locations&)> reveal;
    std::function<void(bool)> remindersChanged;
    void searching(const disk_review::Volume& volume);
    void display(disk_review::LocalReview results, const disk_review::Volume& volume, qint64 elapsed);
private:
    void resizeEvent(QResizeEvent*) final;
    void drive(const disk_review::Volume& volume);
    void updatePicker();
    void clearResults();
    void showCategory(int row);
    void addRow(QVBoxLayout* layout, disk_review::Kind kind, const disk_review::Entry& file);
    disk_review::LocalReview results_;
    disk_review::Kind selected_ = disk_review::Kind::Duplicate;
    disk_review::Volume current_;
    std::vector<disk_review::Volume> drives_;
    QComboBox* picker_;
    QLabel *free_, *heading_, *total_, *hint_, *status_;
    QPushButton* refresh_;
    QProgressBar* capacity_;
    QListWidget* categories_;
    QComboBox* compact_;
    QScrollArea* list_;
    QWidget* sidebar_;
};
}
#endif
