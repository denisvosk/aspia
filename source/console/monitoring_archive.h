// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef CONSOLE_MONITORING_ARCHIVE_H
#define CONSOLE_MONITORING_ARCHIVE_H
#include "proto/system_info.pb.h"
#include <QString>
#include <functional>
#include <memory>
#include <thread>
namespace console {
class MonitoringArchive final {
public:
    using Restore=std::function<void(const QString&,const proto::system_info::MonitoringReport&,qint64)>;
    using Ready=std::function<void(bool)>;
    MonitoringArchive(Restore restore,Ready ready);
    ~MonitoringArchive();
    bool append(QString scope,proto::system_info::MonitoringReport report,qint64 from);
private:
    struct State;
    std::shared_ptr<State> state_;
    std::thread worker_;
};
}
#endif
