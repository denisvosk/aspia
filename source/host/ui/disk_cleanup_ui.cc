// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#include "host/ui/disk_cleanup_ui.h"
#include "base/win/session_info.h"
#include "common/diagnostic_policy.h"
#include "host/disk_cleanup.h"
#include "host/system_settings.h"

#include <memory>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDateTime>
#include <QDialog>
#include <QElapsedTimer>
#include <QGridLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLocale>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QSettings>
#include <QThread>
#include <QTimer>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <qt_windows.h>
#include <shlobj.h>
#include <shellapi.h>

namespace host {
namespace {
using namespace disk_review;

class ReviewJob final : public QThread {
public:
    explicit ReviewJob(bool background) : automatic(background) {}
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
        result = reviewSystemDrive(stop, automatic);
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
using Locations = std::map<std::wstring, std::vector<std::wstring>>;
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
    QPointer<QDialog> review_;
    std::unique_ptr<ReviewJob> job_;
    LocalReview result_;
    qint64 elapsed_ = 0;
    QComboBox* categories_ = nullptr;
    QTreeWidget* list_ = nullptr;
    QLabel* space_ = nullptr;
    QLabel* status_ = nullptr;
    QLabel* hint_ = nullptr;
    QPushButton* group_ = nullptr;
    QPushButton* refresh_ = nullptr;

    static QString bytes(uint64_t n) {
        double size = static_cast<double>(n);
        int unit = 0;
        while (size >= 1024 && unit < 4) { size /= 1024; ++unit; }
        const QString units[] = {tr("B"), tr("KB"), tr("MB"), tr("GB"), tr("TB")};
        return QLocale().toString(size, 'f', unit && size < 100 ? 1 : 0) +
            QLatin1Char(' ') + units[unit];
    }
    static QString label(Kind kind) {
        switch (kind) {
            case Kind::Duplicate: return tr("Identical files");
            case Kind::SimilarFolder: return tr("Similar folders");
            case Kind::Large: return tr("Large files");
            case Kind::Video: return tr("Videos");
            case Kind::Photos: return tr("Photo folders");
            case Kind::Archive: return tr("Archives and images");
            case Kind::OldArchive: return tr("Old archives");
            case Kind::Installer: return tr("Installers");
            case Kind::Old: return tr("Over 3 years old");
            case Kind::Temp: return tr("Temporary files");
            case Kind::Cache: return tr("Browser cache");
            case Kind::SameSize: return tr("Same size only");
        }
        return {};
    }
    static QString spaceText(const Volume& v) {
        return tr("%1 free of %2").arg(bytes(v.available), bytes(v.total));
    }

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
        start(true);
    }

    void start(bool automatic) {
        if (job_) return;
        job_ = std::make_unique<ReviewJob>(automatic);
        connect(job_.get(), &QThread::finished, this, [this] {
            auto job = std::move(job_);
            job->wait();
            if (job->stop.load()) {
                if (review_) start(false);
                return;
            }
            const auto v = systemVolume();
            elapsed_ = job->elapsed;
            if (review_) {
                // A user who just inspected the files does not need a second popup.
                if (v.total) {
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
            if (!job->automatic || !v.total) return;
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
        layout->addWidget(new QLabel(spaceText(v), dialog));
        layout->addSpacing(4);
        layout->addWidget(new QLabel(tr("Found:"), dialog));
        auto* summary = new QGridLayout;
        int line = 0;
        for (const auto& pair : result_.sizes) {
            if (!LocalReview::suggestible(pair.first) || !pair.second) continue;
            summary->addWidget(new QLabel(label(pair.first), dialog), line, 0);
            summary->addWidget(new QLabel(bytes(pair.second), dialog), line++, 1, Qt::AlignRight);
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

    Locations locations(QTreeWidgetItem* row, bool entireGroup) const {
        Locations result;
        if (!row) return result;
        const auto add = [&result](QTreeWidgetItem* item) {
            const auto path = item->data(0, Qt::UserRole).toString().toStdWString();
            if (item->data(1, Qt::UserRole).toBool()) {
                result.try_emplace(path);
            } else {
                const auto split = path.rfind(L'\\');
                if (split != std::wstring::npos)
                    result[path.substr(0, split == 2 ? 3 : split)].push_back(path);
            }
        };
        if (!entireGroup) add(row);
        else for (int i = 0; i < list_->topLevelItemCount(); ++i) {
            auto* item = list_->topLevelItem(i);
            if (item->text(0) == row->text(0)) add(item);
        }
        return result;
    }

    void openLocations(QTreeWidgetItem* row, bool entireGroup) {
        const auto paths = locations(row, entireGroup);
        if (paths.size() > 5 && QMessageBox::question(review_, tr("Free up disk space"),
            tr("Open %1 Explorer windows?").arg(int(paths.size())), QMessageBox::Yes | QMessageBox::No,
            QMessageBox::No) != QMessageBox::Yes) return;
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
        auto* dialog = new QDialog(owner_);
        review_ = dialog;
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->setWindowTitle(tr("Free up disk space"));
        dialog->resize(960, 520);
        auto* layout = new QVBoxLayout(dialog);
        auto* top = new QHBoxLayout;
        categories_ = new QComboBox(dialog);
        space_ = new QLabel(dialog);
        refresh_ = new QPushButton(tr("Check again"), dialog);
        top->addWidget(categories_);
        top->addStretch();
        top->addWidget(space_);
        top->addWidget(refresh_);
        layout->addLayout(top);
        hint_ = new QLabel(dialog);
        hint_->setWordWrap(true);
        layout->addWidget(hint_);
        list_ = new QTreeWidget(dialog);
        list_->setRootIsDecorated(false);
        list_->setUniformRowHeights(false);
        list_->setHeaderLabels({tr("Group"), tr("Name"), QString(), tr("Size"), tr("Modified"), tr("Folder")});
        list_->setColumnWidth(0, 68);
        list_->setColumnWidth(1, 260);
        list_->setColumnWidth(2, 155);
        list_->setColumnWidth(3, 96);
        list_->setColumnWidth(4, 110);
        list_->header()->setStretchLastSection(false);
        list_->setColumnWidth(5, 540);
        layout->addWidget(list_);
        status_ = new QLabel(dialog);
        status_->setWordWrap(true);
        layout->addWidget(status_);
        auto* controls = new QHBoxLayout;
        auto* reminders = new QCheckBox(tr("Show low space reminders"), dialog);
        reminders->setChecked(!prefs_.value("DiskCleanup/Muted", false).toBool());
        auto* copy = new QPushButton(tr("Copy path"), dialog);
        group_ = new QPushButton(dialog);
        group_->hide();
        auto* close = new QPushButton(tr("Close"), dialog);
        controls->addWidget(reminders);
        controls->addStretch();
        controls->addWidget(copy);
        controls->addWidget(group_);
        controls->addWidget(close);
        layout->addLayout(controls);
        copy->setEnabled(false);
        connect(reminders, &QCheckBox::toggled, dialog, [this](bool on) {
            prefs_.setValue("DiskCleanup/Muted", !on);
            prefs_.sync();
        });
        connect(close, &QPushButton::clicked, dialog, &QDialog::reject);
        connect(categories_, QOverload<int>::of(&QComboBox::currentIndexChanged), dialog,
                [this] { showCategory(); });
        connect(refresh_, &QPushButton::clicked, dialog, [this] { refresh(); });
        connect(list_, &QTreeWidget::itemSelectionChanged, dialog, [this, copy] {
            const bool enabled = !list_->selectedItems().isEmpty();
            copy->setEnabled(enabled);
            group_->setVisible(enabled && !list_->isColumnHidden(0));
            if (enabled && !list_->isColumnHidden(0)) {
                const int count = int(locations(list_->currentItem(), true).size());
                group_->setText(count == 1 ? tr("Show all in one folder") : tr("Open all folders (%1)").arg(count));
            }
        });
        connect(copy, &QPushButton::clicked, dialog, [this] {
            if (const auto* row = list_->currentItem(); row && row->isSelected())
                QApplication::clipboard()->setText(row->data(0, Qt::UserRole).toString());
        });
        connect(group_, &QPushButton::clicked, dialog, [this] {
            openLocations(list_->currentItem(), true);
        });
        connect(list_, &QTreeWidget::itemDoubleClicked, dialog, [this](QTreeWidgetItem* row) {
            openLocations(row, false);
        });
        connect(dialog, &QDialog::finished, this, [this] {
            if (job_) job_->stop.store(true);
            review_ = nullptr;
            result_ = {};
        });
        if (notice_) {
            notice_->accept();
            render(systemVolume());
        } else {
            refresh();
        }
        dialog->show();
    }

    void refresh() {
        refresh_->setEnabled(false);
        categories_->setEnabled(false);
        list_->clear();
        hint_->setText(tr("Checking your folders on the Windows drive. No files are deleted."));
        status_->setText(tr("Closing the window stops the search."));
        start(false);
    }

    void render(const Volume& v) {
        space_->setText(v.total ? tr("Drive %1:  %2").arg(QChar(v.letter)).arg(spaceText(v)) :
                                 tr("System drive unavailable"));
        const int previous = categories_->currentIndex() < 0 ? -1 : categories_->currentData().toInt();
        categories_->blockSignals(true);
        categories_->clear();
        for (const auto& pair : result_.sizes) {
            const auto title = tr("%1 — %2").arg(label(pair.first), bytes(pair.second));
            categories_->addItem(title, int(pair.first));
        }
        int index = categories_->findData(previous);
        if (index < 0) index = categories_->findData(int(Kind::Duplicate));
        categories_->setCurrentIndex(index < 0 ? 0 : index);
        categories_->blockSignals(false);
        categories_->setEnabled(categories_->count() != 0);
        refresh_->setEnabled(true);
        showCategory();
        QString text = tr("Checked in %1 s. Skipped: %2.")
            .arg(QLocale().toString(elapsed_ / 1000.0, 'f', 1)).arg(result_.skipped);
        if (result_.limited) text += QLatin1Char(' ') + tr("Partial review: some results or comparisons were omitted.");
        status_->setText(text);
    }

    void showCategory() {
        list_->clear();
        if (categories_->currentIndex() < 0) {
            hint_->setText(tr("Nothing to suggest in the folders checked."));
            return;
        }
        const auto kind = static_cast<Kind>(categories_->currentData().toInt());
        const bool folder = kind == Kind::Temp || kind == Kind::Cache ||
            kind == Kind::SimilarFolder || kind == Kind::Photos;
        QString tip;
        switch (kind) {
            case Kind::Duplicate:
                tip = tr("Files in each group matched byte for byte. Keep at least one copy. The total excludes one copy per group.");
                break;
            case Kind::SimilarFolder:
                tip = tr("Only file names, relative paths and sizes match. Check the contents before deciding.");
                break;
            case Kind::SameSize:
                tip = tr("These files have the same size. Their contents were not confirmed to match.");
                break;
            case Kind::Temp: case Kind::Cache:
                tip = tr("Only files older than 7 days are counted. The folder can contain newer files too. Do not remove the whole folder.");
                break;
            case Kind::Photos:
                tip = tr("Only photos in each folder are counted. Other files may be present.");
                break;
            default:
                tip = tr("Review these files in Explorer. A large or old file can still be important.");
                break;
        }
        hint_->setText(tip);
        const bool grouped = kind == Kind::Duplicate || kind == Kind::SimilarFolder || kind == Kind::SameSize;
        list_->setColumnHidden(0, !grouped);
        int group = 0;
        for (const auto& g : result_.groups) {
            if (g.kind != kind) continue;
            ++group;
            for (const auto& f : g.rows) {
                const auto path = QString::fromStdWString(f.path);
                const auto split = path.lastIndexOf(QLatin1Char('\\'));
                const auto date = f.modified > 0 ? QLocale().toString(
                    QDateTime::fromSecsSinceEpoch(f.modified).date(), QLocale::ShortFormat) : QString();
                auto* item = new QTreeWidgetItem(list_, {QString::number(group), path.mid(split + 1),
                    QString(), bytes(f.bytes), date, path.left(split == 2 ? 3 : split)});
                auto* open = new QPushButton(tr("Open folder"), list_);
                open->setAutoDefault(false);
                connect(open, &QPushButton::clicked, list_, [this, item] {
                    list_->setCurrentItem(item);
                    openLocations(item, false);
                });
                list_->setItemWidget(item, 2, open);
                item->setData(0, Qt::UserRole, path);
                item->setData(1, Qt::UserRole, folder);
                item->setToolTip(1, QStringLiteral("<qt>%1</qt>").arg(path.toHtmlEscaped()));
                if (group % 2) for (int col = 0; col < list_->columnCount(); ++col)
                    item->setBackground(col, list_->palette().alternateBase());
            }
        }
        if (list_->topLevelItemCount()) list_->setCurrentItem(list_->topLevelItem(0));
    }
};

void installDiskCleanup(QWidget* window, QAction* action) {
    new DiskCleanup(window, action);
}
} // namespace host
