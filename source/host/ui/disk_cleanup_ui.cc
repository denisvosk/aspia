// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#include "host/ui/disk_cleanup_ui.h"
#include "host/ui/disk_review_window.h"
#include "base/win/session_info.h"
#include "common/diagnostic_policy.h"
#include "host/disk_cleanup.h"
#include "host/system_settings.h"

#include <memory>
#include <QAction>
#include <QApplication>
#include <QDateTime>
#include <QDialog>
#include <QElapsedTimer>
#include <QGridLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QSettings>
#include <QThread>
#include <QTimer>
#include <QVBoxLayout>
#include <qt_windows.h>
#include <shlobj.h>
#include <shellapi.h>

namespace host {
namespace {
using namespace disk_review;

// Reading the label of a sleeping hard disk can take seconds.
class DriveListJob final : public QThread {
public:
    std::vector<Volume> volumes;
    ~DriveListJob() override { wait(); }
private:
    void run() override { volumes = localVolumes(); }
};

class ReviewJob final : public QThread {
public:
    ReviewJob(const Volume& target, bool background) : requested(target), automatic(background) {}
    const Volume requested;
    Volume after;
    const bool automatic;
    std::atomic_bool stop{false};
    LocalReview result;
    qint64 elapsed = 0;

    ~ReviewJob() override {
        stop.store(true);
        wait();
    }
private:
    void run() override {
        const bool lowered = automatic && SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN);
        QElapsedTimer timer;
        timer.start();
        result = reviewLocalDrive(requested, stop, automatic);
        if (!stop.load()) after = localVolume(requested.letter);
        elapsed = timer.elapsed();
        if (lowered) SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_END);
    }
};

bool canNotify() {
    DWORD id = 0;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &id) || !id) return false;
    base::win::SessionInfo session(id);
    return session.isValid() && session.connectState() == base::win::SessionInfo::ConnectState::ACTIVE &&
        !session.isUserLocked() && !QApplication::activeModalWidget();
}

// Empty vector = open this directory. Otherwise select the requested
// items together in one Explorer window per directory, without running them.
bool reveal(const std::wstring& directory, const std::vector<std::wstring>& files) {
    constexpr DWORD skip = FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_OFFLINE;
    const auto attr = GetFileAttributesW(directory.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || (attr & skip) || !(attr & FILE_ATTRIBUTE_DIRECTORY)) return false;
    PIDLIST_ABSOLUTE parent = nullptr;
    if (FAILED(SHParseDisplayName(directory.c_str(), nullptr, &parent, 0, nullptr))) return false;
    bool ok = false;
    if (files.empty()) {
        SHELLEXECUTEINFOW info{};
        info.cbSize = sizeof(info);
        info.fMask = SEE_MASK_IDLIST | SEE_MASK_FLAG_NO_UI;
        info.lpIDList = parent;
        info.lpVerb = L"explore";
        info.nShow = SW_SHOWNORMAL;
        ok = ShellExecuteExW(&info) != FALSE;
    } else {
        std::vector<PIDLIST_ABSOLUTE> items;
        std::vector<PCUITEMID_CHILD> children;
        for (const auto& file : files) {
            const auto flags = GetFileAttributesW(file.c_str());
            if (flags == INVALID_FILE_ATTRIBUTES || (flags & (skip | FILE_ATTRIBUTE_DIRECTORY))) continue;
            PIDLIST_ABSOLUTE item = nullptr;
            if (FAILED(SHParseDisplayName(file.c_str(), nullptr, &item, 0, nullptr))) continue;
            items.push_back(item);
            if (ILIsParent(parent, item, TRUE)) children.push_back(ILFindLastID(item));
        }
        if (!children.empty()) {
            ok = SUCCEEDED(SHOpenFolderAndSelectItems(parent, static_cast<UINT>(children.size()),
                                                       children.data(), 0)) && children.size() == files.size();
        }
        for (auto item : items) CoTaskMemFree(item);
    }
    CoTaskMemFree(parent);
    return ok;
}

} // namespace

class DiskCleanup final : public QObject {
    Q_DECLARE_TR_FUNCTIONS(host::DiskCleanup)
public:
    DiskCleanup(QWidget* window, QAction* action) : QObject(window), owner_(window) {
        connect(action, &QAction::triggered, this, [this] { openReview(); });
        auto* timer = new QTimer(this);
        connect(timer, &QTimer::timeout, this, [this] { checkSpace(); });
        timer->start(30 * 60 * 1000);
        QTimer::singleShot(60000, this, [this] { checkSpace(); });
    }

private:
    QWidget* owner_;
    QPointer<QDialog> notice_;
    QPointer<DiskReviewWindow> review_;
    std::unique_ptr<ReviewJob> job_;
    std::unique_ptr<DriveListJob> drives_job_;
    bool list_pending_ = false;
    Volume wanted_;
    LocalReview result_;
    qint64 elapsed_ = 0;
    // Persist only notification state, never names, paths or review results.
    QSettings prefs_{QSettings::IniFormat, QSettings::UserScope, "aspia", "host"};
    Reminder read(const Volume& v) {
        Reminder r;
        prefs_.beginGroup(QStringLiteral("DiskCleanup/%1").arg(QChar(v.letter)));
        r.shown = prefs_.value("Shown", 0).toInt();
        r.snoozed_until = prefs_.value("Snooze", 0).toLongLong();
        r.checked_free = prefs_.value("CheckedFree", 0).toULongLong();
        r.checked_at = prefs_.value("CheckedAt", 0).toLongLong();
        r.checked_level = prefs_.value("CheckedLevel", 0).toInt();
        prefs_.endGroup();
        r.muted = prefs_.value("DiskCleanup/Muted", false).toBool();
        return r;
    }
    void save(const Volume& v, const Reminder& r) {
        prefs_.beginGroup(QStringLiteral("DiskCleanup/%1").arg(QChar(v.letter)));
        prefs_.setValue("Shown", r.shown);
        prefs_.setValue("Snooze", qlonglong(r.snoozed_until));
        prefs_.setValue("CheckedFree", qulonglong(r.checked_free));
        prefs_.setValue("CheckedAt", qlonglong(r.checked_at));
        prefs_.setValue("CheckedLevel", r.checked_level);
        prefs_.endGroup();
        prefs_.sync();
    }

    void checkSpace() {
        if (job_ || notice_ || review_ || prefs_.value("DiskCleanup/Muted", false).toBool()) return;
        SystemSettings settings;
        if (!(settings.diagnosticModules() & common::diagnostics::kDisk)) return;
        const auto v = systemVolume();
        if (!v.total) return;
        auto r = read(v);
        const int threshold = settings.diagnosticDiskPercent();
        const int level = v.level(threshold);
        if (r.shown && v.recovered(threshold)) {
            r.recover();
            save(v, r);
        }
        if (!r.due(level, QDateTime::currentSecsSinceEpoch(), v.available) || !canNotify()) return;
        start(v, true);
    }

    void loadDrives() {
        if (!review_) return;
        if (drives_job_) { list_pending_ = true; return; }
        drives_job_ = std::make_unique<DriveListJob>();
        connect(drives_job_.get(), &QThread::finished, this, [this] {
            auto job = std::move(drives_job_);
            job->wait();
            if (list_pending_) { list_pending_ = false; loadDrives(); return; }
            if (!review_) return;
            if (wanted_.letter && std::none_of(job->volumes.begin(), job->volumes.end(),
                    [this](const Volume& v) { return wanted_.sameMedia(v); }))
                unavailable(wanted_.letter);
            review_->setDrives(std::move(job->volumes));
        }, Qt::QueuedConnection);
        drives_job_->start(QThread::LowPriority);
    }
    void unavailable(wchar_t letter) {
        if (job_) job_->stop.store(true);
        wanted_ = {};
        result_ = {};
        if (review_) review_->unavailable(letter);
    }
    void start(const Volume& target, bool automatic) {
        // Only one disk walk at a time. A run that is stopping yields to
        // the latest selection, even after several rapid changes.
        if (job_) { job_->stop.store(true); return; }
        job_ = std::make_unique<ReviewJob>(target, automatic);
        connect(job_.get(), &QThread::finished, this, [this] {
            auto job = std::move(job_);
            job->wait();
            if (job->stop.load() || (review_ && !wanted_.sameMedia(job->requested))) {
                if (review_ && wanted_.canReview(false)) start(wanted_, false);
                return;
            }
            const auto& v = job->after;
            if (!job->requested.sameMedia(v) || job->result.unavailable) {
                if (review_) { unavailable(job->requested.letter); loadDrives(); }
                return;
            }
            elapsed_ = job->elapsed;
            if (review_) {
                // A user who just inspected the files does not need a second popup.
                if (v.system) {
                    const int severity = v.level(SystemSettings().diagnosticDiskPercent());
                    auto state = read(v);
                    if (severity) {
                        if (job->result.useful()) state.notified(severity, QDateTime::currentSecsSinceEpoch(), v.available);
                        else state.checked(severity, QDateTime::currentSecsSinceEpoch(), v.available);
                        save(v, state);
                    }
                }
                result_ = std::move(job->result);
                render(v);
                return;
            }
            if (!job->automatic || !v.system) return;
            // Do not show a stale warning after cleanup, logout or a settings change.
            SystemSettings settings;
            if (!(settings.diagnosticModules() & common::diagnostics::kDisk)) return;
            const int level = v.level(settings.diagnosticDiskPercent());
            const auto now = QDateTime::currentSecsSinceEpoch();
            auto r = read(v);
            if (!r.due(level, now, v.available)) return;
            if (!job->result.useful()) {
                r.checked(level, now, v.available);
                save(v, r);
                return;
            }
            if (!canNotify()) return;
            r.notified(level, now, v.available);
            save(v, r);
            result_ = std::move(job->result);
            wanted_ = v;
            prompt(v, level);
        }, Qt::QueuedConnection);
        job_->start(automatic ? QThread::LowPriority : QThread::NormalPriority);
    }

    void prompt(const Volume& v, int level) {
        auto* dialog = new QDialog(owner_);
        notice_ = dialog;
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->setAttribute(Qt::WA_ShowWithoutActivating);
        dialog->setWindowTitle(tr("Aspia Host — Disk space"));
        auto* layout = new QVBoxLayout(dialog);
        layout->setContentsMargins(22, 18, 22, 18);
        layout->setSpacing(10);
        auto* title = new QLabel((level == 2 ? tr("Critically low space on drive %1:") :
            tr("Drive %1: is running low on space")).arg(QChar(v.letter)), dialog);
        QFont heading = title->font();
        heading.setBold(true);
        heading.setPointSize(12);
        title->setFont(heading);
        if (level == 2) title->setStyleSheet("color: #bc3026;");
        layout->addWidget(title);
        layout->addWidget(new QLabel(DiskReviewWindow::spaceText(v), dialog));
        layout->addSpacing(4);
        layout->addWidget(new QLabel(tr("Found:"), dialog));
        auto* summary = new QGridLayout;
        int line = 0;
        for (const auto& pair : result_.sizes) {
            if (!LocalReview::suggestible(pair.first) || !pair.second) continue;
            summary->addWidget(new QLabel(DiskReviewWindow::label(pair.first), dialog), line, 0);
            summary->addWidget(new QLabel(DiskReviewWindow::bytes(pair.second), dialog), line++, 1, Qt::AlignRight);
        }
        layout->addLayout(summary);
        auto* note = new QLabel(tr("Categories may overlap. No files are deleted automatically."), dialog);
        note->setWordWrap(true);
        layout->addWidget(note);
        layout->addSpacing(4);
        auto* row = new QHBoxLayout;
        auto* view = new QPushButton(tr("View files"), dialog);
        auto* later = new QPushButton(tr("Remind me in a week"), dialog);
        auto* never = new QPushButton(tr("Don't show again"), dialog);
        view->setDefault(true);
        row->addWidget(view);
        row->addWidget(later);
        row->addWidget(never);
        layout->addLayout(row);
        connect(view, &QPushButton::clicked, this, [this] { openReview(); });
        connect(later, &QPushButton::clicked, dialog, [this, v, dialog] {
            auto r = read(v);
            r.snoozed_until = QDateTime::currentSecsSinceEpoch() + 7 * Reminder::day;
            save(v, r);
            dialog->accept();
        });
        connect(never, &QPushButton::clicked, dialog, [this, dialog] {
            prefs_.setValue("DiskCleanup/Muted", true);
            prefs_.sync();
            dialog->accept();
        });
        connect(dialog, &QDialog::finished, this, [this] {
            notice_ = nullptr;
            if (!review_) result_ = {};
        });
        dialog->show();
    }

    void openLocations(Locations paths) {
        const auto expected = wanted_;
        if (paths.size() > 5 && QMessageBox::question(review_, tr("Free up disk space"),
            tr("Open %1 Explorer windows?").arg(int(paths.size())), QMessageBox::Yes | QMessageBox::No,
            QMessageBox::No) != QMessageBox::Yes) return;
        if (!review_ || !wanted_.sameMedia(expected)) return;
        if (!expected.sameMedia(localVolume(expected.letter))) {
            unavailable(expected.letter);
            loadDrives();
            return;
        }
        bool ok = true;
        for (const auto& pair : paths)
            if (!reveal(pair.first, pair.second)) ok = false;
        if (!ok) QMessageBox::information(review_, tr("Free up disk space"),
            tr("Cannot show this item. Check access or refresh the list."));
    }

    void openReview() {
        if (review_) {
            review_->showNormal();
            review_->raise();
            review_->activateWindow();
            return;
        }
        auto* dialog = new DiskReviewWindow(owner_, !prefs_.value("DiskCleanup/Muted", false).toBool());
        review_ = dialog;
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->remindersChanged = [this](bool on) {
            prefs_.setValue("DiskCleanup/Muted", !on);
            prefs_.sync();
        };
        dialog->reveal = [this](const Locations& paths) { openLocations(paths); };
        dialog->selectDrive = [this](Volume v) { refresh(v); };
        dialog->reloadDrives = [this] { loadDrives(); };
        dialog->rescan = [this] {
            if (wanted_.canReview(false)) refresh(wanted_);
            loadDrives();
        };
        auto* changes = new QTimer(dialog);
        connect(changes, &QTimer::timeout, dialog, [this, mask = GetLogicalDrives()]() mutable {
            const DWORD current = GetLogicalDrives();
            if (current != mask) { mask = current; loadDrives(); }
        });
        changes->start(2000);
        connect(dialog, &QDialog::finished, this, [this] {
            if (job_) job_->stop.store(true);
            review_ = nullptr;
            wanted_ = {};
            result_ = {};
        });
        if (notice_) {
            notice_->accept();
            const auto v = systemVolume();
            if (wanted_.sameMedia(v)) render(v);
            else refresh(v);
        } else {
            refresh(systemVolume());
        }
        loadDrives();
        dialog->show();
    }

    void refresh(const Volume& v) {
        if (!review_) return;
        if (!v.canReview(false)) { unavailable(v.letter); return; }
        wanted_ = v;
        review_->searching(wanted_);
        start(wanted_, false);
    }
    void render(const Volume& v) {
        wanted_ = v;
        review_->display(std::move(result_), wanted_, elapsed_);
    }
};

void installDiskCleanup(QWidget* window, QAction* action) {
    new DiskCleanup(window, action);
}
} // namespace host
