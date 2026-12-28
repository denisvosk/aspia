// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#include "console/monitoring_archive.h"
#include "common/monitor_journal.h"
#include "base/crypto/os_crypt.h"
#include "build/build_config.h"
#include "base/task_runner.h"
#include "qt_base/application.h"
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QLockFile>
#include <QStandardPaths>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
namespace console {
namespace {
using Report=proto::system_info::MonitoringReport;
QByteArray protectArchive(const QByteArray& data) {
    std::string result;
    return base::OSCrypt::encryptString(std::string_view(data.constData(),size_t(data.size())),&result)?QByteArray::fromStdString(result):QByteArray();
}
QByteArray unprotectArchive(const QByteArray& data) {
    std::string result;
    return base::OSCrypt::decryptString(std::string_view(data.constData(),size_t(data.size())),&result)?QByteArray::fromStdString(result):QByteArray();
}
void put(QByteArray& out,quint64 value,int bytes){for(int i=0;i<bytes;++i)out.append(char(value>>(i*8)));}
quint64 get(const QByteArray& in,int offset,int bytes){quint64 value=0;for(int i=0;i<bytes;++i)value|=quint64(quint8(in[offset+i]))<<(i*8);return value;}
QByteArray encode(const QString& scope,const Report& report,qint64 from,const QString& generation) {
    const auto key=scope.toLatin1();const auto bytes=QByteArray::fromStdString(report.SerializeAsString());
    if(!monitoring_archive_detail::validHex(scope,64)||!monitoring_archive_detail::validHex(generation,32)||bytes.size()>272*1024)return {};
    QByteArray out("AMR2",4);put(out,quint64(from),8);put(out,quint32(bytes.size()),4);out+=key;out+=generation.toLatin1();out+=bytes;
    return qCompress(out,3);
}
bool decode(const QByteArray& compressed,QString* scope,Report* report,qint64* from,QString* generation) {
    if(compressed.size()<4)return false;
    quint32 expected=0;for(int i=0;i<4;++i)expected=(expected<<8)|quint8(compressed[i]);
    if(expected<80||expected>280*1024)return false;
    const auto data=qUncompress(compressed);
    const bool legacy=data.left(4)==QByteArray("AMR1",4);
    const int header=legacy?80:112;
    if(data.size()!=int(expected)||data.size()<header||(!legacy&&data.left(4)!=QByteArray("AMR2",4))||get(data,12,4)!=quint64(data.size()-header))return false;
    *generation=legacy?QString(32,QLatin1Char('0')):QString::fromLatin1(data.mid(80,32));
    if(!monitoring_archive_detail::validHex(*generation,32))return false;
    const auto key=data.mid(16,64);for(char c:key)if(!((c>='0'&&c<='9')||(c>='a'&&c<='f')))return false;
    if(!report->ParseFromArray(data.constData()+header,data.size()-header)||report->records_size()>256||
       report->status()!=Report::SUCCESS||report->journal_id().size()>128||report->current().sessions_size()>64)return false;
    for(const auto& r:report->records())if(!r.seq()||r.sample().sessions_size()>64||r.sample().network_size()>64||r.event().connection_id().size()>256)return false;
    *scope=QString::fromLatin1(key);*from=qint64(get(data,4,8));return true;
}
}
struct MonitoringArchive::State {
    struct Work{QString scope;Report report;qint64 from;size_t bytes;QString generation;};
    QString directory;
    std::atomic_bool alive{true};
    std::mutex mutex;std::condition_variable wake;
    bool stopping=false;size_t queued_bytes=0;int callbacks=0;
    std::deque<Work> queue;
    std::shared_ptr<base::TaskRunner> runner;
    Restore restore;Ready ready;
};
MonitoringArchive::MonitoringArchive(Restore restore,Ready ready):state_(std::make_shared<State>()) {
    state_->runner=qt_base::Application::uiTaskRunner();state_->restore=std::move(restore);state_->ready=std::move(ready);
    const QString base=QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    const QString directory=base.isEmpty()?QString():base+QStringLiteral("/monitor-history");
    state_->directory=directory;
    const auto state=state_;
    try { worker_=std::thread([state,directory](){
      try {
        auto post=[state](std::function<void()> callback){
            {std::unique_lock<std::mutex>lock(state->mutex);state->wake.wait(lock,[&](){return state->stopping||state->callbacks<8;});if(state->stopping)return false;++state->callbacks;}
            state->runner->postTask([state,callback=std::move(callback)](){
                if(state->alive)callback();
                {std::lock_guard<std::mutex>lock(state->mutex);--state->callbacks;}state->wake.notify_all();
            });return true;
        };
#if defined(OS_WIN)
        const bool directory_ready=!directory.isEmpty()&&QDir().mkpath(directory)&&!QFileInfo(directory).isSymLink();
#else
        // OSCrypt is a plaintext placeholder on these desktop platforms. Never persist this data there.
        const bool directory_ready=false;
#endif
        QLockFile lock(directory+QStringLiteral("/console.lock"));lock.setStaleLockTime(0);
        std::unique_ptr<common::MonitorJournal> journal;
        if(directory_ready&&lock.tryLock(0)) {
            journal=std::make_unique<common::MonitorJournal>(directory,protectArchive,unprotectArchive,128ULL*1024*1024,35);
            if(!journal->open())journal.reset();
        }
        if(journal) {
            quint64 cursor=0;
            do {
                if(!state->alive)return;
                const auto page=journal->read(cursor,QDateTime::currentSecsSinceEpoch()-35*86400,128,512*1024);
                for(const auto& record:page.records) {
                    QString scope,generation,current;Report report;qint64 from=0;
                    if(decode(record.payload,&scope,&report,&from,&generation)&&
                       monitoring_archive_detail::generation(directory,scope,&current)&&current==generation) {
                        if(page.gap)report.set_gap(true);
                        if(!post([state,scope,report=std::move(report),from,generation,directory](){
                            QString current;
                            if(monitoring_archive_detail::generation(directory,scope,&current)&&current==generation)
                                state->restore(scope,report,from);
                        }))return;
                    }
                }
                if(!page.more||page.next<=cursor)break;cursor=page.next;
            }while(true);
        }
        if(!post([state,healthy=bool(journal)](){state->ready(healthy);}))return;
        while(true) {
            State::Work work;
            {std::unique_lock<std::mutex>guard(state->mutex);state->wake.wait(guard,[&](){return state->stopping||!state->queue.empty();});
                if(state->stopping)break;work=std::move(state->queue.front());state->queue.pop_front();state->queued_bytes-=work.bytes;}
            if(!journal)continue;
            QString current;
            if(!monitoring_archive_detail::generation(directory,work.scope,&current)||current!=work.generation)continue;
            // Independent compressed pages keep writes small. Cursor only advances with stored data.
            int first=0;
            do {
                int count=std::min(128,work.report.records_size()-first);bool saved=false;
                do {
                    Report part=work.report;part.clear_records();part.clear_current();
                    for(int i=0;i<count;++i)*part.add_records()=work.report.records(first+i);
                    if(count)part.set_next_seq(part.records(count-1).seq());
                    const auto payload=encode(work.scope,part,work.from,work.generation);
                    if(!payload.isEmpty()&&payload.size()<=48*1024) {
                        const qint64 utc=QDateTime::currentSecsSinceEpoch(); // One skewed PC must not expire archives for other PCs.
                        saved=journal->append(utc,payload);break;
                    }
                    if(count<=1)break;count/=2;
                }while(true);
                if(!saved){journal.reset();post([state](){state->ready(false);});break;}first+=count;
                if(!count)break;
            }while(first<work.report.records_size());
        }
      } catch (...) {
        {std::lock_guard<std::mutex> guard(state->mutex);state->stopping=true;state->queue.clear();state->queued_bytes=0;}
        state->wake.notify_all();
        // The archive is optional. Never let storage/allocation errors terminate the Console.
        try { state->runner->postTask([state](){if(state->alive)state->ready(false);}); } catch (...) {}
      }
    }); } catch (...) {
        {std::lock_guard<std::mutex> guard(state->mutex);state->stopping=true;}
        state->ready(false);
    }
}
MonitoringArchive::~MonitoringArchive(){state_->alive=false;{std::lock_guard<std::mutex>lock(state_->mutex);state_->stopping=true;}state_->wake.notify_all();if(worker_.joinable())worker_.join();}
bool MonitoringArchive::append(QString scope,Report report,qint64 from) {
    const size_t bytes=report.ByteSizeLong();if(bytes>272*1024)return false;
    QString generation;
    if(!monitoring_archive_detail::generation(state_->directory,scope,&generation))return false;
    std::lock_guard<std::mutex>lock(state_->mutex);
    if(state_->stopping||state_->queued_bytes+bytes>4*1024*1024||state_->queue.size()>=128)return false;
    state_->queued_bytes+=bytes;state_->queue.push_back({std::move(scope),std::move(report),from,bytes,std::move(generation)});state_->wake.notify_one();return true;
}
bool MonitoringArchive::revoke(const QString& scope) {
    // Persist before returning, so closing the Console cannot lose revocation.
    const bool saved=monitoring_archive_detail::revoke(state_->directory,scope);
    std::lock_guard<std::mutex> lock(state_->mutex);
    for(auto i=state_->queue.begin();i!=state_->queue.end();) {
        if(i->scope==scope){state_->queued_bytes-=i->bytes;i=state_->queue.erase(i);}else ++i;
    }
    return saved;
}

}
