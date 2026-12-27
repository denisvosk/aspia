// Copyright (C) 2026 Aspia+ contributors. GPL v3 or later.
#include "common/session_audit_store.h"

#include <gtest/gtest.h>
#include <sqlite3.h>
#include <chrono>
#include <filesystem>
#include <limits>

namespace common {
namespace {

constexpr int64_t kNow = 1800000000;

proto::SessionAuditRecord record(char id = 'a', uint64_t host = 42)
{
    proto::SessionAuditRecord r;
    r.set_event_id(std::string(16, id));
    r.set_host_id(host);
    r.set_user_name("ivanov");
    r.set_client_computer("WORK-PC");
    r.set_peer_address("192.0.2.1");
    r.set_session_type(1);
    r.set_started_at(kNow - 60);
    r.set_duration_seconds(60);
    r.set_state(proto::SessionAuditRecord::ACTIVE);
    r.set_revision(1);
    return r;
}

class SessionAuditStoreTest : public testing::Test
{
protected:
    void SetUp() override
    {
        store = SessionAuditStore::open(":memory:");
        ASSERT_TRUE(store);
    }
    proto::SessionAuditList list()
    {
        proto::SessionAuditList result;
        EXPECT_TRUE(store->auditList(proto::SessionAuditRequest(), &result));
        return result;
    }
    bool save(const proto::SessionAuditRecord& r)
    { return store->saveReport(r, kNow, "TARGET-PC", "192.0.2.2"); }
    std::unique_ptr<SessionAuditStore> store;
};

TEST_F(SessionAuditStoreTest, PersistsConfirmedLoginAndServerMetadata)
{
    auto r = record();
    r.set_id(999);
    r.set_host_name("spoofed");
    r.set_host_address("spoofed");
    r.set_last_seen(1);
    ASSERT_TRUE(save(r));
    const auto rows = list();
    ASSERT_EQ(rows.record_size(), 1);
    EXPECT_EQ(rows.record(0).id(), 1);
    EXPECT_EQ(rows.record(0).user_name(), "ivanov");
    EXPECT_EQ(rows.record(0).host_name(), "TARGET-PC");
    EXPECT_EQ(rows.record(0).host_address(), "192.0.2.2");
    EXPECT_EQ(rows.record(0).last_seen(), kNow);
}

TEST_F(SessionAuditStoreTest, DuplicateDoesNotCreateAnotherRow)
{
    ASSERT_TRUE(save(record()));
    ASSERT_TRUE(save(record()));
    EXPECT_EQ(list().record_size(), 1);
}

TEST_F(SessionAuditStoreTest, HostNamespaceSeparatesIdentifiers)
{
    ASSERT_TRUE(save(record('a', 1)));
    ASSERT_TRUE(save(record('a', 2)));
    EXPECT_EQ(list().record_size(), 2);
}

TEST_F(SessionAuditStoreTest, StaleRevisionCannotOverwriteEnd)
{
    auto r = record();
    ASSERT_TRUE(save(r));
    auto finished = r;
    finished.set_state(proto::SessionAuditRecord::FINISHED);
    finished.set_ended_at(kNow);
    finished.set_revision(2);
    ASSERT_TRUE(save(finished));
    ASSERT_TRUE(save(r));
    EXPECT_EQ(list().record(0).state(), proto::SessionAuditRecord::FINISHED);
    r.set_revision(3);
    EXPECT_FALSE(save(r));
}

TEST_F(SessionAuditStoreTest, ImmutableIdentityCannotChange)
{
    auto r = record();
    ASSERT_TRUE(save(r));
    r.set_revision(2);
    r.set_user_name("someone_else");
    EXPECT_FALSE(save(r));
    EXPECT_EQ(list().record(0).user_name(), "ivanov");
}

TEST_F(SessionAuditStoreTest, DurationCannotGoBackwards)
{
    auto r = record();
    ASSERT_TRUE(save(r));
    r.set_revision(2);
    r.set_duration_seconds(59);
    EXPECT_FALSE(save(r));
}

TEST_F(SessionAuditStoreTest, SnapshotNameSurvivesHostRename)
{
    auto r = record();
    ASSERT_TRUE(save(r));
    r.set_revision(2);
    ASSERT_TRUE(store->saveReport(r, kNow, "RENAMED-PC", "192.0.2.3"));
    EXPECT_EQ(list().record(0).host_name(), "TARGET-PC");
}

TEST_F(SessionAuditStoreTest, LostObservationDoesNotInventEndTime)
{
    auto r = record();
    ASSERT_TRUE(save(r));
    ASSERT_TRUE(store->interruptHost(r.host_id()));
    auto rows = list();
    ASSERT_EQ(rows.record_size(), 1);
    EXPECT_EQ(rows.record(0).state(), proto::SessionAuditRecord::INTERRUPTED);
    EXPECT_EQ(rows.record(0).ended_at(), 0);
    EXPECT_EQ(rows.record(0).duration_seconds(), 60);
    r.set_revision(2);
    ASSERT_TRUE(save(r));
    EXPECT_EQ(list().record(0).state(), proto::SessionAuditRecord::ACTIVE);
}

TEST_F(SessionAuditStoreTest, RouterRestartPreservesDurationAndReceipt)
{
    ASSERT_TRUE(save(record()));
    ASSERT_TRUE(store->interruptAll());
    const auto rows = list();
    EXPECT_EQ(rows.record(0).state(), proto::SessionAuditRecord::INTERRUPTED);
    EXPECT_EQ(rows.record(0).last_seen(), kNow);
    EXPECT_EQ(rows.record(0).duration_seconds(), 60);
}

TEST_F(SessionAuditStoreTest, RejectsMalformedOrOversizedReports)
{
    auto r = record();
    r.set_event_id("short");
    EXPECT_FALSE(save(r));
    r = record(); r.set_host_id(0); EXPECT_FALSE(save(r));
    r = record(); r.set_revision(0); EXPECT_FALSE(save(r));
    r = record(); r.set_user_name(""); EXPECT_FALSE(save(r));
    r = record(); r.set_user_name(std::string(257, 'x')); EXPECT_FALSE(save(r));
    r = record(); r.set_client_computer(std::string(1025, 'x')); EXPECT_FALSE(save(r));
    r = record(); r.set_session_type(3); EXPECT_FALSE(save(r));
    r = record(); r.set_session_type(32); EXPECT_FALSE(save(r));
    r = record(); r.set_user_name(std::string("a\0b", 3)); EXPECT_FALSE(save(r));
    r = record(); r.set_duration_seconds(std::numeric_limits<uint64_t>::max()); EXPECT_FALSE(save(r));
    EXPECT_EQ(list().record_size(), 0);
}

TEST_F(SessionAuditStoreTest, RejectsUnboundedFutureAndInvalidEndState)
{
    auto r = record();
    r.set_started_at(kNow + 86401); EXPECT_FALSE(save(r));
    r = record(); r.set_ended_at(kNow); EXPECT_FALSE(save(r));
    r = record(); r.set_state(proto::SessionAuditRecord::FINISHED); EXPECT_FALSE(save(r));
    r = record(); r.set_state(proto::SessionAuditRecord::UNKNOWN); EXPECT_FALSE(save(r));
}

TEST_F(SessionAuditStoreTest, WallClockAdjustmentDoesNotChangeMonotonicDuration)
{
    auto r = record();
    r.set_state(proto::SessionAuditRecord::FINISHED);
    r.set_ended_at(r.started_at() - 10); // NTP/manual clock correction.
    ASSERT_TRUE(save(r));
    EXPECT_EQ(list().record(0).duration_seconds(), 60);
}

TEST_F(SessionAuditStoreTest, StableCompositePagination)
{
    for (char id = 'a'; id <= 'e'; ++id)
        ASSERT_TRUE(save(record(id)));
    proto::SessionAuditRequest request;
    request.set_limit(2);
    request.set_request_id(91);
    proto::SessionAuditList first;
    ASSERT_TRUE(store->auditList(request, &first));
    ASSERT_EQ(first.record_size(), 2);
    EXPECT_EQ(first.request_id(), 91);
    EXPECT_EQ(first.record(0).event_id(), std::string(16, 'e'));
    request.set_before_id(first.next_before_id());
    request.set_before_started_at(first.next_before_started_at());
    proto::SessionAuditList second;
    ASSERT_TRUE(store->auditList(request, &second));
    ASSERT_EQ(second.record_size(), 2);
    EXPECT_EQ(second.record(0).event_id(), std::string(16, 'c'));
    request.set_before_id(second.next_before_id());
    request.set_before_started_at(second.next_before_started_at());
    proto::SessionAuditList third;
    ASSERT_TRUE(store->auditList(request, &third));
    ASSERT_EQ(third.record_size(), 1);
    EXPECT_EQ(third.next_before_id(), 0);
}

TEST_F(SessionAuditStoreTest, LateArrivalsAreOrderedByStartTime)
{
    auto recent = record('r');
    auto old = record('o');
    old.set_started_at(kNow - 1000);
    ASSERT_TRUE(save(recent));
    ASSERT_TRUE(save(old));
    EXPECT_EQ(list().record(0).event_id(), recent.event_id());
}

TEST_F(SessionAuditStoreTest, BoundedQueriesAndExactUserFilters)
{
    auto r = record();
    r.set_user_name("' OR 1=1 --");
    ASSERT_TRUE(save(r));
    ASSERT_TRUE(save(record('b', 43)));
    proto::SessionAuditRequest request;
    request.set_user_name(r.user_name());
    request.set_host_id(42);
    request.set_from_time(kNow - 60);
    request.set_to_time(kNow);
    proto::SessionAuditList result;
    ASSERT_TRUE(store->auditList(request, &result));
    EXPECT_EQ(result.record_size(), 1);
    request.set_limit(501);
    ASSERT_TRUE(store->auditList(request, &result));
    EXPECT_EQ(result.error_code(), proto::SessionAuditList::INVALID_REQUEST);
    request.set_limit(10); request.set_before_id(1);
    ASSERT_TRUE(store->auditList(request, &result));
    EXPECT_EQ(result.error_code(), proto::SessionAuditList::INVALID_REQUEST);
}

TEST_F(SessionAuditStoreTest, PresenceIsIndependentOfRemoteSessions)
{
    ASSERT_TRUE(store->observeHost(42, "OFFICE-PC", "Windows", "192.0.2.1", kNow, true));
    proto::HostPresenceList result;
    proto::HostPresenceRequest request;
    request.set_request_id(4);
    ASSERT_TRUE(store->presenceList(request, &result));
    ASSERT_EQ(result.host_size(), 1);
    EXPECT_TRUE(result.host(0).online());
    EXPECT_EQ(result.request_id(), 4);
    EXPECT_EQ(list().record_size(), 0);
    ASSERT_TRUE(store->observeHost(42, "OFFICE-PC", "Windows", "192.0.2.1", kNow + 60, false));
    ASSERT_TRUE(store->presenceList(request, &result));
    EXPECT_EQ(result.host(0).first_seen(), kNow);
    EXPECT_EQ(result.host(0).last_seen(), kNow + 60);
    EXPECT_FALSE(result.host(0).online());
}

TEST_F(SessionAuditStoreTest, PresenceRestartDoesNotInventNewLastSeen)
{
    ASSERT_TRUE(store->observeHost(42, "PC", "Windows", "192.0.2.1", kNow, true));
    ASSERT_TRUE(store->resetPresence());
    proto::HostPresenceList result;
    ASSERT_TRUE(store->presenceList(proto::HostPresenceRequest(), &result));
    EXPECT_FALSE(result.host(0).online());
    EXPECT_EQ(result.host(0).last_seen(), kNow);
}

TEST_F(SessionAuditStoreTest, PresencePaginationAndLimits)
{
    for (uint64_t i = 1; i <= 5; ++i)
        ASSERT_TRUE(store->observeHost(i, "PC", "Windows", "192.0.2.1", kNow, true));
    proto::HostPresenceRequest request;
    request.set_limit(2);
    proto::HostPresenceList result;
    ASSERT_TRUE(store->presenceList(request, &result));
    ASSERT_EQ(result.host_size(), 2);
    EXPECT_EQ(result.next_after_host_id(), 2);
    request.set_after_host_id(result.next_after_host_id());
    ASSERT_TRUE(store->presenceList(request, &result));
    EXPECT_EQ(result.host(0).host_id(), 3);
    request.set_limit(501);
    ASSERT_TRUE(store->presenceList(request, &result));
    EXPECT_EQ(result.error_code(), proto::HostPresenceList::INVALID_REQUEST);
}

TEST_F(SessionAuditStoreTest, ActiveAckRetainedForCrashRecovery)
{
    auto r = record();
    ASSERT_TRUE(store->queue(&r));
    proto::SessionAuditAck ack;
    ack.set_event_id(r.event_id()); ack.set_revision(r.revision()); ack.set_accepted(true);
    ASSERT_TRUE(store->acknowledge(ack));
    EXPECT_TRUE(store->pending(42, 100).empty());
    ASSERT_TRUE(store->interruptOutbox());
    auto pending = store->pending(42, 100);
    ASSERT_EQ(pending.size(), 1);
    EXPECT_EQ(pending[0].state(), proto::SessionAuditRecord::INTERRUPTED);
    EXPECT_EQ(pending[0].ended_at(), 0);
    EXPECT_GT(pending[0].revision(), ack.revision());
}

TEST_F(SessionAuditStoreTest, StaleAckCannotRemoveTerminalEvent)
{
    auto r = record();
    ASSERT_TRUE(store->queue(&r));
    proto::SessionAuditAck ack;
    ack.set_event_id(r.event_id()); ack.set_revision(r.revision()); ack.set_accepted(true);
    r.set_state(proto::SessionAuditRecord::FINISHED); r.set_ended_at(kNow);
    ASSERT_TRUE(store->queue(&r));
    ASSERT_TRUE(store->acknowledge(ack));
    ASSERT_EQ(store->pending(42, 100).size(), 1);
    ack.set_revision(r.revision());
    ASSERT_TRUE(store->acknowledge(ack));
    EXPECT_TRUE(store->pending(42, 100).empty());
}

TEST_F(SessionAuditStoreTest, NegativeAckKeepsPendingRecord)
{
    auto r = record();
    ASSERT_TRUE(store->queue(&r));
    proto::SessionAuditAck ack;
    ack.set_event_id(r.event_id()); ack.set_revision(r.revision());
    EXPECT_FALSE(store->acknowledge(ack));
    EXPECT_EQ(store->pending(42, 100).size(), 1);
    EXPECT_TRUE(store->pending(43, 100).empty());
}

TEST_F(SessionAuditStoreTest, DeferredRejectionCannotStarveLaterRecords)
{
    auto first = record('a');
    auto second = record('b');
    ASSERT_TRUE(store->queue(&first));
    ASSERT_TRUE(store->queue(&second));
    proto::SessionAuditAck rejection;
    rejection.set_event_id(first.event_id());
    rejection.set_revision(first.revision());
    ASSERT_TRUE(store->defer(rejection));
    const auto pending = store->pending(42, 1);
    ASSERT_EQ(pending.size(), 1);
    EXPECT_EQ(pending[0].event_id(), second.event_id());
    ASSERT_TRUE(store->retryDeferred());
    EXPECT_EQ(store->pending(42, 100).size(), 2);
}

TEST_F(SessionAuditStoreTest, RouterIdentityComesOnlyFromIssuedGrant)
{
    const std::string grant(16, 'g');
    ASSERT_TRUE(store->issueGrant(42, grant, "petrova", "192.0.2.90", kNow));
    auto r = record();
    r.set_audit_grant_token(grant);
    r.set_router_user_name("forged administrator");
    r.set_router_client_address("forged address");
    r.set_router_identity_verified(false);
    ASSERT_TRUE(save(r));
    const auto rows = list();
    ASSERT_EQ(rows.record_size(), 1);
    EXPECT_EQ(rows.record(0).user_name(), "ivanov"); // Host account remains a separate identity.
    EXPECT_EQ(rows.record(0).router_user_name(), "petrova");
    EXPECT_EQ(rows.record(0).router_client_address(), "192.0.2.90");
    EXPECT_TRUE(rows.record(0).router_identity_verified());
    EXPECT_TRUE(rows.record(0).audit_grant_token().empty());
}

TEST_F(SessionAuditStoreTest, HostOutboxKeepsGrantThroughAckAndCrashRecovery)
{
    auto r = record();
    const std::string grant(16, 'g');
    r.set_audit_grant_token(grant);
    ASSERT_TRUE(store->queue(&r));
    ASSERT_EQ(store->pending(42, 1).size(), 1);
    EXPECT_EQ(store->pending(42, 1)[0].audit_grant_token(), grant);
    proto::SessionAuditAck ack;
    ack.set_event_id(r.event_id()); ack.set_revision(r.revision()); ack.set_accepted(true);
    ASSERT_TRUE(store->acknowledge(ack));
    ASSERT_TRUE(store->interruptOutbox());
    auto pending = store->pending(42, 1);
    ASSERT_EQ(pending.size(), 1);
    EXPECT_EQ(pending[0].audit_grant_token(), grant);
    EXPECT_EQ(pending[0].state(), proto::SessionAuditRecord::INTERRUPTED);
}

TEST_F(SessionAuditStoreTest, ClaimedRouterIdentityWithoutGrantIsDiscarded)
{
    auto r = record();
    r.set_router_user_name("petrova");
    r.set_router_client_address("192.0.2.90");
    r.set_router_identity_verified(true);
    ASSERT_TRUE(save(r));
    auto rows = list();
    EXPECT_FALSE(rows.record(0).router_identity_verified());
    EXPECT_TRUE(rows.record(0).router_user_name().empty());
    EXPECT_TRUE(rows.record(0).router_client_address().empty());
}

TEST_F(SessionAuditStoreTest, UnknownOrMalformedGrantKeepsHostAuditUnattributed)
{
    auto r = record();
    r.set_audit_grant_token("not-a-valid-grant");
    ASSERT_TRUE(save(r));
    r = record('b');
    r.set_audit_grant_token("short");
    ASSERT_TRUE(save(r));
    auto rows = list();
    ASSERT_EQ(rows.record_size(), 2);
    for (const auto& row : rows.record())
    {
        EXPECT_FALSE(row.router_identity_verified());
        EXPECT_EQ(row.user_name(), "ivanov");
    }
}

TEST_F(SessionAuditStoreTest, GrantCannotAttributeAnotherHost)
{
    const std::string grant(16, 'g');
    ASSERT_TRUE(store->issueGrant(42, grant, "petrova", "192.0.2.90", kNow));
    auto wrong = record('x', 43);
    wrong.set_audit_grant_token(grant);
    ASSERT_TRUE(save(wrong));
    EXPECT_FALSE(list().record(0).router_identity_verified());
    auto correct = record('c', 42);
    correct.set_audit_grant_token(grant);
    ASSERT_TRUE(save(correct));
    EXPECT_TRUE(list().record(0).router_identity_verified());
}

TEST_F(SessionAuditStoreTest, GrantCanBindOnlyOneActualEvent)
{
    const std::string grant(16, 'g');
    ASSERT_TRUE(store->issueGrant(42, grant, "petrova", "192.0.2.90", kNow));
    auto first = record('a');
    first.set_audit_grant_token(grant);
    ASSERT_TRUE(save(first));
    auto replay = record('b');
    replay.set_audit_grant_token(grant);
    ASSERT_TRUE(save(replay));
    auto rows = list();
    ASSERT_EQ(rows.record_size(), 2);
    EXPECT_FALSE(rows.record(0).router_identity_verified());
    EXPECT_TRUE(rows.record(1).router_identity_verified());
    first.set_revision(2);
    first.set_state(proto::SessionAuditRecord::FINISHED);
    first.set_ended_at(kNow);
    ASSERT_TRUE(save(first));
    rows = list();
    EXPECT_EQ(rows.record(1).router_user_name(), "petrova");
}

TEST_F(SessionAuditStoreTest, GrantCannotBeReassigned)
{
    const std::string grant(16, 'g');
    ASSERT_TRUE(store->issueGrant(42, grant, "petrova", "192.0.2.90", kNow));
    EXPECT_FALSE(store->issueGrant(42, grant, "sidorov", "192.0.2.91", kNow + 1));
    auto r = record();
    r.set_audit_grant_token(grant);
    ASSERT_TRUE(save(r));
    EXPECT_EQ(list().record(0).router_user_name(), "petrova");
}

TEST_F(SessionAuditStoreTest, FirstVerifiedIdentitySurvivesLaterChanges)
{
    const std::string first_grant(16, 'a');
    const std::string second_grant(16, 'b');
    ASSERT_TRUE(store->issueGrant(42, first_grant, "petrova", "192.0.2.90", kNow));
    ASSERT_TRUE(store->issueGrant(42, second_grant, "sidorov", "192.0.2.91", kNow));
    auto r = record();
    r.set_audit_grant_token(first_grant);
    ASSERT_TRUE(save(r));
    r.set_revision(2);
    r.set_audit_grant_token(second_grant);
    r.set_router_user_name("sidorov");
    ASSERT_TRUE(save(r));
    EXPECT_EQ(list().record(0).router_user_name(), "petrova");
    r.set_revision(3);
    r.clear_audit_grant_token();
    ASSERT_TRUE(save(r));
    EXPECT_EQ(list().record(0).router_user_name(), "petrova");
}

TEST_F(SessionAuditStoreTest, InvalidSessionDoesNotConsumeGrant)
{
    const std::string grant(16, 'g');
    ASSERT_TRUE(store->issueGrant(42, grant, "petrova", "192.0.2.90", kNow));
    auto invalid = record('x');
    invalid.set_audit_grant_token(grant);
    invalid.set_user_name("");
    EXPECT_FALSE(save(invalid));
    auto valid = record('v');
    valid.set_audit_grant_token(grant);
    ASSERT_TRUE(save(valid));
    EXPECT_TRUE(list().record(0).router_identity_verified());
}

TEST_F(SessionAuditStoreTest, RouterUserFilterHasStablePaginationAndDoesNotUseHostLogin)
{
    for (char id = 'a'; id <= 'e'; ++id)
    {
        const std::string grant(16, id);
        ASSERT_TRUE(store->issueGrant(42, grant, id == 'c' ? "sidorov" : "petrova", "192.0.2.90", kNow));
        auto r = record(id);
        r.set_audit_grant_token(grant);
        ASSERT_TRUE(save(r));
    }
    proto::SessionAuditRequest request;
    request.set_router_user_name("petrova");
    request.set_user_name("ivanov");
    request.set_limit(2);
    proto::SessionAuditList first;
    ASSERT_TRUE(store->auditList(request, &first));
    ASSERT_EQ(first.record_size(), 2);
    EXPECT_EQ(first.record(0).event_id(), std::string(16, 'e'));
    EXPECT_EQ(first.record(1).event_id(), std::string(16, 'd'));
    request.set_before_id(first.next_before_id());
    request.set_before_started_at(first.next_before_started_at());
    proto::SessionAuditList second;
    ASSERT_TRUE(store->auditList(request, &second));
    ASSERT_EQ(second.record_size(), 2);
    EXPECT_EQ(second.record(0).event_id(), std::string(16, 'b'));
    EXPECT_EQ(second.record(1).event_id(), std::string(16, 'a'));
    EXPECT_EQ(second.next_before_id(), 0);
    request.clear_before_id(); request.clear_before_started_at();
    request.set_router_user_name("' OR 1=1 --");
    ASSERT_TRUE(store->auditList(request, &second));
    EXPECT_EQ(second.record_size(), 0);
}

TEST(SessionAuditPersistenceTest, UnusedGrantAndVerifiedIdentitySurviveReopen)
{
    const auto suffix = std::chrono::steady_clock::now().time_since_epoch().count();
    const std::filesystem::path path = std::filesystem::path(testing::TempDir()) /
        ("aspia-audit-grants-" + std::to_string(suffix) + ".db3");
    const std::string grant(16, 'g');
    auto r = record();
    r.set_audit_grant_token(grant);
    {
        auto store = SessionAuditStore::open(path.string());
        ASSERT_TRUE(store);
        ASSERT_TRUE(store->issueGrant(42, grant, "petrova", "192.0.2.90", kNow));
    }
    {
        auto store = SessionAuditStore::open(path.string());
        ASSERT_TRUE(store);
        ASSERT_TRUE(store->saveReport(r, kNow + 172800, "PC", "192.0.2.2"));
    }
    {
        auto store = SessionAuditStore::open(path.string());
        ASSERT_TRUE(store);
        ASSERT_TRUE(store->interruptAll());
        r.set_revision(2);
        r.clear_audit_grant_token();
        r.set_state(proto::SessionAuditRecord::FINISHED);
        r.set_ended_at(kNow + 100);
        ASSERT_TRUE(store->saveReport(r, kNow + 172801, "PC renamed", "192.0.2.3"));
        proto::SessionAuditList rows;
        ASSERT_TRUE(store->auditList(proto::SessionAuditRequest(), &rows));
        ASSERT_EQ(rows.record_size(), 1);
        EXPECT_TRUE(rows.record(0).router_identity_verified());
        EXPECT_EQ(rows.record(0).router_user_name(), "petrova");
        EXPECT_TRUE(rows.record(0).audit_grant_token().empty());
    }
    std::error_code error;
    std::filesystem::remove(path, error);
    std::filesystem::remove(path.string() + "-wal", error);
    std::filesystem::remove(path.string() + "-shm", error);
}

TEST(SessionAuditPersistenceTest, IdentityWriteFailureRollsBackBothSessionAndGrantBinding)
{
    const auto suffix = std::chrono::steady_clock::now().time_since_epoch().count();
    const std::filesystem::path path = std::filesystem::path(testing::TempDir()) /
        ("aspia-audit-rollback-" + std::to_string(suffix) + ".db3");
    {
        auto store = SessionAuditStore::open(path.string());
        ASSERT_TRUE(store);
        const std::string grant(16, 'g');
        ASSERT_TRUE(store->issueGrant(42, grant, "petrova", "192.0.2.90", kNow));
        sqlite3* injection = nullptr;
        ASSERT_EQ(sqlite3_open(path.string().c_str(), &injection), SQLITE_OK);
        ASSERT_EQ(sqlite3_exec(injection,
            "CREATE TRIGGER fail_identity BEFORE INSERT ON audit_router_identity "
            "BEGIN SELECT RAISE(ABORT,'injected identity write failure'); END;",
            nullptr, nullptr, nullptr), SQLITE_OK);
        auto rejected = record('a');
        rejected.set_audit_grant_token(grant);
        EXPECT_FALSE(store->saveReport(rejected, kNow, "PC", "192.0.2.2"));
        proto::SessionAuditList rows;
        ASSERT_TRUE(store->auditList(proto::SessionAuditRequest(), &rows));
        EXPECT_EQ(rows.record_size(), 0);
        ASSERT_EQ(sqlite3_exec(injection, "DROP TRIGGER fail_identity", nullptr, nullptr, nullptr), SQLITE_OK);
        EXPECT_EQ(sqlite3_close(injection), SQLITE_OK);
        auto accepted = record('b');
        accepted.set_audit_grant_token(grant);
        ASSERT_TRUE(store->saveReport(accepted, kNow, "PC", "192.0.2.2"));
        ASSERT_TRUE(store->auditList(proto::SessionAuditRequest(), &rows));
        ASSERT_EQ(rows.record_size(), 1);
        EXPECT_TRUE(rows.record(0).router_identity_verified());
    }
    std::error_code error;
    std::filesystem::remove(path, error);
    std::filesystem::remove(path.string() + "-wal", error);
    std::filesystem::remove(path.string() + "-shm", error);
}

TEST(SessionAuditPersistenceTest, CommittedOutboxAndJournalSurviveReopen)
{
    const auto suffix = std::chrono::steady_clock::now().time_since_epoch().count();
    const std::filesystem::path path = std::filesystem::path(testing::TempDir()) /
        ("aspia-audit-" + std::to_string(suffix) + ".db3");
    {
        auto store = SessionAuditStore::open(path.string());
        ASSERT_TRUE(store);
        auto r = record();
        ASSERT_TRUE(store->queue(&r));
        ASSERT_TRUE(store->saveReport(r, kNow, "PC", "192.0.2.2"));
    }
    {
        auto store = SessionAuditStore::open(path.string());
        ASSERT_TRUE(store);
        EXPECT_EQ(store->pending(42, 100).size(), 1);
        proto::SessionAuditList result;
        ASSERT_TRUE(store->auditList(proto::SessionAuditRequest(), &result));
        EXPECT_EQ(result.record_size(), 1);
    }
    std::error_code error;
    std::filesystem::remove(path, error);
    std::filesystem::remove(path.string() + "-wal", error);
    std::filesystem::remove(path.string() + "-shm", error);
}

TEST_F(SessionAuditStoreTest, RouterRoleIsSnapshotAndHostCannotPromoteIt)
{
    const std::string user_grant(16, 'u');
    ASSERT_TRUE(store->issueGrant(42, user_grant, "operator", "192.0.2.90", kNow,
        proto::ROUTER_OPERATOR_USER));
    auto r = record();
    r.set_audit_grant_token(user_grant);
    r.set_router_operator_role(proto::ROUTER_OPERATOR_ADMIN);
    ASSERT_TRUE(save(r));
    auto rows = list();
    ASSERT_EQ(rows.record_size(), 1);
    EXPECT_EQ(rows.record(0).router_operator_role(), proto::ROUTER_OPERATOR_USER);

    // A new login has admin rights. Its grant must not rewrite an older accepted session.
    const std::string admin_grant(16, 'a');
    ASSERT_TRUE(store->issueGrant(42, admin_grant, "operator", "192.0.2.90", kNow,
        proto::ROUTER_OPERATOR_ADMIN));
    r.set_revision(2);
    r.set_audit_grant_token(admin_grant);
    ASSERT_TRUE(save(r));
    rows = list();
    EXPECT_EQ(rows.record(0).router_operator_role(), proto::ROUTER_OPERATOR_USER);
    auto second = record('b');
    second.set_audit_grant_token(admin_grant);
    ASSERT_TRUE(save(second));
    rows = list();
    ASSERT_EQ(rows.record_size(), 2);
    EXPECT_EQ(rows.record(0).router_operator_role(), proto::ROUTER_OPERATOR_ADMIN);
    EXPECT_EQ(rows.record(1).router_operator_role(), proto::ROUTER_OPERATOR_USER);
}

TEST_F(SessionAuditStoreTest, UnverifiedAndLegacyRolesStayUnknown)
{
    auto direct = record();
    direct.set_router_operator_role(proto::ROUTER_OPERATOR_ADMIN);
    direct.set_router_identity_verified(true);
    direct.set_router_user_name("Admin");
    ASSERT_TRUE(save(direct));
    EXPECT_EQ(list().record(0).router_operator_role(), proto::ROUTER_OPERATOR_UNKNOWN);
    const std::string grant(16, 'g');
    ASSERT_TRUE(store->issueGrant(42, grant, "Admin", "192.0.2.90", kNow));
    auto legacy = record('b');
    legacy.set_audit_grant_token(grant);
    ASSERT_TRUE(save(legacy));
    const auto rows = list();
    ASSERT_TRUE(rows.record(0).router_identity_verified());
    EXPECT_EQ(rows.record(0).router_operator_role(), proto::ROUTER_OPERATOR_UNKNOWN);
}

TEST(SessionAuditPersistenceTest, MigratesOldGrantSchemaAndKeepsRolesAcrossRestart)
{
    const auto suffix = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto path = std::filesystem::path(testing::TempDir()) /
        ("aspia-role-migration-" + std::to_string(suffix) + ".db3");
    sqlite3* db = nullptr;
    ASSERT_EQ(sqlite3_open(path.string().c_str(), &db), SQLITE_OK);
    ASSERT_EQ(sqlite3_exec(db,
        "CREATE TABLE audit_grants(token BLOB PRIMARY KEY,host_id INTEGER NOT NULL,"
        "router_user_name TEXT NOT NULL,client_address TEXT NOT NULL,created_at INTEGER NOT NULL,"
        "event_id BLOB NOT NULL DEFAULT X'');"
        "CREATE TABLE audit_router_identity(host_id INTEGER NOT NULL,event_id BLOB NOT NULL,"
        "router_user_name TEXT NOT NULL,client_address TEXT NOT NULL,PRIMARY KEY(host_id,event_id));"
        "INSERT INTO audit_grants VALUES(CAST('gggggggggggggggg' AS BLOB),42,'old-user','192.0.2.90',1800000000,X'');",
        nullptr, nullptr, nullptr), SQLITE_OK);
    ASSERT_EQ(sqlite3_close(db), SQLITE_OK);
    {
        auto store = SessionAuditStore::open(path.string());
        ASSERT_TRUE(store);
        auto old = record();
        old.set_audit_grant_token(std::string(16, 'g'));
        ASSERT_TRUE(store->saveReport(old, kNow, "PC", "192.0.2.2"));
        ASSERT_TRUE(store->issueGrant(42, std::string(16, 'n'), "new-user", "192.0.2.91", kNow,
            proto::ROUTER_OPERATOR_ADMIN));
    }
    {
        auto store = SessionAuditStore::open(path.string());
        ASSERT_TRUE(store); // Reopening repeats the migration safely.
        auto fresh = record('b');
        fresh.set_audit_grant_token(std::string(16, 'n'));
        ASSERT_TRUE(store->saveReport(fresh, kNow, "PC", "192.0.2.2"));
        proto::SessionAuditList rows;
        ASSERT_TRUE(store->auditList(proto::SessionAuditRequest(), &rows));
        ASSERT_EQ(rows.record_size(), 2);
        EXPECT_EQ(rows.record(0).router_operator_role(), proto::ROUTER_OPERATOR_ADMIN);
        EXPECT_EQ(rows.record(1).router_user_name(), "old-user");
        EXPECT_EQ(rows.record(1).router_operator_role(), proto::ROUTER_OPERATOR_UNKNOWN);
    }
    std::error_code error;
    std::filesystem::remove(path, error);
    std::filesystem::remove(path.string() + "-wal", error);
    std::filesystem::remove(path.string() + "-shm", error);
}

TEST_F(SessionAuditStoreTest, UserStatisticsCountOnlyVerifiedDesktopSessionsOnce)
{
    const auto grant = std::string(16, 'g');
    ASSERT_TRUE(store->issueGrant(42, grant, "operator", "192.0.2.90", kNow));
    auto desktop = record(); desktop.set_audit_grant_token(grant);
    desktop.set_router_user_name("forged");
    ASSERT_TRUE(save(desktop));
    ASSERT_TRUE(save(desktop));
    desktop.set_revision(2); desktop.set_state(proto::SessionAuditRecord::FINISHED);
    desktop.set_ended_at(kNow); ASSERT_TRUE(save(desktop));
    auto unverified = record('b'); unverified.set_router_user_name("operator");
    unverified.set_router_identity_verified(true); ASSERT_TRUE(save(unverified));
    auto reused = record('c'); reused.set_audit_grant_token(grant); ASSERT_TRUE(save(reused));
    auto other_host = record('d', 43); other_host.set_audit_grant_token(grant); ASSERT_TRUE(save(other_host));
    for (uint32_t type : {4u, 8u, 16u})
    {
        const char id = static_cast<char>('d' + type);
        const auto token = std::string(16, id);
        ASSERT_TRUE(store->issueGrant(42, token, "operator", "192.0.2.90", kNow));
        auto poll = record(id); poll.set_session_type(type); poll.set_audit_grant_token(token);
        ASSERT_TRUE(save(poll));
    }
    ASSERT_TRUE(store->issueGrant(42, std::string(16, 'v'), "operator", "192.0.2.90", kNow));
    auto view = record('v'); view.set_session_type(2); view.set_audit_grant_token(std::string(16, 'v'));
    view.set_started_at(kNow - 30); ASSERT_TRUE(save(view)); ASSERT_TRUE(store->interruptAll());
    std::map<std::string, RouterUserSessionStatistics> stats;
    ASSERT_TRUE(store->routerUserSessionStatistics(kNow, &stats));
    ASSERT_EQ(stats.size(), 1u);
    EXPECT_EQ(stats.at("operator").count, 2u);
    EXPECT_EQ(stats.at("operator").count_30_days, 2u);
    EXPECT_EQ(stats.at("operator").last_started_at, kNow - 30);
    EXPECT_EQ(stats.at("operator").first_record_at, kNow - 60);
}

TEST_F(SessionAuditStoreTest, UserStatisticsUseInclusiveRollingBoundaryAndKeepLoginHistoriesSeparate)
{
    constexpr int64_t thirty_days = 30LL * 24 * 60 * 60;
    const int64_t starts[] = {kNow - thirty_days - 1, kNow - thirty_days, kNow, kNow + 1};
    for (int i = 0; i < 4; ++i)
    {
        const char id = static_cast<char>('a' + i);
        const auto token = std::string(16, id);
        ASSERT_TRUE(store->issueGrant(42, token, "old-login", "192.0.2.90", kNow));
        auto r = record(id); r.set_started_at(starts[i]); r.set_audit_grant_token(token);
        ASSERT_TRUE(save(r));
    }
    ASSERT_TRUE(store->issueGrant(42, std::string(16, 'n'), "new-login", "192.0.2.90", kNow));
    auto renamed = record('n'); renamed.set_audit_grant_token(std::string(16, 'n')); ASSERT_TRUE(save(renamed));
    std::map<std::string, RouterUserSessionStatistics> stats;
    ASSERT_TRUE(store->routerUserSessionStatistics(kNow, &stats));
    ASSERT_EQ(stats.size(), 2u);
    EXPECT_EQ(stats.at("old-login").count, 3u);
    EXPECT_EQ(stats.at("old-login").count_30_days, 2u);
    EXPECT_EQ(stats.at("old-login").last_started_at, kNow);
    EXPECT_EQ(stats.at("old-login").first_record_at, starts[0]);
    EXPECT_EQ(stats.at("new-login").count, 1u);
    EXPECT_FALSE(store->routerUserSessionStatistics(0, &stats));
    EXPECT_TRUE(stats.empty());
    EXPECT_FALSE(store->routerUserSessionStatistics(kNow, nullptr));
}

TEST(SessionAuditPersistenceTest, StatisticsBackfillExistingAuditTransactionallyAndSurviveRestart)
{
    const auto suffix = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto path = std::filesystem::path(testing::TempDir()) /
        ("aspia-stats-migration-" + std::to_string(suffix) + ".db3");
    sqlite3* db = nullptr;
    ASSERT_EQ(sqlite3_open(path.string().c_str(), &db), SQLITE_OK);
    ASSERT_EQ(sqlite3_exec(db,
        "CREATE TABLE audit(id INTEGER PRIMARY KEY AUTOINCREMENT,host_id INTEGER NOT NULL,"
        "event_id BLOB NOT NULL,started_at INTEGER NOT NULL,user_name TEXT NOT NULL,"
        "state INTEGER NOT NULL,revision INTEGER NOT NULL,payload BLOB NOT NULL,UNIQUE(host_id,event_id));"
        "CREATE TABLE audit_router_identity(host_id INTEGER NOT NULL,event_id BLOB NOT NULL,"
        "router_user_name TEXT NOT NULL,client_address TEXT NOT NULL,PRIMARY KEY(host_id,event_id));"
        "INSERT INTO audit_router_identity VALUES(42,CAST('aaaaaaaaaaaaaaaa' AS BLOB),'legacy-login','192.0.2.90');",
        nullptr, nullptr, nullptr), SQLITE_OK);
    auto r = record();
    const auto payload = r.SerializeAsString();
    sqlite3_stmt* insert = nullptr;
    ASSERT_EQ(sqlite3_prepare_v2(db, "INSERT INTO audit(host_id,event_id,started_at,user_name,state,revision,payload) "
        "VALUES(42,CAST('aaaaaaaaaaaaaaaa' AS BLOB),?,'ivanov',1,1,?)", -1, &insert, nullptr), SQLITE_OK);
    ASSERT_EQ(sqlite3_bind_int64(insert, 1, r.started_at()), SQLITE_OK);
    ASSERT_EQ(sqlite3_bind_blob(insert, 2, payload.data(), static_cast<int>(payload.size()), SQLITE_TRANSIENT), SQLITE_OK);
    ASSERT_EQ(sqlite3_step(insert), SQLITE_DONE); sqlite3_finalize(insert);
    ASSERT_EQ(sqlite3_close(db), SQLITE_OK);
    for (int attempt = 0; attempt < 2; ++attempt)
    {
        auto reopened = SessionAuditStore::open(path.string()); ASSERT_TRUE(reopened);
        std::map<std::string, RouterUserSessionStatistics> stats;
        ASSERT_TRUE(reopened->routerUserSessionStatistics(kNow, &stats));
        ASSERT_EQ(stats.size(), 1u);
        EXPECT_EQ(stats.at("legacy-login").count, 1u);
        EXPECT_EQ(stats.at("legacy-login").last_started_at, r.started_at());
    }
    std::error_code error;
    std::filesystem::remove(path, error);
    std::filesystem::remove(path.string() + "-wal", error);
    std::filesystem::remove(path.string() + "-shm", error);
}

TEST(SessionAuditPersistenceTest, FailedStatisticsMigrationRollsBackItsMarker)
{
    const auto suffix = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto path = std::filesystem::path(testing::TempDir()) /
        ("aspia-stats-rollback-" + std::to_string(suffix) + ".db3");
    sqlite3* db = nullptr;
    ASSERT_EQ(sqlite3_open(path.string().c_str(), &db), SQLITE_OK);
    ASSERT_EQ(sqlite3_exec(db,
        "CREATE TABLE audit(id INTEGER PRIMARY KEY AUTOINCREMENT,host_id INTEGER NOT NULL,"
        "event_id BLOB NOT NULL,started_at INTEGER NOT NULL,user_name TEXT NOT NULL,"
        "state INTEGER NOT NULL,revision INTEGER NOT NULL,payload BLOB NOT NULL,UNIQUE(host_id,event_id));"
        "INSERT INTO audit VALUES(1,42,CAST('aaaaaaaaaaaaaaaa' AS BLOB),1800000000,'ivanov',1,1,X'FF');",
        nullptr, nullptr, nullptr), SQLITE_OK);
    ASSERT_EQ(sqlite3_close(db), SQLITE_OK);
    EXPECT_FALSE(SessionAuditStore::open(path.string()));
    ASSERT_EQ(sqlite3_open(path.string().c_str(), &db), SQLITE_OK);
    sqlite3_stmt* columns = nullptr;
    ASSERT_EQ(sqlite3_prepare_v2(db, "PRAGMA table_info(audit)", -1, &columns, nullptr), SQLITE_OK);
    while (sqlite3_step(columns) == SQLITE_ROW)
        EXPECT_STRNE(reinterpret_cast<const char*>(sqlite3_column_text(columns, 1)), "session_type");
    sqlite3_finalize(columns); ASSERT_EQ(sqlite3_close(db), SQLITE_OK);
    std::error_code error;
    std::filesystem::remove(path, error);
    std::filesystem::remove(path.string() + "-wal", error);
    std::filesystem::remove(path.string() + "-shm", error);
}

} // namespace
} // namespace common
