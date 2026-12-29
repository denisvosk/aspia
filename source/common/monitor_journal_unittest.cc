// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#include "build/build_config.h"
#include "common/monitor_journal.h"
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <gtest/gtest.h>
#if defined(OS_WIN)
#include <Windows.h>
#else
#include <unistd.h>
#endif

namespace common {
namespace {
constexpr qint64 kNow = 1800000000;
const auto identityCodec = [](const QByteArray& data) { return data; };

QString segment(const QString& directory)
{
    const auto names = QDir(directory).entryList({QStringLiteral("*.amj")}, QDir::Files, QDir::Name);
    return names.isEmpty() ? QString() : directory + QLatin1Char('/') + names.first();
}
QByteArray readBytes(const QString& path)
{
    QFile file(path); if (!file.open(QIODevice::ReadOnly)) return {}; return file.readAll();
}
bool writeBytes(const QString& path, const QByteArray& bytes)
{
    QFile file(path); return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}
quint64 directoryBytes(const QString& path)
{
    quint64 size = 0;
    for (const auto& info : QDir(path).entryInfoList(QDir::Files | QDir::Hidden)) size += quint64(info.size());
    return size;
}
}

TEST(MonitorJournal, RelativeLookbackDoesNotRebaseEarlierServiceRuns)
{
    QTemporaryDir directory; ASSERT_TRUE(directory.isValid());
    MonitorJournal journal(directory.path(), identityCodec, identityCodec);
    ASSERT_TRUE(journal.open());
    quint64 before=0;
    ASSERT_TRUE(journal.append(kNow-2*86400, QByteArray("old"), &before));
    ASSERT_TRUE(journal.append(kNow-3*86400, QByteArray("new")));
    const auto page=journal.read(0,kNow-3600,256,240*1024,before,kNow-3*86400-3600);
    ASSERT_EQ(page.records.size(),1u);
    EXPECT_EQ(page.records.front().payload,QByteArray("new"));
    EXPECT_TRUE(journal.read(page.next,kNow-3600,256,240*1024,before,kNow-3*86400-3600).records.empty());
}
TEST(MonitorJournal, IndependentReadersRetriesAndRestartReservation)
{
    QTemporaryDir directory; ASSERT_TRUE(directory.isValid());
    QString id;
    quint64 last = 0;
    {
        MonitorJournal journal(directory.path(), identityCodec, identityCodec);
        ASSERT_TRUE(journal.open()); id = journal.identity();
        for (int i = 0; i < 10; ++i) ASSERT_TRUE(journal.append(kNow + i, QByteArray::number(i), &last));
        const auto first = journal.read(0, 0, 3);
        const auto retry = journal.read(0, 0, 3);
        const auto second_console = journal.read(0, 0, 256);
        ASSERT_EQ(first.records.size(), size_t(3)); ASSERT_TRUE(first.more);
        ASSERT_EQ(retry.records.size(), first.records.size());
        EXPECT_EQ(retry.next, first.next); EXPECT_EQ(retry.records[2].payload, first.records[2].payload);
        EXPECT_EQ(second_console.records.size(), size_t(10));
        const auto rest = journal.read(first.next, 0);
        EXPECT_EQ(rest.records.size(), size_t(7)); EXPECT_EQ(rest.next, last);
        EXPECT_EQ(journal.newest(), last);
    }
    MonitorJournal reopened(directory.path(), identityCodec, identityCodec);
    ASSERT_TRUE(reopened.open()); EXPECT_EQ(reopened.identity(), id);
    EXPECT_EQ(reopened.read(0, 0).records.size(), size_t(10));
    quint64 next = 0; ASSERT_TRUE(reopened.append(kNow + 10, QByteArray("new"), &next));
    EXPECT_GT(next, last); EXPECT_GE(next, quint64(129));
}

TEST(MonitorJournal, CorruptMiddleAndTruncatedTailRecoverLaterBlocks)
{
    QTemporaryDir directory; ASSERT_TRUE(directory.isValid());
    {
        MonitorJournal journal(directory.path(), identityCodec, identityCodec);
        ASSERT_TRUE(journal.open());
        ASSERT_TRUE(journal.append(kNow, QByteArray("first")));
        ASSERT_TRUE(journal.append(kNow + 1, QByteArray("damaged")));
        ASSERT_TRUE(journal.append(kNow + 2, QByteArray("last")));
    }
    const auto path = segment(directory.path()); auto bytes = readBytes(path);
    ASSERT_GT(bytes.size(), 100);
    bytes[45 + 40] = 'X'; // Corrupt the second frame's payload, not its length.
    bytes += QByteArray("ASPMON01\xff\xff", 10);
    ASSERT_TRUE(writeBytes(path, bytes));
    MonitorJournal recovered(directory.path(), identityCodec, identityCodec);
    ASSERT_TRUE(recovered.open()); const auto page = recovered.read(0, 0);
    ASSERT_EQ(page.records.size(), size_t(2)); EXPECT_TRUE(page.gap);
    EXPECT_EQ(page.records[0].payload, QByteArray("first"));
    EXPECT_EQ(page.records[1].payload, QByteArray("last"));
    EXPECT_LT(page.records[0].seq, page.records[1].seq);
}

TEST(MonitorJournal, MissingStateChangesGenerationWithoutDeletingIntactHistory)
{
    QTemporaryDir directory; ASSERT_TRUE(directory.isValid()); QString id;
    {
        MonitorJournal journal(directory.path(), identityCodec, identityCodec);
        ASSERT_TRUE(journal.open()); id = journal.identity();
        ASSERT_TRUE(journal.append(kNow, QByteArray("keep")));
    }
    ASSERT_TRUE(QFile::remove(directory.path() + QStringLiteral("/state")));
    MonitorJournal recovered(directory.path(), identityCodec, identityCodec);
    ASSERT_TRUE(recovered.open()); EXPECT_NE(recovered.identity(), id);
    const auto page = recovered.read(0, 0);
    ASSERT_EQ(page.records.size(), size_t(1)); EXPECT_EQ(page.records[0].payload, QByteArray("keep"));
    EXPECT_TRUE(page.gap);
}

TEST(MonitorJournal, InvalidHeaderLengthCannotHideLaterValidFrame)
{
    QTemporaryDir directory; ASSERT_TRUE(directory.isValid());
    {
        MonitorJournal journal(directory.path(), identityCodec, identityCodec);
        ASSERT_TRUE(journal.open());
        ASSERT_TRUE(journal.append(kNow, QByteArray("broken-header")));
        ASSERT_TRUE(journal.append(kNow + 1, QByteArray("recover-me")));
    }
    const auto path = segment(directory.path()); auto bytes = readBytes(path);
    ASSERT_GT(bytes.size(), 12);
    for (int i = 8; i < 12; ++i) bytes[i] = char(0xff);
    ASSERT_TRUE(writeBytes(path, bytes));
    MonitorJournal recovered(directory.path(), identityCodec, identityCodec);
    ASSERT_TRUE(recovered.open());
    const auto page = recovered.read(0, 0);
    ASSERT_EQ(page.records.size(), size_t(1));
    EXPECT_EQ(page.records.front().payload, QByteArray("recover-me"));
    EXPECT_TRUE(page.gap);
}

TEST(MonitorJournal, FailedReservationMustBePersistedOnRetry)
{
    QTemporaryDir directory; ASSERT_TRUE(directory.isValid());
    MonitorJournal journal(directory.path(), identityCodec, identityCodec);
    ASSERT_TRUE(journal.open());
    const QString state = directory.path() + QStringLiteral("/state");
    const auto original = readBytes(state);
    ASSERT_TRUE(QFile::remove(state)); ASSERT_TRUE(QDir().mkdir(state));
    EXPECT_FALSE(journal.append(kNow, QByteArray("must-not-write")));
    ASSERT_TRUE(QDir().rmdir(state)); ASSERT_TRUE(writeBytes(state, original));
    quint64 seq = 0; ASSERT_TRUE(journal.append(kNow, QByteArray("saved"), &seq));
    const auto fields = readBytes(state).split('\n'); ASSERT_GE(fields.size(), 3);
    EXPECT_GT(fields[1].toULongLong(), seq);
}

TEST(MonitorJournal, StrictBudgetDoesNotIgnoreForeignFileSpace)
{
    QTemporaryDir directory; ASSERT_TRUE(directory.isValid());
    constexpr quint64 maximum = 4 * 1024 * 1024;
    MonitorJournal journal(directory.path(), identityCodec, identityCodec, maximum);
    ASSERT_TRUE(journal.open());
    QFile foreign(directory.path() + QStringLiteral("/foreign"));
    ASSERT_TRUE(foreign.open(QIODevice::WriteOnly)); ASSERT_TRUE(foreign.resize(qint64(maximum - 4096))); foreign.close();
    EXPECT_FALSE(journal.append(kNow, QByteArray(8192, 'x')));
    EXPECT_LE(directoryBytes(directory.path()), maximum);
    EXPECT_TRUE(journal.read(0, 0).records.empty());
}

TEST(MonitorJournal, RotationRespectsBudgetAndSignalsOldCursorGap)
{
    QTemporaryDir directory; ASSERT_TRUE(directory.isValid());
    constexpr quint64 maximum = 4 * 1024 * 1024;
    MonitorJournal journal(directory.path(), identityCodec, identityCodec, maximum);
    ASSERT_TRUE(journal.open());
    const QByteArray payload(48 * 1024, 'x');
    for (int i = 0; i < 130; ++i)
    {
        ASSERT_TRUE(journal.append(kNow + i, payload));
        ASSERT_LE(directoryBytes(directory.path()), maximum);
    }
    EXPECT_GT(journal.oldest(), quint64(2)); EXPECT_TRUE(journal.read(1, 0).gap);
    const auto a = journal.read(journal.oldest() - 1, 0, 256, 100000);
    EXPECT_EQ(a.records.size(), size_t(2)); EXPECT_TRUE(a.more);
}

TEST(MonitorJournal, BackfillSkipsKnownRangeBeforeReadingAndContinuesAtNewTail)
{
    QTemporaryDir directory; ASSERT_TRUE(directory.isValid());
    int reads=0;
    MonitorJournal journal(directory.path(),identityCodec,[&](const QByteArray& b){++reads;return b;});
    ASSERT_TRUE(journal.open());
    for(int i=1;i<=9;++i)ASSERT_TRUE(journal.append(kNow+i,QByteArray::number(i)));
    auto page=journal.read(0,0,2,1000,0,0,3,8);
    ASSERT_EQ(page.records.size(),size_t(2));EXPECT_EQ(reads,2);
    EXPECT_EQ(page.next,8u);EXPECT_TRUE(page.more);
    page=journal.read(page.next,0,2,1000,0,0,3,8);
    ASSERT_EQ(page.records.size(),size_t(1));EXPECT_EQ(page.records[0].seq,9u);
    EXPECT_EQ(reads,3);EXPECT_FALSE(page.more);
    EXPECT_EQ(journal.read(0,0,20,1000,0,0,3,99).records.size(),size_t(9));
}

TEST(MonitorJournal, LastDayCountsRetainedFramesNotTheWholeSegmentOrFutureClock)
{
    QTemporaryDir directory; ASSERT_TRUE(directory.isValid());
    MonitorJournal journal(directory.path(), identityCodec, identityCodec);
    ASSERT_TRUE(journal.open());
    ASSERT_TRUE(journal.append(kNow - 86400, QByteArray("boundary")));
    ASSERT_TRUE(journal.append(kNow - 1, QByteArray("last")));
    ASSERT_TRUE(journal.append(kNow, QByteArray("now")));
    const auto day = journal.historyWindow(kNow);
    EXPECT_EQ(day.day_bytes, quint64(2 * 40 + 4 + 3));
    EXPECT_EQ(day.oldest, kNow - 86400);
    EXPECT_EQ(day.newest, kNow);
    EXPECT_FALSE(day.incomplete);
    ASSERT_TRUE(journal.append(kNow + 100, QByteArray("future")));
    const auto rollback = journal.historyWindow(kNow);
    EXPECT_EQ(rollback.day_bytes, day.day_bytes);
    EXPECT_TRUE(rollback.incomplete);
}

TEST(MonitorJournal, SmallerBudgetKeepsNewestIndexAndCountsTracksWithHistory)
{
    QTemporaryDir directory; ASSERT_TRUE(directory.isValid());
    constexpr quint64 limit = 4 * 1024 * 1024;
    quint64 end = 0;
    {
        MonitorJournal old(directory.path(), identityCodec, identityCodec, 2 * limit);
        ASSERT_TRUE(old.open());
        const QByteArray payload(48 * 1024, 'x');
        for (int i = 0; i < 100; ++i)
            ASSERT_TRUE(old.append(kNow + i, payload, &end));
        ASSERT_GT(directoryBytes(directory.path()), limit);
    }
    ASSERT_TRUE(writeBytes(directory.path() + QStringLiteral("/usage-1.dat"), QByteArray(73,'a')));
    MonitorJournal current(directory.path(), identityCodec, identityCodec, limit, 90, 65536);
    ASSERT_TRUE(current.open());
    EXPECT_GT(current.oldest(), 1u);
    EXPECT_EQ(current.newest(), end);
    EXPECT_EQ(current.read(end - 1, 0).records.size(), size_t(1));
    ASSERT_TRUE(current.append(kNow + 100, QByteArray("latest")));
    const auto usage = current.diskUsage();
    ASSERT_TRUE(usage.valid);
    EXPECT_EQ(usage.total, directoryBytes(directory.path()));
    EXPECT_LE(usage.total + 65536, limit);
    EXPECT_EQ(usage.daily, 73u);
    EXPECT_GT(usage.history, 0u);
    EXPECT_LT(usage.history + usage.daily, usage.total);
}

TEST(MonitorJournal, HostKeepsNinetyDaysAndConsoleHonorsItsOwnLimit)
{
    QTemporaryDir a, b;
    ASSERT_TRUE(a.isValid() && b.isValid());
    MonitorJournal host(a.path(), identityCodec, identityCodec);
    MonitorJournal console(b.path(), identityCodec, identityCodec, MonitorJournal::kBudgetBytes, 35);
    for (auto* storage : { &host, &console })
    {
        ASSERT_TRUE(storage->open());
        ASSERT_TRUE(storage->append(kNow, QByteArray("first")));
        ASSERT_TRUE(storage->append(kNow + 40 * 86400, QByteArray("normal")));
        ASSERT_TRUE(storage->append(kNow + 90 * 86400, QByteArray("boundary")));
    }
    EXPECT_EQ(host.read(0, 0).records.size(), size_t(3));
    EXPECT_EQ(console.read(0, 0).records.size(), size_t(1));
    ASSERT_TRUE(host.append(kNow + 91 * 86400, QByteArray("next")));
    const auto page = host.read(0, 0);
    ASSERT_EQ(page.records.size(), size_t(3));
    EXPECT_EQ(page.records.front().payload, QByteArray("normal"));
}

TEST(MonitorJournal, TimeRetentionUsesHighWaterAcrossClockRollback)
{
    QTemporaryDir directory; ASSERT_TRUE(directory.isValid());
    MonitorJournal journal(directory.path(), identityCodec, identityCodec, 4 * 1024 * 1024, 2);
    ASSERT_TRUE(journal.open());
    ASSERT_TRUE(journal.append(kNow, QByteArray("old")));
    ASSERT_TRUE(journal.append(kNow + 3 * 86400, QByteArray("recent")));
    EXPECT_EQ(journal.read(0, 0).records.size(), size_t(1));
    ASSERT_TRUE(journal.append(kNow + 86400, QByteArray("clock-rollback")));
    const auto page = journal.read(0, 0); ASSERT_EQ(page.records.size(), size_t(2));
    EXPECT_EQ(page.records[0].payload, QByteArray("recent"));
    EXPECT_EQ(page.records[1].payload, QByteArray("clock-rollback"));
}

TEST(MonitorJournal, DecodeFailureMakesProgressAndReportsGap)
{
    QTemporaryDir directory; ASSERT_TRUE(directory.isValid());
    const auto decode = [](const QByteArray& data) { return data == QByteArray("bad") ? QByteArray() : data; };
    MonitorJournal journal(directory.path(), identityCodec, decode);
    ASSERT_TRUE(journal.open());
    ASSERT_TRUE(journal.append(kNow, QByteArray("bad")));
    ASSERT_TRUE(journal.append(kNow + 1, QByteArray("good")));
    const auto page = journal.read(0, 0); ASSERT_EQ(page.records.size(), size_t(1));
    EXPECT_TRUE(page.gap); EXPECT_EQ(page.next, quint64(2)); EXPECT_EQ(page.records[0].payload, QByteArray("good"));
    EXPECT_TRUE(journal.read(page.next, 0).records.empty());
    EXPECT_FALSE(journal.read(0, 0, 0).more);
}

TEST(MonitorJournal, RejectStateAndSegmentLinks)
{
    QTemporaryDir directory; QTemporaryDir outside;
    ASSERT_TRUE(directory.isValid()); ASSERT_TRUE(outside.isValid());
    const QString target = outside.path() + QStringLiteral("/important");
    ASSERT_TRUE(writeBytes(target, QByteArray("untouched")));
    const QString state = directory.path() + QStringLiteral("/state");
#if defined(OS_WIN)
    ASSERT_TRUE(CreateHardLinkW(state.toStdWString().c_str(), target.toStdWString().c_str(), nullptr));
#else
    ASSERT_EQ(link(QFile::encodeName(target).constData(), QFile::encodeName(state).constData()), 0);
#endif
    MonitorJournal denied(directory.path(), identityCodec, identityCodec);
    EXPECT_FALSE(denied.open()); EXPECT_EQ(readBytes(target), QByteArray("untouched"));
    ASSERT_TRUE(QFile::remove(state));
    MonitorJournal journal(directory.path(), identityCodec, identityCodec); ASSERT_TRUE(journal.open());
    ASSERT_TRUE(journal.append(kNow, QByteArray("record")));
    const auto path = segment(directory.path()); ASSERT_TRUE(QFile::remove(path));
#if defined(OS_WIN)
    ASSERT_TRUE(CreateHardLinkW(path.toStdWString().c_str(), target.toStdWString().c_str(), nullptr));
#else
    ASSERT_EQ(link(QFile::encodeName(target).constData(), QFile::encodeName(path).constData()), 0);
#endif
    EXPECT_FALSE(journal.append(kNow + 1, QByteArray("must-not-touch")));
    EXPECT_EQ(readBytes(target), QByteArray("untouched"));
    EXPECT_TRUE(journal.read(0, 0).gap);
}

#if defined(OS_WIN)
TEST(MonitorJournal, UndeletableSegmentCannotBreakStorageCap)
{
    QTemporaryDir directory; ASSERT_TRUE(directory.isValid());
    constexpr quint64 maximum = 4 * 1024 * 1024;
    MonitorJournal journal(directory.path(), identityCodec, identityCodec, maximum);
    ASSERT_TRUE(journal.open());
    const QByteArray payload(48 * 1024, 'x');
    ASSERT_TRUE(journal.append(kNow, payload));
    const auto first_segment = segment(directory.path());
    const auto name = QDir::toNativeSeparators(first_segment).toStdWString();
    HANDLE locked = CreateFileW(name.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr, OPEN_EXISTING, 0, nullptr);
    ASSERT_NE(locked, INVALID_HANDLE_VALUE);
    struct Close { HANDLE value; ~Close() { if (value != INVALID_HANDLE_VALUE) CloseHandle(value); } } close{locked};
    bool stopped = false;
    int index = 1;
    for (; index < 130; ++index)
    {
        if (!journal.append(kNow + index, payload)) { stopped = true; break; }
        ASSERT_LE(directoryBytes(directory.path()), maximum);
    }
    EXPECT_TRUE(stopped);
    EXPECT_TRUE(QFileInfo::exists(first_segment));
    EXPECT_LE(directoryBytes(directory.path()), maximum);
    CloseHandle(close.value); close.value = INVALID_HANDLE_VALUE;
    EXPECT_TRUE(journal.append(kNow + index, payload));
    EXPECT_LE(directoryBytes(directory.path()), maximum);
}
#endif

} // namespace common
