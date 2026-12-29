// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef COMMON_MONITOR_JOURNAL_H
#define COMMON_MONITOR_JOURNAL_H
#include "common/monitor_clock.h"
#include <QByteArray>
#include <QString>
#include <functional>
#include <memory>
#include <map>
#include <vector>
namespace common {
// Single-worker framed append-only journal. Codec must authenticate/protect each independent block.
// Readers never acknowledge/remove data. Header checksums detect damage, not hostile modification.
class MonitorJournal final {
public:
    using Codec = std::function<QByteArray(const QByteArray&)>;
    struct Record { quint64 seq = 0; qint64 utc = 0; QByteArray payload; };
    struct Page { std::vector<Record> records; quint64 next = 0; bool more = false, gap = false; };
    MonitorJournal(QString directory, Codec protect, Codec unprotect,
        quint64 maximum_bytes = 128ULL * 1024 * 1024, int retention_days = monitor_clock::kHostRetentionDays);
    ~MonitorJournal();
    bool open();
    QString identity() const { return identity_; }
    quint64 oldest() const;
    quint64 newest() const;
    bool append(qint64 utc, const QByteArray& payload, quint64* sequence = nullptr);
    Page read(quint64 after, qint64 from, size_t count = 256, size_t bytes = 256 * 1024,
              quint64 run_after = 0, qint64 run_from = 0);
    bool healthy() const { return healthy_; }
private:
    struct Entry { QString file; qint64 offset; quint32 size; quint64 seq; qint64 utc; };
    bool saveState();
    bool trim(qint64 now, quint64 incoming_bytes = 0);
    QString directory_, identity_, active_;
    Codec protect_, unprotect_;
    std::vector<Entry> index_;
    std::map<QString, qint64> segment_times_;
    quint64 next_ = 1, reserved_ = 1, maximum_bytes_;
    qint64 highest_time_ = 0, active_day_ = -1;
    int retention_days_;
    bool healthy_ = false, damaged_ = false;
};
}
#endif
