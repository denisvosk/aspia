// Copyright (C) 2026 Aspia+ contributors. GPL-3.0-or-later.
#include "client/ui/recent_connections_settings.h"
#include <gtest/gtest.h>
#include <QFile>
#include <QTemporaryDir>

TEST(SavedConnections, RoundTripStoresOnlyConnectionPointFields)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("client.ini"));
    const client::RecentConnections entries = {
        {"router:v1:example", "42", "operator", false},
        {"direct:v1", "pc.example:8050", "user", false},
        {"router:v1:example", "71", "", true}
    };
    {
        QSettings settings(path, QSettings::IniFormat);
        client::writeRecentConnections(settings, entries);
        settings.sync();
        ASSERT_EQ(settings.status(), QSettings::NoError);
        const auto saved = settings.value(QStringLiteral("RecentConnectionsV1")).toList();
        ASSERT_EQ(saved.size(), 3);
        for (const auto& row : saved)
        {
            const auto map = row.toMap();
            EXPECT_EQ(map.size(), 4);
            EXPECT_TRUE(map.contains(QStringLiteral("scope")));
            EXPECT_TRUE(map.contains(QStringLiteral("address")));
            EXPECT_TRUE(map.contains(QStringLiteral("username")));
            EXPECT_TRUE(map.contains(QStringLiteral("oneTimePassword")));
        }
    }
    QSettings reopened(path, QSettings::IniFormat);
    EXPECT_EQ(client::readRecentConnections(reopened), entries);
    client::writeRecentConnections(reopened, {});
    reopened.sync();
    EXPECT_TRUE(client::readRecentConnections(reopened).empty());
}

TEST(SavedConnections, UnknownFieldsDoNotBecomePersistedCredentials)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("client.ini"));
    QSettings settings(path, QSettings::IniFormat);
    QVariantMap imported;
    imported.insert(QStringLiteral("scope"), QStringLiteral("direct:v1"));
    imported.insert(QStringLiteral("address"), QStringLiteral("pc.example"));
    imported.insert(QStringLiteral("username"), QStringLiteral("operator"));
    imported.insert(QStringLiteral("password"), QStringLiteral("DO_NOT_PERSIST_TEST_SECRET"));
    imported.insert(QStringLiteral("lastConnected"), QStringLiteral("PRIVATE_TEST_DATE"));
    settings.setValue(QStringLiteral("RecentConnectionsV1"), QVariantList{imported});
    auto entries = client::readRecentConnections(settings);
    ASSERT_EQ(entries.size(), 1u);
    client::writeRecentConnections(settings, entries);
    settings.sync();
    QFile file(path);
    ASSERT_TRUE(file.open(QIODevice::ReadOnly));
    const auto bytes = file.readAll();
    EXPECT_FALSE(bytes.contains("DO_NOT_PERSIST_TEST_SECRET"));
    EXPECT_FALSE(bytes.contains("PRIVATE_TEST_DATE"));
}
