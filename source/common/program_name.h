// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef COMMON_PROGRAM_NAME_H
#define COMMON_PROGRAM_NAME_H
#include <QCryptographicHash>
#include <QString>

namespace common::program_name {
// PE metadata is a grouping hint, never a trust or access decision.
inline bool valid(const QString& name) {
    if(name.size()<=4 || name.size()>255 || !name.endsWith(QStringLiteral(".exe"),Qt::CaseInsensitive))return false;
    for(const auto c:name)
        if(c.unicode()<32 || QStringLiteral("\\/:*?\"<>|").contains(c) ||
           (c.unicode()>=0x202a && c.unicode()<=0x202e) ||
           (c.unicode()>=0x2066 && c.unicode()<=0x2069))return false;
    return true;
}
inline QByteArray key(const QString& name) {
    return valid(name)?QCryptographicHash::hash(name.toCaseFolded().toUtf8(),QCryptographicHash::Sha256):QByteArray();
}
}
#endif
