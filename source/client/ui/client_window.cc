//
// Aspia Project
// Copyright (C) 2016-2024 Dmitry Chapyshev <dmitry@aspia.ru>
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program. If not, see <https://www.gnu.org/licenses/>.
//

#include "client/ui/client_window.h"

#include "base/logging.h"
#include "base/net/address.h"
#include "build/build_config.h"
#include "client/router_config_storage.h"
#include "client/ui/application.h"
#include "client/ui/client_settings.h"
#include "client/ui/client_settings_dialog.h"
#include "client/ui/desktop/desktop_config_dialog.h"
#include "client/ui/desktop/qt_desktop_window.h"
#include "client/ui/file_transfer/qt_file_manager_window.h"
#include "client/ui/sys_info/qt_system_info_window.h"
#include "client/ui/text_chat/qt_text_chat_window.h"
#include "client/ui/update_settings_dialog.h"
#include "common/desktop_session_constants.h"
#include "common/ui/about_dialog.h"
#include "common/ui/language_action.h"
#include "common/ui/session_type.h"
#include "common/ui/update_dialog.h"

#include <QActionGroup>
#include <QDesktopServices>
#include <QMessageBox>
#include <QUrl>
#include <QSignalBlocker>
#include <QListWidget>
#include <QLayout>
#include <QScreen>
#include <QTimer>
#include <algorithm>

namespace client {

//--------------------------------------------------------------------------------------------------
ClientWindow::ClientWindow(QWidget* parent)
    : QMainWindow(parent)
{
    LOG(LS_INFO) << "Ctor";

    ClientSettings settings;
    Application::instance()->setAttribute(
        Qt::AA_DontShowIconsInMenus, !settings.showIconsInMenus());

    ui.setupUi(this);
    ui.label_status->hide();
    setMinimumWidth(350);

    createLanguageMenu(settings.locale());
    reloadSessionTypes();

    ui.edit_password->setInputMethodHints(Qt::ImhHiddenText | Qt::ImhSensitiveData |
        Qt::ImhNoAutoUppercase | Qt::ImhNoPredictiveText);
    ui.checkbox_remember->setChecked(settings.rememberConnections());
    ui.checkbox_one_time_password->setChecked(false);
    connect(ui.list_connections, &QListWidget::currentRowChanged,
            this, &ClientWindow::selectRecentConnection);
    connect(ui.list_connections, &QListWidget::itemClicked, this, [this](QListWidgetItem*) {
        selectRecentConnection(ui.list_connections->currentRow());
    });
    connect(ui.button_remove_recent, &QToolButton::clicked, this, [this]() {
        const int index = ui.list_connections->currentRow();
        if (index < 0 || index >= static_cast<int>(visible_history_.size()))
            return;
        ++history_generation_; // A pending connection must not restore a removed entry.
        ClientSettings settings;
        auto entries = settings.recentConnections();
        removeRecentConnection(&entries, visible_history_[index]);
        settings.setRecentConnections(entries);
        reloadHistory();
    });
    connect(ui.checkbox_remember, &QCheckBox::toggled, this, [](bool enabled) {
        ClientSettings().setRememberConnections(enabled);
    });
    connect(ui.checkbox_one_time_password, &QCheckBox::toggled,
            this, &ClientWindow::updateCredentialMode);
    connect(ui.edit_address, &QLineEdit::textChanged, this, &ClientWindow::updateCredentialMode);
    connect(ui.edit_username, &QLineEdit::textEdited, ui.edit_password, &QLineEdit::clear);
    connect(ui.button_show_password, &QToolButton::pressed, this, [this]() {
        ui.edit_password->setEchoMode(QLineEdit::Normal);
    });
    connect(ui.button_show_password, &QToolButton::released, this, [this]() {
        ui.edit_password->setEchoMode(QLineEdit::Password);
    });
    if (!settings.addressList().isEmpty())
    {
        auto entries = settings.recentConnections();
        const QStringList legacy = settings.addressList();
        for (auto it = legacy.crbegin(); it != legacy.crend(); ++it)
        {
            const QString address = it->trimmed();
            const bool by_id = !address.isEmpty() && std::all_of(address.begin(), address.end(),
                [](QChar c) { return c >= QLatin1Char('0') && c <= QLatin1Char('9'); });
            rememberRecentConnection(&entries, {by_id ? historyScope() : "direct:v1",
                address.toStdString(), {}, false});
        }
        settings.setRecentConnections(entries);
        settings.setAddressList({});
    }
    reloadHistory(true);

    ui.action_show_icons_in_menus->setChecked(settings.showIconsInMenus());
    connect(ui.action_show_icons_in_menus, &QAction::triggered, this, [=](bool enable)
    {
        LOG(LS_INFO) << "[ACTION] Show icons in menus: " << enable;

        Application* instance = Application::instance();
        instance->setAttribute(Qt::AA_DontShowIconsInMenus, !enable);

        ClientSettings settings;
        settings.setShowIconsInMenus(enable);
    });

    connect(ui.edit_address, &QLineEdit::returnPressed, this, [this]() {
        (ui.edit_username->isEnabled() && ui.edit_username->text().isEmpty()
            ? ui.edit_username : ui.edit_password)->setFocus();
    });
    connect(ui.edit_username, &QLineEdit::returnPressed, ui.edit_password, QOverload<>::of(&QWidget::setFocus));
    connect(ui.edit_password, &QLineEdit::returnPressed, this, &ClientWindow::connectToHost);

    connect(ui.menu_language, &QMenu::triggered, this, &ClientWindow::onLanguageChanged);
    connect(ui.action_settings, &QAction::triggered, this, &ClientWindow::onSettings);
    connect(ui.action_help, &QAction::triggered, this, &ClientWindow::onHelp);
    connect(ui.action_about, &QAction::triggered, this, &ClientWindow::onAbout);
    connect(ui.action_exit, &QAction::triggered, this, &ClientWindow::close);
    connect(ui.action_clear_history, &QAction::triggered, this, [this]()
    {
        LOG(LS_INFO) << "[ACTION] Clear history";

        QMessageBox messagebox(this);
        messagebox.setWindowTitle(tr("Confirmation"));
        messagebox.setText(tr("Remove all saved IDs and usernames?"));
        messagebox.setIcon(QMessageBox::Question);
        messagebox.setStandardButtons(QMessageBox::Yes | QMessageBox::No);
        messagebox.button(QMessageBox::Yes)->setText(tr("Yes"));
        messagebox.button(QMessageBox::No)->setText(tr("No"));

        if (messagebox.exec() == QMessageBox::Yes)
        {
            LOG(LS_INFO) << "[ACTION] Accepted by user";

            ClientSettings settings;
            settings.setAddressList(QStringList());
            ++history_generation_;
            settings.setRecentConnections({});
            reloadHistory();
        }
        else
        {
            LOG(LS_INFO) << "[ACTION] Rejected by user";
        }
    });

    connect(ui.combo_session_type, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &ClientWindow::sessionTypeChanged);

    connect(ui.button_session_config, &QPushButton::clicked,
            this, &ClientWindow::sessionConfigButtonPressed);

    connect(ui.button_connect, &QPushButton::clicked, this, &ClientWindow::connectToHost);

#if defined(OS_WIN)
    connect(ui.action_check_for_updates, &QAction::triggered, this, &ClientWindow::onCheckUpdates);
    connect(ui.action_update_settings, &QAction::triggered, this, [this]()
    {
        LOG(LS_INFO) << "[ACTION] Update settings dialog";
        UpdateSettingsDialog(this).exec();
    });

    if (settings.checkUpdates())
    {
        update_checker_ = std::make_unique<common::UpdateChecker>();

        update_checker_->setUpdateServer(settings.updateServer().toStdU16String());
        update_checker_->setPackageName(u"client");

        LOG(LS_INFO) << "Start update checker";
        update_checker_->start(Application::uiTaskRunner(), this);
    }
#else
    ui.action_check_for_updates->setVisible(false);
    ui.action_update_settings->setVisible(false);
#endif

    if (ui.edit_address->text().isEmpty())
        ui.edit_address->setFocus();
    else if (ui.edit_username->isEnabled() && ui.edit_username->text().isEmpty())
        ui.edit_username->setFocus();
    else
        ui.edit_password->setFocus();
    fitHeight();
}

//--------------------------------------------------------------------------------------------------
ClientWindow::~ClientWindow()
{
    LOG(LS_INFO) << "Dtor";
}

//--------------------------------------------------------------------------------------------------
void ClientWindow::closeEvent(QCloseEvent* /* event */)
{
    LOG(LS_INFO) << "Close event detected";
    QApplication::quit();
}

//--------------------------------------------------------------------------------------------------
void ClientWindow::onUpdateCheckedFinished(const base::ByteArray& result)
{
    if (result.empty())
    {
        LOG(LS_ERROR) << "Error while retrieving update information";
    }
    else
    {
        common::UpdateInfo update_info = common::UpdateInfo::fromXml(result);
        if (!update_info.isValid())
        {
            LOG(LS_INFO) << "No updates available";
        }
        else
        {
            const base::Version& current_version = base::Version::kCurrentShortVersion;
            const base::Version& update_version = update_info.version();

            if (update_version > current_version)
            {
                LOG(LS_INFO) << "New version available: " << update_version.toString();
                common::UpdateDialog(update_info, this).exec();
            }
        }
    }

    QTimer::singleShot(0, this, [this]()
    {
        LOG(LS_INFO) << "Destroy update checker";
        update_checker_.reset();
    });
}

//--------------------------------------------------------------------------------------------------
void ClientWindow::onLanguageChanged(QAction* action)
{
    QString new_locale = static_cast<common::LanguageAction*>(action)->locale();
    client::Application* application = client::Application::instance();

    LOG(LS_INFO) << "[ACTION] Language changed: " << new_locale.toStdString();

    ClientSettings settings;
    settings.setLocale(new_locale);
    application->setLocale(new_locale);

    ui.retranslateUi(this);
    reloadSessionTypes();
    reloadHistory();
    setConnecting(pending_session_ != nullptr);
    fitHeight();
}

//--------------------------------------------------------------------------------------------------
void ClientWindow::onSettings()
{
    LOG(LS_INFO) << "[ACTION] Settings button";
    const std::string old_scope = historyScope();
    ClientSettingsDialog(this).exec();
    if (old_scope != historyScope())
    {
        ui.edit_address->clear();
        ui.edit_username->clear();
        ui.edit_password->clear();
        reloadHistory(true);
    }
}

//--------------------------------------------------------------------------------------------------
void ClientWindow::onHelp()
{
    LOG(LS_INFO) << "[ACTION] Help button";
    QDesktopServices::openUrl(QUrl("https://aspia.org/help"));
}

//--------------------------------------------------------------------------------------------------
void ClientWindow::onAbout()
{
    LOG(LS_INFO) << "[ACTION] About button";
    common::AboutDialog(tr("Aspia Client"), this).exec();
}

//--------------------------------------------------------------------------------------------------
void ClientWindow::sessionTypeChanged(int item_index)
{
    proto::SessionType session_type = static_cast<proto::SessionType>(
        ui.combo_session_type->itemData(item_index).toInt());

    LOG(LS_INFO) << "[ACTION] Session type changed: " << session_type;

    switch (session_type)
    {
        case proto::SESSION_TYPE_DESKTOP_MANAGE:
        case proto::SESSION_TYPE_DESKTOP_VIEW:
            ui.button_session_config->setEnabled(true);
            break;

        default:
            ui.button_session_config->setEnabled(false);
            break;
    }

    ClientSettings settings;
    settings.setSessionType(session_type);
}

//--------------------------------------------------------------------------------------------------
void ClientWindow::sessionConfigButtonPressed()
{
    LOG(LS_INFO) << "[ACTION] Session config button";

    proto::SessionType session_type = static_cast<proto::SessionType>(
        ui.combo_session_type->currentData().toInt());
    ClientSettings settings;

    switch (session_type)
    {
        case proto::SESSION_TYPE_DESKTOP_MANAGE:
        {
            DesktopConfigDialog dialog(session_type,
                                       settings.desktopManageConfig(),
                                       common::kSupportedVideoEncodings,
                                       this);

            if (dialog.exec() == DesktopConfigDialog::Accepted)
                settings.setDesktopManageConfig(dialog.config());
        }
        break;

        case proto::SESSION_TYPE_DESKTOP_VIEW:
        {
            DesktopConfigDialog dialog(session_type,
                                       settings.desktopViewConfig(),
                                       common::kSupportedVideoEncodings,
                                       this);

            if (dialog.exec() == DesktopConfigDialog::Accepted)
                settings.setDesktopViewConfig(dialog.config());
        }
        break;

        default:
            break;
    }
}

//--------------------------------------------------------------------------------------------------
void ClientWindow::connectToHost()
{
    if (pending_session_)
    {
        pending_session_->close();
        pending_session_.clear();
        setConnecting(false);
        ui.label_status->setText(tr("Connection cancelled."));
        ui.label_status->show();
        fitHeight();
        return;
    }
    const auto show_error = [this](const QString& text, QWidget* field) {
        ui.label_status->setText(text);
        ui.label_status->show();
        field->setFocus();
        fitHeight();
    };
    RouterConfig router_config = RouterConfigStorage().routerConfig();
    Config config;
    QString current_address = ui.edit_address->text().trimmed();
    if (current_address.isEmpty())
    {
        show_error(tr("Enter a Host ID or computer address."), ui.edit_address);
        return;
    }
    const bool host_id_entered = std::all_of(current_address.begin(), current_address.end(),
        [](QChar c) { return c >= QLatin1Char('0') && c <= QLatin1Char('9'); });
    if (host_id_entered)
    {
        bool valid_id = false;
        const auto id = current_address.toULongLong(&valid_id);
        if (!valid_id || id == 0)
        {
            show_error(tr("Enter a valid Host ID."), ui.edit_address);
            return;
        }
        current_address = QString::number(id);
        if (!router_config.isValid())
        {
            show_error(tr("Configure the Router in the Settings menu before connecting by ID."), ui.edit_address);
            return;
        }
        config.address_or_id = current_address.toStdU16String();
        config.router_config = std::move(router_config);
    }
    else
    {
        const base::Address address = base::Address::fromString(
            current_address.toStdU16String(), DEFAULT_HOST_TCP_PORT);
        if (!address.isValid())
        {
            show_error(tr("An invalid computer address was entered."), ui.edit_address);
            return;
        }
        config.address_or_id = address.host();
        config.port = address.port();
    }
    const bool one_time = host_id_entered && ui.checkbox_one_time_password->isChecked();
    const QString username = one_time ? QString() : ui.edit_username->text().trimmed();
    if (!one_time && username.isEmpty())
    {
        show_error(tr("Username cannot be empty."), ui.edit_username);
        return;
    }
    if (ui.edit_password->text().isEmpty())
    {
        show_error(tr("Password cannot be empty."), ui.edit_password);
        return;
    }
    // A one-time Host username is already resolved, so SessionWindow needs no extra dialog.
    config.username = one_time ? u"#" + config.address_or_id : username.toStdU16String();
    config.password = ui.edit_password->text().toStdU16String();
    ui.edit_password->clear();
    ui.edit_password->setEchoMode(QLineEdit::Password);
    ClientSettings settings;
    config.session_type = static_cast<proto::SessionType>(ui.combo_session_type->currentData().toInt());
    config.display_name = settings.displayName().toStdU16String();
    const RecentConnection entry{host_id_entered ? historyScope() : "direct:v1",
        current_address.toStdString(), username.toStdString(), one_time};
    const bool remember = ui.checkbox_remember->isChecked();
    const unsigned generation = history_generation_;

    SessionWindow* session_window = nullptr;

    switch (config.session_type)
    {
        case proto::SESSION_TYPE_DESKTOP_MANAGE:
            session_window = new QtDesktopWindow(config.session_type, settings.desktopManageConfig());
            break;

        case proto::SESSION_TYPE_DESKTOP_VIEW:
            session_window = new QtDesktopWindow(config.session_type, settings.desktopViewConfig());
            break;

        case proto::SESSION_TYPE_FILE_TRANSFER:
            session_window = new client::QtFileManagerWindow();
            break;

        case proto::SESSION_TYPE_SYSTEM_INFO:
            session_window = new client::QtSystemInfoWindow();
            break;

        case proto::SESSION_TYPE_TEXT_CHAT:
            session_window = new client::QtTextChatWindow();
            break;

        default:
            NOTREACHED();
            break;
    }

    if (!session_window)
    {
        LOG(LS_ERROR) << "Session window not created";
        return;
    }

    session_window->setAttribute(Qt::WA_DeleteOnClose);
    session_window->setInlineConnectionStatus(true);
    pending_session_ = session_window;
    setConnecting(true);
    connect(session_window, &SessionWindow::connectionMessage, this,
        [this, session_window](const QString& message) {
            if (pending_session_ != session_window)
                return;
            ui.label_status->setText(message);
            ui.label_status->show();
            fitHeight();
        });
    connect(session_window, &SessionWindow::connectionEstablished, this,
        [this, session_window, entry, remember, generation]() {
            bool saved = true;
            if (remember && generation == history_generation_ && ClientSettings().rememberConnections())
            {
                ClientSettings settings;
                auto entries = settings.recentConnections();
                saved = rememberRecentConnection(&entries, entry);
                settings.setRecentConnections(entries);
                reloadHistory();
            }
            if (pending_session_ == session_window)
            {
                pending_session_.clear();
                setConnecting(false);
                ui.label_status->setText(saved ? tr("Connected.") :
                    tr("Connected. The list is full (50 entries); remove an unused entry to save another."));
                fitHeight();
            }
        });
    connect(session_window, &SessionWindow::connectionStopped, this, [this, session_window]() {
        if (pending_session_ == session_window)
        {
            pending_session_.clear();
            setConnecting(false);
            ui.edit_password->setFocus();
        }
    });
    if (!session_window->connectToHost(config))
    {
        session_window->close();
        pending_session_.clear();
        setConnecting(false);
    }
}

//--------------------------------------------------------------------------------------------------
void ClientWindow::onCheckUpdates()
{
    LOG(LS_INFO) << "[ACTION] Check updates";
#if defined(OS_WIN)
    ClientSettings settings;
    common::UpdateDialog(settings.updateServer().toStdU16String(),
                         u"client", this).exec();
#endif
}

std::string ClientWindow::historyScope() const
{
    const RouterConfig router = RouterConfigStorage().routerConfig();
    return recentRouterScope(QString::fromStdU16String(router.address).trimmed().toLower().toStdString(),
        router.port, QString::fromStdU16String(router.username).toStdString());
}

void ClientWindow::reloadHistory(bool select_first)
{
    std::optional<RecentConnection> selected;
    const int previous = ui.list_connections->currentRow();
    if (previous >= 0 && previous < static_cast<int>(visible_history_.size()))
        selected = visible_history_[previous];
    const QSignalBlocker block(ui.list_connections);
    ui.list_connections->clear();
    visible_history_.clear();
    const std::string scope = historyScope();
    for (const auto& entry : ClientSettings().recentConnections())
    {
        if (entry.scope != scope && entry.scope != "direct:v1")
            continue;
        const QString login = entry.one_time_password ? tr("One-time password") :
            (entry.username.empty() ? tr("Enter username") : QString::fromStdString(entry.username));
        const QString address = QString::fromStdString(entry.address);
        ui.list_connections->addItem(!entry.one_time_password && entry.username.empty() ?
            tr("%1 (username not saved)").arg(address) :
            QStringLiteral("%1 \u2014 %2").arg(address, login));
        auto* item = ui.list_connections->item(ui.list_connections->count() - 1);
        item->setToolTip(item->text());
        visible_history_.push_back(entry);
        if (selected && *selected == entry)
            ui.list_connections->setCurrentRow(static_cast<int>(visible_history_.size()) - 1);
    }
    if (select_first && !visible_history_.empty())
    {
        ui.list_connections->setCurrentRow(0);
        selectRecentConnection(0);
    }
    ui.button_remove_recent->setEnabled(!pending_session_ && ui.list_connections->currentRow() >= 0);
    fitHeight();
}

void ClientWindow::selectRecentConnection(int index)
{
    ui.button_remove_recent->setEnabled(!pending_session_ && index >= 0);
    if (pending_session_ || index < 0 || index >= static_cast<int>(visible_history_.size()))
        return;
    const RecentConnection& entry = visible_history_[index];
    ui.edit_address->setText(QString::fromStdString(entry.address));
    ui.checkbox_one_time_password->setChecked(entry.one_time_password);
    ui.edit_username->setText(QString::fromStdString(entry.username));
    updateCredentialMode();
    (ui.edit_username->isEnabled() && entry.username.empty()
        ? ui.edit_username : ui.edit_password)->setFocus();
    ui.label_status->hide();
    fitHeight();
}

void ClientWindow::updateCredentialMode()
{
    const QString address = ui.edit_address->text().trimmed();
    const bool by_id = !address.isEmpty() && std::all_of(address.begin(), address.end(),
        [](QChar c) { return c >= QLatin1Char('0') && c <= QLatin1Char('9'); });
    const QSignalBlocker block(ui.checkbox_one_time_password);
    if (!by_id)
        ui.checkbox_one_time_password->setChecked(false);
    ui.checkbox_one_time_password->setEnabled(!pending_session_ && by_id);
    ui.edit_username->setEnabled(!pending_session_ && !ui.checkbox_one_time_password->isChecked());
    ui.edit_password->clear();
    ui.edit_password->setEchoMode(QLineEdit::Password);
}

void ClientWindow::fitHeight()
{
    QTimer::singleShot(0, this, [this]() {
        const int row_height = std::max(ui.list_connections->sizeHintForRow(0),
            ui.list_connections->fontMetrics().height() + 8);
        ui.list_connections->setFixedHeight(row_height * std::clamp(ui.list_connections->count(), 2, 6) +
            2 * ui.list_connections->frameWidth());
        setMinimumHeight(0);
        setMaximumHeight(QWIDGETSIZE_MAX);
        layout()->activate();
        QScreen* display = QGuiApplication::screenAt(frameGeometry().center());
        if (!display)
            display = QGuiApplication::primaryScreen();
        if (display)
        {
            const int maximum = display->availableGeometry().height() - 48;
            const int excess = sizeHint().height() - maximum;
            if (excess > 0)
                ui.list_connections->setFixedHeight(std::max(row_height + 2 *
                    ui.list_connections->frameWidth(), ui.list_connections->height() - excess));
        }
        layout()->activate();
        setFixedHeight(sizeHint().height());
    });
}

void ClientWindow::setConnecting(bool connecting)
{
    ui.edit_address->setEnabled(!connecting);
    ui.edit_username->setEnabled(!connecting && !ui.checkbox_one_time_password->isChecked());
    ui.edit_password->setEnabled(!connecting);
    ui.button_show_password->setEnabled(!connecting);
    ui.list_connections->setEnabled(!connecting);
    ui.button_remove_recent->setEnabled(!connecting && ui.list_connections->currentRow() >= 0);
    ui.checkbox_remember->setEnabled(!connecting);
    const QString address = ui.edit_address->text().trimmed();
    ui.checkbox_one_time_password->setEnabled(!connecting && !address.isEmpty() &&
        std::all_of(address.begin(), address.end(),
            [](QChar c) { return c >= QLatin1Char('0') && c <= QLatin1Char('9'); }));
    ui.combo_session_type->setEnabled(!connecting);
    ui.button_session_config->setEnabled(!connecting &&
        (ui.combo_session_type->currentData().toInt() == proto::SESSION_TYPE_DESKTOP_MANAGE ||
         ui.combo_session_type->currentData().toInt() == proto::SESSION_TYPE_DESKTOP_VIEW));
    ui.action_settings->setEnabled(!connecting);
    ui.button_connect->setText(connecting ? tr("Cancel") : tr("Connect"));
}

//--------------------------------------------------------------------------------------------------
void ClientWindow::createLanguageMenu(const QString& current_locale)
{
    QActionGroup* language_group = new QActionGroup(this);
    Application::LocaleList locale_list = qt_base::Application::instance()->localeList();

    for (const auto& locale : std::as_const(locale_list))
    {
        common::LanguageAction* action_language =
            new common::LanguageAction(locale.first, locale.second, this);

        action_language->setActionGroup(language_group);
        action_language->setCheckable(true);

        if (current_locale == locale.first)
            action_language->setChecked(true);

        ui.menu_language->addAction(action_language);
    }
}

//--------------------------------------------------------------------------------------------------
void ClientWindow::reloadSessionTypes()
{
    ClientSettings settings;
    proto::SessionType current_session_type = settings.sessionType();
    QComboBox* combobox = ui.combo_session_type;

    auto add_session = [=](const QString& icon, proto::SessionType session_type)
    {
        combobox->addItem(QIcon(icon),
                          common::sessionTypeToLocalizedString(session_type),
                          QVariant(session_type));
    };

    combobox->clear();

    add_session(":/img/monitor-keyboard.png", proto::SESSION_TYPE_DESKTOP_MANAGE);
    add_session(":/img/monitor.png", proto::SESSION_TYPE_DESKTOP_VIEW);
    add_session(":/img/folder-stand.png", proto::SESSION_TYPE_FILE_TRANSFER);
    add_session(":/img/computer_info.png", proto::SESSION_TYPE_SYSTEM_INFO);
    add_session(":/img/text-chat.png", proto::SESSION_TYPE_TEXT_CHAT);

    int item_index = combobox->findData(QVariant(current_session_type));
    if (item_index != -1)
    {
        combobox->setCurrentIndex(item_index);
        sessionTypeChanged(item_index);
    }
}

} // namespace client
