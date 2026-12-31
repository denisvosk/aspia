// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#include "console/host_preferences_dialog.h"
#include "console/diagnostic_request.h"
#include "common/host_preferences.h"
#include "base/crypto/password_hash.h"
#include "base/crypto/random.h"
#include "base/crypto/secure_memory.h"
#include "base/net/address.h"
#include "base/peer/user.h"
#include "build/build_config.h"
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QGuiApplication>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollArea>
#include <QScreen>
#include <QSpinBox>
#include <QTabWidget>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>
#include <map>
#include <QTimer>

namespace console {
namespace {
using namespace common::host_preferences;
QString msg(const char* text) {
    return QCoreApplication::translate("console::HostPreferencesDialog", text);
}

QLineEdit* passwordEdit(QWidget* parent) {
    auto* e = new QLineEdit(parent);
    e->setEchoMode(QLineEdit::Password);
    e->setMaxLength(1024);
    e->setInputMethodHints(Qt::ImhHiddenText | Qt::ImhSensitiveData | Qt::ImhNoPredictiveText);
    return e;
}
bool makeProtection(const QString& text, Protection* out) {
    auto password = text.toStdString();
    const auto salt = base::Random::byteArray(kSaltSize);
    if (salt.size() != kSaltSize || password.empty()) { base::memZero(&password); return false; }
    auto hash = base::PasswordHash::hash(base::PasswordHash::SCRYPT, password, salt);
    base::memZero(&password);
    out->set_salt(base::toStdString(salt));
    out->set_password_hash(base::toStdString(hash));
    base::memZero(&hash);
    return out->password_hash().size() == base::PasswordHash::kBytesSize;
}
QStringList permissions() {
    return {msg("Desktop control"),msg("Desktop view"),msg("File transfer"),
            msg("System information"),msg("Text chat")};
}
bool editAccount(QWidget* parent, Admin* state, int row, std::map<std::string,Change>* changes) {
    const bool add = row < 0;
    Account account;
    if (add) { account.set_enabled(true); account.set_sessions(31); }
    else account = state->accounts(row);
    QDialog d(parent);
    d.setWindowTitle(add ? msg("Add Host user") : msg("Edit Host user"));
    d.setMinimumWidth(420);
    auto* form = new QFormLayout(&d);
    auto* name = new QLineEdit(QString::fromStdString(account.name()),&d);
    name->setMaxLength(int(base::User::kMaxUserNameLength));
    auto* pass = passwordEdit(&d);
    auto* repeat = passwordEdit(&d);
    if (!add) pass->setPlaceholderText(msg("Leave blank to keep the current password"));
    form->addRow(msg("User name"),name);
    form->addRow(msg("New password"),pass);
    form->addRow(msg("Repeat password"),repeat);
    auto* enabled = new QCheckBox(msg("Account enabled"),&d);
    enabled->setChecked(account.enabled());
    form->addRow(enabled);
    auto* box = new QGroupBox(msg("Allowed sessions"),&d);
    auto* checks = new QVBoxLayout(box);
    QVector<QCheckBox*> rights;
    for (const auto& text : permissions()) {
        auto* check = new QCheckBox(text,box);
        check->setChecked(account.sessions() & (1u << rights.size()));
        checks->addWidget(check);
        rights.push_back(check);
    }
    form->addRow(box);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel,&d);
    buttons->button(QDialogButtonBox::Cancel)->setText(msg("Cancel"));
    form->addRow(buttons);
    QObject::connect(buttons,&QDialogButtonBox::rejected,&d,&QDialog::reject);
    QObject::connect(buttons,&QDialogButtonBox::accepted,&d,[&]{
        auto warn = [&](const QString& text){ QMessageBox::warning(&d,d.windowTitle(),text); };
        const auto login = name->text();
        if (!base::User::isValidUserName(login.toStdU16String())) {
            warn(msg("Invalid user name.")); return;
        }
        for (int i=0; i<state->accounts_size(); ++i)
            if (i != row && login.compare(QString::fromStdString(state->accounts(i).name()),Qt::CaseInsensitive)==0) {
                warn(msg("This name already exists on Host.")); return;
            }
        if (pass->text()!=repeat->text()) { warn(msg("Passwords do not match.")); return; }
        if (add || login.toStdString()!=account.name() || !pass->text().isEmpty()) {
            auto password = pass->text().toStdU16String();
            if (!base::User::isValidPassword(password)) {
                base::memZero(&password); warn(msg("A new or renamed account needs a password of 1–64 characters.")); return;
            }
            if (!base::User::isSafePassword(password) && QMessageBox::question(&d,d.windowTitle(),
                    msg("This password is weak. Use it anyway?"), QMessageBox::Yes|QMessageBox::No,
                    QMessageBox::No)!=QMessageBox::Yes) { base::memZero(&password); return; }
            auto user = base::User::create(login.toStdU16String(),password);
            base::memZero(&password);
            if (!user.isValid()) { warn(msg("Could not prepare credentials.")); return; }
            changes->erase(account.name());
            account.set_name(login.toStdString());
            auto& change = (*changes)[account.name()];
            change.set_name(account.name());
            change.set_salt(base::toStdString(user.salt));
            change.set_verifier(base::toStdString(user.verifier));
        }
        account.set_enabled(enabled->isChecked());
        unsigned mask = 0;
        for (int i=0; i<rights.size(); ++i)
            if (rights[i]->isChecked()) mask |= 1u << i;
        account.set_sessions(mask);
        *(add ? state->add_accounts() : state->mutable_accounts(row)) = account;
        d.accept();
    });
    return d.exec()==QDialog::Accepted;
}
void selectValue(QComboBox* box, uint32_t v) {
    int pos = box->findData(int(v));
    if (pos < 0) { box->addItem(QString::number(v),int(v)); pos = box->count()-1; }
    box->setCurrentIndex(pos);
}
} // namespace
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
    QCheckBox *journal_, *traffic_, *totals_, *catalog_, *cleanup_, *automatic_;
    QSpinBox *space_, *age_;
    QComboBox* frequency_;
    Values original_, desired_;
    bool writing_ = false, editable_ = false;

    QWidget *security_, *routerPage_, *usersPage_, *advanced_, *generalOptions_;
    QScrollArea* scrolling(QWidget* page) {
        auto* area = new QScrollArea(tabs_);
        area->setFrameShape(QFrame::NoFrame);
        area->setWidgetResizable(true);
        area->setWidget(page);
        return area;
    }
    QSpinBox *port_, *length_;
    QCheckBox *protect_, *oneTime_, *confirm_, *noQuit_, *routerOn_, *custom_;
    QLineEdit *password_, *repeat_, *server_, *address_, *key_;
    QComboBox *expiry_, *characters_, *delay_, *absent_, *capture_;
    QTreeWidget* users_;
    Admin accounts_;
    std::map<std::string,Change> changes_;
    std::string revision_, savedRevision_;
    bool extended_ = false, loading_ = false;
    void showAccounts(int current) {
        users_->clear();
        const auto labels = permissions();
        for (const auto& user : accounts_.accounts()) {
            QStringList granted;
            for (int i=0; i<labels.size(); ++i)
                if (user.sessions() & (1u<<i)) granted << labels[i];
            auto* item = new QTreeWidgetItem(users_,{QString::fromStdString(user.name()),
                user.enabled() ? tr("Enabled") : tr("Disabled"),granted.join(QLatin1Char('\n'))});
            item->setToolTip(2, item->text(2));
        }
        if (current >= 0 && current < users_->topLevelItemCount())
            users_->setCurrentItem(users_->topLevelItem(current));
    }
    void addAdminPages(QWidget* general, QFormLayout* form) {
        generalOptions_ = new QWidget(general);
        form->addRow(generalOptions_);
        form = new QFormLayout(generalOptions_);
        form->setContentsMargins(0,0,0,0);
        port_ = new QSpinBox(generalOptions_);
        port_->setRange(1,65535);
        form->addRow(tr("Host TCP port"),port_);
        custom_ = new QCheckBox(tr("Custom update server"),general);
        server_ = new QLineEdit(general);
        form->addRow(custom_);
        form->addRow(tr("Server URL"),server_);
        connect(custom_,&QCheckBox::toggled,this,[this](bool on) {
            if (!loading_ && !on) server_->setText(QString::fromStdU16String(DEFAULT_UPDATE_SERVER));
        });
        auto* note = new QLabel(tr("A new TCP port takes effect after the Host service restarts."),general);
        note->setWordWrap(true);
        form->addRow(note);
        security_ = new QWidget(tabs_);
        auto* securityPanel = security_;
        security_ = scrolling(securityPanel);
        tabs_->insertTab(1,security_,tr("Security"));
        auto* layout = new QVBoxLayout(securityPanel);
        layout->setSpacing(6);
        auto* protection = new QGroupBox(tr("Local access to Host settings"),securityPanel);
        auto* guard = new QFormLayout(protection);
        protect_ = new QCheckBox(tr("Require a password to open settings on this computer"),protection);
        password_ = passwordEdit(protection);
        repeat_ = passwordEdit(protection);
        guard->addRow(protect_);
        guard->addRow(tr("New password"),password_);
        guard->addRow(tr("Repeat password"),repeat_);
        connect(protect_,&QCheckBox::toggled,this,[this](bool on){
            if (!on) {password_->clear(); repeat_->clear();}
        });
        layout->addWidget(protection);
        auto* otp = new QGroupBox(tr("One-time connection password"),securityPanel);
        auto* op = new QFormLayout(otp);
        oneTime_ = new QCheckBox(tr("Enable one-time passwords"),otp);
        op->addRow(oneTime_);
        expiry_ = new QComboBox(otp);
        expiry_->addItem(tr("On reboot"),0);
        for (int m : {5,30,60,360,720,1440})
            expiry_->addItem(m<60 ? tr("Every %1 min").arg(m) : tr("Every %1 h").arg(m/60),m*60000);
        op->addRow(tr("Change password"),expiry_);
        characters_ = new QComboBox(otp);
        characters_->addItem(tr("Letters and digits"),7);
        characters_->addItem(tr("Letters"),3);
        characters_->addItem(tr("Digits"),4);
        op->addRow(tr("Characters"),characters_);
        length_ = new QSpinBox(otp); length_->setRange(6,16);
        op->addRow(tr("Length"),length_);
        layout->addWidget(otp);
        auto* admission = new QGroupBox(tr("Connection confirmation"),securityPanel);
        auto* af = new QFormLayout(admission);
        confirm_ = new QCheckBox(tr("Require confirmation"),admission);
        af->addRow(confirm_);
        delay_ = new QComboBox(admission);
        delay_->addItem(tr("Never"),0);
        for (int sec : {15,30,45,60}) delay_->addItem(tr("After %1 s").arg(sec),sec*1000);
        af->addRow(tr("Accept automatically"),delay_);
        absent_ = new QComboBox(admission);
        absent_->addItem(tr("Accept connection"),0);
        absent_->addItem(tr("Reject connection"),1);
        af->addRow(tr("When nobody is logged in"),absent_);
        layout->addWidget(admission);
        noQuit_ = new QCheckBox(tr("Prevent closing the Host application"),securityPanel);
        layout->addWidget(noQuit_);
        layout->addStretch();
        routerPage_ = new QWidget(tabs_);
        tabs_->insertTab(2,routerPage_,tr("Router"));
        auto* routerForm = new QFormLayout(routerPage_);
        routerOn_ = new QCheckBox(tr("Connect to Router"),routerPage_);
        address_ = new QLineEdit(routerPage_);
        key_ = new QLineEdit(routerPage_);
        routerForm->addRow(routerOn_);
        routerForm->addRow(tr("Address and port"),address_);
        routerForm->addRow(tr("Public key (hex)"),key_);
        auto* warning = new QLabel(tr("Changing the Router address, key or connection state may disconnect this computer."),routerPage_);
        warning->setWordWrap(true); routerForm->addRow(warning);
        usersPage_ = new QWidget(tabs_);
        tabs_->insertTab(3,usersPage_,tr("Users"));
        auto* userLayout = new QVBoxLayout(usersPage_);
        auto* hint = new QLabel(tr("Host accounts only. Router accounts are managed separately."),usersPage_);
        hint->setWordWrap(true);
        userLayout->addWidget(hint);
        users_ = new QTreeWidget(usersPage_);
        users_->setRootIsDecorated(false);
        users_->setWordWrap(true);
        users_->setHeaderLabels({tr("User name"),tr("Status"),tr("Allowed sessions")});
        users_->header()->setSectionResizeMode(0,QHeaderView::ResizeToContents);
        users_->header()->setSectionResizeMode(1,QHeaderView::ResizeToContents);
        users_->setTextElideMode(Qt::ElideNone);
        userLayout->addWidget(users_);
        auto* row = new QHBoxLayout;
        auto* add = new QPushButton(tr("Add…"),usersPage_);
        auto* edit = new QPushButton(tr("Edit…"),usersPage_);
        auto* remove = new QPushButton(tr("Delete"),usersPage_);
        for (auto* b : {add,edit,remove}) row->addWidget(b);
        row->addStretch(); userLayout->addLayout(row);
        auto modify = [this](int i) {
            if (editAccount(this,&accounts_,i,&changes_)) {
                showAccounts(i<0 ? accounts_.accounts_size()-1 : i);
                changed();
            }
        };
        connect(add,&QPushButton::clicked,this,[modify]{modify(-1);});
        connect(edit,&QPushButton::clicked,this,[this,modify]{
            int i=users_->indexOfTopLevelItem(users_->currentItem());
            if(i>=0) modify(i);
        });
        connect(users_,&QTreeWidget::itemDoubleClicked,this,[edit]{edit->click();});
        connect(remove,&QPushButton::clicked,this,[this]{
            int i=users_->indexOfTopLevelItem(users_->currentItem());
            if (i<0) return;
            const auto name = accounts_.accounts(i).name();
            if (QMessageBox::question(this,tr("Users"),tr("Delete %1 from Host when saving?").arg(QString::fromStdString(name)),
                                      QMessageBox::Yes|QMessageBox::No,QMessageBox::No)!=QMessageBox::Yes) return;
            changes_.erase(name);
            accounts_.mutable_accounts()->DeleteSubrange(i,1);
            showAccounts(qMin(i,accounts_.accounts_size()-1)); changed();
        });
        advanced_ = new QWidget(tabs_);
        tabs_->insertTab(4,advanced_,tr("Screen"));
        auto* cap = new QFormLayout(advanced_);
        capture_ = new QComboBox(advanced_);
        cap->addRow(tr("Screen capture"),capture_);
        for (auto* e : {server_,address_,key_,password_,repeat_})
            connect(e,&QLineEdit::textChanged,this,[this]{changed();});
        for (auto* c : {expiry_,characters_,delay_,absent_,capture_})
            connect(c,QOverload<int>::of(&QComboBox::currentIndexChanged),this,[this]{changed();});
        for (auto* spin : {port_,length_})
            connect(spin,QOverload<int>::of(&QSpinBox::valueChanged),this,[this]{changed();});
    }
    void loadAdmin(const Report& r) {
        revision_ = r.revision();
        changes_.clear();
        password_->clear(); repeat_->clear();
        const auto& a = r.values().admin();
        accounts_.Clear();
        *accounts_.mutable_accounts() = a.accounts();
        showAccounts(0);
        protect_->setChecked(a.protected_settings());
        password_->setPlaceholderText(a.protected_settings() ? tr("Leave blank to keep the current password") :
                                                               tr("Set a local settings password"));
        noQuit_->setChecked(a.disable_shutdown());
        port_->setValue(int(a.tcp_port()));
        server_->setText(QString::fromStdString(a.update_server()));
        custom_->setChecked(server_->text()!=QString::fromStdU16String(DEFAULT_UPDATE_SERVER));
        oneTime_->setChecked(a.one_time());
        if (!extended_) return;
        selectValue(expiry_,a.expire_ms());
        selectValue(characters_,a.characters());
        length_->setValue(int(a.length()));
        confirm_->setChecked(a.confirm_connection());
        selectValue(delay_,a.confirm_ms());
        selectValue(absent_,a.reject_without_user()?1:0);
        routerOn_->setChecked(a.router_enabled());
        address_->setText(QString::fromStdString(a.router()));
        key_->setText(QString::fromLatin1(QByteArray::fromStdString(a.router_public_key()).toHex()));
        capture_->clear();
        capture_->addItem(tr("Automatic"),0);
        capture_->addItem(QStringLiteral("DXGI"),3);
        capture_->addItem(QStringLiteral("GDI"),2);
        if (r.supports_mirror()) capture_->addItem(QStringLiteral("MIRROR"),6);
        selectValue(capture_,a.capturer());
    }
    void readAdmin(Admin* a) const {
        *a = original_.admin();
        if (a->remote_journal()) a->set_remote_journal(journal_->isChecked() ? 2 : 1);
        *a->mutable_accounts() = accounts_.accounts();
        a->set_protected_settings(protect_->isChecked());
        a->set_catalog(catalog_->isChecked());
        a->set_disable_shutdown(noQuit_->isChecked());
        a->set_tcp_port(port_->value());
        a->set_update_server(server_->text().trimmed().toStdString());
        a->set_one_time(oneTime_->isChecked());
        a->set_expire_ms(expiry_->currentData().toUInt());
        a->set_characters(characters_->currentData().toUInt());
        a->set_length(length_->value());
        a->set_confirm_connection(confirm_->isChecked());
        a->set_confirm_ms(delay_->currentData().toUInt());
        a->set_reject_without_user(absent_->currentData().toBool());
        a->set_router_enabled(routerOn_->isChecked());
        if (a->router_enabled()) {
            a->set_router(address_->text().trimmed().toStdString());
            a->set_router_public_key(QByteArray::fromHex(key_->text().trimmed().toLatin1()).toStdString());
        }
        a->set_capturer(capture_->currentData().toUInt());
    }
    bool dirty() const {
        return !changes_.empty() || !password_->text().isEmpty() || !repeat_->text().isEmpty() ||
               !common::host_preferences::equal(original_, values());
    }
    bool prepare(Request* q) {
        using namespace common::host_preferences;
        const auto& old = original_.admin();
        auto* next = desired_.mutable_admin();
        if (next->protected_settings() && (!old.protected_settings() || !password_->text().isEmpty() ||
                                         !repeat_->text().isEmpty())) {
            if (password_->text().isEmpty() || password_->text()!=repeat_->text()) {
                tabs_->setCurrentWidget(security_); password_->setFocus();
                status_->setText(tr("Enter the same non-empty password twice.")); return false;
            }
            if (!makeProtection(password_->text(),q->mutable_protection())) {
                status_->setText(tr("Could not prepare credentials.")); return false;
            }
        }
        if (next->router_enabled()) {
            auto address = base::Address::fromString(address_->text().trimmed().toStdU16String(),DEFAULT_ROUTER_TCP_PORT);
            if (!address.isValid() || !QRegularExpression(QStringLiteral("^[a-fA-F0-9]{64}$")).match(key_->text().trimmed()).hasMatch()) {
                tabs_->setCurrentWidget(routerPage_);
                status_->setText(tr("Check the Router address and 64 hexadecimal key characters.")); return false;
            }
            next->set_router(QString::fromStdU16String(address.toString()).toStdString());
        }
        if (next->update_server()!=old.update_server()) {
            const QUrl url(server_->text().trimmed(),QUrl::StrictMode);
            if (!url.isValid() || url.host().isEmpty() || url.scheme()!=QStringLiteral("https") ||
                !url.userInfo().isEmpty() || url.hasQuery() || url.hasFragment()) {
                tabs_->setCurrentIndex(0);
                status_->setText(tr("Use an HTTPS update address without credentials or URL parameters.")); return false;
            }
        }
        QStringList risks;
        if (next->router_enabled()!=old.router_enabled() || next->router()!=old.router() ||
            next->router_public_key()!=old.router_public_key())
            risks << tr("Router changes can interrupt access to this computer.");
        if (next->tcp_port()!=old.tcp_port()) risks << tr("The new TCP port requires a service restart.");
        if (next->update_server()!=old.update_server()) risks << tr("The source of future Host updates will change.");
        if (old.protected_settings() && !next->protected_settings()) risks << tr("Local password protection will be removed.");
        if (old.protected_settings() && q->has_protection()) risks << tr("The current local settings password will be replaced.");
        if (old.accounts_size()!=next->accounts_size() || !changes_.empty() ||
            !std::equal(old.accounts().begin(),old.accounts().end(),next->accounts().begin(),
                    [](const auto& a,const auto& b){return a.SerializeAsString()==b.SerializeAsString();}))
            risks << tr("Check your own account. Changed credentials or permissions can prevent reconnection.");
        if (!risks.isEmpty() && QMessageBox::question(this,windowTitle(),
                risks.join(QLatin1Char('\n')) + QStringLiteral("\n\n") + tr("Apply these changes?"),
                QMessageBox::Yes|QMessageBox::No,QMessageBox::No)!=QMessageBox::Yes) return false;
        q->set_settings_version(kVersion);
        q->set_revision(revision_);
        for (const auto& pair : changes_) *q->add_changes() = pair.second;
        return true;
    }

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
        if (extended_) readAdmin(v.mutable_admin());
        return v;
    }
    void changed() {
        if (loading_) return;
        totals_->setEnabled(traffic_->isChecked());
        catalog_->setEnabled(extended_);
        server_->setEnabled(extended_ && custom_->isChecked());
        password_->setEnabled(protect_->isChecked());
        repeat_->setEnabled(protect_->isChecked());
        for (auto* c : {characters_,expiry_}) c->setEnabled(oneTime_->isChecked());
        length_->setEnabled(oneTime_->isChecked());
        delay_->setEnabled(confirm_->isChecked());
        absent_->setEnabled(confirm_->isChecked());
        address_->setEnabled(routerOn_->isChecked());
        key_->setEnabled(routerOn_->isChecked());
        frequency_->setEnabled(automatic_->isChecked());
        save_->setEnabled(editable_ && dirty());
        if (editable_) status_->clear();
    }
    void load(const Report& report) {
        loading_ = true;
        original_ = report.values();
        extended_ = common::host_preferences::full(report);
        loadAdmin(report);
        for (auto* page : {security_,routerPage_,usersPage_,advanced_})
            tabs_->setTabVisible(tabs_->indexOf(page),extended_);
        generalOptions_->setVisible(extended_);
        catalog_->setToolTip(extended_ ? tr("You can grant this permission now. Recording requires traffic measurement.") :
                                         tr("Update Host to manage this permission."));
        for (int i=0; i<7; ++i) modules_[i]->setChecked((original_.diagnostic_modules() & (1u<<i)) != 0);
        modules_[6]->setVisible(report.supports_disk_review());
        space_->setValue(int(original_.disk_percent()));
        age_->setValue(int(original_.shadow_days()));
        traffic_->setChecked(original_.traffic());
        totals_->setChecked(original_.remote_totals());
        catalog_->setChecked(report.catalog_allowed());
        journal_->setEnabled(extended_ && original_.admin().remote_journal() != 0);
        journal_->setChecked(extended_ && original_.admin().remote_journal() == 2);
        cleanup_->setChecked(original_.weekly_cleanup());
        automatic_->setChecked(original_.auto_update());
        frequency_->setCurrentIndex(frequency_->findData(int(original_.update_days())));
        editable_ = extended_ || !report.password_protected();
        loading_ = false;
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
        if (phase == Phase::Load) {
            loading_ = true;
            password_->clear(); repeat_->clear();
            changes_.clear();
            loading_ = false;
        }
        if (phase == Phase::Write) {
            q.set_action(extended_ ? Request::APPLY_ADMIN : Request::APPLY);
            if (extended_ && !prepare(&q)) return;
            *q.mutable_expected() = original_;
            *q.mutable_desired() = desired_;
            if (!common::host_preferences::valid(q)) { status_->setText(tr("Invalid settings. Reload settings.")); return; }
            loading_ = true;
            password_->clear(); repeat_->clear();
            changes_.clear();
            loading_ = false;
        } else {
            q.set_action(Request::READ);
            q.set_settings_version(common::host_preferences::kVersion);
        }
        writing_ = phase != Phase::Load;
        editable_ = false;
        tabs_->setEnabled(false);
        save_->setEnabled(false);
        reload_->setEnabled(false);
        buttons_->button(QDialogButtonBox::Close)->setEnabled(!writing_);
        if (phase == Phase::Write) {
            status_->setText(tr("Saving settings on Host…"));
        } else {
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
            if ((r.settings_version() || r.values().has_admin() || (phase!=Phase::Load && extended_)) &&
                !common::host_preferences::full(r)) { fail(tr("Result not confirmed. Reload settings.")); return; }
            if (phase == Phase::Write) {
                savedRevision_ = r.revision();
                if (extended_ && !common::host_preferences::equal(r.values(),desired_)) {
                    fail(tr("Result not confirmed. Reload settings.")); return;
                }
                run(Phase::Verify); return;
            }
            const bool mismatch = phase == Phase::Verify && (!common::host_preferences::equal(r.values(), desired_) || r.revision()!=savedRevision_);
            load(r);
            writing_ = false;
            reload_->setEnabled(true);
            buttons_->button(QDialogButtonBox::Close)->setEnabled(true);
            if (mismatch) status_->setText(tr("Settings differ. Showing actual values from Host."));
            else if (!editable_) status_->setText(tr("Password-protected settings. Read only."));
            else if (!extended_ && phase==Phase::Load) status_->setText(tr("This Host supports basic settings only. Update Host for full access."));
            else if (phase==Phase::Load && r.password_protected()) status_->setText(tr("Local settings are password protected. Administrator access confirmed."));
            else status_->setText(phase == Phase::Verify ? tr("Saved and verified on Host.") : tr("Settings read from Host."));
        }, this);
        task->begin();
    }
    bool discard() {
        return !editable_ || !dirty() || QMessageBox::question(this,windowTitle(),tr("Discard unsaved changes?"),
            QMessageBox::Yes|QMessageBox::No,QMessageBox::No)==QMessageBox::Yes;
    }
    void reject() override { if (!writing_ && discard()) QDialog::reject(); }
public:
    HostPreferencesDialog(const InventoryTarget& target, QWidget* parent) : QDialog(parent), target_(target) {
        setAttribute(Qt::WA_DeleteOnClose);
        setWindowTitle(tr("Host settings") + QStringLiteral(" — ") + target.name +
                       QStringLiteral("  [") + target.address + QStringLiteral("]"));
        setMinimumWidth(580);
        save_->setText(tr("Save"));
        buttons_->button(QDialogButtonBox::Close)->setText(tr("Close"));
        auto* layout = new QVBoxLayout(this);
        layout->addWidget(tabs_);
        const auto available = QGuiApplication::primaryScreen()->availableGeometry().size();
        resize(qMin(840,available.width()-40),qMin(765,available.height()-68));
        status_->setWordWrap(true);
        status_->setTextFormat(Qt::PlainText);
        layout->addWidget(status_);
        layout->addWidget(buttons_);
        auto* general = new QWidget(tabs_);
        auto* diagnostics = new QWidget(tabs_);
        tabs_->addTab(general, tr("General"));
        auto* diagnosticPage = scrolling(diagnostics);
        tabs_->addTab(diagnosticPage, tr("Diagnostics"));
        tabs_->setCurrentWidget(diagnosticPage);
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

        journal_ = new QCheckBox(tr("Remote connection journal"),diagnostics);
        journal_->setToolTip(tr("Records application signals and active RDP sessions without recording input or window titles."));
        cleanup_ = new QCheckBox(tr("Weekly cleanup: ETLLogs and Windows Temp"),diagnostics);
        for (auto* check : {traffic_,totals_,catalog_,journal_,cleanup_}) checks->addWidget(check);
        checks->addWidget(new QLabel(tr("Unused files older than 7 days."), diagnostics));
        checks->addStretch();
        addAdminPages(general,updates);
        for (auto* check : findChildren<QCheckBox*>())
            connect(check,&QCheckBox::toggled,this,[this]{changed();});
        for (auto* spin : {space_,age_})
            connect(spin,QOverload<int>::of(&QSpinBox::valueChanged),this,[this]{changed();});
        connect(frequency_,QOverload<int>::of(&QComboBox::currentIndexChanged),this,[this]{changed();});
        connect(buttons_,&QDialogButtonBox::rejected,this,&HostPreferencesDialog::reject);
        connect(reload_,&QPushButton::clicked,this,[this]{if (discard()) run(Phase::Load);});
        connect(save_,&QPushButton::clicked,this,[this]{
            desired_ = values();
            if (editable_ && dirty()) run(Phase::Write);
        });
        run(Phase::Load);
    }
};

void openHostPreferences(const InventoryTarget& target, QWidget* parent) {
    (new HostPreferencesDialog(target,parent))->open();
}

namespace {
class ProtectHostsDialog final : public QDialog {
    QVector<InventoryTarget> targets_;
    QTreeWidget* results_ = new QTreeWidget(this);
    QLineEdit* password_ = passwordEdit(this);
    QLineEdit* repeat_ = passwordEdit(this);
    QPushButton* start_ = new QPushButton(msg("Set password on all listed computers"),this);
    QPushButton* cancel_ = new QPushButton(msg("Close"),this);
    QLabel* summary_ = new QLabel(this);
    QString secret_;
    int index_ = 0, installed_ = 0, replaced_ = 0;
    bool running_ = false, stopping_ = false;

    void clearSecret() {
        if (!secret_.isEmpty()) base::memZero(secret_.data(),size_t(secret_.size())*sizeof(QChar));
        secret_.clear();
    }
    void status(const QString& text) {
        auto* item = results_->topLevelItem(index_);
        item->setText(2,text);
        item->setToolTip(2,text);
        results_->scrollToItem(item);
    }
    void complete(const QString& text) {
        status(text);
        ++index_;
        QTimer::singleShot(0,this,[this]{next();});
    }
    void next() {
        if (stopping_ || index_ >= targets_.size()) {
            running_ = false;
            clearSecret();
            cancel_->setText(msg("Close"));
            cancel_->setEnabled(true);
            summary_->setText(msg("New: %1. Replaced: %2. Not confirmed: %3. Not processed: %4.")
                .arg(installed_).arg(replaced_).arg(index_-installed_-replaced_).arg(targets_.size()-index_));
            return;
        }
        status(msg("Reading settings from Host…"));
        Request q;
        q.set_action(Request::READ);
        q.set_settings_version(kVersion);
        auto* read = new DiagnosticRequest(targets_.at(index_).config,q,[this](const Report& r,const QString& error){
            if (!error.isEmpty()) { complete(error); return; }
            if (r.status()==Report::ACCESS_DENIED) { complete(msg("Access denied")); return; }
            if (r.status()!=Report::SUCCESS || !r.has_values()) { complete(msg("Could not read settings.")); return; }
            if (!full(r)) { complete(msg("Update Host for this operation.")); return; }
            if (stopping_) { complete(msg("Not changed")); return; }
            Request set = settingsPasswordUpdate(r);
            if (!makeProtection(secret_,set.mutable_protection()) || !valid(set)) {
                complete(msg("Could not prepare credentials.")); return;
            }
            status(msg("Saving settings on Host…"));
            auto* apply = new DiagnosticRequest(targets_.at(index_).config,set,
                [this, wasProtected=r.password_protected(), before=r.revision(), expected=set.desired()](const Report& result,const QString& failure){
                if (!failure.isEmpty()) { complete(msg("Result not confirmed. Reload settings. %1").arg(failure)); return; }
                if (result.status()==Report::CONFLICT) { complete(msg("Settings changed on Host. Reload before editing.")); return; }
                if (result.status()==Report::ACCESS_DENIED) { complete(msg("Access denied")); return; }
                // Host acknowledges only after re-reading protection, salt and hash from disk.
                if (result.status()==Report::SUCCESS && full(result) && result.password_protected() &&
                    result.revision()!=before && equal(result.values(),expected)) {
                    if (wasProtected) ++replaced_;
                    else ++installed_;
                    complete(wasProtected ? msg("Password replaced and verified.") : msg("Password set and verified."));
                } else complete(msg("Result not confirmed. Reload settings."));
            },this);
            apply->begin();
        },this);
        read->begin();
    }
    void reject() override {
        if (!running_) { QDialog::reject(); return; }
        stopping_ = true;
        cancel_->setEnabled(false);
        summary_->setText(msg("Stopping after the current request…"));
    }
public:
    ProtectHostsDialog(const QVector<InventoryTarget>& marked,const QVector<InventoryTarget>& selected,QWidget* parent)
        : QDialog(parent) {
        setAttribute(Qt::WA_DeleteOnClose);
        setWindowTitle(msg("Local Host settings password"));
        resize(740,480);
        auto* layout = new QVBoxLayout(this);
        auto* scope = new QComboBox(this);
        if (!marked.isEmpty()) scope->addItem(msg("Checked computers (%1)").arg(marked.size()),0);
        if (!selected.isEmpty()) scope->addItem(msg("Selected rows (%1)").arg(selected.size()),1);
        layout->addWidget(scope);
        auto* intro = new QLabel(msg("The new local settings password will replace any existing one on every computer listed below. Connection accounts will not change."),this);
        intro->setWordWrap(true);
        layout->addWidget(intro);
        results_->setRootIsDecorated(false);
        results_->setWordWrap(true);
        results_->setHeaderLabels({msg("Computer"),msg("Address / ID"),msg("Result")});
        results_->setColumnWidth(0,200);
        results_->setColumnWidth(1,105);
        auto choose = [this,scope,marked,selected] {
            if (running_ || !start_->isEnabled()) return;
            targets_ = scope->currentData().toInt()==0 ? marked : selected;
            results_->clear();
            for (const auto& t : targets_) new QTreeWidgetItem(results_,{t.name,t.address,msg("Not processed")});
        };
        connect(scope,QOverload<int>::of(&QComboBox::currentIndexChanged),this,choose);
        choose();
        layout->addWidget(results_);
        auto* form = new QFormLayout;
        form->addRow(msg("New password"),password_);
        form->addRow(msg("Repeat password"),repeat_);
        layout->addLayout(form);
        summary_->setWordWrap(true);
        layout->addWidget(summary_);
        auto* actions = new QHBoxLayout;
        actions->addStretch();
        actions->addWidget(start_); actions->addWidget(cancel_);
        layout->addLayout(actions);
        start_->setAutoDefault(false);
        cancel_->setAutoDefault(false);
        connect(cancel_,&QPushButton::clicked,this,[this]{reject();});
        connect(start_,&QPushButton::clicked,this,[this,scope]{
            if (password_->text().isEmpty() || password_->text()!=repeat_->text()) {
                summary_->setText(msg("Enter the same non-empty password twice.")); return;
            }
            scope->setEnabled(false);
            secret_ = password_->text();
            password_->clear(); repeat_->clear();
            password_->setEnabled(false); repeat_->setEnabled(false);
            running_ = true;
            start_->setEnabled(false);
            cancel_->setText(msg("Stop"));
            summary_->clear();
            next();
        });
        password_->setFocus();
    }
    ~ProtectHostsDialog() override { clearSecret(); }
};
} // namespace

void protectMarkedHosts(const QVector<InventoryTarget>& marked, const QVector<InventoryTarget>& selected, QWidget* parent) {
    if (marked.isEmpty() && selected.isEmpty()) {
        QMessageBox::information(parent,msg("Local Host settings password"),
            msg("Check computers or select rows first."));
        return;
    }
    (new ProtectHostsDialog(marked,selected,parent))->open();
}
} // namespace console
