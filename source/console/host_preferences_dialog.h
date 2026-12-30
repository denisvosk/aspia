// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef CONSOLE_HOST_PREFERENCES_DIALOG_H
#define CONSOLE_HOST_PREFERENCES_DIALOG_H
#include "common/host_preferences.h"
#include "console/diagnostic_request.h"
#include "console/inventory_report.h"
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QPushButton>
#include <QSpinBox>
#include <QTabWidget>
#include <QVBoxLayout>

namespace console {
class HostPreferencesDialog final : public QDialog {
    Q_DECLARE_TR_FUNCTIONS(console::HostPreferencesDialog)
    using Values = common::host_preferences::Values;
    using Request = common::host_preferences::Request;
    using Report = common::host_preferences::Report;
    enum class Phase { Load, Write, Verify };
    const InventoryTarget target_;
    QTabWidget* tabs_ = new QTabWidget(this);
    QLabel* status_ = new QLabel(this);
    QDialogButtonBox* buttons_ = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Close, this);
    QPushButton* save_ = buttons_->button(QDialogButtonBox::Save);
    QPushButton* reload_ = buttons_->addButton(tr("Reload"), QDialogButtonBox::ActionRole);
    QCheckBox* modules_[7] = {};
    QCheckBox *traffic_, *totals_, *catalog_, *cleanup_, *automatic_;
    QSpinBox *space_, *age_;
    QComboBox* frequency_;
    Values original_, desired_;
    bool writing_ = false, editable_ = false;

    Values values() const {
        Values v;
        unsigned mask = 0;
        for (int i=0; i<7; ++i) if (modules_[i]->isChecked()) mask |= 1u << i;
        v.set_diagnostic_modules(mask);
        v.set_disk_percent(space_->value());
        v.set_shadow_days(age_->value());
        v.set_traffic(traffic_->isChecked());
        v.set_remote_totals(traffic_->isChecked() ? totals_->isChecked() : original_.remote_totals());
        v.set_weekly_cleanup(cleanup_->isChecked());
        v.set_auto_update(automatic_->isChecked());
        v.set_update_days(frequency_->currentData().toUInt());
        return v;
    }
    void changed() {
        totals_->setEnabled(traffic_->isChecked());
        frequency_->setEnabled(automatic_->isChecked());
        save_->setEnabled(editable_ && !common::host_preferences::equal(original_, values()));
        if (editable_) status_->clear();
    }
    void load(const Report& report) {
        original_ = report.values();
        for (int i=0; i<7; ++i) modules_[i]->setChecked((original_.diagnostic_modules() & (1u<<i)) != 0);
        modules_[6]->setVisible(report.supports_disk_review());
        space_->setValue(int(original_.disk_percent()));
        age_->setValue(int(original_.shadow_days()));
        traffic_->setChecked(original_.traffic());
        totals_->setChecked(original_.remote_totals());
        catalog_->setChecked(report.catalog_allowed());
        cleanup_->setChecked(original_.weekly_cleanup());
        automatic_->setChecked(original_.auto_update());
        frequency_->setCurrentIndex(frequency_->findData(int(original_.update_days())));
        editable_ = !report.password_protected();
        changed();
        tabs_->setEnabled(true);
        for (int i=0; i<tabs_->count(); ++i) tabs_->widget(i)->setEnabled(editable_);
    }
    void fail(const QString& text) {
        status_->setText(text);
        writing_ = false;
        reload_->setEnabled(true);
        buttons_->button(QDialogButtonBox::Close)->setEnabled(true);
    }
    void run(Phase phase) {
        Request q;
        writing_ = phase != Phase::Load;
        editable_ = false;
        tabs_->setEnabled(false);
        save_->setEnabled(false);
        reload_->setEnabled(false);
        buttons_->button(QDialogButtonBox::Close)->setEnabled(!writing_);
        if (phase == Phase::Write) {
            q.set_action(Request::APPLY);
            *q.mutable_expected() = original_;
            *q.mutable_desired() = desired_;
            status_->setText(tr("Saving settings on Host…"));
        } else {
            q.set_action(Request::READ);
            status_->setText(writing_ ? tr("Checking saved settings…") : tr("Reading settings from Host…"));
        }
        auto* task = new DiagnosticRequest(target_.config, q, [this,phase](const Report& r, const QString& error) {
            if (!error.isEmpty()) {
                fail(writing_ ? tr("Result not confirmed. Reload settings. %1").arg(error) : error);
                return;
            }
            if (r.status() != Report::SUCCESS || !r.has_values() || !common::host_preferences::valid(r.values())) {
                if (phase == Phase::Verify) { fail(tr("Result not confirmed. Reload settings.")); return; }
                switch (r.status()) {
                case Report::ACCESS_DENIED: fail(tr("Router administrator access required")); break;
                case Report::CONFLICT: fail(tr("Settings changed on Host. Reload before editing.")); break;
                case Report::PROTECTED: fail(tr("Password-protected settings. Read only.")); break;
                case Report::BUSY: fail(tr("Host is busy. Try again.")); break;
                case Report::INVALID: fail(tr("Invalid settings. Reload settings.")); break;
                case Report::IO_ERROR: fail(tr("Could not verify settings on Host. Reload settings.")); break;
                default: fail(writing_ ? tr("Result not confirmed. Reload settings.") :
                                         tr("Host does not support remote settings or sent an invalid response."));
                }
                return;
            }
            if (phase == Phase::Write) { run(Phase::Verify); return; }
            const bool mismatch = phase == Phase::Verify && !common::host_preferences::equal(r.values(), desired_);
            load(r);
            writing_ = false;
            reload_->setEnabled(true);
            buttons_->button(QDialogButtonBox::Close)->setEnabled(true);
            if (mismatch) status_->setText(tr("Settings differ. Showing actual values from Host."));
            else if (!editable_) status_->setText(tr("Password-protected settings. Read only."));
            else status_->setText(phase == Phase::Verify ? tr("Saved and verified on Host.") : tr("Settings read from Host."));
        }, this);
        task->begin();
    }
    void reject() override { if (!writing_) QDialog::reject(); }
public:
    HostPreferencesDialog(const InventoryTarget& target, QWidget* parent) : QDialog(parent), target_(target) {
        setAttribute(Qt::WA_DeleteOnClose);
        setWindowTitle(tr("Host settings") + QStringLiteral(" — ") + target.name +
                       QStringLiteral("  [") + target.address + QStringLiteral("]"));
        setMinimumWidth(495);
        auto* layout = new QVBoxLayout(this);
        layout->addWidget(tabs_);
        status_->setWordWrap(true);
        status_->setTextFormat(Qt::PlainText);
        layout->addWidget(status_);
        layout->addWidget(buttons_);
        auto* general = new QWidget(tabs_);
        auto* diagnostics = new QWidget(tabs_);
        tabs_->addTab(general, tr("General"));
        tabs_->addTab(diagnostics, tr("Diagnostics"));
        tabs_->setCurrentWidget(diagnostics);
        auto* updates = new QFormLayout(general);
        automatic_ = new QCheckBox(tr("Automatic checking and installation of updates"), general);
        updates->addRow(automatic_);
        frequency_ = new QComboBox(general);
        frequency_->addItem(tr("Once a day"),1);
        frequency_->addItem(tr("Once a week"),7);
        frequency_->addItem(tr("Once a month"),30);
        updates->addRow(tr("Check for updates:"),frequency_);
        auto* checks = new QVBoxLayout(diagnostics);
        const QStringList labels = {tr("Antivirus protection status"), tr("Antivirus event logs"),
            tr("Free space on local disks"), tr("Shadow copies and storage limits"),
            tr("Windows System errors and warnings"), tr("Windows Application errors and warnings"),
        tr("Allow on-demand file review (names, sizes and duplicates)")};
        for (int i=0; i<7; ++i) {
            modules_[i] = new QCheckBox(labels.at(i),diagnostics);
            checks->addWidget(modules_[i]);
        }
        auto* thresholds = new QFormLayout;
        space_ = new QSpinBox(diagnostics); space_->setRange(1,50); space_->setSuffix(tr(" %"));
        age_ = new QSpinBox(diagnostics); age_->setRange(1,35); age_->setSuffix(tr(" days"));
        thresholds->addRow(tr("Warn if free space is below:"),space_);
        thresholds->addRow(tr("Warn if shadow copy is older than:"),age_);
        checks->addLayout(thresholds);
        traffic_ = new QCheckBox(tr("Measure LAN and Internet traffic (ETW)"),diagnostics);
        totals_ = new QCheckBox(tr("Remote access totals in the Host diagnostic log"),diagnostics);
        catalog_ = new QCheckBox(tr("Allow Console to manage application tracks"),diagnostics);
        catalog_->setEnabled(false);
        catalog_->setToolTip(tr("This permission can only be changed locally on Host."));
        cleanup_ = new QCheckBox(tr("Weekly cleanup: ETLLogs and Windows Temp"),diagnostics);
        for (auto* check : {traffic_,totals_,catalog_,cleanup_}) checks->addWidget(check);
        checks->addWidget(new QLabel(tr("Unused files older than 7 days."), diagnostics));
        checks->addStretch();
        for (auto* check : findChildren<QCheckBox*>())
            connect(check,&QCheckBox::toggled,this,[this]{changed();});
        for (auto* spin : {space_,age_})
            connect(spin,QOverload<int>::of(&QSpinBox::valueChanged),this,[this]{changed();});
        connect(frequency_,QOverload<int>::of(&QComboBox::currentIndexChanged),this,[this]{changed();});
        connect(buttons_,&QDialogButtonBox::rejected,this,&HostPreferencesDialog::reject);
        connect(reload_,&QPushButton::clicked,this,[this]{run(Phase::Load);});
        connect(save_,&QPushButton::clicked,this,[this]{
            desired_ = values();
            if (editable_ && !common::host_preferences::equal(original_, desired_)) run(Phase::Write);
        });
        run(Phase::Load);
    }
};
}
#endif
