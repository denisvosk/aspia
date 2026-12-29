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

#include "console/address_book_tab.h"
#include <QDateTime>
#include <QStringList>

#include "base/logging.h"
#include "base/peer/host_id.h"
#include "base/crypto/data_cryptor_chacha20_poly1305.h"
#include "base/crypto/data_cryptor_fake.h"
#include "base/crypto/password_hash.h"
#include "base/crypto/secure_memory.h"
#include "base/strings/unicode.h"
#include "client/online_checker/online_checker.h"
#include "console/address_book_dialog.h"
#include "console/computer_dialog.h"
#include "console/computer_factory.h"
#include "console/computer_group_dialog.h"
#include "console/computer_item.h"
#include "console/computer_visual.h"
#include "console/open_address_book_dialog.h"
#include "console/settings.h"
#include "console/diagnostic_widget.h"
#include "console/diagnostic_report.h"
#include "console/monitoring_controller.h"
#include "console/monitoring_widget.h"
#include "console/network_resources_widget.h"
#include "console/network_diagnostics_widget.h"
#include "console/host_update_request.h"
#include "console/shadow_copies_dialog.h"
#include <QTabBar>
#include <QSettings>
#include "qt_base/application.h"
#include "qt_base/frozen_tree_column.h"

#include <QFileDialog>
#include <QMenu>
#include <QMessageBox>
#include <QTimer>
#include <QTabWidget>
#include <QPainter>
#include <QSignalBlocker>
#include <QHBoxLayout>
#include <QSpinBox>
#include <QPushButton>
#include <QLabel>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QScrollBar>

namespace console {

namespace {

constexpr quint8 kLiveColumnLayoutVersion = 1;

// Updating a sorted column can move its row immediately. Keep every batch in a
// fixed order, then restore the operator's chosen sort once all rows are ready.
class ScopedComputerSortPause final
{
public:
    explicit ScopedComputerSortPause(QTreeWidget* tree)
        : tree_(tree), enabled_(tree->isSortingEnabled()),
          column_(tree->header()->sortIndicatorSection()),
          order_(tree->header()->sortIndicatorOrder())
    {
        if (enabled_) tree_->setSortingEnabled(false);
    }
    ~ScopedComputerSortPause()
    {
        if (enabled_) {
            tree_->header()->setSortIndicator(column_, order_);
            tree_->setSortingEnabled(true);
        }
    }
private:
    QTreeWidget* tree_;
    bool enabled_;
    int column_;
    Qt::SortOrder order_;
};

//--------------------------------------------------------------------------------------------------
void cleanupComputer(proto::address_book::Computer* computer)
{
    if (!computer)
        return;

    base::memZero(computer->mutable_name());
    base::memZero(computer->mutable_address());
    base::memZero(computer->mutable_username());
    base::memZero(computer->mutable_password());
    base::memZero(computer->mutable_comment());
    base::memZero(computer->mutable_last_known_computer_name());
    base::memZero(computer->mutable_last_known_name_address());
}

//--------------------------------------------------------------------------------------------------
void cleanupComputerGroup(proto::address_book::ComputerGroup* computer_group)
{
    if (!computer_group)
        return;

    for (int i = 0; i < computer_group->computer_size(); ++i)
        cleanupComputer(computer_group->mutable_computer(i));

    for (int i = 0; i < computer_group->computer_group_size(); ++i)
    {
        proto::address_book::ComputerGroup* child_group =
            computer_group->mutable_computer_group(i);

        base::memZero(child_group->mutable_name());
        base::memZero(child_group->mutable_comment());

        cleanupComputerGroup(child_group);
    }
}

//--------------------------------------------------------------------------------------------------
void cleanupData(proto::address_book::Data* data)
{
    if (!data)
        return;

    cleanupComputerGroup(data->mutable_root_group());
}

//--------------------------------------------------------------------------------------------------
void cleanupFile(proto::address_book::File* file)
{
    if (!file)
        return;

    base::memZero(file->mutable_hashing_salt());
    base::memZero(file->mutable_data());
}

} // namespace

//--------------------------------------------------------------------------------------------------
AddressBookTab::AddressBookTab(const QString& file_path,
                               proto::address_book::File&& file,
                               proto::address_book::Data&& data,
                               std::string&& key,
                               QWidget* parent)
    : QWidget(parent),
      file_path_(file_path),
      key_(std::move(key)),
      file_(std::move(file)),
      data_(std::move(data))
{
    LOG(LS_INFO) << "Ctor";
    ui.setupUi(this);

    ui.tree_group->setComputerMimeType(ui.tree_computer->mimeType());

    Settings settings;
    // Restore after the final splitter children have been installed.
    ui.tree_computer->setIconSize(QSize(kComputerIconSize, kComputerIconSize));
    auto* frozen_name = new qt_base::FrozenTreeColumn(ui.tree_computer);
    frozen_name->setDragHandler([this](QTreeWidgetItem* item, Qt::DropActions actions) {
        ui.tree_computer->startDragForItem(item, actions);
    });
    ui.tree_computer->setColumnWidth(ComputerItem::COLUMN_INDEX_HEALTH, 30);
    updateHealthToolTip();
    auto* header = ui.tree_computer->header();
    if (header->visualIndex(ComputerItem::COLUMN_INDEX_HEALTH) == ComputerItem::COLUMN_INDEX_HEALTH)
        header->moveSection(header->visualIndex(ComputerItem::COLUMN_INDEX_HEALTH), 1);
    connect(ui.tree_computer, &QTreeWidget::itemChanged, this,
            [this](QTreeWidgetItem* row, int column)
    {
        if (column != ComputerItem::COLUMN_INDEX_MARKED) return;
        auto* item = dynamic_cast<ComputerItem*>(row);
        if (!item) return;
        const bool marked = item->checkState(column) == Qt::Checked;
        if (item->computer()->operator_marked() == marked) return;
        item->computer()->set_operator_marked(marked);
        setChanged(true);
    });

    group_timer_.setSingleShot(true);
    group_timer_.setInterval(500);
    connect(&group_timer_, &QTimer::timeout, this, [this]() {
        if (isVisible()) checkGroup(false);
    });

    reloadAll();

    connect(ui.tree_group, &ComputerGroupTree::itemSelectionChanged, this, [this]()
    {
        if (ui.tree_group->dragging())
            return;

        QList<QTreeWidgetItem*> items = ui.tree_group->selectedItems();
        if (!items.isEmpty())
            onGroupItemClicked(items.front(), 0);
    });

    connect(ui.tree_group, &ComputerGroupTree::itemClicked,
            this, &AddressBookTab::onGroupItemClicked);

    connect(ui.tree_group, &ComputerGroupTree::customContextMenuRequested,
            this, &AddressBookTab::onGroupContextMenu);

    connect(ui.tree_group, &ComputerGroupTree::itemCollapsed,
            this, &AddressBookTab::onGroupItemCollapsed);

    connect(ui.tree_group, &ComputerGroupTree::itemExpanded,
            this, &AddressBookTab::onGroupItemExpanded);

    connect(ui.tree_group, &ComputerGroupTree::sig_itemDropped,
            this, &AddressBookTab::onGroupItemDropped);

    connect(ui.tree_computer, &ComputerTree::itemClicked,
            this, &AddressBookTab::onComputerItemClicked);

    connect(ui.tree_computer, &ComputerTree::customContextMenuRequested,
            this, &AddressBookTab::onComputerContextMenu);

    connect(ui.tree_computer, &ComputerTree::itemDoubleClicked,
            this, &AddressBookTab::onComputerItemDoubleClicked);
    ensureDiagnostics();
    restoreState(settings.addressBookState());
    connect(ui.splitter, &QSplitter::splitterMoved, this, [this]() {
        Settings().setAddressBookState(saveState());
    });
}

//--------------------------------------------------------------------------------------------------
AddressBookTab::~AddressBookTab()
{
    LOG(LS_INFO) << "Dtor";

    cleanupData(&data_);
    cleanupFile(&file_);

    base::memZero(&key_);

    Settings settings;
    settings.setAddressBookState(saveState());
}

//--------------------------------------------------------------------------------------------------
// static
AddressBookTab* AddressBookTab::createNew(QWidget* parent)
{
    LOG(LS_INFO) << "[ACTION] Create new";

    proto::address_book::File file;
    proto::address_book::Data data;
    std::string key;

    file.set_encryption_type(proto::address_book::ENCRYPTION_TYPE_NONE);

    AddressBookDialog dialog(parent, QString(), &file, &data, &key);
    if (dialog.exec() != QDialog::Accepted)
    {
        LOG(LS_INFO) << "[ACTION] Create new rejected by user";
        return nullptr;
    }

    LOG(LS_INFO) << "[ACTION] Create new accepted by user";

    AddressBookTab* tab = new AddressBookTab(
        QString(), std::move(file), std::move(data), std::move(key), parent);

    tab->setChanged(true);
    return tab;
}

//--------------------------------------------------------------------------------------------------
// static
AddressBookTab* AddressBookTab::openFromFile(const QString& file_path, QWidget* parent)
{
    LOG(LS_INFO) << "Open address book from file: '" << file_path.toStdString() << "'";

    if (file_path.isEmpty())
    {
        LOG(LS_ERROR) << "Empty file path";
        return nullptr;
    }

    QFile file(file_path);
    if (!file.open(QIODevice::ReadOnly))
    {
        LOG(LS_ERROR) << "Unable to open file: " << file.errorString().toStdString();
        showOpenError(parent, tr("Unable to open address book file \"%1\".").arg(file_path));
        return nullptr;
    }

    QByteArray buffer = file.readAll();
    if (buffer.isEmpty())
    {
        LOG(LS_ERROR) << "Unable to read address book file";
        showOpenError(parent, tr("Unable to read address book file \"%1\".").arg(file_path));
        return nullptr;
    }

    proto::address_book::File address_book_file;

    if (!address_book_file.ParseFromArray(buffer.constData(), buffer.size()))
    {
        LOG(LS_ERROR) << "Unable to parse address book file";
        showOpenError(parent,
                      tr("The address book file \"%1\" is corrupted or has an unknown format.")
                      .arg(file_path));
        return nullptr;
    }

    proto::address_book::Data address_book_data;

    std::unique_ptr<base::DataCryptor> cryptor;
    std::string key;

    switch (address_book_file.encryption_type())
    {
        case proto::address_book::ENCRYPTION_TYPE_NONE:
            cryptor = std::make_unique<base::DataCryptorFake>();
            break;

        case proto::address_book::ENCRYPTION_TYPE_CHACHA20_POLY1305:
        {
            OpenAddressBookDialog dialog(parent, file_path, address_book_file.encryption_type());
            if (dialog.exec() != QDialog::Accepted)
                return nullptr;

            key = base::PasswordHash::hash(
                base::PasswordHash::SCRYPT,
                dialog.password().toStdString(),
                address_book_file.hashing_salt());

            cryptor = std::make_unique<base::DataCryptorChaCha20Poly1305>(key);
        }
        break;

        default:
            LOG(LS_ERROR) << "Unexpected encryption type: " << address_book_file.encryption_type();
            break;
    }

    if (!cryptor)
    {
        LOG(LS_ERROR) << "Unsupported encryption type";
        showOpenError(parent, tr("The address book file is encrypted with an unsupported encryption type."));
        return nullptr;
    }

    std::string decrypted_data;
    if (!cryptor->decrypt(address_book_file.data(), &decrypted_data))
    {
        LOG(LS_ERROR) << "Unable to decrypt address book";
        showOpenError(parent, tr("Unable to decrypt the address book with the specified password."));
        return nullptr;
    }

    if (!address_book_data.ParseFromString(decrypted_data))
    {
        LOG(LS_ERROR) << "Unable to parse address book";
        showOpenError(parent, tr("The address book file is corrupted or has an unknown format."));
        return nullptr;
    }

    base::memZero(&decrypted_data);

    return new AddressBookTab(file_path,
                              std::move(address_book_file),
                              std::move(address_book_data),
                              std::move(key),
                              parent);
}

//--------------------------------------------------------------------------------------------------
QString AddressBookTab::addressBookName() const
{
    return QString::fromStdString(data_.root_group().name());
}

//--------------------------------------------------------------------------------------------------
QString AddressBookTab::addressBookGuid() const
{
    return QString::fromStdString(data_.guid());
}

//--------------------------------------------------------------------------------------------------
ComputerItem* AddressBookTab::currentComputer() const
{
    return dynamic_cast<ComputerItem*>(ui.tree_computer->currentItem());
}

//--------------------------------------------------------------------------------------------------
std::string AddressBookTab::displayName() const
{
    return data_.display_name();
}

//--------------------------------------------------------------------------------------------------
proto::address_book::ComputerGroup* AddressBookTab::currentComputerGroup() const
{
    ComputerGroupItem* current_item =
        dynamic_cast<ComputerGroupItem*>(ui.tree_group->currentItem());
    if (!current_item)
        return nullptr;

    return current_item->computerGroup();
}

//--------------------------------------------------------------------------------------------------
proto::address_book::ComputerGroup* AddressBookTab::rootComputerGroup()
{
    return data_.mutable_root_group();
}

//--------------------------------------------------------------------------------------------------
AddressBookTab* AddressBookTab::duplicateTab() const
{
    LOG(LS_INFO) << "[ACTION] Duplicate tab";
    return new AddressBookTab(filePath(),
                              proto::address_book::File(file_),
                              proto::address_book::Data(data_),
                              std::string(key_),
                              static_cast<QWidget*>(parent()));
}

//--------------------------------------------------------------------------------------------------
bool AddressBookTab::save()
{
    LOG(LS_INFO) << "[ACTION] Save";
    return saveToFile(file_path_);
}

//--------------------------------------------------------------------------------------------------
bool AddressBookTab::saveAs()
{
    LOG(LS_INFO) << "[ACTION] Save as";
    return saveToFile(QString());
}

//--------------------------------------------------------------------------------------------------
void AddressBookTab::reloadAll()
{
    LOG(LS_INFO) << "Reload address book";

    stopOnlineChecker();
    presence_.clear();
    endpoint_identity_.clear();
    monitoring_offline_.clear();
    ui.tree_group->clear();
    ui.tree_computer->clear();

    ComputerGroupItem* group_item = new ComputerGroupItem(data_.mutable_root_group(), nullptr);

    ui.tree_group->addTopLevelItem(group_item);
    ui.tree_group->setCurrentItem(group_item);

    updateComputerList(group_item);

    group_item->setExpanded(group_item->IsExpanded());

    std::function<void(ComputerGroupItem*)> restore_child = [&](ComputerGroupItem* item)
    {
        for (int i = 0; i < item->childCount(); ++i)
        {
            ComputerGroupItem* child_item = dynamic_cast<ComputerGroupItem*>(item->child(i));
            if (child_item)
            {
                if (child_item->IsExpanded())
                    child_item->setExpanded(true);

                restore_child(child_item);
            }
        }
    };

    restore_child(group_item);

    ui.tree_group->sortItems(0, Qt::AscendingOrder);
}

//--------------------------------------------------------------------------------------------------
bool AddressBookTab::isRouterEnabled() const
{
    return data_.enable_router();
}

//--------------------------------------------------------------------------------------------------
std::optional<client::RouterConfig> AddressBookTab::routerConfig() const
{
    if (!data_.enable_router())
        return std::nullopt;

    const proto::address_book::Router& router = data_.router();
    client::RouterConfig router_config;

    router_config.address  = base::utf16FromUtf8(router.address());
    router_config.port     = static_cast<uint16_t>(router.port());
    router_config.username = base::utf16FromUtf8(router.username());
    router_config.password = base::utf16FromUtf8(router.password());

    return std::move(router_config);
}

//--------------------------------------------------------------------------------------------------
void AddressBookTab::addComputerGroup()
{
    LOG(LS_INFO) << "[ACTION] Add computer group";
    stopOnlineChecker();

    ComputerGroupItem* parent_item =
        dynamic_cast<ComputerGroupItem*>(ui.tree_group->currentItem());
    if (!parent_item)
    {
        LOG(LS_ERROR) << "Unable to get parent item";
        return;
    }

    std::unique_ptr<proto::address_book::ComputerGroup> computer_group =
        std::make_unique<proto::address_book::ComputerGroup>();
    proto::address_book::ComputerGroupConfig* group_config = computer_group->mutable_config();

    ComputerFactory::setDefaultDesktopManageConfig(
        group_config->mutable_session_config()->mutable_desktop_manage());
    ComputerFactory::setDefaultDesktopViewConfig(
        group_config->mutable_session_config()->mutable_desktop_view());

    proto::address_book::InheritConfig* inherit = group_config->mutable_inherit();
    inherit->set_credentials(true);
    inherit->set_desktop_manage(true);
    inherit->set_desktop_view(true);

    ComputerGroupDialog dialog(this,
                               ComputerGroupDialog::CreateComputerGroup,
                               parentName(parent_item),
                               computer_group.get());
    if (dialog.exec() != QDialog::Accepted)
    {
        LOG(LS_INFO) << "[ACTION] Add computer group rejected by user";
        return;
    }

    LOG(LS_INFO) << "[ACTION] Add computer group accepted by user";

    proto::address_book::ComputerGroup* computer_group_released = computer_group.release();

    ComputerGroupItem* item = parent_item->addChildComputerGroup(computer_group_released);
    ui.tree_group->setCurrentItem(item);
    ui.tree_group->sortItems(0, Qt::AscendingOrder);
    setChanged(true);
}

//--------------------------------------------------------------------------------------------------
void AddressBookTab::addComputer()
{
    LOG(LS_INFO) << "[ACTION] Add computer";
    stopOnlineChecker();

    ComputerGroupItem* parent_item =
        dynamic_cast<ComputerGroupItem*>(ui.tree_group->currentItem());
    if (!parent_item)
        return;

    ComputerDialog dialog(this,
                          ComputerDialog::Mode::CREATE,
                          parentName(parent_item));
    if (dialog.exec() != QDialog::Accepted)
    {
        LOG(LS_INFO) << "[ACTION] Add computer rejected by user";
        return;
    }

    LOG(LS_INFO) << "[ACTION] Add computer accepted by user";

    proto::address_book::Computer* computer =
        new proto::address_book::Computer(dialog.computer());

    parent_item->addChildComputer(computer);
    if (ui.tree_group->currentItem() == parent_item)
    {
        ui.tree_computer->addTopLevelItem(new ComputerItem(computer, parent_item));
    }

    setChanged(true);
}

//--------------------------------------------------------------------------------------------------
void AddressBookTab::copyComputer()
{
    LOG(LS_INFO) << "[ACTION] Copy computer";
    stopOnlineChecker();

    ComputerItem* current_item = dynamic_cast<ComputerItem*>(ui.tree_computer->currentItem());
    if (!current_item)
    {
        LOG(LS_ERROR) << "Unable to get current item";
        return;
    }

    ComputerGroupItem* parent_group_item = current_item->parentComputerGroupItem();
    if (!parent_group_item)
    {
        LOG(LS_ERROR) << "Unable to get parent group item";
        return;
    }

    ComputerDialog dialog(this,
                          ComputerDialog::Mode::COPY,
                          parentName(parent_group_item),
                          *current_item->computer());
    if (dialog.exec() != QDialog::Accepted)
    {
        LOG(LS_INFO) << "[ACTION] Copy computer rejected by user";
        return;
    }

    LOG(LS_INFO) << "[ACTION] Copy computer accepted by user";

    proto::address_book::Computer* computer =
        new proto::address_book::Computer(dialog.computer());

    parent_group_item->addChildComputer(computer);
    if (ui.tree_group->currentItem() == parent_group_item)
    {
        ui.tree_computer->addTopLevelItem(new ComputerItem(computer, parent_group_item));
    }

    setChanged(true);
}

//--------------------------------------------------------------------------------------------------
void AddressBookTab::modifyAddressBook()
{
    LOG(LS_INFO) << "[ACTION] Modify address book";
    stopOnlineChecker();

    ComputerGroupItem* root_item = rootComputerGroupItem();
    if (!root_item)
    {
        LOG(LS_ERROR) << "Invalid root item";
        return;
    }

    AddressBookDialog dialog(this, file_path_, &file_, &data_, &key_);
    if (dialog.exec() != QDialog::Accepted)
    {
        LOG(LS_INFO) << "[ACTION] Address book not modified";
        return;
    }

    LOG(LS_INFO) << "[ACTION] Address book modified";
    // Router details belong to the previous account, even for the same host IDs.
    presence_.clear();
    endpoint_identity_.clear();
    monitoring_offline_.clear();
    if (auto* group = dynamic_cast<ComputerGroupItem*>(ui.tree_group->currentItem()))
        updateComputerList(group);

    root_item->updateItem();
    setChanged(true);
}

//--------------------------------------------------------------------------------------------------
void AddressBookTab::modifyComputerGroup()
{
    LOG(LS_INFO) << "[ACTION] Modify computer group";
    stopOnlineChecker();

    ComputerGroupItem* current_item =
        dynamic_cast<ComputerGroupItem*>(ui.tree_group->currentItem());
    if (!current_item)
    {
        LOG(LS_ERROR) << "Unable to get current item for group";
        return;
    }

    ComputerGroupItem* parent_item = dynamic_cast<ComputerGroupItem*>(current_item->parent());
    if (!parent_item)
    {
        LOG(LS_ERROR) << "Unable to get parent item for group";
        return;
    }

    proto::address_book::ComputerGroup* computer_group = current_item->computerGroup();
    if (!computer_group->has_config())
    {
        proto::address_book::ComputerGroupConfig* group_config = computer_group->mutable_config();

        ComputerFactory::setDefaultDesktopManageConfig(
            group_config->mutable_session_config()->mutable_desktop_manage());
        ComputerFactory::setDefaultDesktopViewConfig(
            group_config->mutable_session_config()->mutable_desktop_view());

        proto::address_book::InheritConfig* inherit = group_config->mutable_inherit();
        inherit->set_credentials(true);
        inherit->set_desktop_manage(true);
        inherit->set_desktop_view(true);
    }

    ComputerGroupDialog dialog(this,
                               ComputerGroupDialog::ModifyComputerGroup,
                               parentName(parent_item),
                               computer_group);
    if (dialog.exec() != QDialog::Accepted)
    {
        LOG(LS_INFO) << "[ACTION] Computer group not modified";
        return;
    }

    LOG(LS_INFO) << "[ACTION] Computer group modified";

    current_item->updateItem();
    setChanged(true);
}

//--------------------------------------------------------------------------------------------------
void AddressBookTab::modifyComputer()
{
    LOG(LS_INFO) << "[ACTION] Modify computer";
    stopOnlineChecker();

    ComputerItem* current_item = dynamic_cast<ComputerItem*>(ui.tree_computer->currentItem());
    if (!current_item)
    {
        LOG(LS_ERROR) << "Unable to get current item";
        return;
    }

    ComputerDialog dialog(this,
                          ComputerDialog::Mode::MODIFY,
                          parentName(current_item->parentComputerGroupItem()),
                          *current_item->computer());
    if (dialog.exec() != QDialog::Accepted)
    {
        LOG(LS_INFO) << "[ACTION] Computer not modified";
        return;
    }

    LOG(LS_INFO) << "[ACTION] Computer modified";

    presence_.remove(presenceKey(current_item));
    current_item->computer()->CopyFrom(dialog.computer());
    current_item->updateItem();
    updateComputerList(current_item->parentComputerGroupItem());
    setChanged(true);
}

//--------------------------------------------------------------------------------------------------
void AddressBookTab::removeComputerGroup()
{
    LOG(LS_INFO) << "[ACTION] Remove computer group";
    stopOnlineChecker();

    ComputerGroupItem* current_item =
        dynamic_cast<ComputerGroupItem*>(ui.tree_group->currentItem());
    if (!current_item)
    {
        LOG(LS_ERROR) << "Unable to get current item for group";
        return;
    }

    ComputerGroupItem* parent_item = dynamic_cast<ComputerGroupItem*>(current_item->parent());
    if (!parent_item)
    {
        LOG(LS_ERROR) << "Unable to get parent item for group";
        return;
    }

    QString message =
        tr("Are you sure you want to delete computer group \"%1\" and all child items?")
        .arg(QString::fromStdString(current_item->computerGroup()->name()));

    QMessageBox message_box(QMessageBox::Question,
                            tr("Confirmation"),
                            message,
                            QMessageBox::Yes | QMessageBox::No,
                            this);
    message_box.button(QMessageBox::Yes)->setText(tr("Yes"));
    message_box.button(QMessageBox::No)->setText(tr("No"));

    if (message_box.exec() == QMessageBox::Yes)
    {
        LOG(LS_INFO) << "[ACTION] Computer group removing confirmed by user";
        cleanupComputerGroup(current_item->computerGroup());

        if (parent_item->deleteChildComputerGroup(current_item))
            setChanged(true);
    }
    else
    {
        LOG(LS_INFO) << "[ACTION] Computer group removing rejected by user";
    }
}

//--------------------------------------------------------------------------------------------------
void AddressBookTab::removeComputer()
{
    LOG(LS_INFO) << "[ACTION] Remove computer";
    stopOnlineChecker();

    ComputerItem* current_item = dynamic_cast<ComputerItem*>(ui.tree_computer->currentItem());
    if (!current_item)
    {
        LOG(LS_ERROR) << "Unable to get current item";
        return;
    }

    QString message = tr("Are you sure you want to delete computer \"%1\"?")
        .arg(QString::fromStdString(current_item->computer()->name()));

    QMessageBox message_box(QMessageBox::Question,
                            tr("Confirmation"),
                            message,
                            QMessageBox::Yes | QMessageBox::No,
                            this);
    message_box.button(QMessageBox::Yes)->setText(tr("Yes"));
    message_box.button(QMessageBox::No)->setText(tr("No"));

    if (message_box.exec() == QMessageBox::Yes)
    {
        LOG(LS_INFO) << "[ACTION] Computer removing confirmed by user";
        ComputerGroupItem* parent_group = current_item->parentComputerGroupItem();

        cleanupComputer(current_item->computer());

        if (parent_group->deleteChildComputer(current_item->computer()))
        {
            delete current_item;
            setChanged(true);
        }
    }
    else
    {
        LOG(LS_INFO) << "[ACTION] Computer removing rejected by user";
    }
}

//--------------------------------------------------------------------------------------------------
void AddressBookTab::startOnlineChecker()
{
    checkGroup(true);
}

QString AddressBookTab::presenceKey(ComputerItem* item) const
{
    client::Config config;
    config.router_config = routerConfig();
    config.address_or_id = base::utf16FromUtf8(item->computer()->address());
    config.port = static_cast<uint16_t>(item->computer()->port());
    return inventoryEndpointKey(config);
}

void AddressBookTab::showPresence(ComputerItem* item, const Presence& sample)
{
    item->setIcon(ComputerItem::COLUMN_INDEX_NAME, computerPresenceIcon(sample.online ? 1 : 0));
    item->setText(ComputerItem::COLUMN_INDEX_STATUS, sample.online ? tr("Online") : tr("Offline"));
    item->setToolTip(ComputerItem::COLUMN_INDEX_STATUS, tr("Checked at %1").arg(sample.checked_at));
    if (sample.online && !sample.name.isEmpty())
        item->setText(ComputerItem::COLUMN_INDEX_LOCAL_NAME, sample.name);
    item->setText(ComputerItem::COLUMN_INDEX_LOCAL_IP,
        sample.addresses.isEmpty() ? tr("No data") : sample.addresses.join(QStringLiteral(", ")));
    item->setText(ComputerItem::COLUMN_INDEX_HOST_VERSION,
        sample.version.isEmpty() ? tr("No data") : sample.version);
    item->setDesktopState(sample.desktop);
}

void AddressBookTab::showUnconfirmed(ComputerItem* item)
{
    const auto key = presenceKey(item);
    auto previous = presence_.find(key);
    QString hint = tr("Could not verify the status through the router.");
    if (previous != presence_.end()) {
        previous->age.invalidate();
        hint += QLatin1Char('\n') + tr("Last result: %1 (%2)")
            .arg(previous->online ? tr("Online") : tr("Offline"), previous->checked_at);
    }
    item->setIcon(ComputerItem::COLUMN_INDEX_NAME, computerPresenceIcon(-1));
    item->setText(ComputerItem::COLUMN_INDEX_STATUS, tr("Unconfirmed"));
    item->setToolTip(ComputerItem::COLUMN_INDEX_STATUS, hint);
    item->setText(ComputerItem::COLUMN_INDEX_LOCAL_IP, QString());
    item->setText(ComputerItem::COLUMN_INDEX_HOST_VERSION, QString());
    item->setDesktopState(0);
    monitoring_offline_.remove(key);
    updateEndpointIdentity(key, QString(), {}, -1);
}

void AddressBookTab::checkGroup(bool force)
{
    stopOnlineChecker();
    const ScopedComputerSortPause sort_pause(ui.tree_computer);
    const auto router = routerConfig();
    client::OnlineChecker::ComputerList computers;

    for (int i = 0; i < ui.tree_computer->topLevelItemCount(); ++i)
    {
        ComputerItem* computer_item = static_cast<ComputerItem*>(ui.tree_computer->topLevelItem(i));
        if (!computer_item)
        {
            LOG(LS_ERROR) << "Unable to get computer item: " << i;
            continue;
        }

        proto::address_book::Computer* computer = computer_item->computer();
        if (!computer)
        {
            LOG(LS_ERROR) << "Unable to get computer: " << i;
            continue;
        }

        if (!force && presence_.value(presenceKey(computer_item)).fresh())
            continue;
        if (!router && base::isHostId(computer->address())) {
            showUnconfirmed(computer_item);
            continue;
        }
        awaiting_status_.insert(computer_item->computerId());
        client::OnlineChecker::Computer computer_to_check;
        computer_to_check.computer_id = computer_item->computerId();
        computer_to_check.address_or_id = base::utf16FromUtf8(computer->address());
        computer_to_check.port = computer->port();

        computers.emplace_back(std::move(computer_to_check));
    }

    if (computers.empty())
    {
        LOG(LS_INFO) << "No computers to check";
        return;
    }

    emit sig_updateStateForComputers(true);

    online_checker_ = std::make_unique<client::OnlineChecker>(qt_base::Application::uiTaskRunner());
    online_checker_->checkComputers(router, computers, this);
}

//--------------------------------------------------------------------------------------------------
void AddressBookTab::stopOnlineChecker()
{
    group_timer_.stop();
    ++check_generation_;
    awaiting_status_.clear();
    if (online_checker_) {
        online_checker_.reset();
        emit sig_updateStateForComputers(false);
    }
}

//--------------------------------------------------------------------------------------------------
void AddressBookTab::onGroupItemClicked(QTreeWidgetItem* item, int /* column */)
{
    LOG(LS_INFO) << "[ACTION] Group item clicked";

    ComputerGroupItem* current_item = dynamic_cast<ComputerGroupItem*>(item);
    if (!current_item)
    {
        LOG(LS_ERROR) << "Unable to get current item";
        return;
    }

    bool is_root = !current_item->parent();
    emit sig_computerGroupActivated(true, is_root);
    // Qt emits both selectionChanged and itemClicked for a single mouse click.
    auto* first = static_cast<ComputerItem*>(ui.tree_computer->topLevelItem(0));
    if (first && first->parentComputerGroupItem() == current_item) return;
    updateComputerList(current_item);
    if (ui.tree_computer->topLevelItemCount()) group_timer_.start();
}

//--------------------------------------------------------------------------------------------------
void AddressBookTab::onGroupContextMenu(const QPoint& point)
{
    LOG(LS_INFO) << "[ACTION] Group context menu";

    ComputerGroupItem* current_item =
        dynamic_cast<ComputerGroupItem*>(ui.tree_group->itemAt(point));
    if (!current_item)
    {
        LOG(LS_ERROR) << "Unable to get current item";
        return;
    }

    ui.tree_group->setCurrentItem(current_item);
    onGroupItemClicked(current_item, 0);

    bool is_root = !current_item->parent();
    emit sig_computerGroupContextMenu(ui.tree_group->viewport()->mapToGlobal(point), is_root);
}

//--------------------------------------------------------------------------------------------------
void AddressBookTab::onGroupItemCollapsed(QTreeWidgetItem* item)
{
    LOG(LS_INFO) << "[ACTION] Group item collapsed";

    ComputerGroupItem* current_item = dynamic_cast<ComputerGroupItem*>(item);
    if (!current_item)
    {
        LOG(LS_INFO) << "Unable to get current item";
        return;
    }

    current_item->SetExpanded(false);
    setChanged(true);
}

//--------------------------------------------------------------------------------------------------
void AddressBookTab::onGroupItemExpanded(QTreeWidgetItem* item)
{
    LOG(LS_INFO) << "[ACTION] Group item expanded";

    ComputerGroupItem* current_item = dynamic_cast<ComputerGroupItem*>(item);
    if (!current_item)
    {
        LOG(LS_ERROR) << "Unable to get current item";
        return;
    }

    current_item->SetExpanded(true);
    setChanged(true);
}

//--------------------------------------------------------------------------------------------------
void AddressBookTab::onGroupItemDropped()
{
    LOG(LS_INFO) << "[ACTION] Group item dropped";

    ComputerGroupItem* current_item =
        dynamic_cast<ComputerGroupItem*>(ui.tree_group->currentItem());
    if (!current_item)
    {
        LOG(LS_ERROR) << "Unable to get current item";
        return;
    }

    ui.tree_group->sortItems(0, Qt::AscendingOrder);
    updateComputerList(current_item);
    setChanged(true);
}

//--------------------------------------------------------------------------------------------------
void AddressBookTab::onComputerItemClicked(QTreeWidgetItem* item, int /* column */)
{
    LOG(LS_INFO) << "[ACTION] Computer item clicked";

    ComputerItem* current_item = dynamic_cast<ComputerItem*>(item);
    if (!current_item)
    {
        LOG(LS_ERROR) << "Unable to get current item";
        return;
    }

    emit sig_computerActivated(true);
    client::Config selected_config; selected_config.router_config = routerConfig();
    selected_config.address_or_id = QString::fromStdString(current_item->computer()->address()).toStdU16String();
    selected_config.port = static_cast<uint16_t>(current_item->computer()->port());
    const QString selected_key = inventoryEndpointKey(selected_config);
    if (diagnostics_) diagnostics_->selectEndpoint(selected_key);
    emit sig_endpointSelected(selected_key);
}

//--------------------------------------------------------------------------------------------------
void AddressBookTab::onComputerContextMenu(const QPoint& point)
{
    LOG(LS_INFO) << "[ACTION] Computer context menu";

    ComputerItem* current_item = dynamic_cast<ComputerItem*>(ui.tree_computer->itemAt(point));
    if (current_item)
    {
        ui.tree_computer->setCurrentItem(current_item);
        onComputerItemClicked(current_item, 0);
    }

    emit sig_computerContextMenu(current_item, ui.tree_computer->viewport()->mapToGlobal(point));
}

//--------------------------------------------------------------------------------------------------
void AddressBookTab::onComputerItemDoubleClicked(QTreeWidgetItem* item, int column)
{
    if (column == ComputerItem::COLUMN_INDEX_MARKED || column == ComputerItem::COLUMN_INDEX_HEALTH) return;
    LOG(LS_INFO) << "[ACTION] Computer item double clicked";

    ComputerItem* current_item = dynamic_cast<ComputerItem*>(item);
    if (!current_item)
    {
        LOG(LS_ERROR) << "Unable to get current item";
        return;
    }

    emit sig_computerDoubleClicked(current_item->computerToConnect());
}

//--------------------------------------------------------------------------------------------------
void AddressBookTab::showEvent(QShowEvent* event)
{
    ComputerGroupItem* current_group =
        dynamic_cast<ComputerGroupItem*>(ui.tree_group->currentItem());
    if (!current_group)
    {
        emit sig_computerGroupActivated(false, false);
    }
    else
    {
        bool is_root = !current_group->parent();
        emit sig_computerGroupActivated(true, is_root);
    }

    ComputerItem* current_computer = dynamic_cast<ComputerItem*>(ui.tree_computer->currentItem());

    if (!current_computer)
        emit sig_computerActivated(false);
    else
        emit sig_computerActivated(true);

    QWidget::showEvent(event);
}

//--------------------------------------------------------------------------------------------------
void AddressBookTab::keyPressEvent(QKeyEvent* event)
{
    QWidget* focus_widget = QApplication::focusWidget();

    switch (event->key())
    {
        case Qt::Key_Insert:
        {
            LOG(LS_INFO) << "[ACTION] Insert key pressed";
            if (focus_widget == ui.tree_group)
                addComputerGroup();
            else if (focus_widget == ui.tree_computer)
                addComputer();
        }
        break;

        case Qt::Key_F2:
        {
            if (focus_widget == ui.tree_group)
            {
                ComputerGroupItem* current_item =
                    dynamic_cast<ComputerGroupItem*>(ui.tree_group->currentItem());
                if (!current_item)
                {
                    LOG(LS_ERROR) << "Unable to get current item";
                    break;
                }

                LOG(LS_INFO) << "[ACTION] F2 key pressed";

                if (current_item->parent())
                    modifyComputerGroup();
                else
                    modifyAddressBook();
            }
            else if (focus_widget == ui.tree_computer)
            {
                LOG(LS_INFO) << "[ACTION] F2 key pressed";
                modifyComputer();
            }
        }
        break;

        case Qt::Key_Delete:
        {
            LOG(LS_INFO) << "[ACTION] Delete key pressed";
            if (focus_widget == ui.tree_group)
                removeComputerGroup();
            else if (focus_widget == ui.tree_computer)
                removeComputer();
        }
        break;

        case Qt::Key_Return:
        {
            if (focus_widget == ui.tree_computer)
            {
                LOG(LS_INFO) << "[ACTION] Enter key pressed";
                ComputerItem* current_item =
                    dynamic_cast<ComputerItem*>(ui.tree_computer->currentItem());
                if (!current_item)
                    break;

                emit sig_computerDoubleClicked(current_item->computerToConnect());
            }
        }
        break;

        default:
            break;
    }

    QWidget::keyPressEvent(event);
}

//--------------------------------------------------------------------------------------------------
void AddressBookTab::onOnlineCheckerResult(int computer_id, bool online)
{
    const ScopedComputerSortPause sort_pause(ui.tree_computer);
    ComputerItem* item = nullptr;

    for (int i = 0; i < ui.tree_computer->topLevelItemCount(); ++i)
    {
        item = static_cast<ComputerItem*>(ui.tree_computer->topLevelItem(i));
        if (!item)
            return;

        if (item->computerId() == computer_id)
            break;
        item = nullptr;
    }

    if (!item)
    {
        LOG(LS_ERROR) << "Computer with id " << computer_id << " not found in list";
        return;
    }

    if (!awaiting_status_.remove(computer_id)) return;
    const auto endpoint = presenceKey(item);
    auto& sample = presence_[endpoint];
    sample = Presence();
    sample.age.start();
    sample.checked_at = QDateTime::currentDateTime().toString(Qt::ISODate);
    sample.online = online;
    showPresence(item, sample);
    updateEndpointIdentity(endpoint, QString(), {}, online ? 1 : 0);
    if (online) monitoring_offline_.remove(endpoint);
    else monitoring_offline_.insert(endpoint);
    const auto* computer = item->computer();
    const bool has_cached_name = !computer->last_known_computer_name().empty() &&
        computer->last_known_name_address() == computer->address();
    item->setText(ComputerItem::COLUMN_INDEX_LOCAL_NAME, has_cached_name ?
        QString::fromStdString(computer->last_known_computer_name()) : tr("No data"));
    item->setToolTip(ComputerItem::COLUMN_INDEX_LOCAL_NAME, has_cached_name ?
        tr("Last received computer name") : QString());
    updateMonitoring();
}

//--------------------------------------------------------------------------------------------------
void AddressBookTab::onOnlineCheckerDetails(int computer_id, const proto::HostStatus& details)
{
    if (details.status() != proto::HostStatus::STATUS_ONLINE) return;
    const ScopedComputerSortPause sort_pause(ui.tree_computer);
    for (int i = 0; i < ui.tree_computer->topLevelItemCount(); ++i)
    {
        auto* item = static_cast<ComputerItem*>(ui.tree_computer->topLevelItem(i));
        if (!item || item->computerId() != computer_id) continue;
        const auto key = presenceKey(item);
        auto cached = presence_.find(key);
        if (cached == presence_.end() || !cached->online) return;
        cached->version = QString::fromStdString(details.host_version());
        cached->name = QString::fromStdString(details.computer_name());
        if (!details.computer_name().empty())
        {
            item->setText(ComputerItem::COLUMN_INDEX_LOCAL_NAME,
                          QString::fromStdString(details.computer_name()));
            item->setToolTip(ComputerItem::COLUMN_INDEX_LOCAL_NAME, QString());
            auto* computer = item->computer();
            if (computer->last_known_computer_name() != details.computer_name() ||
                computer->last_known_name_address() != computer->address())
            {
                computer->set_last_known_computer_name(details.computer_name());
                computer->set_last_known_name_address(computer->address());
                setChanged(true);
            }
        }
        if (!details.host_version().empty())
            item->setText(ComputerItem::COLUMN_INDEX_HOST_VERSION,
                          QString::fromStdString(details.host_version()));
        if (!details.details_available()) return;
        QStringList addresses;
        for (const auto& ip : details.local_ip())
        {
            // Older Hosts can report link-local addresses from inactive adapters.
            if (ip.empty() || ip == "0.0.0.0" || ip.compare(0, 4, "127.") == 0 ||
                ip.compare(0, 8, "169.254.") == 0 || ip.find(':') != std::string::npos)
                continue;
            addresses.append(QString::fromStdString(ip));
        }
        addresses.removeDuplicates();
        item->setText(ComputerItem::COLUMN_INDEX_LOCAL_IP,
                      addresses.isEmpty() ? tr("No data") : addresses.join(", "));
        cached->addresses = addresses;
        cached->desktop = details.desktop_state();
        updateEndpointIdentity(key, QString::fromStdString(details.computer_name()), addresses, 1);
        item->setDesktopState(details.desktop_state());
        item->setToolTip(ComputerItem::COLUMN_INDEX_DESKTOP,
            item->toolTip(ComputerItem::COLUMN_INDEX_DESKTOP) + QLatin1Char('\n') +
            tr("Checked at %1; sample age: %2 seconds")
                .arg(QDateTime::currentDateTime().toString(Qt::ISODate))
                .arg(details.details_age_seconds()));
        updateMonitoring();
        return;
    }
}

void AddressBookTab::onOnlineCheckerFinished()
{
    LOG(LS_INFO) << "Online checked finished";

    const auto generation = check_generation_;
    QTimer::singleShot(0, this, [this, generation]()
    {
        if (generation != check_generation_) return;
        const ScopedComputerSortPause sort_pause(ui.tree_computer);
        for (int i = 0; i < ui.tree_computer->topLevelItemCount(); ++i) {
            auto* item = static_cast<ComputerItem*>(ui.tree_computer->topLevelItem(i));
            if (awaiting_status_.contains(item->computerId())) showUnconfirmed(item);
        }
        stopOnlineChecker();
        updateMonitoring();
    });
}

//--------------------------------------------------------------------------------------------------

void AddressBookTab::ensureDiagnostics()
{
    if (diagnostics_) return;
    diagnostic_tabs_ = new QTabWidget(this);
    diagnostic_tabs_->setMinimumWidth(0);
    ui.tree_computer->setParent(diagnostic_tabs_);
    diagnostic_tabs_->addTab(ui.tree_computer, tr("Computers"));
    const auto guid = addressBookGuid();
    diagnostics_ = new DiagnosticWidget(diagnostic_tabs_, guid.isEmpty() ? filePath() : guid);
    diagnostics_->hide();
    ui.splitter->addWidget(diagnostic_tabs_);
    ui.splitter->setStretchFactor(0, 0); ui.splitter->setStretchFactor(1, 1);
    ui.tree_group->setMinimumWidth(150);
    ui.splitter->setCollapsible(0, false);
    diagnostic_tabs_->setTabsClosable(true);
    for (auto side : {QTabBar::LeftSide, QTabBar::RightSide})
        if (auto* button = diagnostic_tabs_->tabBar()->tabButton(0, side)) button->hide();
    connect(diagnostic_tabs_, &QTabWidget::tabCloseRequested, this, [this](int index) {
        if (index <= 0) return;
        auto* page = diagnostic_tabs_->widget(index);
        if (page == diagnostics_) diagnostics_->pause();
        if (page == statistics_ && monitoring_) monitoring_->setHistoryEnabled(false);
        if (page == network_resources_) network_resources_->stop();
        if (page == network_diagnostics_) network_diagnostics_->stop();
        diagnostic_tabs_->removeTab(index);
        page->hide();
    });
    connect(diagnostics_, &DiagnosticWidget::refreshRequested, this, &AddressBookTab::startOnlineChecker);
    connect(diagnostics_, &DiagnosticWidget::resultChanged, this, [this]() { updateDiagnosticIcons(); });
    connect(diagnostics_, &DiagnosticWidget::endpointSelected, this, [this](const QString& key) {
        const QSignalBlocker blocker(ui.tree_computer);
        for (int i = 0; i < ui.tree_computer->topLevelItemCount(); ++i) {
            auto* item = static_cast<ComputerItem*>(ui.tree_computer->topLevelItem(i));
            client::Config config; config.router_config = routerConfig();
            config.address_or_id = QString::fromStdString(item->computer()->address()).toStdU16String();
            config.port = static_cast<uint16_t>(item->computer()->port());
            if (inventoryEndpointKey(config) == key) {
                // A selection echoed by Diagnostics must not reset the clicked column to zero.
                if (ui.tree_computer->currentItem() != item)
                    ui.tree_computer->setCurrentItem(item);
                break;
            }
        }
        emit sig_endpointSelected(key);
    });
    monitoring_ = new MonitoringController(this);
    statistics_ = new MonitoringWidget(monitoring_, diagnostic_tabs_);
    statistics_->hide();
    network_resources_ = new NetworkResourcesWidget(diagnostic_tabs_);
    network_resources_->hide();
    connect(this, &AddressBookTab::sig_targetsChanged, network_resources_, &NetworkResourcesWidget::setTargets);
    connect(this, &AddressBookTab::sig_endpointSelected, network_resources_, &NetworkResourcesWidget::selectEndpoint);
    connect(network_resources_, &NetworkResourcesWidget::connectRequested, this, &AddressBookTab::connectEndpoint);
    connect(diagnostics_, &DiagnosticWidget::connectRequested, this, &AddressBookTab::connectEndpoint);
    connect(statistics_, &MonitoringWidget::connectRequested, this, &AddressBookTab::connectEndpoint);
    connect(network_resources_, &NetworkResourcesWidget::endpointSelected, diagnostics_, &DiagnosticWidget::selectEndpoint);
    network_diagnostics_ = new NetworkDiagnosticsWidget(diagnostic_tabs_);
    network_diagnostics_->hide();
    connect(this, &AddressBookTab::sig_targetsChanged, network_diagnostics_, &NetworkDiagnosticsWidget::setTargets);
    connect(this, &AddressBookTab::sig_endpointSelected, network_diagnostics_, &NetworkDiagnosticsWidget::selectEndpoint);
    connect(network_diagnostics_, &NetworkDiagnosticsWidget::endpointSelected, diagnostics_, &DiagnosticWidget::selectEndpoint);
    connect(network_diagnostics_, &NetworkDiagnosticsWidget::connectRequested, this, &AddressBookTab::connectEndpoint);
    connect(network_diagnostics_, &NetworkDiagnosticsWidget::updateHostRequested, this, &AddressBookTab::requestHostUpdate);
    connect(diagnostics_, &DiagnosticWidget::updateHostRequested, this, &AddressBookTab::requestHostUpdate);
    connect(diagnostics_, &DiagnosticWidget::shadowCopiesRequested, this, &AddressBookTab::requestShadowCopies);
    connect(this, &AddressBookTab::sig_targetsChanged, monitoring_, &MonitoringController::setTargets);
    connect(this, &AddressBookTab::sig_targetsChanged, statistics_, &MonitoringWidget::setTargets);
    connect(this, &AddressBookTab::sig_endpointSelected, statistics_, &MonitoringWidget::selectEndpoint);
    connect(statistics_, &MonitoringWidget::endpointSelected, diagnostics_, &DiagnosticWidget::selectEndpoint);
    connect(monitoring_, &MonitoringController::resultChanged, this, &AddressBookTab::updateMonitoring);
    monitoring_controls_ = new QWidget(this);
    auto* controls_layout = new QHBoxLayout(monitoring_controls_);
    controls_layout->setContentsMargins(4, 2, 4, 2);
    auto* toggle = new QPushButton(tr("Monitoring"), monitoring_controls_);
    toggle->setCheckable(true);
    toggle->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    toggle->setToolTip(tr("Poll current activity and network load for this computer list. Event logs are not read by this timer."));
    controls_layout->addWidget(toggle);
    controls_layout->addWidget(new QLabel(tr("Refresh:"), monitoring_controls_));
    auto* interval = new QSpinBox(monitoring_controls_); interval->setRange(1, 3600);
    interval->setValue(30); interval->setSuffix(tr(" sec"));
    interval->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    controls_layout->addWidget(interval);
    auto* refresh_now = new QPushButton(tr("Refresh now"), monitoring_controls_);
    refresh_now->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    controls_layout->addWidget(refresh_now);
    // Keep the summary in the layout even when empty: it takes all spare width.
    wan_summary_ = new QLabel(monitoring_controls_);
    wan_summary_->setTextFormat(Qt::PlainText);
    wan_summary_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    // A zero minimum falls back to the full single-line label width in Qt.
    wan_summary_->setMinimumWidth(1);
    controls_layout->addWidget(wan_summary_, 1);
    connect(toggle, &QPushButton::toggled, monitoring_, &MonitoringController::setEnabled);
    connect(monitoring_, &MonitoringController::pollingChanged, this, [this]() {
        if (live_visible_ != monitoring_->isEnabled()) showLiveColumns(monitoring_->isEnabled());
    });
    connect(interval, QOverload<int>::of(&QSpinBox::valueChanged), monitoring_, &MonitoringController::setIntervalSeconds);
    connect(refresh_now, &QPushButton::clicked, this, [this]() { startOnlineChecker(); monitoring_->refresh(false); });
    monitoring_controls_->hide();
    auto* age_timer = new QTimer(this);
    age_timer->setInterval(1000);
    connect(age_timer, &QTimer::timeout, this, [this]() { updateMonitoring(); });
    age_timer->start();
    refreshToolTargets();
}

QTabWidget* AddressBookTab::toolTabs()
{
    ensureDiagnostics();
    return diagnostic_tabs_;
}

QVector<QWidget*> AddressBookTab::toolControls()
{
    ensureDiagnostics();
    return {monitoring_controls_, diagnostics_->controlsWidget(), statistics_->controlsWidget(), network_resources_->controlsWidget(), network_diagnostics_->controlsWidget()};
}

int AddressBookTab::activeToolIndex() const
{
    if (!diagnostic_tabs_) return 0;
    auto* page = diagnostic_tabs_->currentWidget();
    if (page == diagnostics_) return 1;
    if (page == statistics_) return 2;
    if (page == network_resources_) return 3;
    if (page == network_diagnostics_) return 4;
    return 0;
}

void AddressBookTab::updateMonitoring(const QString& key)
{
    if (!monitoring_) return;
    const ScopedComputerSortPause sort_pause(ui.tree_computer);
    // Reuse the once-per-second freshness pass. Count a configured endpoint
    // only once even if the book contains aliases for the same PC.
    const bool summarize = live_visible_ && key.isEmpty();
    QSet<QString> endpoints;
    int measured = 0;
    double sum[2]{}, maximum[2]{};
    QString leaders[2];
    for (int i = 0; i < ui.tree_computer->topLevelItemCount(); ++i) {
        auto* item = static_cast<ComputerItem*>(ui.tree_computer->topLevelItem(i));
        client::Config config; config.router_config = routerConfig();
        config.address_or_id = QString::fromStdString(item->computer()->address()).toStdU16String();
        config.port = static_cast<uint16_t>(item->computer()->port());
        const auto endpoint = inventoryEndpointKey(config);
        if (!key.isEmpty() && endpoint != key) continue;
        const bool include = summarize && !endpoints.contains(endpoint);
        if (include) endpoints.insert(endpoint);
        const auto report = monitoring_->latest(endpoint);
        if (!report.has_current()) {
            item->clearMonitoring();
            const auto error = monitoring_->status(endpoint);
            if (monitoring_->isEnabled() && !error.isEmpty()) item->setDesktopState(0);
            for (int column = ComputerItem::COLUMN_INDEX_IDLE; column <= ComputerItem::COLUMN_INDEX_PRIVATE_PROCESS; ++column)
                item->setToolTip(column, error);
            continue;
        }
        // A timer repaint or cached sample cannot cancel a later offline result.
        // A resultChanged signal with a successful current response can: restored
        // history has no current snapshot and cannot take this path.
        if (!key.isEmpty() && report.status() == proto::system_info::MonitoringReport::SUCCESS &&
            report.current().time_utc() > 0) monitoring_offline_.remove(endpoint);
        const auto age = monitoring_->liveAgeSeconds(endpoint);
        const bool stale = monitoring_offline_.contains(endpoint) ||
            report.status() != proto::system_info::MonitoringReport::SUCCESS ||
            age < 0 || age > qBound(5, monitoring_->intervalSeconds() * 2, 60);
        item->setMonitoring(report, stale, monitoring_->receivedUtc(endpoint), age);
        const auto& net = report.live_network();
        const auto& sample = report.current().traffic();
        if (include && !stale && report.has_live_network() && sample.observed_ms() && !sample.incomplete()) {
            ++measured;
            for (int dir = 0; dir < 2; ++dir) {
                const auto bytes = dir ? net.wan().tx() : net.wan().rx();
                const double mbps = double(bytes) * 0.008 / sample.observed_ms();
                sum[dir] += mbps;
                if (mbps > maximum[dir]) {
                    maximum[dir] = mbps;
                    leaders[dir] = item->text(ComputerItem::COLUMN_INDEX_NAME);
                }
            }
        }
        if (monitoring_offline_.contains(endpoint)) {
            item->setDesktopState(0);
            item->setToolTip(ComputerItem::COLUMN_INDEX_DESKTOP,
                tr("Offline") + QLatin1Char('\n') + item->toolTip(ComputerItem::COLUMN_INDEX_IDLE));
        }
        const auto error = monitoring_->status(endpoint);
        if (stale && !error.isEmpty()) {
            for (int column = ComputerItem::COLUMN_INDEX_IDLE; column <= ComputerItem::COLUMN_INDEX_PRIVATE_PROCESS; ++column)
                item->setToolTip(column, item->toolTip(column) + QLatin1Char('\n') + error);
        }
    }
    if (summarize) {
        const auto label = [](double speed) {
            return speed > 0 && speed < .01 ? QStringLiteral("<0.01") :
                QString::number(speed, 'f', speed < 10 ? 2 : 1);
        };
        auto summary = tr("WAN, ~5 s | %1/%2 PCs").arg(measured).arg(endpoints.size());
        QStringList details;
        for (int dir = 0; dir < 2 && measured; ++dir) {
            const QString arrow = dir ? QStringLiteral("  ↑ ") : QStringLiteral("  ↓ ");
            const QString group = arrow + label(sum[dir]);
            summary += group;
            QString line = group + QLatin1Char(' ') + tr("Mbit/s");
            if (maximum[dir] > 0) {
                const auto name = wan_summary_->fontMetrics().elidedText(leaders[dir], Qt::ElideMiddle, 135);
                summary += QStringLiteral(" (") + name + QStringLiteral(": ") + label(maximum[dir]) + QLatin1Char(')');
                line += QStringLiteral("  |  ") + leaders[dir] + QStringLiteral(": ") +
                    label(maximum[dir]) + QLatin1Char(' ') + tr("Mbit/s");
            }
            details << line;
        }
        if (measured) summary += QLatin1Char(' ') + tr("Mbit/s");
        wan_summary_->setText(summary);
        details << tr("Group estimate from fresh complete samples. Top computer in parentheses. Polls are not simultaneous. The router may carry other traffic.");
        const auto traffic=monitoring_->pollTraffic();
        if(!traffic.isEmpty())details << traffic;
        wan_summary_->setToolTip(details.join(QLatin1Char('\n')).toHtmlEscaped());
    }
}

QVector<InventoryTarget> AddressBookTab::currentInventoryTargets()
{
    // Resolve inherited credentials at the root before filtering the selected subtree.
    auto targets = inventoryTargets(*rootComputerGroup(), routerConfig(), displayName());
    const auto* selected = currentComputerGroup();
    QString prefix;
    std::function<void(const proto::address_book::ComputerGroup&, QString)> locate;
    locate = [&](const proto::address_book::ComputerGroup& group, QString path) {
        if (!group.name().empty()) {
            if (!path.isEmpty()) path += QStringLiteral(" / ");
            path += QString::fromStdString(group.name());
        }
        if (&group == selected) prefix = path;
        for (const auto& child : group.computer_group()) locate(child, path);
    };
    locate(*rootComputerGroup(), QString());
    if (selected && selected != rootComputerGroup()) {
        for (int i = targets.size() - 1; i >= 0; --i)
            if (targets[i].group != prefix && !targets[i].group.startsWith(prefix + QStringLiteral(" / ")))
                targets.removeAt(i);
    }
    for (auto& target : targets) {
        const auto identity = endpoint_identity_.value(target.key);
        if (!identity.local_name.isEmpty()) target.local_name = identity.local_name;
        target.local_addresses = identity.local_addresses;
        target.online_state = identity.online_state;
    }
    return targets;
}

void AddressBookTab::refreshToolTargets()
{
    if (!diagnostics_) return;
    auto directory = inventoryTargets(*rootComputerGroup(), routerConfig(), displayName());
    for (auto& target : directory) {
        const auto identity = endpoint_identity_.value(target.key);
        if (!identity.local_name.isEmpty()) target.local_name = identity.local_name;
        target.local_addresses = identity.local_addresses;
        target.online_state = identity.online_state;
    }
    monitoring_->setProgramDirectory(directory, filePath());
    network_resources_->setDirectoryTargets(directory);
    const auto targets = currentInventoryTargets();
    diagnostics_->setTargets(targets);
    updateDiagnosticIcons();
    emit sig_targetsChanged(targets);
    updateMonitoring();
}

void AddressBookTab::showDiagnostics()
{
    ensureDiagnostics();
    refreshToolTargets();
    openTool(diagnostics_, tr("Computer diagnostics"));
}

void AddressBookTab::openTool(QWidget* widget, const QString& title)
{
    if (diagnostic_tabs_->indexOf(widget) < 0) diagnostic_tabs_->addTab(widget, title);
    diagnostic_tabs_->setCurrentWidget(widget);
}
void AddressBookTab::showStatistics()
{
    ensureDiagnostics(); refreshToolTargets(); openTool(statistics_, tr("Statistics"));
}
void AddressBookTab::showNetworkResources()
{
    ensureDiagnostics(); refreshToolTargets(); openTool(network_resources_, tr("Network resources"));
}
void AddressBookTab::showNetworkDiagnostics()
{
    ensureDiagnostics(); refreshToolTargets(); openTool(network_diagnostics_, tr("Network diagnostics"));
}
void AddressBookTab::requestHostUpdate(const QString& key)
{
    const auto targets = inventoryTargets(*rootComputerGroup(), routerConfig(), displayName());
    for (const auto& target : targets) if (target.key == key) {
        showHostUpdateDialog(target, this);
        return;
    }
}
void AddressBookTab::requestShadowCopies(const QString& key)
{
    const auto targets = inventoryTargets(*rootComputerGroup(), routerConfig(), displayName());
    for (const auto& target : targets) if (target.key == key) { showShadowCopiesDialog(target, this); return; }
}
void AddressBookTab::connectEndpoint(const QString& key)
{
    // Search the full book tree, including descendant groups; inherit the same
    // credentials and desktop settings as the normal Computers double click.
    std::function<bool(ComputerGroupItem*)> visit = [&](ComputerGroupItem* group) {
        auto* data = group->computerGroup();
        for (int i = 0; i < data->computer_size(); ++i) {
            auto* computer = data->mutable_computer(i);
            client::Config config; config.router_config = routerConfig();
            config.address_or_id = QString::fromStdString(computer->address()).toStdU16String();
            config.port = static_cast<uint16_t>(computer->port());
            if (inventoryEndpointKey(config) != key) continue;
            ComputerItem item(computer, group);
            emit sig_computerDoubleClicked(item.computerToConnect()); return true;
        }
        for (int i = 0; i < group->childCount(); ++i)
            if (visit(static_cast<ComputerGroupItem*>(group->child(i)))) return true;
        return false;
    };
    if (auto* root = rootComputerGroupItem()) visit(root);
}
void AddressBookTab::updateEndpointIdentity(const QString& key, const QString& name,
                                           const QStringList& addresses, int online)
{
    auto& identity = endpoint_identity_[key];
    if (!name.isEmpty()) identity.local_name = name;
    identity.local_addresses = addresses; identity.online_state = online;
    if (diagnostics_) diagnostics_->setEndpointStatus(key, online);
    if (monitoring_) monitoring_->programEndpointStatus(key, online);
    if (statistics_) statistics_->setEndpointStatus(key, online);
    if (network_diagnostics_) network_diagnostics_->setEndpointStatus(key, online);
    if (network_resources_) {
        network_resources_->setEndpointIdentity(key, identity.local_name, addresses);
        network_resources_->setEndpointStatus(key, online);
    }
}

void AddressBookTab::updateDiagnosticIcons()
{
    const ScopedComputerSortPause sort_pause(ui.tree_computer);
    if (!diagnostics_) return;
    for (int i = 0; i < ui.tree_computer->topLevelItemCount(); ++i) {
        auto* item = dynamic_cast<ComputerItem*>(ui.tree_computer->topLevelItem(i));
        if (!item) continue;
        client::Config config; config.router_config = routerConfig();
        config.address_or_id = QString::fromStdString(item->computer()->address()).toStdU16String();
        config.port = static_cast<uint16_t>(item->computer()->port());
        const auto report = diagnostics_->result(inventoryEndpointKey(config));
        const int severity = diagnosticSeverity(report);
        QIcon icon;
        if (severity >= 2) {
            QPixmap image(20, 20); image.fill(Qt::transparent);
            QPainter painter(&image); painter.setRenderHint(QPainter::Antialiasing);
            painter.setPen(Qt::NoPen); painter.setBrush(severity == 3 ? QColor(190,40,40) : QColor(171,108,0));
            painter.drawPolygon(QPolygonF({QPointF(10,1), QPointF(19,18), QPointF(1,18)}));
            painter.setPen(Qt::white); painter.drawText(image.rect().adjusted(0,3,0,0), Qt::AlignCenter, QStringLiteral("!"));
            painter.end(); icon = QIcon(image);
        }
        item->setIcon(ComputerItem::COLUMN_INDEX_HEALTH, icon);
        item->setToolTip(ComputerItem::COLUMN_INDEX_HEALTH,
            report.isEmpty() ? tr("Diagnostics have not been collected") : diagnosticAttentionText(report));
    }
}

void AddressBookTab::setChanged(bool value)
{
    is_changed_ = value;
    // Revoke old credentials even when a book edit does not change the visible group.
    if (monitoring_)
        monitoring_->setProgramDirectory(inventoryTargets(*rootComputerGroup(), routerConfig(), displayName()), filePath());
    emit sig_addressBookChanged(value);
}

//--------------------------------------------------------------------------------------------------
void AddressBookTab::updateHealthToolTip()
{
    ui.tree_computer->headerItem()->setToolTip(ComputerItem::COLUMN_INDEX_HEALTH,
        tr("Tools > %1. Older results show their original collection time.").arg(tr("Computer diagnostics")));
}

void AddressBookTab::retranslateUi()
{
    ui.retranslateUi(this);
    updateHealthToolTip();
    if (diagnostic_tabs_) {
        diagnostic_tabs_->setTabText(diagnostic_tabs_->indexOf(ui.tree_computer), tr("Computers"));
        diagnostic_tabs_->setTabText(diagnostic_tabs_->indexOf(diagnostics_), tr("Computer diagnostics"));
        if (statistics_) diagnostic_tabs_->setTabText(diagnostic_tabs_->indexOf(statistics_), tr("Statistics"));
        if (network_resources_) diagnostic_tabs_->setTabText(diagnostic_tabs_->indexOf(network_resources_), tr("Network resources"));
        if (network_diagnostics_) diagnostic_tabs_->setTabText(diagnostic_tabs_->indexOf(network_diagnostics_), tr("Network diagnostics"));
    }

    ComputerGroupItem* root_item = rootComputerGroupItem();
    if (root_item)
        root_item->updateItem();

    QTreeWidgetItem* current = ui.tree_group->currentItem();
    if (current)
        updateComputerList(static_cast<ComputerGroupItem*>(current));
}

//--------------------------------------------------------------------------------------------------
quint32 AddressBookTab::hiddenLiveColumns() const
{
    if (!live_visible_) return live_hidden_;
    quint32 hidden = 0;
    for (int i = ComputerItem::COLUMN_INDEX_WAN_RX; i <= ComputerItem::COLUMN_INDEX_PRIVATE_PROCESS; ++i)
        if (ui.tree_computer->isColumnHidden(i))
            hidden |= 1u << (i - ComputerItem::COLUMN_INDEX_WAN_RX);
    return hidden;
}

void AddressBookTab::showLiveColumns(bool visible)
{
    live_hidden_ = hiddenLiveColumns();
    live_visible_ = visible;
    wan_summary_->clear();
    wan_summary_->setToolTip(QString());
    ui.tree_computer->setProperty("liveColumns", visible);
    for (int i = ComputerItem::COLUMN_INDEX_WAN_RX; i <= ComputerItem::COLUMN_INDEX_PRIVATE_PROCESS; ++i)
        ui.tree_computer->setColumnHidden(i, !visible || (live_hidden_ & (1u << (i - ComputerItem::COLUMN_INDEX_WAN_RX))));
}

QByteArray AddressBookTab::saveState()
{
    QByteArray buffer;

    {
        QDataStream stream(&buffer, QIODevice::WriteOnly);
        stream.setVersion(QDataStream::Qt_5_12);

        stream << ui.tree_computer->header()->saveState();
        stream << ui.splitter->saveState();
        stream << hiddenLiveColumns() << kLiveColumnLayoutVersion;
    }

    return buffer;
}

//--------------------------------------------------------------------------------------------------
void AddressBookTab::restoreState(const QByteArray& state)
{
    QSettings settings;
    const bool compact_migration = !settings.value(QStringLiteral("Computers/compact-columns-v3"), false).toBool();
    QDataStream stream(state);
    stream.setVersion(QDataStream::Qt_5_12);

    QByteArray columns_state;
    QByteArray splitter_state;

    stream >> columns_state;
    stream >> splitter_state;

    if (!columns_state.isEmpty())
    {
        ui.tree_computer->header()->restoreState(columns_state);
        ui.tree_computer->header()->setStretchLastSection(false);
    }

    if (!splitter_state.isEmpty())
    {
        ui.splitter->restoreState(splitter_state);
        const auto sizes = ui.splitter->sizes();
        if (sizes.size() == 2 && compact_migration && sizes[0] <= 150)
            ui.splitter->setSizes({220, qMax(500, width() - 220)});
    }
    else
    {
        QList<int> sizes;
        sizes.push_back(220);
        sizes.push_back(qMax(500, width() - 220));
        ui.splitter->setSizes(sizes);
    }
    auto* header = ui.tree_computer->header();
    header->setStretchLastSection(false);
    if (compact_migration) {
        const int widths[] = {230, 85, 180, 135, 135, 90, 135, 145, 65, 170, 120, 45, 190, 90, 125, 115, 115, 150};
        for (int i = 0; i < 18; ++i) ui.tree_computer->setColumnWidth(i, widths[i]);
        settings.setValue(QStringLiteral("Computers/compact-columns-v3"), true);
    }
    if (!stream.atEnd()) {
        stream >> live_hidden_;
        // 4964 saved the network block beside Address / ID. Move it only once,
        // retaining widths, hidden sections and subsequent manual reordering.
        quint8 layout_version = 0;
        if (!stream.atEnd()) stream >> layout_version;
        if (layout_version < kLiveColumnLayoutVersion) {
            for (int i = ComputerItem::COLUMN_INDEX_WAN_RX; i <= ComputerItem::COLUMN_INDEX_PRIVATE_PROCESS; ++i)
                header->moveSection(header->visualIndex(i), header->count() - 1);
        }
    } else {
        // New layouts and layouts predating live monitoring already append these columns.
        const auto fm = header->fontMetrics();
        const int rate_width = fm.horizontalAdvance(QStringLiteral("1 023.9 MB/s*")) + 12;
        for (int i = ComputerItem::COLUMN_INDEX_WAN_RX; i <= ComputerItem::COLUMN_INDEX_PRIVATE_PROCESS; ++i) {
            const bool process = i == ComputerItem::COLUMN_INDEX_WAN_PROCESS ||
                                 i == ComputerItem::COLUMN_INDEX_LAN_PROCESS ||
                                 i == ComputerItem::COLUMN_INDEX_PRIVATE_PROCESS;
            header->resizeSection(i, qMax(fm.horizontalAdvance(ui.tree_computer->headerItem()->text(i)) + 24,
                                          process ? fm.horizontalAdvance(QStringLiteral("aspia_host_service.exe")) + 12 : rate_width));
        }
        for (int i : {ComputerItem::COLUMN_INDEX_RX, ComputerItem::COLUMN_INDEX_TX})
            if (header->sectionSize(i) == 115) header->resizeSection(i, rate_width);
        if (header->sectionSize(ComputerItem::COLUMN_INDEX_IDLE) == 190)
            header->resizeSection(ComputerItem::COLUMN_INDEX_IDLE, fm.horizontalAdvance(tr("No activity - 23 h. 59 min.")) + 10);
    }
    for (int i = ComputerItem::COLUMN_INDEX_WAN_RX; i <= ComputerItem::COLUMN_INDEX_PRIVATE_PROCESS; ++i)
        ui.tree_computer->headerItem()->setToolTip(i, tr("Latest 5 s sample. Hover a value for the one-minute average and directional leaders."));
    showLiveColumns(monitoring_ && monitoring_->isEnabled());
}

//--------------------------------------------------------------------------------------------------
void AddressBookTab::updateComputerList(ComputerGroupItem* computer_group)
{
    if (wan_summary_) {
        wan_summary_->clear();
        wan_summary_->setToolTip(QString());
    }
    auto* previous_current = currentComputer();
    const auto* current_computer = previous_current ? previous_current->computer() : nullptr;
    const int current_column = qMax(0, ui.tree_computer->currentColumn());
    QSet<const proto::address_book::Computer*> selected;
    for (auto* row : ui.tree_computer->selectedItems())
        if (auto* item = dynamic_cast<ComputerItem*>(row)) selected.insert(item->computer());
    auto* first = ui.tree_computer->topLevelItemCount() ?
        static_cast<ComputerItem*>(ui.tree_computer->topLevelItem(0)) : nullptr;
    const bool same_group = first && first->parentComputerGroupItem() == computer_group;
    const int vertical = ui.tree_computer->verticalScrollBar()->value();
    const int horizontal = ui.tree_computer->horizontalScrollBar()->value();
    const QSignalBlocker blocker(ui.tree_computer);
    const ScopedComputerSortPause sort_pause(ui.tree_computer);
    stopOnlineChecker();

    for (int i = ui.tree_computer->topLevelItemCount() - 1; i >= 0; --i)
        std::unique_ptr<QTreeWidgetItem> item_deleter(ui.tree_computer->takeTopLevelItem(i));

    ui.tree_computer->addTopLevelItems(computer_group->ComputerList());
    for (int i = 0; i < ui.tree_computer->topLevelItemCount(); ++i) {
        auto* item = static_cast<ComputerItem*>(ui.tree_computer->topLevelItem(i));
        const auto cached = presence_.constFind(presenceKey(item));
        if (cached != presence_.cend() && cached->fresh()) showPresence(item, cached.value());
    }
    refreshToolTargets();
    updateDiagnosticIcons();
    for (int i = 0; i < ui.tree_computer->topLevelItemCount(); ++i) {
        auto* item = static_cast<ComputerItem*>(ui.tree_computer->topLevelItem(i));
        if (item->computer() == current_computer)
            ui.tree_computer->setCurrentItem(item, current_column, QItemSelectionModel::NoUpdate);
        item->setSelected(selected.contains(item->computer()));
    }
    if (same_group) ui.tree_computer->verticalScrollBar()->setValue(vertical);
    ui.tree_computer->horizontalScrollBar()->setValue(horizontal);
}

//--------------------------------------------------------------------------------------------------
bool AddressBookTab::saveToFile(const QString& file_path)
{
    LOG(LS_INFO) << "Save address book to file: '" << file_path.toStdString() << "'";

    std::string serialized_data = data_.SerializeAsString();
    std::unique_ptr<base::DataCryptor> cryptor;

    switch (file_.encryption_type())
    {
        case proto::address_book::ENCRYPTION_TYPE_NONE:
            cryptor = std::make_unique<base::DataCryptorFake>();
            break;

        case proto::address_book::ENCRYPTION_TYPE_CHACHA20_POLY1305:
            cryptor = std::make_unique<base::DataCryptorChaCha20Poly1305>(key_);
            break;

        default:
            LOG(LS_FATAL) << "Unknown encryption type: " << file_.encryption_type();
            return false;
    }

    std::string encrypted_data;
    CHECK(cryptor->encrypt(serialized_data, &encrypted_data));
    base::memZero(&serialized_data);

    file_.set_data(std::move(encrypted_data));

    QString path = file_path;
    if (path.isEmpty())
    {
        LOG(LS_INFO) << "File path is empty. Show dialog to save file";
        Settings settings;

        path = QFileDialog::getSaveFileName(this,
                                            tr("Save Address Book"),
                                            settings.lastDirectory(),
                                            tr("Aspia Address Book (*.aab)"));
        if (path.isEmpty())
        {
            LOG(LS_INFO) << "File path not selected";
            return false;
        }

        LOG(LS_INFO) << "Selected file path: " << path.toStdString();
        settings.setLastDirectory(QFileInfo(path).absolutePath());
    }

    QFile file(path);
    if (!file.open(QIODevice::WriteOnly))
    {
        LOG(LS_ERROR) << "Unable to open file for write";
        showSaveError(this, tr("Unable to create or open address book file."));
        return false;
    }

    base::ByteArray buffer = base::serialize(file_);

    int64_t bytes_written = file.write(
        reinterpret_cast<const char*>(buffer.data()), static_cast<qint64>(buffer.size()));

    base::memZero(buffer.data(), buffer.size());

    if (bytes_written != static_cast<int64_t>(buffer.size()))
    {
        LOG(LS_ERROR) << "Unable to write file: " << file.errorString().toStdString();
        showSaveError(this, tr("Unable to write address book file."));
        return false;
    }

    file_path_ = path;

    LOG(LS_INFO) << "Address book saved";
    setChanged(false);
    return true;
}

//--------------------------------------------------------------------------------------------------
ComputerGroupItem* AddressBookTab::rootComputerGroupItem()
{
    ComputerGroupItem* root_item = nullptr;

    for (int i = 0; i < ui.tree_group->topLevelItemCount(); ++i)
    {
        root_item = dynamic_cast<ComputerGroupItem*>(ui.tree_group->topLevelItem(i));
        if (root_item)
            break;
    }

    return root_item;
}

//--------------------------------------------------------------------------------------------------
// static
QString AddressBookTab::parentName(ComputerGroupItem* item)
{
    if (!item->parent())
        return tr("Root Group");

    return QString::fromStdString(item->computerGroup()->name());
}

//--------------------------------------------------------------------------------------------------
// static
void AddressBookTab::showOpenError(QWidget* parent, const QString& message)
{
    QMessageBox dialog(parent);

    dialog.setIcon(QMessageBox::Warning);
    dialog.setWindowTitle(tr("Warning"));
    dialog.setInformativeText(message);
    dialog.setText(tr("Could not open address book"));
    dialog.setStandardButtons(QMessageBox::Ok);

    dialog.exec();
}

//--------------------------------------------------------------------------------------------------
// static
void AddressBookTab::showSaveError(QWidget* parent, const QString& message)
{
    QMessageBox dialog(parent);

    dialog.setIcon(QMessageBox::Warning);
    dialog.setWindowTitle(tr("Warning"));
    dialog.setInformativeText(message);
    dialog.setText(tr("Failed to save address book"));
    dialog.setStandardButtons(QMessageBox::Ok);

    dialog.exec();
}

} // namespace console
