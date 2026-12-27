// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef CONSOLE_INVENTORY_CACHE_POLICY_H
#define CONSOLE_INVENTORY_CACHE_POLICY_H
#include "console/inventory_report.h"
#include <QCryptographicHash>
#include <QHash>
namespace console {
inline QString inventoryCacheScope(const QString& book,const std::optional<client::RouterConfig>& router) {
    if(book.isEmpty()||!router)return {};
    QByteArray identity=book.toUtf8();identity.append('\0');identity+=QString::fromStdU16String(router->address).toUtf8();
    identity.append('\0');identity+=QByteArray::number(router->port);identity.append('\0');identity+=QString::fromStdU16String(router->username).toUtf8();
    return QString::fromLatin1(QCryptographicHash::hash(identity,QCryptographicHash::Sha256).toHex());
}
class InventoryCachePending final {
public:
    bool restore(const QJsonObject& root,const QString& scope,const QVector<InventoryTarget>& targets) {
        clear();if(scope.isEmpty()||root.value(QStringLiteral("version")).toInt()!=2||root.value(QStringLiteral("scope")).toString()!=scope)return false;
        const auto entries=root.value(QStringLiteral("entries")).toObject();
        for(const auto& target:targets){const auto entry=entries.value(target.key).toObject();
            if(entry.value(QStringLiteral("summary")).isObject())snapshots_.insert(target.key,entry.value(QStringLiteral("summary")).toObject());
            if(entry.value(QStringLiteral("presence")).isObject())presence_.insert(target.key,entry.value(QStringLiteral("presence")).toObject());}
        return true;
    }
    QHash<QString,QJsonObject> snapshots(bool permissionConfirmed){if(!permissionConfirmed)return {};auto values=std::move(snapshots_);snapshots_.clear();return values;}
    QHash<QString,QJsonObject> presence(bool permissionConfirmed){if(!permissionConfirmed)return {};auto values=std::move(presence_);presence_.clear();return values;}
    void clear(){snapshots_.clear();presence_.clear();}
private:
    QHash<QString,QJsonObject> snapshots_,presence_;
};
}
#endif
