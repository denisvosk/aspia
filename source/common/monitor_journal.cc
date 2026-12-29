// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#include "common/monitor_journal.h"
#include "build/build_config.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QUuid>
#include <algorithm>
#include <limits>
#if defined(OS_WIN)
#include <Windows.h>
#include <io.h>
#else
#include <sys/stat.h>
#endif

namespace common {
namespace {
constexpr int kHeader = 40;
constexpr quint32 kMaxBlock = 64 * 1024;
constexpr qint64 kSegment = 2 * 1024 * 1024;
constexpr quint64 kMetadataReserve = 4096;
constexpr size_t kMaxEntries = 262144;
const QByteArray kMagic("ASPMON01", 8);

quint32 crc(const QByteArray& data)
{
    quint32 value = 0xffffffff;
    for (unsigned char c : data)
    {
        value ^= c;
        for (int i = 0; i < 8; ++i)
            value = (value >> 1) ^ ((0U - (value & 1U)) & 0xedb88320U);
    }
    return ~value;
}
void put(QByteArray& data, quint64 value, int bytes)
{
    for (int i = 0; i < bytes; ++i) data.append(char((value >> (i * 8)) & 255));
}
quint64 get(const QByteArray& data, int offset, int bytes)
{
    quint64 value = 0;
    for (int i = 0; i < bytes; ++i)
        value |= quint64(static_cast<unsigned char>(data[offset + i])) << (i * 8);
    return value;
}

bool segmentName(const QString& name)
{
    if (name.size() != 24 || !name.endsWith(QStringLiteral(".amj"))) return false;
    for (int i = 0; i < 20; ++i)
        if (name[i] < QLatin1Char('0') || name[i] > QLatin1Char('9')) return false;
    return true;
}

// Directory protection/pinning belongs to the service. These checks additionally reject
// pre-existing links and validate the object actually opened, not just its earlier pathname.
bool safeFile(const QString& path, bool allow_missing = false)
{
    const QFileInfo info(path);
    if (info.isSymLink()) return false;
    if (!info.exists()) return allow_missing;
    if (!info.isFile()) return false;
#if defined(OS_WIN)
    const auto name = QDir::toNativeSeparators(info.absoluteFilePath()).toStdWString();
    HANDLE handle = CreateFileW(name.c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return false;
    BY_HANDLE_FILE_INFORMATION details{};
    const bool ok = GetFileInformationByHandle(handle, &details) && details.nNumberOfLinks == 1 &&
        !(details.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY));
    CloseHandle(handle);
    return ok;
#else
    struct stat details{};
    const auto name = QFile::encodeName(info.absoluteFilePath());
    return lstat(name.constData(), &details) == 0 && S_ISREG(details.st_mode) && details.st_nlink == 1;
#endif
}

bool safeHandle(const QFile& file)
{
#if defined(OS_WIN)
    const auto raw = _get_osfhandle(file.handle());
    if (raw == -1) return false;
    BY_HANDLE_FILE_INFORMATION details{};
    if (!GetFileInformationByHandle(reinterpret_cast<HANDLE>(raw), &details) ||
        details.nNumberOfLinks != 1 ||
        (details.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY))) return false;
    wchar_t actual[32768]{};
    const DWORD length = GetFinalPathNameByHandleW(reinterpret_cast<HANDLE>(raw), actual, 32768,
        FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (!length || length >= 32768) return false;
    const std::wstring expected = L"\\\\?\\" + QDir::toNativeSeparators(
        QFileInfo(file.fileName()).absoluteFilePath()).toStdWString();
    return CompareStringOrdinal(actual, -1, expected.c_str(), -1, TRUE) == CSTR_EQUAL;
#else
    struct stat details{};
    return fstat(file.handle(), &details) == 0 && S_ISREG(details.st_mode) && details.st_nlink == 1;
#endif
}

MonitorJournal::DiskUsage measureDirectory(const QString& directory)
{
    MonitorJournal::DiskUsage result;
    const auto entries = QDir(directory).entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden);
    for (const auto& entry : entries)
    {
        // Foreign directories/links are never walked or removed to make room.
        if (!safeFile(entry.filePath()) || entry.size() < 0 ||
            quint64(entry.size()) > std::numeric_limits<quint64>::max() - result.total)
            return {};
        const auto size = quint64(entry.size());
        const auto name = entry.fileName();
        result.total += size;
        if (segmentName(name)) result.history += size;
        else if (name.startsWith(QStringLiteral("usage-")) && name.endsWith(QStringLiteral(".dat"))) {
            bool ok = false;
            const auto slot = name.mid(6, name.size() - 10).toUInt(&ok);
            if (ok && slot < 30 && name == QStringLiteral("usage-%1.dat").arg(slot)) result.daily += size;
        }
    }
    result.valid = true;
    return result;
}
} // namespace

MonitorJournal::MonitorJournal(QString path, Codec protect, Codec unprotect, quint64 maximum, int days,
                               quint64 writer_reserve)
    : directory_(std::move(path)), protect_(std::move(protect)), unprotect_(std::move(unprotect)),
      maximum_bytes_(std::clamp<quint64>(maximum, 4 * 1024 * 1024, kBudgetBytes)),
      retention_days_(std::clamp(days, 1, monitor_clock::kHostRetentionDays)),
      writer_reserve_(writer_reserve) {}
MonitorJournal::~MonitorJournal() = default;

bool MonitorJournal::saveState()
{
    const QString path = directory_ + QStringLiteral("/state");
    if (!safeFile(path, true)) return false;
    QByteArray data = identity_.toLatin1(); data.append('\n');
    data += QByteArray::number(reserved_); data.append('\n');
    data += QByteArray::number(highest_time_); data.append('\n');
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size() && file.commit();
}

bool MonitorJournal::open()
{
    usage_ = {};
    healthy_ = false; damaged_ = false; index_.clear(); segment_times_.clear(); active_.clear();
    identity_.clear(); next_ = reserved_ = 1; highest_time_ = 0; active_day_ = -1;
    if (QFileInfo(directory_).isSymLink() || !QDir().mkpath(directory_) ||
        !QFileInfo(directory_).isDir()) return false;
    const QString state_path = directory_ + QStringLiteral("/state");
    if (!safeFile(state_path, true)) return false;
    QFile state(state_path);
    if (state.open(QIODevice::ReadOnly) && safeHandle(state) && state.size() <= 256)
    {
        const auto fields = state.read(256).split('\n');
        bool sequence_ok = false, time_ok = false;
        if (fields.size() >= 3 && !QUuid(QString::fromLatin1(fields[0])).isNull())
        {
            const auto reserved = fields[1].toULongLong(&sequence_ok);
            const auto highest = fields[2].toLongLong(&time_ok);
            if (sequence_ok && time_ok && reserved > 0 &&
                reserved <= std::numeric_limits<quint64>::max() - 1024 && highest >= 0)
            {
                identity_ = QString::fromLatin1(fields[0]);
                reserved_ = reserved; highest_time_ = highest;
            }
        }
    }
    state.close();
    const bool recovered_identity = identity_.isEmpty();
    if (recovered_identity) identity_ = QUuid::createUuid().toString(QUuid::WithoutBraces);
    next_ = reserved_;
    const auto files = QDir(directory_).entryInfoList({QStringLiteral("*.amj")}, QDir::Files, QDir::Name);
    // When opening with a smaller budget, still recover the newest frames
    // within the supported size before trimming oldest-first.
    constexpr quint64 recovery_limit = kBudgetBytes;
    quint64 scanned = 0;
    for (const auto& info : files)
    {
        if (!segmentName(info.fileName()) || !safeFile(info.filePath()) || info.size() < 0 ||
            info.size() > kSegment + kMaxBlock + kHeader ||
            quint64(info.size()) > recovery_limit - scanned)
        { damaged_ = true; continue; }
        scanned += quint64(info.size());
        QFile file(info.filePath());
        if (!file.open(QIODevice::ReadOnly) || !safeHandle(file)) { damaged_ = true; continue; }
        const auto data = file.read(kSegment + kMaxBlock + kHeader + 1);
        if (data.size() != info.size()) { damaged_ = true; continue; }
        int pos = 0;
        while (pos + kHeader <= data.size())
        {
            const int begin = data.indexOf(kMagic, pos);
            if (begin < 0) { damaged_ = true; break; }
            if (begin != pos) damaged_ = true;
            if (begin + kHeader > data.size()) { damaged_ = true; break; }
            const auto header = data.mid(begin, kHeader);
            const auto size = quint32(get(header, 8, 4));
            if (!size || size > kMaxBlock || quint32(get(header, 12, 4)) != ~size ||
                crc(header.left(36)) != get(header, 36, 4) ||
                quint64(begin) + kHeader + size > quint64(data.size()))
            { damaged_ = true; pos = begin + 1; continue; }
            const auto body = data.mid(begin + kHeader, int(size));
            const quint64 seq = get(header, 16, 8);
            const qint64 utc = qint64(get(header, 24, 8));
            if (crc(body) != get(header, 32, 4) || !seq || utc <= 0 ||
                seq > std::numeric_limits<quint64>::max() - 1024 ||
                (!index_.empty() && seq <= index_.back().seq))
            { damaged_ = true; pos = begin + 1; continue; }
            if (index_.size() >= kMaxEntries)
            {
                const QString oldest_file = index_.front().file;
                index_.erase(std::remove_if(index_.begin(), index_.end(),
                    [&](const Entry& entry) { return entry.file == oldest_file; }), index_.end());
                damaged_ = true;
            }
            index_.push_back({info.filePath(), begin + kHeader, size, seq, utc});
            segment_times_[info.filePath()] = std::max(segment_times_[info.filePath()], utc);
            next_ = std::max(next_, seq + 1); highest_time_ = std::max(highest_time_, utc);
            pos = begin + kHeader + int(size);
        }
        if (pos != data.size()) damaged_ = true;
    }
    if (recovered_identity)
    {
        // Metadata loss changes the generation, but intact blocks are retained and readable.
        damaged_ = damaged_ || !files.isEmpty();
        reserved_ = next_;
        if (!saveState()) return false;
    }
    trim(highest_time_);
    healthy_ = true;
    return true;
}

quint64 MonitorJournal::oldest() const { return index_.empty() ? next_ : index_.front().seq; }
quint64 MonitorJournal::newest() const { return index_.empty() ? 0 : index_.back().seq; }

MonitorJournal::HistoryWindow MonitorJournal::historyWindow(qint64 now) const
{
    // Only on explicit diagnostic export. Use indexed protected frame lengths:
    // no decryption or reads of old files, even after clock rollback.
    HistoryWindow result;
    result.incomplete = damaged_ || !healthy_;
    for (const auto& entry : index_)
    {
        if (entry.utc > now) { result.incomplete = true; continue; }
        if (!result.oldest || entry.utc < result.oldest) result.oldest = entry.utc;
        result.newest = std::max(result.newest, entry.utc);
        if (entry.utc > now - 86400) result.day_bytes += kHeader + entry.size;
    }
    if (!result.oldest || result.oldest > now - 86400) result.incomplete = true;
    return result;
}

bool MonitorJournal::append(qint64 utc, const QByteArray& payload, quint64* sequence)
{
    if (!healthy_ || utc <= 0 || payload.isEmpty() || payload.size() > 48 * 1024 ||
        next_ > std::numeric_limits<quint64>::max() - 1024) return false;
    const auto body = protect_(payload);
    if (body.isEmpty() || body.size() > int(kMaxBlock)) return false;
    highest_time_ = std::max(highest_time_, utc);
    if (next_ >= reserved_)
    {
        const auto previous = reserved_;
        reserved_ = next_ + 128;
        if (!saveState()) { reserved_ = previous; return false; }
    }
    if (active_.isEmpty() || QFileInfo(active_).size() >= kSegment || utc / 86400 != active_day_)
    {
        active_ = directory_ + QLatin1Char('/') + QStringLiteral("%1.amj").arg(next_, 20, 10, QLatin1Char('0'));
        active_day_ = utc / 86400;
        // A new segment name must never reuse an existing object after a metadata failure.
        if (QFileInfo::exists(active_)) { active_.clear(); return false; }
    }
    const auto frame_bytes = quint64(kHeader + body.size());
    if (!trim(highest_time_, frame_bytes) || index_.size() >= kMaxEntries || !safeFile(active_, true)) return false;
    QByteArray header = kMagic;
    put(header, quint32(body.size()), 4); put(header, ~quint32(body.size()), 4);
    put(header, next_, 8); put(header, quint64(utc), 8); put(header, crc(body), 4); put(header, crc(header), 4);
    QFile file(active_);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Append) || !safeHandle(file)) return false;
    const auto offset = file.size();
    if (offset < 0 || offset > kSegment + kMaxBlock) return false;
    const QByteArray frame = header + body;
    if (file.write(frame) != frame.size() || !file.flush())
    {
        // Never append behind a partial frame in the same run. Reopening recovers intact blocks.
        active_.clear(); healthy_ = false; damaged_ = true;
        return false;
    }
    usage_.total += frame_bytes;
    usage_.history += frame_bytes;
    index_.push_back({active_, offset + kHeader, quint32(body.size()), next_, utc});
    segment_times_[active_] = std::max(segment_times_[active_], utc);
    if (sequence) *sequence = next_;
    ++next_;
    return true;
}

bool MonitorJournal::trim(qint64 now, quint64 incoming)
{
    const auto files = QDir(directory_).entryInfoList({QStringLiteral("*.amj")}, QDir::Files, QDir::Name);
    usage_ = measureDirectory(directory_);
    if (!usage_.valid) return false;
    const auto fits = [&]() {
        const auto total = usage_.total;
        return total <= maximum_bytes_ && incoming <= maximum_bytes_ - total &&
            kMetadataReserve <= maximum_bytes_ - total - incoming &&
            writer_reserve_ <= maximum_bytes_ - total - incoming - kMetadataReserve;
    };
    for (const auto& file : files)
    {
        if (file.filePath() == active_ || !segmentName(file.fileName())) continue;
        const auto found = segment_times_.find(file.filePath());
        const qint64 last = found == segment_times_.end() ? 0 : found->second;
        const bool expired = last > 0 && now > last && now - last > qint64(retention_days_) * 86400;
        if (!fits() || index_.size() >= kMaxEntries || expired)
        {
            if (safeFile(file.filePath()) && QFile::remove(file.filePath()))
            {
                segment_times_.erase(file.filePath());
                index_.erase(std::remove_if(index_.begin(), index_.end(),
                    [&](const Entry& entry) { return entry.file == file.filePath(); }), index_.end());
                // Recount after removals: foreign files and failed deletes still consume the budget.
                usage_ = measureDirectory(directory_);
                if (!usage_.valid) return false;
            }
        }
    }
    return fits();
}

MonitorJournal::Page MonitorJournal::read(quint64 after, qint64 from, size_t count, size_t bytes,
                                          quint64 run_after, qint64 run_from,
                                          quint64 cached_first, quint64 cached_last)
{
    Page page;
    page.next = after;
    page.gap = damaged_ || (after && after < oldest() - 1);
    if (!count || !bytes) return page;
    count = std::min<size_t>(count, 256); bytes = std::min<size_t>(bytes, 256 * 1024);
    size_t used = 0, visited = 0;
    auto it = std::upper_bound(index_.begin(), index_.end(), after,
        [](quint64 seq, const Entry& entry) { return seq < entry.seq; });
    const bool skip = cached_first && cached_first <= cached_last && cached_last <= newest();
    for (; it != index_.end(); ++it)
    {
        if (skip && it->seq >= cached_first && it->seq <= cached_last)
        {
            // Skip before the file open, decryption and page byte budget.
            page.next = it->seq;
            continue;
        }
        const auto cutoff = run_from > 0 && it->seq > run_after ? run_from : from;
        if (it->utc < cutoff) { page.next = it->seq; continue; }
        if (page.records.size() >= count || visited++ >= 512) { page.more = true; break; }
        QFile file(it->file);
        if (!safeFile(it->file) || !file.open(QIODevice::ReadOnly) || !safeHandle(file) || !file.seek(it->offset))
        { page.gap = true; page.next = it->seq; continue; }
        const auto encrypted = file.read(it->size);
        if (encrypted.size() != int(it->size)) { page.gap = true; page.next = it->seq; continue; }
        auto data = unprotect_(encrypted);
        if (data.isEmpty() || data.size() > 48 * 1024)
        { page.gap = true; page.next = it->seq; continue; }
        if (used + size_t(data.size()) > bytes) { page.more = true; break; }
        used += size_t(data.size());
        page.records.push_back({it->seq, it->utc, std::move(data)});
        page.next = it->seq;
    }
    return page;
}
} // namespace common
