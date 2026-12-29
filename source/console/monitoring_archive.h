// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef CONSOLE_MONITORING_ARCHIVE_H
#define CONSOLE_MONITORING_ARCHIVE_H
#include "proto/system_info.pb.h"
#include <QString>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QUuid>
#include <functional>
#include <memory>
#include <thread>
namespace base { struct TransferTotals; }
namespace client { struct RouterConfig; }
namespace console {
namespace monitoring_archive_detail {
// Scope names are opaque digests. A generation change makes older pages in the
// shared append-only journal unreadable by this scope without touching others.
inline bool validHex(const QString& text,int length) {
    if(text.size()!=length)return false;
    for(const QChar c:text)if(!((c>=QLatin1Char('0')&&c<=QLatin1Char('9'))||(c>=QLatin1Char('a')&&c<=QLatin1Char('f'))))return false;
    return true;
}
inline bool generation(const QString& directory,const QString& scope,QString* value) {
    if(!value||directory.isEmpty()||!validHex(scope,64)||QFileInfo(directory).isSymLink())return false;
    const QString path=QDir(directory).filePath(QStringLiteral("scope-")+scope+QStringLiteral(".epoch"));
    const QFileInfo info(path);if(info.isSymLink())return false;
    if(!info.exists()){*value=QString(32,QLatin1Char('0'));return true;}
    QFile file(path);if(!file.open(QIODevice::ReadOnly)||file.size()!=32)return false;
    const QString token=QString::fromLatin1(file.readAll());if(!validHex(token,32))return false;
    *value=token;return true;
}
inline bool revoke(const QString& directory,const QString& scope) {
    if(directory.isEmpty()||!validHex(scope,64)||QFileInfo(directory).isSymLink()||!QDir().mkpath(directory))return false;
    const QString path=QDir(directory).filePath(QStringLiteral("scope-")+scope+QStringLiteral(".epoch"));
    if(QFileInfo(path).isSymLink())return false;
    const QByteArray token=QUuid::createUuid().toString(QUuid::WithoutBraces).remove(QLatin1Char('-')).toLatin1();
    QSaveFile file(path);if(!file.open(QIODevice::WriteOnly))return false;
    file.setPermissions(QFileDevice::ReadOwner|QFileDevice::WriteOwner);
    return file.write(token)==token.size()&&file.commit();
}
}

class MonitoringArchive final {
public:
    using Restore=std::function<void(const QString&,const proto::system_info::MonitoringReport&,qint64)>;
    using Ready=std::function<void(bool)>;
    MonitoringArchive(Restore restore,Ready ready);
    ~MonitoringArchive();
    bool append(QString scope,proto::system_info::MonitoringReport report,qint64 from);
    bool revoke(const QString& scope);
    quint64 diskBytes() const;
    void checkReader(const client::RouterConfig&,const std::shared_ptr<base::TransferTotals>&,Ready);
    void cancelCheck();
private:
    struct Reader;
    std::shared_ptr<Reader> reader_;
    struct State;
    std::shared_ptr<State> state_;
    std::thread worker_;
};
}
#endif
