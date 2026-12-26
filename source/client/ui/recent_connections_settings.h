// Copyright (C) 2026 Aspia+ contributors. GPL-3.0-or-later.
#ifndef CLIENT_UI_RECENT_CONNECTIONS_SETTINGS_H
#define CLIENT_UI_RECENT_CONNECTIONS_SETTINGS_H
#include "client/recent_connections.h"
#include <QSettings>
#include <QVariant>
namespace client {
inline RecentConnections readRecentConnections(const QSettings& settings)
{
    RecentConnections result;
    const QVariantList saved = settings.value(QStringLiteral("RecentConnectionsV1")).toList().mid(0, static_cast<int>(kRecentConnectionLimit));
    // Rebuild through the same bounded validator; never deserialize a Config or credentials.
    for (auto it = saved.crbegin(); it != saved.crend(); ++it)
    {
        const QVariantMap row = it->toMap();
        RecentConnection entry;
        entry.scope = row.value(QStringLiteral("scope")).toString().toStdString();
        entry.address = row.value(QStringLiteral("address")).toString().toStdString();
        entry.username = row.value(QStringLiteral("username")).toString().toStdString();
        entry.one_time_password = row.value(QStringLiteral("oneTimePassword")).toBool();
        rememberRecentConnection(&result, entry);
    }
    return result;
}

inline void writeRecentConnections(QSettings& settings, const RecentConnections& entries)
{
    QVariantList saved;
    for (const auto& entry : entries)
    {
        if (!validRecentConnection(entry))
            continue;
        QVariantMap row;
        row.insert(QStringLiteral("scope"), QString::fromStdString(entry.scope));
        row.insert(QStringLiteral("address"), QString::fromStdString(entry.address));
        row.insert(QStringLiteral("username"), QString::fromStdString(entry.username));
        row.insert(QStringLiteral("oneTimePassword"), entry.one_time_password);
        saved.append(row);
        if (saved.size() == static_cast<int>(kRecentConnectionLimit))
            break;
    }
    settings.setValue(QStringLiteral("RecentConnectionsV1"), saved);
}

} // namespace client
#endif
