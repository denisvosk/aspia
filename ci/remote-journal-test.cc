// Aspia+ / GPL-3.0-or-later
#include "host/remote_activity.h"
#include "host/settings_transfer.h"
#include "console/remote_journal.h"
#include <QTranslator>
#include <gtest/gtest.h>
#include <map>
#include <tuple>
namespace {
using namespace host::activity;
struct Signals {
    Observer detector;
    Counts data{};
    std::vector<std::tuple<unsigned,Span,int64_t,bool>> changes;
    void poll(int64_t at,bool ok=true,bool gap=false){
        detector.sample(at,data,ok,ok,gap,[this](unsigned id,Span span,int64_t end,bool lost){
            changes.emplace_back(id,span,end,lost);
        });
    }
};
TEST(RemoteActivity, WindowLeftAfterDisconnectAndPasswordPrompt) {
    Signals s;
    auto& u=s.data[RemoteUtilities];
    u.windowsKnown=true;u.processes=1;s.poll(5);
    u.inbound=1;s.poll(10);s.poll(15);
    EXPECT_TRUE(s.changes.empty());
    ++u.windows;s.poll(20);s.poll(25);
    ASSERT_EQ(s.changes.size(),1u);
    EXPECT_EQ(s.detector.active(RemoteUtilities).start,20);
    s.poll(30);u.inbound=0;s.poll(35);s.poll(40);s.poll(45);
    ASSERT_EQ(s.changes.size(),2u);
    EXPECT_EQ(std::get<2>(s.changes.back()),30);
    EXPECT_FALSE(s.detector.active(RemoteUtilities).start);
}
TEST(RemoteActivity, IdleServiceAndSingleReconnectAreNotASession) {
    Signals s;s.poll(5);
    auto& r=s.data[RuDesk];r.windowsKnown=true;r.processes=2;r.tcp=1;
    auto& a=s.data[AnyDesk];a.processes=1;a.tcp=1;
    for(int i=10;i<80;i+=5){r.udp=i%2?3:6;r.tcp=i%3?0:1;s.poll(i);}
    ++a.processes;++a.tcp;s.poll(80);--a.tcp;s.poll(85);
    EXPECT_TRUE(s.changes.empty());
    ++a.tcp;s.poll(90);s.poll(95);
    EXPECT_EQ(s.changes.size(),1u);
    --a.tcp;s.poll(100);++a.tcp;s.poll(105);
    EXPECT_EQ(s.changes.size(),1u);
    s.poll(110,false);
    ASSERT_EQ(s.changes.size(),2u);
    EXPECT_TRUE(std::get<3>(s.changes.back()));
}
TEST(RemoteActivity, RdpConfirmedByWindowsOnly) {
    Signals s;s.data[Rdp].processes=1;s.poll(5);s.poll(10);
    EXPECT_EQ(s.detector.active(Rdp).hints,unsigned(Wts));
    s.data[Rdp].processes=0;s.poll(15);
    EXPECT_EQ(s.changes.size(),2u);
}
using Map=std::map<std::string,std::string>;
TEST(Transfer, ProfileRoundTripAndLegacyBackup) {
    Map source{{"TcpPort","8050"},{"Users/0/Verifier","private"},{"RouterPublicKey","key"},
        {"DiagnosticModules","63"},{"DiagnosticPolicyVersion","1"},{"DiagnosticDiskPercent","12"},
        {"DiagnosticShadowDays","7"},{"AutomaticCleanupEnabled","false"},{"TrafficSplitEnabled","true"},
        {"TrafficCatalogEnabled","true"},{"TrafficToolsEnabled","false"},{"RemoteJournalEnabled","false"}};
    const auto copy=host::transfer::profile(source);
    EXPECT_EQ(copy.size(),10u);
    EXPECT_FALSE(copy.count("Users/0/Verifier"));EXPECT_FALSE(copy.count("RouterPublicKey"));
    Map local{{"Users/0/Verifier","unchanged"},{"TcpPort","5555"},{"RouterPublicKey","original"}};
    ASSERT_TRUE(host::transfer::merge(local,copy));
    EXPECT_EQ(local.at("TcpPort"),"5555");EXPECT_EQ(local.at("Users/0/Verifier"),"unchanged");
    EXPECT_EQ(local.at("RouterPublicKey"),"original");
    EXPECT_EQ(host::transfer::profile(local),copy);
    ASSERT_TRUE(host::transfer::merge(local,Map{{"TcpPort","8051"},{"RouterEnabled","false"}}));
    EXPECT_EQ(local.at("TcpPort"),"8051");EXPECT_EQ(local.at("RemoteJournalEnabled"),"false");
    EXPECT_EQ(local.at("AutomaticCleanupEnabled"),"false");
    ASSERT_TRUE(host::transfer::merge(local,source));EXPECT_EQ(local,source);
    for(const auto& item:Map{{"TcpPort","123"},{"DiagnosticModules","-1"},{"RemoteJournalEnabled","wrong"},
                            {"AspiaDiagnosticProfile","2"},{"DiagnosticDiskPercent","51"}}) {
        auto bad=copy;bad[item.first]=item.second;
        EXPECT_FALSE(host::transfer::merge(local,bad));EXPECT_EQ(local,source);
    }
    EXPECT_FALSE(host::transfer::merge(local,Map{}));
    EXPECT_FALSE(host::transfer::merge(local,Map{{"Other","value"}}));
    EXPECT_EQ(local,source);
}
TEST(RemoteJournal, GroupFilterAndRender) {
    using namespace proto::system_info;
    console::RemoteJournal dialog;
    MonitoringSnapshot snapshot;snapshot.set_time_utc(1798660425);
    auto* aspia=snapshot.add_active_remote();aspia->set_started_at(snapshot.time_utc()-685);
    aspia->set_aspia_mode(1);
    dialog.current(QStringLiteral("Office-01"),snapshot);
    snapshot.clear_active_remote();
    auto* rdp=snapshot.add_remote_observations();rdp->set_tool(9);rdp->set_age_seconds(154);
    dialog.current(QStringLiteral("Office-02"),snapshot);
    snapshot.clear_remote_observations();
    auto* u=snapshot.add_remote_observations();u->set_tool(8);u->set_hints(13);u->set_age_seconds(60);
    dialog.current(QStringLiteral("Desk-07"),snapshot);
    MonitoringEvent event;
    for(int i=0;i<6;++i) {
        if(i<4) {
            event.set_kind(i%2?MonitoringEvent::TOOL_START:MonitoringEvent::TOOL_END);
            event.mutable_observation()->set_tool(i<2?6:1);
            event.mutable_observation()->set_age_seconds(122);
            event.mutable_observation()->set_hints(i<2?7:3);
        } else {
            event.set_kind(i%2?MonitoringEvent::REMOTE_START:MonitoringEvent::REMOTE_END);
            event.set_aspia_mode(4);event.set_duration_s(122);event.set_exact_end(true);
        }
        dialog.eventRow(i<2?QStringLiteral("Desk-07"):QStringLiteral("Office-02"),snapshot.time_utc()-122*(i+1),event);
    }
    dialog.issue(QStringLiteral("Shop-03"),QStringLiteral("Host 2.7.2"));
    dialog.updateRows(4,1);
    dialog.resize(1160,710);dialog.show();QApplication::processEvents();
    auto* table=dialog.findChild<QTreeWidget*>();ASSERT_NE(table,nullptr);
    EXPECT_EQ(table->topLevelItemCount(),10);
    const auto path=qEnvironmentVariable("JOURNAL_PREVIEW");
    if(!path.isEmpty()) EXPECT_TRUE(dialog.grab().save(path));
    dialog.findChild<QLineEdit*>()->setText(QStringLiteral("RuDesk"));
    EXPECT_EQ(table->topLevelItemCount(),2);
    dialog.findChild<QLineEdit*>()->clear();
    dialog.findChild<QComboBox*>()->setCurrentIndex(1);
    EXPECT_EQ(table->topLevelItemCount(),2);
    dialog.clearRows();dialog.updateRows(0,1);
    EXPECT_EQ(table->topLevelItemCount(),0);
}
}
int main(int argc,char** argv){
    QApplication app(argc,argv);
    QTranslator translator;
    const auto path=qEnvironmentVariable("JOURNAL_QM");
    if(!path.isEmpty()&&translator.load(path))app.installTranslator(&translator);
    testing::InitGoogleTest(&argc,argv);
    return RUN_ALL_TESTS();
}
