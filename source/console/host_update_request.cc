// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#include "console/host_update_request.h"
#include "client/client_system_info.h"
#include "client/client_proxy.h"
#include "client/client_session_state.h"
#include "client/status_window_proxy.h"
#include "client/system_info_window_proxy.h"
#include "client/system_info_control_proxy.h"

#include "qt_base/application.h"

namespace console {
HostUpdateRequest::HostUpdateRequest(const client::Config& config,
    const proto::system_info::HostUpdateRequest& request, Callback callback, QObject* parent)
    : QObject(parent), request_(request), callback_(std::move(callback)) {
    timer_.setSingleShot(true);
    connect(&timer_, &QTimer::timeout, this, [this]() { finish({}, tr("Host update request timed out")); });
    status_ = std::make_shared<client::StatusWindowProxy>(qt_base::Application::uiTaskRunner(), this);
    window_ = std::make_shared<client::SystemInfoWindowProxy>(qt_base::Application::uiTaskRunner(), this);
    auto worker = std::make_unique<client::ClientSystemInfo>(qt_base::Application::ioTaskRunner());
    client::Config read_config = config;
    read_config.session_type = proto::SESSION_TYPE_SYSTEM_INFO;
    auto state = std::make_shared<client::SessionState>(read_config);
    state->setAutoReconnect(false);
    worker->setSessionState(state); worker->setStatusWindow(status_); worker->setSystemInfoWindow(window_);
    client_ = std::make_unique<client::ClientProxy>(qt_base::Application::ioTaskRunner(), std::move(worker));
}
HostUpdateRequest::~HostUpdateRequest() {
    status_->dettach(); window_->dettach(); client_.reset();
}
void HostUpdateRequest::begin() { timer_.start(20000); client_->start(); }
void HostUpdateRequest::start(std::shared_ptr<client::SystemInfoControlProxy> control) {
    if (done_ || sent_) return;
    sent_ = true;
    proto::system_info::SystemInfoRequest request;
    request.set_category("host-update.v1"); *request.mutable_host_update() = request_;
    timer_.start(20000); control->onSystemInfoRequest(request);
}
void HostUpdateRequest::setSystemInfo(const proto::system_info::SystemInfo& info) {
    if (info.ByteSizeLong() > 8192 ||
        !info.has_host_update() || info.footer().category() != "host-update.v1") {
        finish({}, tr("This Host does not support remote updates, or returned an invalid response")); return;
    }
    const auto& report = info.host_update();
    if (report.progress() > 100 || !proto::system_info::HostUpdateReport_Status_IsValid(report.status())) {
        finish({}, tr("Invalid Host update response")); return;
    }
    finish(report, QString());
}
void HostUpdateRequest::finish(const proto::system_info::HostUpdateReport& report, const QString& error) {
    if (done_) return;
    done_ = true; timer_.stop(); status_->dettach(); window_->dettach(); client_.reset();
    auto callback = std::move(callback_);
    // The owner may remove the task in callback. Defer deletion first.
    deleteLater();
    if (callback) callback(report, error);
}
void HostUpdateRequest::onStopped() { finish({}, tr("Host update session ended")); }
void HostUpdateRequest::onHostDisconnected(base::TcpChannel::ErrorCode code) {
    finish({}, tr("Host disconnected (code %1)").arg(static_cast<int>(code)));
}
void HostUpdateRequest::onWaitForRouterTimeout() { finish({}, tr("Router connection timed out")); }
void HostUpdateRequest::onWaitForHostTimeout() { finish({}, tr("Host is unavailable")); }
void HostUpdateRequest::onVersionMismatch() { finish({}, tr("Incompatible Host version")); }
void HostUpdateRequest::onAccessDenied(base::ClientAuthenticator::ErrorCode code) {
    proto::system_info::HostUpdateReport report;
    report.set_status(proto::system_info::HostUpdateReport::ACCESS_DENIED);
    finish(report, tr("Authentication or session permission denied (code %1)").arg(static_cast<int>(code)));
}
void HostUpdateRequest::onRouterError(const client::RouterController::Error& error) {
    proto::system_info::HostUpdateReport report;
    if (error.type == client::RouterController::ErrorType::AUTHENTICATION ||
        (error.type == client::RouterController::ErrorType::ROUTER &&
         error.code.router == client::RouterController::ErrorCode::ACCESS_DENIED))
        report.set_status(proto::system_info::HostUpdateReport::ACCESS_DENIED);
    finish(report, tr("Router connection failed"));
}
}

#include "console/inventory_report.h"
#include <QDialog>
#include <QDialogButtonBox>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QVBoxLayout>
#include <QPointer>
#include <QCoreApplication>

namespace console {
namespace {
using UpdateReport = proto::system_info::HostUpdateReport;
class HostUpdateDialog final : public QDialog {
public:
    HostUpdateDialog(const InventoryTarget& target, QWidget* parent) : QDialog(parent), target_(target) {
        setWindowTitle(QCoreApplication::translate("console::HostUpdateDialog", "Update Host — %1").arg(target.name));
        setMinimumWidth(470);
        auto* layout = new QVBoxLayout(this);
        version_ = new QLabel(this); version_->setTextFormat(Qt::PlainText); layout->addWidget(version_);
        status_ = new QLabel(QCoreApplication::translate("console::HostUpdateDialog", "Connecting…"), this); status_->setTextFormat(Qt::PlainText);
        status_->setWordWrap(true); layout->addWidget(status_);
        progress_ = new QProgressBar(this); progress_->setRange(0,100); progress_->hide(); layout->addWidget(progress_);
        clock_ = new QLabel(this);
        clock_->setWordWrap(true); clock_->setTextFormat(Qt::PlainText); clock_->hide(); layout->addWidget(clock_);
        auto* note = new QLabel(QCoreApplication::translate("console::HostUpdateDialog", "Uses the update server configured on this Host. Installation may disconnect the session."), this);
        note->setWordWrap(true); layout->addWidget(note);
        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
        run_ = buttons->addButton(QCoreApplication::translate("console::HostUpdateDialog", "Update"), QDialogButtonBox::ActionRole); run_->setEnabled(false);
        connect(run_, &QPushButton::clicked, this, [this] {
            accepted_ = true; failures_ = 0; clock_->hide(); request(true);
        });
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject); layout->addWidget(buttons);
        timer_.setSingleShot(true);
        connect(&timer_, &QTimer::timeout, this, [this] { request(false); });
        request(false);
    }
private:
    void showClock(const UpdateReport& report, bool run) {
        // Only the UPDATE reply identifies the attempt made from this dialog.
        // Later queries can refer to a previous attempt or a restarted service.
        if (!run && accepted_) return;
        QString text;
        if (!run && report.clock_status() != UpdateReport::CLOCK_UNKNOWN) {
            text = QCoreApplication::translate("console::HostUpdateDialog", "Update will correct the Windows clock using Router time before checking for updates.");
        } else if (report.clock_status() == UpdateReport::CLOCK_UNKNOWN) {
            text = QCoreApplication::translate("console::HostUpdateDialog", "This Host does not report clock synchronization.");
        } else {
            switch (report.clock_status()) {
            case UpdateReport::CLOCK_IN_SYNC:
                text = QCoreApplication::translate("console::HostUpdateDialog", "Windows time already matches Router time."); break;
            case UpdateReport::CLOCK_ADJUSTED:
                text = QCoreApplication::translate("console::HostUpdateDialog", "Windows date and time corrected using Router time."); break;
            case UpdateReport::CLOCK_NO_REFERENCE:
                text = QCoreApplication::translate("console::HostUpdateDialog", "No recent Router time. The Windows clock was left unchanged."); break;
            case UpdateReport::CLOCK_FAILED:
                text = QCoreApplication::translate("console::HostUpdateDialog", "Cannot correct the Windows clock (code %1).").arg(report.clock_error()); break;
            default: break;
            }
        }
        clock_->setText(text);
        clock_->setVisible(!text.isEmpty());
    }
    void request(bool run) {
        if (pending_) return;
        timer_.stop(); run_->setEnabled(false);
        proto::system_info::HostUpdateRequest query;
        query.set_action(run ? proto::system_info::HostUpdateRequest::UPDATE : proto::system_info::HostUpdateRequest::QUERY);
        if (run) status_->setText(QCoreApplication::translate("console::HostUpdateDialog", "Starting update…"));
        pending_ = new HostUpdateRequest(target_.config, query,
            [this, run](const UpdateReport& report, const QString& error) {
                pending_.clear();
                if (!error.isEmpty()) {
                    progress_->hide();
                    if (report.status() == UpdateReport::ACCESS_DENIED) {
                        accepted_ = false;
                        status_->setText(QCoreApplication::translate("console::HostUpdateDialog", "Administrator access required"));
                        run_->setEnabled(false);
                    } else if (accepted_ && ++failures_ <= 30) {
                        status_->setText(QCoreApplication::translate("console::HostUpdateDialog", "Waiting for Host to reconnect…")); timer_.start(3000);
                    } else { status_->setText(error); run_->setEnabled(false); }
                    return;
                }
                failures_ = 0;
                if (report.status() != UpdateReport::ACCESS_DENIED && report.status() != UpdateReport::UNAVAILABLE)
                    showClock(report, run);
                version_->setText(QCoreApplication::translate("console::HostUpdateDialog", "Installed: %1").arg(QString::fromStdString(report.current_version())));
                if (!report.available_version().empty()) expected_ = QString::fromStdString(report.available_version());
                if (accepted_ && !expected_.isEmpty() && expected_ == QString::fromStdString(report.current_version())) {
                    status_->setText(QCoreApplication::translate("console::HostUpdateDialog", "Host updated to %1").arg(expected_)); progress_->hide(); return;
                }
                QString text;
                switch (report.status()) {
                case UpdateReport::IDLE: text = accepted_ ? QCoreApplication::translate("console::HostUpdateDialog", "Host reconnected. Check the installed version.") : QCoreApplication::translate("console::HostUpdateDialog", "Ready to check for an update"); break;
                case UpdateReport::CHECKING: text = QCoreApplication::translate("console::HostUpdateDialog", "Checking for updates…"); break;
                case UpdateReport::DOWNLOADING: text = QCoreApplication::translate("console::HostUpdateDialog", "Downloading %1 — %2%").arg(expected_).arg(report.progress()); break;
                case UpdateReport::INSTALLING: text = QCoreApplication::translate("console::HostUpdateDialog", "Installer started. Waiting for Host…"); break;
                case UpdateReport::INSTALLER_FINISHED: text = QCoreApplication::translate("console::HostUpdateDialog", "Installer finished. Check the installed version after Host restarts."); break;
                case UpdateReport::UP_TO_DATE: text = QCoreApplication::translate("console::HostUpdateDialog", "Latest version is already installed"); break;
                case UpdateReport::ACCESS_DENIED: text = QCoreApplication::translate("console::HostUpdateDialog", "Administrator access required"); break;
                case UpdateReport::UNAVAILABLE: text = QCoreApplication::translate("console::HostUpdateDialog", "Remote update is unavailable on this Host"); break;
                case UpdateReport::FAILED:
                    if (report.error_code() == "check_failed") text = QCoreApplication::translate("console::HostUpdateDialog", "Cannot retrieve update information");
                    else if (report.error_code() == "invalid_manifest") text = QCoreApplication::translate("console::HostUpdateDialog", "Invalid update information");
                    else if (report.error_code() == "download_failed") text = QCoreApplication::translate("console::HostUpdateDialog", "Update download failed");
                    else if (report.error_code() == "disabled") text = QCoreApplication::translate("console::HostUpdateDialog", "Automatic update was disabled during the operation");
                    else text = QCoreApplication::translate("console::HostUpdateDialog", "Cannot start or complete installation");
                    if (report.native_error()) text += QCoreApplication::translate("console::HostUpdateDialog", " (code %1)").arg(report.native_error());
                    break;
                default: text = QCoreApplication::translate("console::HostUpdateDialog", "Unknown update state"); break;
                }
                status_->setText(text);
                const bool active = report.status() == UpdateReport::CHECKING || report.status() == UpdateReport::DOWNLOADING || report.status() == UpdateReport::INSTALLING;
                progress_->setVisible(report.status() == UpdateReport::DOWNLOADING); progress_->setValue(static_cast<int>(report.progress()));
                run_->setEnabled(!active && report.status() != UpdateReport::ACCESS_DENIED && report.status() != UpdateReport::UNAVAILABLE);
                if (active) { accepted_ = true; timer_.start(2000); }
            }, this);
        pending_->begin();
    }
    InventoryTarget target_;
    QLabel *version_ = nullptr, *status_ = nullptr, *clock_ = nullptr;
    QProgressBar* progress_ = nullptr;
    QPushButton* run_ = nullptr;
    QTimer timer_;
    QPointer<HostUpdateRequest> pending_;
    QString expected_;
    bool accepted_ = false;
    int failures_ = 0;
};
}
void showHostUpdateDialog(const InventoryTarget& target, QWidget* parent) {
    auto* dialog = new HostUpdateDialog(target, parent);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->open();
}
}
