// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
// Exercise the real scheduler with inert transport/archive implementations.
#include "console/monitoring_controller.h"
#include "console/monitoring_request.h"
#include "console/monitoring_archive.h"
#include "client/client_proxy.h"
#include <QCoreApplication>
#include <QEventLoop>
#include <QTimer>
#include <gtest/gtest.h>

namespace {
using Report = proto::system_info::MonitoringReport;
struct Call {
    QPointer<console::MonitoringRequest> request;
    proto::system_info::MonitoringRequest query;
    console::MonitoringRequest::Callback callback;
};
QVector<Call> calls;
bool defer_archive = false;
console::MonitoringArchive::Ready archive_ready;
void settle(int milliseconds) {
    QEventLoop loop;
    QTimer::singleShot(milliseconds, &loop, &QEventLoop::quit);
    loop.exec();
}
Report response(qint64 time = 100) {
    Report result; result.set_status(Report::SUCCESS); result.set_journal_id("test");
    result.set_next_seq(1); result.mutable_current()->set_time_utc(time); return result;
}
console::InventoryTarget target() {
    console::InventoryTarget result; result.key = QStringLiteral("test-endpoint");
    result.name = QStringLiteral("Computer"); result.address = QStringLiteral("1"); return result;
}
class MonitoringControllerTest : public testing::Test {
    void SetUp() override { calls.clear(); defer_archive = false; archive_ready = {}; }
    void TearDown() override { calls.clear(); archive_ready = {}; }
};
}

// No network connection, archive directory, protected storage or worker thread is
// created. Callback copies allow a late transport reply to be simulated.
namespace client { ClientProxy::~ClientProxy() = default; }
namespace console {
MonitoringArchive::MonitoringArchive(Restore, Ready ready) {
    if (defer_archive) archive_ready = std::move(ready); else ready(false);
}
MonitoringArchive::~MonitoringArchive() = default;
bool MonitoringArchive::append(QString, Report, qint64) { return true; }
MonitoringRequest::MonitoringRequest(const client::Config&, const proto::system_info::MonitoringRequest& query,
    Callback callback, QObject* parent) : QObject(parent), request_(query), callback_(std::move(callback)) {}
MonitoringRequest::~MonitoringRequest() = default;
void MonitoringRequest::begin() { calls.push_back({this, request_, callback_}); }
void MonitoringRequest::readNext(const proto::system_info::MonitoringRequest& query) { request_ = query; begin(); }
void MonitoringRequest::close() { done_ = true; callback_ = {}; }
void MonitoringRequest::start(std::shared_ptr<client::SystemInfoControlProxy>) {}
void MonitoringRequest::setSystemInfo(const proto::system_info::SystemInfo&) {}
void MonitoringRequest::onStopped() {}
void MonitoringRequest::onHostDisconnected(base::TcpChannel::ErrorCode) {}
void MonitoringRequest::onWaitForRouterTimeout() {}
void MonitoringRequest::onWaitForHostTimeout() {}
void MonitoringRequest::onVersionMismatch() {}
void MonitoringRequest::onAccessDenied(base::ClientAuthenticator::ErrorCode) {}
void MonitoringRequest::onRouterError(const client::RouterController::Error&) {}

TEST_F(MonitoringControllerTest, StopCancelsHistoryTimerQueuedPageAndLateReply) {
    MonitoringController controller; controller.setTargets({target()});
    controller.setHistoryIntervalSeconds(1); controller.setHistoryEnabled(true);
    ASSERT_EQ(calls.size(), 1); EXPECT_TRUE(calls[0].query.history());
    const auto late = calls[0].callback;
    auto first = response(); first.set_more(true); late(first, QString());
    controller.refresh(true);
    controller.setHistoryEnabled(false);
    EXPECT_FALSE(controller.busy()); EXPECT_FALSE(controller.isHistoryEnabled());
    EXPECT_TRUE(calls[0].request.isNull());
    late(response(999), QString());
    EXPECT_EQ(controller.latest(target().key).current().time_utc(), 100);
    settle(1300);
    EXPECT_EQ(calls.size(), 1); EXPECT_FALSE(controller.busy());
}
TEST_F(MonitoringControllerTest, ClosingStatisticsPreservesComputersLivePolling) {
    MonitoringController controller; controller.setTargets({target()});
    controller.setIntervalSeconds(1); controller.setHistoryIntervalSeconds(1);
    controller.setEnabled(true); controller.setHistoryEnabled(true);
    ASSERT_EQ(calls.size(), 1); EXPECT_FALSE(calls[0].query.history());
    calls[0].callback(response(), QString()); settle(200);
    ASSERT_EQ(calls.size(), 2); EXPECT_TRUE(calls[1].query.history());
    controller.setHistoryEnabled(false);
    EXPECT_TRUE(controller.isEnabled()); EXPECT_FALSE(controller.isHistoryEnabled());
    settle(1100);
    ASSERT_GT(calls.size(), 2);
    for (int i = 2; i < calls.size(); ++i) EXPECT_FALSE(calls[i].query.history());
}
TEST_F(MonitoringControllerTest, StoppingComputersDoesNotCancelStatistics) {
    MonitoringController controller; controller.setTargets({target()});
    controller.setHistoryIntervalSeconds(1); controller.setHistoryEnabled(true);
    controller.setEnabled(true); controller.setEnabled(false);
    EXPECT_TRUE(controller.isHistoryEnabled()); EXPECT_TRUE(controller.busy());
    ASSERT_EQ(calls.size(), 1); EXPECT_FALSE(calls[0].request.isNull());
    calls[0].callback(response(), QString()); settle(1200);
    ASSERT_GT(calls.size(), 1);
    for (const auto& call : calls) EXPECT_TRUE(call.query.history());
}
TEST_F(MonitoringControllerTest, DeferredArchiveCannotRestartClosedHistory) {
    defer_archive = true;
    MonitoringController controller; controller.setTargets({target()});
    controller.setEnabled(true); controller.setHistoryEnabled(true);
    controller.setHistoryEnabled(false); ASSERT_TRUE(calls.isEmpty());
    ASSERT_TRUE(bool(archive_ready)); archive_ready(false); settle(50);
    ASSERT_EQ(calls.size(), 1); EXPECT_FALSE(calls[0].query.history());
}
TEST_F(MonitoringControllerTest, OldRetryCannotJoinRestartedStatisticsCycle) {
    MonitoringController controller; controller.setTargets({target()});
    controller.setHistoryEnabled(true); ASSERT_EQ(calls.size(), 1);
    const auto late = calls[0].callback; Report busy; busy.set_status(Report::BUSY); late(busy, QString());
    controller.setHistoryEnabled(false); controller.setHistoryEnabled(true);
    ASSERT_EQ(calls.size(), 2);
    calls[1].callback(response(200), QString()); late(response(999), QString()); settle(1150);
    EXPECT_EQ(calls.size(), 2); EXPECT_EQ(controller.latest(target().key).current().time_utc(), 200);
}
TEST_F(MonitoringControllerTest, ContinuousLivePollingDoesNotStarveHistory) {
    MonitoringController controller; controller.setTargets({target()});
    controller.setIntervalSeconds(1); controller.setHistoryIntervalSeconds(1);
    controller.setEnabled(true); controller.setHistoryEnabled(true);
    ASSERT_EQ(calls.size(), 1); EXPECT_FALSE(calls[0].query.history());
    settle(1100); // Both one-second timers request another sweep while live is busy.
    ASSERT_EQ(calls.size(), 1);
    calls[0].callback(response(), QString()); settle(200);
    ASSERT_EQ(calls.size(), 2); EXPECT_TRUE(calls[1].query.history());
    settle(1100); // Both queues remain continuously busy while history is in flight.
    ASSERT_EQ(calls.size(), 2);
    calls[1].callback(response(), QString()); settle(200);
    ASSERT_EQ(calls.size(), 3); EXPECT_FALSE(calls[2].query.history());
}
TEST_F(MonitoringControllerTest, GlobalStopDisablesBothTimers) {
    MonitoringController controller; controller.setTargets({target()});
    controller.setIntervalSeconds(1); controller.setHistoryIntervalSeconds(1);
    controller.setEnabled(true); controller.setHistoryEnabled(true); controller.stop();
    EXPECT_FALSE(controller.isEnabled()); EXPECT_FALSE(controller.isHistoryEnabled()); EXPECT_FALSE(controller.busy());
    settle(1150); EXPECT_EQ(calls.size(), 1);
}
} // namespace console

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
