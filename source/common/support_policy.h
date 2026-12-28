// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "proto/system_info.pb.h"
#include "common/support_flow.h"
#include <QDateTime>
#include <QRegularExpression>
#include <map>
#include <tuple>

namespace common::support {
using Event = proto::system_info::MonitoringEvent;
using Obs = proto::system_info::SupportObservation;
using State = proto::system_info::SupportState;
using Change = proto::system_info::SupportPolicyChange;
constexpr unsigned all = 63;
inline unsigned productBit(Obs::Product p)
{
    switch(p) {
        case Obs::ANYDESK: return 1;
        case Obs::RUSTDESK: return 2;
        case Obs::TEAMVIEWER: return 4;
        case Obs::RUDESKTOP: return 8;
        case Obs::KONTUR: return 16;
        case Obs::RUDESK: return 32;
        default: return 0;
    }
}

inline bool validChange(const State& old, const Change& change, bool local)
{
    return !old.settings_error() && (local || old.manageable()) &&
        old.revision().size() == 16 && change.expected_revision() == old.revision() &&
        !(change.block_mask() & ~all) && (!change.filter_enabled() || change.block_mask());
}

inline Obs::Product productForBit(unsigned bit)
{
    for(auto p:{Obs::ANYDESK,Obs::RUSTDESK,Obs::TEAMVIEWER,Obs::RUDESKTOP,Obs::KONTUR,Obs::RUDESK})
        if(productBit(p)==bit) return p;
    return Obs::OTHER;
}
inline Obs::Product identify(const QString& name)
{
    return productForBit(support_flow::identify(name.toLower().toStdWString()));
}

// Parse only known incoming formats. Never forward a raw line, remote display
// name, token, or any unrelated information from a third-party log.
inline Event incoming(Obs::Product product, const QByteArray& line)
{
    Event result;
    if (line.isEmpty() || line.size() > 1024 || line.contains('\0')) return result;
    QString stamp, id;
    const auto text = QString::fromUtf8(line).trimmed();
    if (product == Obs::ANYDESK) {
        static const QRegularExpression re(QStringLiteral(
            R"(^Incoming\s+(\d{4}-\d\d-\d\d, \d\d:\d\d)\s+([A-Za-z]+)\s+([0-9]{5,15})(?:\s+.*)?$)"));
        auto m = re.match(text);
        if (!m.hasMatch()) return result;
        stamp = m.captured(1); id = m.captured(3);
        if (!QDateTime::fromString(stamp, QStringLiteral("yyyy-MM-dd, HH:mm")).isValid()) return result;
        const QString how = m.captured(2);
        result.set_kind(how == QStringLiteral("User") || how == QStringLiteral("Passwd") ||
                        how == QStringLiteral("Token") ? Event::SUPPORT_ACCEPTED : Event::SUPPORT_REQUEST);
    } else if (product == Obs::TEAMVIEWER) {
        const auto cols = text.split(QLatin1Char('\t'));
        static const QRegularExpression number(QStringLiteral("^[0-9]{5,15}$"));
        if (cols.size() < 5 || !number.match(cols[0]).hasMatch()) return result;
        const QString fmt = QStringLiteral("dd-MM-yyyy HH:mm:ss");
        stamp = cols[2]; id = cols[0];
        auto start = QDateTime::fromString(stamp,fmt), end = QDateTime::fromString(cols[3],fmt);
        if (!start.isValid() || !end.isValid() || start > end ||
            !cols.contains(QStringLiteral("RemoteControl"))) return result;
        start.setTimeSpec(Qt::UTC);
        end.setTimeSpec(Qt::UTC);
        result.set_duration_s(start.secsTo(end));
        result.set_exact_end(true);
        result.set_kind(Event::SUPPORT_ACCEPTED);
    } else return result;
    auto* s = result.mutable_support();
    s->set_product(product); s->set_peer_id(id.toStdString()); s->set_log_time(stamp.toStdString());
    return result;
}

// One row per process and local/remote port pair. Polls are
// observations, never proof of a person connecting or disconnecting.
using Key = std::tuple<int, unsigned, unsigned, std::string, unsigned, unsigned>;
using Snapshot = std::map<Key, Obs>;
class Transitions {
public:
    void discardTcp() {
        for(auto it=previous_.begin();it!=previous_.end();) {
            if(it->second.product()!=Obs::RDP)it=previous_.erase(it);
            else ++it;
        }
    }
    template<class Emit> void update(Snapshot now, bool complete, Emit publish)
    {
        if (!complete) {
            if (!gap_) { Event e; e.set_kind(Event::SUPPORT_GAP); publish(e); }
            gap_ = true;
            previous_.clear();
            return;
        }
        gap_ = false;
        auto event = [&](const auto& pair, bool start) {
            Event e;
            e.set_session_id(std::get<2>(pair.first));
            *e.mutable_support() = pair.second;
            if (pair.second.product() == Obs::RDP)
                e.set_kind(start ? Event::SUPPORT_RDP_SEEN : Event::SUPPORT_RDP_GONE);
            else e.set_kind(start ? Event::SUPPORT_TCP_SEEN : Event::SUPPORT_TCP_GONE);
            publish(e);
        };
        for (auto& pair : previous_) if (!now.count(pair.first)) event(pair, false);
        for (auto& pair : now) if (!previous_.count(pair.first)) event(pair, true);
        previous_ = std::move(now);
    }
private:
    Snapshot previous_;
    bool gap_ = false;
};
} // namespace common::support
