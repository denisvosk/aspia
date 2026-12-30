// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#include "host/update_control.h"
#include "host/manual_update_clock.h"
#include "base/task_runner.h"
#include <gtest/gtest.h>
#include <deque>
namespace host {
namespace {
constexpr std::int64_t kRouterUtc = 1798617600; // 2026-12-30 UTC

TEST(ManualUpdateClock, CorrectsBothDirectionsOnceAndAccountsForElapsedTime) {
    for (const int days : {-42, 31}) {
        int writes = 0;
        auto write = [&](std::int64_t utc) {
            ++writes;
            EXPECT_EQ(utc, kRouterUtc + 2);
            return 0u;
        };
        const auto result = manual_update_clock::synchronize(
            {kRouterUtc, 1000}, 3000, kRouterUtc + days * 86400, write);
        EXPECT_TRUE(result.adjusted);
        EXPECT_EQ(result.error, 0u);
        EXPECT_EQ(writes, 1);
    }
}

TEST(ManualUpdateClock, RejectsMissingStaleAndImplausibleRouterTime) {
    int writes = 0;
    auto write = [&](std::int64_t) { ++writes; return 0u; };
    using Reading = common::monitor_clock::Reading;
    for (const auto& sample : {Reading{0, 6000}, Reading{-1, 6000}, Reading{1, 6000},
                               Reading{4102444800LL, 6000}, Reading{INT64_MAX, 6000},
                               Reading{kRouterUtc, 6001}, Reading{kRouterUtc, 999}}) {
        const auto result = manual_update_clock::synchronize(sample, 6000, kRouterUtc - 86400, write);
        EXPECT_EQ(result.reference_utc, 0);
        EXPECT_FALSE(result.adjusted);
    }
    EXPECT_EQ(writes, 0);
}

TEST(ManualUpdateClock, ToleratesSmallDifferencesAndReportsWriteFailure) {
    int writes = 0;
    auto denied = [&](std::int64_t) { ++writes; return 1314u; };
    for (const int delta : {-5, 0, 5}) {
        const auto result = manual_update_clock::synchronize(
            {kRouterUtc, 9000}, 9000, kRouterUtc + delta, denied);
        EXPECT_EQ(result.reference_utc, kRouterUtc);
        EXPECT_FALSE(result.adjusted);
        EXPECT_EQ(result.error, 0u);
    }
    EXPECT_EQ(writes, 0);
    const auto result = manual_update_clock::synchronize(
        {kRouterUtc, 9000}, 9000, kRouterUtc - 6, denied);
    EXPECT_FALSE(result.adjusted);
    EXPECT_EQ(result.error, 1314u);
    EXPECT_EQ(writes, 1);
}

class QueueRunner final : public base::TaskRunner {
public:
    std::deque<Callback> tasks;
    bool belongsToCurrentThread() const override { return true; }
    void postTask(Callback task) override { tasks.push_back(std::move(task)); }
    void postDelayedTask(Callback task, const Milliseconds&) override { postTask(std::move(task)); }
    void postNonNestableTask(Callback task) override { postTask(std::move(task)); }
    void postNonNestableDelayedTask(Callback task, const Milliseconds&) override { postTask(std::move(task)); }
    void postQuit() override {}
    void drain() { while (!tasks.empty()) { auto task = std::move(tasks.front()); tasks.pop_front(); task(); } }
};
TEST(HostUpdateControl, ExecutesOnOwnerAndRepliesOnRequestRunner) {
    auto owner = std::make_shared<QueueRunner>(); auto reply = std::make_shared<QueueRunner>();
    auto lifetime = std::make_shared<int>(0); bool invoked = false, delivered = false;
    UpdateControl::instance().attach(owner, lifetime, [&](const auto& query) {
        invoked = true; EXPECT_EQ(query.action(), UpdateControl::Request::UPDATE);
        UpdateControl::Report report; report.set_status(UpdateControl::Report::CHECKING); return report;
    });
    UpdateControl::Request query; query.set_action(UpdateControl::Request::UPDATE);
    UpdateControl::instance().request(query, reply, [&](auto report) { delivered = true; EXPECT_EQ(report.status(), UpdateControl::Report::CHECKING); });
    EXPECT_FALSE(invoked); EXPECT_FALSE(delivered);
    owner->drain(); EXPECT_TRUE(invoked); EXPECT_FALSE(delivered);
    reply->drain(); EXPECT_TRUE(delivered); UpdateControl::instance().detach();
}
TEST(HostUpdateControl, DestroyedOwnerNeverRunsQueuedCommand) {
    auto owner = std::make_shared<QueueRunner>(); auto reply = std::make_shared<QueueRunner>();
    auto lifetime = std::make_shared<int>(0); bool invoked = false, delivered = false;
    UpdateControl::instance().attach(owner, lifetime, [&](const auto&) { invoked = true; return UpdateControl::Report(); });
    UpdateControl::instance().request({}, reply, [&](auto report) { delivered = true; EXPECT_EQ(report.status(), UpdateControl::Report::UNAVAILABLE); });
    lifetime.reset(); UpdateControl::instance().detach(); owner->drain(); reply->drain();
    EXPECT_FALSE(invoked); EXPECT_TRUE(delivered);
}
TEST(HostUpdateControl, MissingServiceFailsClosed) {
    auto reply = std::make_shared<QueueRunner>(); bool delivered = false;
    UpdateControl::instance().detach(); UpdateControl::instance().request({}, reply, [&](auto report) {
        delivered = true; EXPECT_EQ(report.status(), UpdateControl::Report::UNAVAILABLE);
    });
    reply->drain(); EXPECT_TRUE(delivered);
}
}
}
