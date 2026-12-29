// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
// Exercise the real scheduler with inert transport/archive implementations.
#include "console/monitoring_controller.h"
#include "console/program_pool.h"
#include "console/monitoring_request.h"
#include "console/monitoring_archive.h"
#include "client/client_proxy.h"
#include <QCoreApplication>
#include <QEventLoop>
#include <QTimer>
#include <QTemporaryDir>
#include <QDateTime>
#include <QCryptographicHash>
#include <QSet>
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
console::MonitoringArchive::Ready archive_ready,reader_check;
console::MonitoringArchive::Restore archive_restore;
QSet<QString> revoked_scopes;
QString scopeFor(const console::InventoryTarget& t) {
    QByteArray value=t.key.toUtf8();value.append('\0');value+=QString::fromStdU16String(t.config.username).toUtf8();value.append('\0');
    if(t.config.router_config)value+=QString::fromStdU16String(t.config.router_config->username).toUtf8();
    return QString::fromLatin1(QCryptographicHash::hash(value,QCryptographicHash::Sha256).toHex());
}
Report savedHistory() {
    Report report;report.set_status(Report::SUCCESS);report.set_journal_id("test");report.set_next_seq(1);
    const auto now=QDateTime::currentSecsSinceEpoch();
    auto* record=report.add_records();record->set_seq(1);record->set_time_utc(now);record->mutable_sample()->set_time_utc(now);
    return report;
}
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
    void SetUp() override { calls.clear(); defer_archive = false; archive_ready = {}; archive_restore = {}; reader_check = {}; revoked_scopes.clear(); }
    void TearDown() override { calls.clear(); archive_ready = {}; archive_restore = {}; reader_check = {}; }
};
}

// No network connection, archive directory, protected storage or worker thread is
// created. Callback copies allow a late transport reply to be simulated.
namespace client { ClientProxy::~ClientProxy() = default; }
namespace console {
MonitoringArchive::MonitoringArchive(Restore restore, Ready ready) {
    archive_restore=std::move(restore);
    if (defer_archive) archive_ready = std::move(ready); else ready(false);
}
MonitoringArchive::~MonitoringArchive() = default;
void MonitoringArchive::checkReader(const client::RouterConfig&,const std::shared_ptr<base::TransferTotals>&,Ready ready){
    reader_check=std::move(ready);
}
void MonitoringArchive::cancelCheck(){reader_check={};}
quint64 MonitoringArchive::diskBytes() const { return 0; }
bool MonitoringArchive::append(QString, Report report, qint64) {
    EXPECT_FALSE(report.has_live_network());
    EXPECT_FALSE(report.has_program_usage());
    return true;
}
bool MonitoringArchive::revoke(const QString& scope) {revoked_scopes.insert(scope);return true;}
MonitoringRequest::MonitoringRequest(const client::Config&, const proto::system_info::MonitoringRequest& query,
    Callback callback, QObject* parent, const std::shared_ptr<base::TransferTotals>&) : QObject(parent), request_(query), callback_(std::move(callback)) {}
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

TEST_F(MonitoringControllerTest, LiveLeadersAreSeparateFromHistoryAndProgramSummaries) {
    MonitoringController controller;const auto pc=target();controller.setTargets({pc});
    controller.setEnabled(true);
    ASSERT_EQ(calls.size(),1);
    EXPECT_TRUE(calls[0].query.want_live_network());
    EXPECT_FALSE(calls[0].query.want_catalog());
    EXPECT_EQ(calls[0].query.program_days(),0u);
    auto reply=response();
    reply.mutable_live_network()->mutable_wan()->mutable_sender()->set_pid(24);
    auto deliver=calls[0].callback;deliver(reply,{});
    EXPECT_EQ(controller.latest(pc.key).live_network().wan().sender().pid(),24u);
    controller.setEnabled(false);controller.setHistoryEnabled(true);
    ASSERT_EQ(calls.size(),2);
    EXPECT_FALSE(calls[1].query.want_live_network());
    EXPECT_EQ(calls[1].query.program_days(),0u);
}

TEST_F(MonitoringControllerTest, WholeBookSelectionSurvivesGroupSwitchOfflineHostAndDelayedReply) {
    MonitoringController controller;
    auto a=target(),b=target();
    b.key=QStringLiteral("z-offline");b.online_state=0;
    controller.setProgramDirectory({a,b,a},QString());
    controller.setTargets({a});
    ASSERT_EQ(controller.programHosts().size(),2);
    ASSERT_TRUE(controller.setWatch({QStringLiteral("F1")}));
    ASSERT_EQ(calls.size(),2);
    EXPECT_TRUE(calls.at(0).query.want_catalog());
    EXPECT_FALSE(calls.at(0).query.has_watch());
    auto good=response();auto* cat=good.mutable_catalog();
    cat->set_supports_name_keys(true);cat->set_enabled(true);
    auto first=calls.at(0).callback,offline=calls.at(1).callback;
    first(good,{});offline({},QStringLiteral("offline"));
    controller.setTargets({b});
    settle(210);
    ASSERT_EQ(calls.size(),3);
    EXPECT_EQ(calls.at(2).query.watch().families(),1u);
    EXPECT_TRUE(calls.at(2).query.watch().persist());
    EXPECT_FALSE(calls.at(2).query.want_catalog());
    auto ack=good;ack.mutable_catalog()->set_watch_applied(true);ack.mutable_catalog()->set_watch_saved(true);
    auto save=calls.at(2).callback;save(ack,{});
    EXPECT_TRUE(controller.programHosts().at(0).applied);
    controller.programEndpointStatus(b.key,1);
    ASSERT_EQ(calls.size(),4);
    auto reconnect=calls.at(3).callback;reconnect(good,{});settle(210);
    ASSERT_EQ(calls.size(),5);
    ASSERT_EQ(calls.at(4).query.watch().families(),1u);
    auto delayed=calls.at(4).callback;
    ASSERT_TRUE(controller.setWatch({}));
    delayed(ack,{});
    ASSERT_EQ(calls.size(),7);
    for(int i:{5,6}){
        ASSERT_TRUE(calls.at(i).query.has_watch());
        EXPECT_TRUE(calls.at(i).query.watch().persist());
        EXPECT_EQ(calls.at(i).query.watch().families(),0u);
        EXPECT_FALSE(controller.programHosts().at(i-5).applied);
        auto clear=calls.at(i).callback;clear(ack,{});
    }
    EXPECT_EQ(controller.programsPending(),0);
    for(const auto& host:controller.programHosts())EXPECT_TRUE(host.applied);
}
TEST_F(MonitoringControllerTest, ActiveUntilRestartDoesNotCountAsSaved) {
    MonitoringController controller;
    controller.setProgramDirectory({target()},QString());
    ASSERT_TRUE(controller.setWatch({QStringLiteral("F1"),QStringLiteral("F4")}));
    ASSERT_EQ(calls.size(),1);
    auto good=response();
    auto* cat=good.mutable_catalog();
    cat->set_supports_name_keys(true);cat->set_enabled(true);
    auto probe=calls.first().callback;
    probe(good,{});
    settle(210);
    ASSERT_EQ(calls.size(),2);
    EXPECT_EQ(calls.at(1).query.watch().families(),9u);
    cat->set_watch_applied(true);cat->set_watch_saved(false);
    auto ack=calls.at(1).callback;
    ack(good,{});
    EXPECT_FALSE(controller.programHosts().first().applied);
    controller.refreshCatalog();
    ASSERT_EQ(calls.size(),3);
    ASSERT_TRUE(calls.at(2).query.has_watch());
    cat->set_watch_saved(true);
    auto retry=calls.at(2).callback;
    retry(good,{});
    EXPECT_TRUE(controller.programHosts().first().applied);
}
TEST_F(MonitoringControllerTest, OlderHostIsNeverSentPersistentRules) {
    MonitoringController controller;
    controller.setProgramDirectory({target()},QString());
    ASSERT_TRUE(controller.setWatch({QStringLiteral("F1")}));
    auto legacy=response();legacy.mutable_catalog()->set_enabled(true);
    ASSERT_EQ(calls.size(),1);
    auto reply=calls.first().callback;reply(legacy,{});
    EXPECT_EQ(controller.programsPending(),0);
    controller.refreshCatalog();
    ASSERT_EQ(calls.size(),2);
    EXPECT_FALSE(calls.at(1).query.has_watch());
    EXPECT_FALSE(controller.programHosts().first().applied);
}
TEST_F(MonitoringControllerTest, CatalogDoesNotDoubleCountOrRetainPathsOnEviction) {
    proto::system_info::NetworkCatalog now,before;
    before.set_enabled(true);
    auto* app=before.add_images();app->set_path("C:\\folder\\A.exe");app->set_pid(27);
    app->set_sha256(std::string(32,'a'));app->set_rx(1254);
    now=before;now.mutable_images(0)->set_rx(2100);
    programs::remember(now,before);
    ASSERT_EQ(now.images_size(),1);EXPECT_EQ(now.images(0).rx(),2100u);
    now.clear_images();programs::remember(now,before);
    ASSERT_EQ(now.images_size(),1);EXPECT_EQ(now.images(0).path(),"A.exe");
    EXPECT_EQ(now.images(0).rx(),0u);EXPECT_EQ(now.images(0).pid(),0u);
}
TEST_F(MonitoringControllerTest, CorrectOnlyCurrentRunAndPreserveOriginalClock) {
    MonitoringController controller; controller.setTargets({target()});
    const auto key=target().key;
    controller.setHistoryEnabled(true);
    ASSERT_EQ(calls.size(),1);
    const auto now=QDateTime::currentSecsSinceEpoch();
    const auto skewed=now-3*86400;
    auto reply=response(skewed);
    reply.mutable_current()->set_host_time_utc(skewed);
    reply.mutable_current()->set_uptime_ms(80000);
    reply.set_run_after_seq(2);
    for (int seq : {2,3}) {
        auto* record=reply.add_records();
        record->set_seq(seq);
        record->set_time_utc(seq==2 ? now-120 : skewed-60);
        record->set_host_time_utc(record->time_utc());
        record->mutable_sample()->set_duration_ms(60000);
    }
    reply.set_next_seq(3);
    const auto callback=calls.front().callback;
    callback(reply,QString());
    ASSERT_EQ(controller.points(key).size(),2);
    EXPECT_EQ(controller.points(key)[0].utc,now-120);
    EXPECT_EQ(controller.points(key)[1].utc,controller.receivedUtc(key)-60);
    EXPECT_EQ(controller.latest(key).current().host_time_utc(),skewed);
    EXPECT_EQ(controller.latest(key).current().time_utc(),controller.receivedUtc(key));
    EXPECT_EQ(controller.liveAgeSeconds(key),0);
}
TEST_F(MonitoringControllerTest, StableScaleAcrossWallTimeChangesAndUnevenResponseDelay) {
    MonitoringController controller; controller.setTargets({target()});
    const auto key=target().key;
    controller.setHistoryEnabled(true);
    const auto start=QDateTime::currentSecsSinceEpoch()-3*86400;
    for(int i=0;i<2;++i){
        if(i)controller.refresh(true);
        ASSERT_EQ(calls.size(),i+1);
        auto reply=response(start+i*60);
        const auto raw=start+i*60+i*3*86400;
        reply.mutable_current()->set_host_time_utc(raw);
        reply.mutable_current()->set_uptime_ms(60000*(i+1));
        auto* record=reply.add_records();
        record->set_seq(i+1);record->set_time_utc(start+i*60);
        record->set_host_time_utc(raw);record->mutable_sample()->set_duration_ms(60000);
        reply.set_next_seq(i+1);
        const auto callback=calls.back().callback;
        callback(reply,QString());
    }
    const auto points=controller.points(key);
    ASSERT_EQ(points.size(),2);
    EXPECT_EQ(points[1].utc-points[0].utc,60);
    EXPECT_EQ(points[1].host_utc-points[0].host_utc,3*86400+60);
}
TEST_F(MonitoringControllerTest, LegacySkewedSampleIsFreshButCachedRepliesDoNotRenewIt) {
    MonitoringController controller; controller.setTargets({target()});
    const auto key=target().key;
    controller.setIntervalSeconds(30);
    controller.setEnabled(true);
    const auto reply=response(QDateTime::currentSecsSinceEpoch()-3*86400);
    ASSERT_EQ(calls.size(),1);
    auto callback=calls.front().callback;
    callback(reply,QString());
    EXPECT_EQ(controller.liveAgeSeconds(key),0);
    const auto first=controller.receivedUtc(key);
    settle(1200);
    controller.refresh(false);
    ASSERT_EQ(calls.size(),2);
    callback=calls.back().callback;
    callback(reply,QString());
    EXPECT_EQ(controller.receivedUtc(key),first);
    EXPECT_GE(controller.liveAgeSeconds(key),1);
}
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
TEST_F(MonitoringControllerTest, EqualTimersUseHistoryForBothViews) {
    MonitoringController controller; controller.setTargets({target()});
    controller.setIntervalSeconds(1); controller.setHistoryIntervalSeconds(1);
    controller.setEnabled(true); controller.setHistoryEnabled(true);
    ASSERT_EQ(calls.size(), 1); EXPECT_FALSE(calls[0].query.history());
    settle(1100); // History becomes due while the initial live request is outstanding.
    ASSERT_EQ(calls.size(), 1);
    calls[0].callback(response(), QString()); settle(200);
    ASSERT_EQ(calls.size(), 2); EXPECT_TRUE(calls[1].query.history());
    settle(1100); // Another interval expires before the history response.
    ASSERT_EQ(calls.size(), 2);
    calls[1].callback(response(), QString()); settle(200);
    ASSERT_EQ(calls.size(), 3); EXPECT_TRUE(calls[2].query.history());
    EXPECT_TRUE(calls[2].query.want_live_network());
    EXPECT_EQ(calls[2].query.after_seq(),1u);
    calls[2].callback(response(), QString()); settle(200);
    EXPECT_EQ(calls.size(),3); // no extra live pass queued behind the history pass
}
TEST_F(MonitoringControllerTest, FasterLiveTimerResumesWithoutReplayingHistory) {
    MonitoringController controller;controller.setTargets({target()});
    controller.setEnabled(true);
    ASSERT_EQ(calls.size(),1);
    calls[0].callback(response(),QString());
    controller.setHistoryEnabled(true);
    ASSERT_EQ(calls.size(),2);
    calls[1].callback(response(),QString());
    controller.setIntervalSeconds(1);settle(1200);
    ASSERT_EQ(calls.size(),3);
    const auto& query=calls[2].query;
    EXPECT_TRUE(query.want_live_network());
    EXPECT_FALSE(query.history());EXPECT_FALSE(query.want_tracks());
    EXPECT_TRUE(query.journal_id().empty());EXPECT_EQ(query.after_seq(),0u);
    EXPECT_EQ(query.limit(),0u);EXPECT_EQ(query.from_utc(),0);
    EXPECT_FALSE(controller.pollTraffic().isEmpty());
    controller.stop();controller.setTargets({});
    EXPECT_TRUE(controller.pollTraffic().isEmpty());
}
static InventoryTarget offlineTarget(){
    auto t=target();t.host_id=1;t.config.username=u"host";
    auto& router=t.config.router_config.emplace();
    router.address=u"router";router.port=8060;router.username=u"admin";router.password=u"test";
    return t;
}
TEST_F(MonitoringControllerTest, OfflineArchiveOpensOnlyAfterRouterAdminLoginAndNeverFeedsCurrentCounters){
    defer_archive=true;
    MonitoringController controller;auto t=offlineTarget();
    controller.setTargets({t});controller.setHistoryEnabled(true);
    archive_restore(scopeFor(t),savedHistory(),QDateTime::currentSecsSinceEpoch()-3*86400);
    archive_ready(true);ASSERT_EQ(calls.size(),1);
    EXPECT_EQ(calls[0].query.after_seq(),1u);
    EXPECT_LT(calls[0].query.from_utc(),QDateTime::currentSecsSinceEpoch()-2*86400);
    calls[0].callback(Report(),QStringLiteral("Offline"));
    EXPECT_TRUE(controller.points(t.key).isEmpty());
    ASSERT_TRUE(bool(reader_check));auto late=reader_check;late(true);
    EXPECT_TRUE(controller.archiveOnly(t.key));
    EXPECT_EQ(controller.points(t.key).size(),1);
    EXPECT_FALSE(controller.latest(t.key).has_current());EXPECT_LT(controller.liveAgeSeconds(t.key),0);
    controller.refresh(true);ASSERT_EQ(calls.size(),2);
    Report denied;denied.set_status(Report::ACCESS_DENIED);calls[1].callback(denied,QString());
    late(true);
    EXPECT_TRUE(controller.points(t.key).isEmpty());EXPECT_FALSE(controller.historyReceived(t.key));
}
TEST_F(MonitoringControllerTest, ArchiveCheckDoesNotQueueBehindLivePolling){
    defer_archive=true;
    MonitoringController controller;const auto t=offlineTarget();
    controller.setTargets({t});controller.setEnabled(true);
    archive_restore(scopeFor(t),savedHistory(),QDateTime::currentSecsSinceEpoch()-86400);
    archive_ready(true);ASSERT_EQ(calls.size(),1);
    ASSERT_FALSE(calls[0].query.history());ASSERT_FALSE(bool(reader_check));
    controller.setHistoryEnabled(true);
    ASSERT_TRUE(bool(reader_check));reader_check(true);
    EXPECT_TRUE(controller.archiveOnly(t.key));
    EXPECT_EQ(controller.points(t.key).size(),1);
    EXPECT_EQ(calls.size(),1);
}
TEST_F(MonitoringControllerTest, DelayedArchiveLoginCannotCrossCredentialChange){
    defer_archive=true;
    MonitoringController controller;auto t=offlineTarget();
    controller.setTargets({t});controller.setHistoryEnabled(true);
    archive_restore(scopeFor(t),savedHistory(),QDateTime::currentSecsSinceEpoch()-86400);
    archive_ready(true);ASSERT_TRUE(bool(reader_check));auto late=reader_check;
    t.config.password=u"changed";controller.setTargets({t});late(true);
    EXPECT_TRUE(controller.points(t.key).isEmpty());EXPECT_FALSE(controller.archiveOnly(t.key));
}
TEST_F(MonitoringControllerTest, WidenAfterRestartSkipsKnownTailAndContinuesInterruptedBackfill){
    defer_archive=true;
    const auto now=QDateTime::currentSecsSinceEpoch();
    const auto t=target();MonitoringController controller;controller.setTargets({t});
    controller.setHistoryFrom(now-7*86400);controller.setHistoryEnabled(true);
    auto tail=savedHistory();tail.mutable_records(0)->set_seq(300);tail.set_next_seq(300);
    archive_restore(scopeFor(t),tail,now-86400);
    auto older=savedHistory();older.mutable_records(0)->set_seq(2);older.set_next_seq(2);older.set_more(true);
    archive_restore(scopeFor(t),older,now-7*86400);
    archive_ready(true);ASSERT_EQ(calls.size(),1);
    EXPECT_EQ(calls[0].query.after_seq(),2u);
    EXPECT_EQ(calls[0].query.cached_first_seq(),300u);
    EXPECT_EQ(calls[0].query.cached_last_seq(),300u);
    auto more=savedHistory();more.mutable_records(0)->set_seq(3);more.set_next_seq(300);
    calls[0].callback(more,{});
    EXPECT_EQ(controller.points(t.key).size(),3);
    controller.refresh(true);ASSERT_EQ(calls.size(),2);
    EXPECT_EQ(calls[1].query.after_seq(),300u);
    EXPECT_EQ(calls[1].query.cached_last_seq(),0u);
}
TEST_F(MonitoringControllerTest, RestoredHistoryNeedsFreshPermissionEvenAfterTimeout) {
    defer_archive=true;MonitoringController controller;const auto t=target();controller.setTargets({t});controller.setHistoryEnabled(true);
    ASSERT_TRUE(bool(archive_restore));archive_restore(scopeFor(t),savedHistory(),QDateTime::currentSecsSinceEpoch()-3600);
    archive_ready(true);ASSERT_EQ(calls.size(),1);
    EXPECT_TRUE(controller.points(t.key).isEmpty());EXPECT_FALSE(controller.historyReceived(t.key));
    calls[0].callback(Report(),QStringLiteral("Timeout"));EXPECT_TRUE(controller.points(t.key).isEmpty());
    controller.refresh(true);ASSERT_EQ(calls.size(),2);calls[1].callback(response(),QString());
    EXPECT_EQ(controller.points(t.key).size(),1);EXPECT_TRUE(controller.historyReceived(t.key));
}
TEST_F(MonitoringControllerTest, DenialRevokesOnlyCurrentScopeAndClearsRestoredHistory) {
    defer_archive=true;MonitoringController controller;const auto t=target();controller.setTargets({t});controller.setHistoryEnabled(true);
    archive_restore(scopeFor(t),savedHistory(),QDateTime::currentSecsSinceEpoch()-3600);archive_ready(true);
    ASSERT_EQ(calls.size(),1);Report denied;denied.set_status(Report::ACCESS_DENIED);calls[0].callback(denied,QString());
    EXPECT_EQ(revoked_scopes,QSet<QString>{scopeFor(t)});EXPECT_TRUE(controller.points(t.key).isEmpty());
    controller.refresh(true);ASSERT_EQ(calls.size(),2);calls[1].callback(response(),QString());
    EXPECT_TRUE(controller.points(t.key).isEmpty());
}
TEST_F(MonitoringControllerTest, ChangedCredentialsWithChangedGroupSizeCannotReuseAuthorization) {
    MonitoringController controller;auto t=target();controller.setTargets({t});controller.setHistoryEnabled(true);
    ASSERT_EQ(calls.size(),1);calls[0].callback(savedHistory(),QString());EXPECT_EQ(controller.points(t.key).size(),1);
    t.config.password=u"changed";auto second=target();second.key=QStringLiteral("another");
    controller.setTargets({t,second});EXPECT_TRUE(controller.points(t.key).isEmpty());EXPECT_FALSE(controller.historyReceived(t.key));
}
TEST_F(MonitoringControllerTest, PersistentGenerationRevokesOneScopeAndFailsClosedOnCorruption) {
    QTemporaryDir directory;ASSERT_TRUE(directory.isValid());const QString a(64,QLatin1Char('a')),b(64,QLatin1Char('b'));
    QString before,other,after,reopened;ASSERT_TRUE(monitoring_archive_detail::generation(directory.path(),a,&before));
    ASSERT_TRUE(monitoring_archive_detail::generation(directory.path(),b,&other));
    ASSERT_TRUE(monitoring_archive_detail::revoke(directory.path(),a));ASSERT_TRUE(monitoring_archive_detail::generation(directory.path(),a,&after));EXPECT_NE(before,after);
    ASSERT_TRUE(monitoring_archive_detail::generation(directory.path(),a,&reopened));EXPECT_EQ(after,reopened);
    ASSERT_TRUE(monitoring_archive_detail::generation(directory.path(),b,&reopened));EXPECT_EQ(other,reopened);
    QFile corrupt(QDir(directory.path()).filePath(QStringLiteral("scope-")+a+QStringLiteral(".epoch")));ASSERT_TRUE(corrupt.open(QIODevice::WriteOnly|QIODevice::Truncate));corrupt.write("bad");corrupt.close();
    EXPECT_FALSE(monitoring_archive_detail::generation(directory.path(),a,&reopened));
    EXPECT_FALSE(monitoring_archive_detail::revoke(directory.path(),QStringLiteral("../other")));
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
