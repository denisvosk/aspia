// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#include "host/update_control.h"
#include "base/task_runner.h"
#include <gtest/gtest.h>
#include <deque>
namespace host {
namespace {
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
