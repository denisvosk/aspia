// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef CONSOLE_TRAFFIC_METER_DISPLAY_H
#define CONSOLE_TRAFFIC_METER_DISPLAY_H
#include "proto/system_info.pb.h"
#include <QCoreApplication>
#include <QString>
#include <QStringList>

namespace console {
// The live view and export share a closed list. Never render a Host-supplied
// label or infer a session from the existence of a process or traffic.
template<class Visitor>
inline void visitTrafficTools(const proto::system_info::MonitoringMeter& meter, Visitor visit)
{
    if (!meter.tools_enabled()) return;
    static const char* const names[] = {
        "AnyDesk", "RustDesk", "TeamViewer", "RuDesktop", "Kontur", "RuDesk"
    };
    unsigned seen = 0;
    for (const auto& entry : meter.tool_traffic()) {
        const unsigned id = entry.tool();
        if (!id || id > sizeof(names) / sizeof(*names)) continue;
        if (!entry.present_samples() && !entry.rx_bytes() && !entry.tx_bytes()) continue;
        const unsigned bit = 1u << (id - 1);
        if (seen & bit) continue;
        seen |= bit;
        visit(entry, QString::fromLatin1(names[id - 1]));
    }
}

inline QString trafficMeterDisplay(const proto::system_info::MonitoringSnapshot& sample)
{
    const auto& meter = sample.meter();
    const auto& traffic = sample.traffic();
    const auto dash = QStringLiteral("\u2014");
    const auto sep = QStringLiteral("  |  ");
    const auto cpu = [&](bool known, quint32 milli) {
        return known && milli <= 100000 ? QString::number(milli / 1000., 'f', 3) + QLatin1Char('%') : dash;
    };
    const auto memory = [&](quint32 kib) {
        if (!kib) return dash;
        if (kib < 1024) return QCoreApplication::translate("TrafficMeter", "%1 KiB").arg(kib);
        return QCoreApplication::translate("TrafficMeter", "%1 MiB").arg(kib / 1024., 0, 'f', 1);
    };
    const auto rate = [&](quint64 bytes) {
        double n = double(bytes) * 1000. / traffic.observed_ms();
        int unit = 0;
        while (n >= 1024. && unit < 3) { n /= 1024.; ++unit; }
        const auto value = n > 0 && n < 0.001 ? QStringLiteral("<0.001") :
            QString::number(n, 'f', (n > 0 && n < 1) ? 3 : unit ? 1 : 0);
        switch (unit) {
            case 0: return QCoreApplication::translate("TrafficMeter", "%1 B/s").arg(value);
            case 1: return QCoreApplication::translate("TrafficMeter", "%1 KiB/s").arg(value);
            case 2: return QCoreApplication::translate("TrafficMeter", "%1 MiB/s").arg(value);
            default: return QCoreApplication::translate("TrafficMeter", "%1 GiB/s").arg(value);
        }
    };

    const bool pilot = sample.has_meter() ? meter.windivert() : traffic.windivert();
    const bool measured = sample.has_traffic() && traffic.observed_ms() &&
        traffic.observed_ms() <= sample.duration_ms() && pilot == traffic.windivert() &&
        (!sample.has_meter() || (meter.enabled() && meter.active() && !meter.win_error()));
    QString line;
    if (!sample.has_meter() && !measured) {
        line = QCoreApplication::translate("TrafficMeter", "Traffic meter: no data");
    } else {
        line = pilot ? QStringLiteral("WinDivert") : QStringLiteral("ETW");
        if (!sample.has_meter())
            line += sep + QCoreApplication::translate("TrafficMeter", "Meter load unavailable");
        else if (!meter.enabled())
            line += sep + QCoreApplication::translate("TrafficMeter", "Disabled");
        else if (meter.win_error())
            line += sep + QCoreApplication::translate("TrafficMeter", "Windows error %1").arg(meter.win_error());
        else if (!meter.active())
            line += sep + QCoreApplication::translate("TrafficMeter", "Starting");
        else {
            const auto load = cpu(meter.cpu_known(), meter.cpu_milli_percent());
            const auto ram = memory(meter.memory_kib());
            const auto count = measured ? QString::number(meter.events()) : dash;
            line += sep + (pilot ?
                QCoreApplication::translate("TrafficMeter", "Process CPU %1 | RAM %2 | Packets %3") :
                QCoreApplication::translate("TrafficMeter", "Thread CPU %1 | Buffers %2 | Events %3"))
                .arg(load, ram, count);
            if (!measured)
                line += sep + QCoreApplication::translate("TrafficMeter", "Waiting for sample");
        }
        if (meter.events_lost() || meter.buffers_lost())
            line += sep + QCoreApplication::translate("TrafficMeter", "Lost: %1 events, %2 buffers")
                .arg(meter.events_lost()).arg(meter.buffers_lost());
    }
    const auto system = sample.cpu_known() && sample.cpu_permille() <= 1000 ?
        QString::number(sample.cpu_permille() / 10., 'f', 1) + QLatin1Char('%') : dash;
    line += QLatin1Char('\n') + QCoreApplication::translate("TrafficMeter", "Host CPU %1 | RAM %2 | System CPU %3")
        .arg(cpu(meter.host_cpu_known(), meter.host_cpu_milli_percent()), memory(meter.host_memory_kib()), system);
    if (measured) {
        line += sep + QCoreApplication::translate("TrafficMeter", "RX+TX: LAN %1 | WAN %2 | Other private %3")
            .arg(rate(traffic.lan_bytes()), rate(traffic.wan_bytes()), rate(traffic.private_bytes()));
        if (traffic.incomplete() || traffic.observed_ms() < sample.duration_ms() ||
            meter.events_lost() || meter.buffers_lost())
            line += QCoreApplication::translate("TrafficMeter", " (partial)");
    }
    if (meter.tools_enabled()) {
        const bool partial = meter.tool_partial() || !meter.tool_samples() || !measured ||
            traffic.incomplete() || traffic.observed_ms() < sample.duration_ms() ||
            meter.events_lost() || meter.buffers_lost();
        QStringList tools;
        visitTrafficTools(meter, [&](const auto& item, const QString& name) {
            const auto speed = [&](quint64 bytes) {
                return measured && (bytes || !partial) ? rate(bytes) : dash;
            };
            tools.append(QStringLiteral("%1 %2 / %3").arg(name, speed(item.rx_bytes()), speed(item.tx_bytes())));
        });
        if (!tools.isEmpty()) {
            line += QLatin1Char('\n') + QCoreApplication::translate("TrafficMeter",
                "Tools (RX / TX): %1. This does not confirm a session.").arg(tools.join(QStringLiteral("; ")));
            if (partial) line += QCoreApplication::translate("TrafficMeter", " (partial)");
        } else if (partial) {
            line += QLatin1Char('\n') + QCoreApplication::translate("TrafficMeter", "Tool data incomplete.");
        }
    }
    return line;
}
} // namespace console
#endif
