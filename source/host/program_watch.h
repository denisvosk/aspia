// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef HOST_PROGRAM_WATCH_H
#define HOST_PROGRAM_WATCH_H
#include "proto/system_info.pb.h"
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <algorithm>


namespace host::traffic {
using Watch=proto::system_info::NetworkWatch;
inline bool validWatch(const Watch& w) {
    const auto valid=[](const auto& x){return x.size()==32;};
    return w.families()<=63 && w.sha256_size()<=48 && w.name_keys_size()<=48 &&
        std::all_of(w.sha256().begin(),w.sha256().end(),valid) &&
        std::all_of(w.name_keys().begin(),w.name_keys().end(),valid);
}
// Called only on the monitoring worker, below a locally pinned directory.
// Only the known, validated selectors are carried across a service restart.
class ProgramWatch {
    QByteArray saved_;
    bool loaded_=false;
    static QByteArray encode(const Watch& input) {
        Watch clean;
        clean.set_persist(true);clean.set_families(input.families());
        for(const auto& digest:input.sha256())clean.add_sha256(digest);
        for(const auto& key:input.name_keys())clean.add_name_keys(key);
        return QByteArray("APW1",4)+QByteArray::fromStdString(clean.SerializeAsString());
    }
public:
    template<class Decode>
    bool load(const QString& path,Decode decode,Watch& watch) {
        if(path.isEmpty() || loaded_)return false;
        loaded_=true;
        QFileInfo info(path);
        if(!info.isFile() || info.isSymLink() || info.size()>16384)return false;
        QFile in(path);
        if(!in.open(QIODevice::ReadOnly))return false;
        auto bytes=decode(in.read(16385));
        if(bytes.size()<5 || bytes.size()>4096 || !bytes.startsWith("APW1") ||
           !watch.ParseFromArray(bytes.constData()+4,bytes.size()-4) ||
           !watch.persist() || !validWatch(watch))return false;
        saved_=encode(watch);
        return true;
    }
    template<class Encode>
    bool save(const QString& path,Encode encodeProtected,const Watch& watch) {
        if(path.isEmpty() || !watch.persist() || !validWatch(watch))return false;
        const auto plain=encode(watch);
        const QFileInfo info(path);
        if(info.isSymLink())return false;
        if(plain==saved_ && info.isFile())return true;
        const auto bytes=encodeProtected(plain);
        if(bytes.isEmpty() || bytes.size()>16384)return false;
        QSaveFile out(path);
        if(!out.open(QIODevice::WriteOnly) || out.write(bytes)!=bytes.size() || !out.commit())return false;
        loaded_=true;saved_=plain;
        return true;
    }
};
}
#endif
