// SPDX-License-Identifier: GPL-3.0-or-later
#include "console/diagnostic_report.h"
#include "host/kes_notifications.h"
#include <gtest/gtest.h>
#include <QJsonArray>
#include <limits>
namespace console {
TEST(DiagnosticReport, PreserveLargeIdentifiersWithoutFloatingPointLoss) {
    proto::system_info::DiagnosticsReport r;
    r.set_status(proto::system_info::DiagnosticsReport::SUCCESS);
    auto* event = r.add_events(); event->set_record_id(std::numeric_limits<uint64_t>::max());
    auto* check = r.add_checks(); check->set_maximum(std::numeric_limits<uint64_t>::max());
    const auto page = diagnosticPage(r);
    EXPECT_EQ(page.value(QStringLiteral("events")).toArray()[0].toObject().value(QStringLiteral("record_id")).toString(), QStringLiteral("18446744073709551615"));
    EXPECT_EQ(page.value(QStringLiteral("checks")).toArray()[0].toObject().value(QStringLiteral("maximum")).toString(), QStringLiteral("18446744073709551615"));
}
TEST(DiagnosticReport, EscapeEventAndComputerTextInStandaloneHtml) {
    proto::system_info::DiagnosticsReport r;
    auto* event = r.add_events(); event->set_message("<script>alert(1)</script>"); event->set_provider("<img src=x onerror=bad>");
    QJsonObject host; host.insert(QStringLiteral("name"), QStringLiteral("<svg onload=bad>"));
    host.insert(QStringLiteral("pages"), QJsonArray{diagnosticPage(r)});
    QJsonObject report; report.insert(QStringLiteral("computers"), QJsonArray{host});
    const auto html = diagnosticHtml(report);
    EXPECT_FALSE(html.contains(QStringLiteral("<script>")));
    EXPECT_FALSE(html.contains(QStringLiteral("<svg")));
    EXPECT_TRUE(html.contains(QStringLiteral("&lt;script&gt;")));
}
TEST(DiagnosticReport, ProtectionAndRestartActionsUseIndependentWindowsSignals) {
    using Check = proto::system_info::DiagnosticCheck;
    proto::system_info::DiagnosticsReport r;
    r.set_status(proto::system_info::DiagnosticsReport::SUCCESS);
    auto* av = r.add_checks(); av->set_key("antivirus"); av->set_state(Check::WARNING);
    auto* signatures = r.add_checks(); signatures->set_key("antivirus_signatures"); signatures->set_state(Check::WARNING);
    auto* restart = r.add_checks(); restart->set_key("windows_update_restart"); restart->set_state(Check::WARNING);
    auto snapshot = [&]() { return QJsonObject{{QStringLiteral("pages"), QJsonArray{diagnosticPage(r)}}}; };
    const auto both = diagnosticAction(snapshot());
    EXPECT_EQ(both.text, QStringLiteral("Signatures + restart"));
    EXPECT_TRUE(both.detail.contains(QStringLiteral("Antivirus signatures: Outdated")));
    EXPECT_TRUE(both.detail.contains(QStringLiteral("Windows Update: Restart required")));
    restart->set_state(Check::OK);
    EXPECT_EQ(diagnosticAction(snapshot()).text, QStringLiteral("Update signatures"));
    signatures->set_state(Check::UNKNOWN);
    EXPECT_EQ(diagnosticAction(snapshot()).text, QStringLiteral("Check protection"));
    av->set_state(Check::CRITICAL);
    EXPECT_EQ(diagnosticAction(snapshot()).severity, Check::CRITICAL);
    av->set_state(Check::UNKNOWN);
    restart->set_state(Check::WARNING);
    EXPECT_EQ(diagnosticAction(snapshot()).text, QStringLiteral("Restart PC"));
    auto retained = snapshot(); retained.insert(QStringLiteral("showing_previous_observations"), true);
    EXPECT_EQ(diagnosticAction(retained).severity, 0);
    EXPECT_TRUE(diagnosticAction(retained).detail.contains(QStringLiteral("Previous observations")));
    restart->set_state(Check::UNKNOWN);
    EXPECT_EQ(diagnosticAction(snapshot()).severity, 0);
}
TEST(DiagnosticReport, OldHostsAndEventsDoNotImplySignatureOrRebootState) {
    using Check = proto::system_info::DiagnosticCheck;
    proto::system_info::DiagnosticsReport r;
    auto* av = r.add_checks(); av->set_key("antivirus"); av->set_state(Check::OK);
    auto* license = r.add_checks(); license->set_key("antivirus_license"); license->set_state(Check::UNKNOWN);
    r.add_events()->set_message("Signatures outdated. Restart required.");
    QJsonObject host{{QStringLiteral("pages"), QJsonArray{diagnosticPage(r)}}};
    EXPECT_EQ(diagnosticChecks(host).size(), 1);
    EXPECT_EQ(diagnosticAction(host).severity, 1);
    EXPECT_TRUE(diagnosticAction(host).detail.contains(QStringLiteral("Windows Update: No data")));
    EXPECT_TRUE(diagnosticAction(host).detail.contains(QStringLiteral("Antivirus signatures: No data")));
    EXPECT_TRUE(diagnosticAttentionText(host).isEmpty());
    EXPECT_EQ(diagnosticAction(QJsonObject()).severity, 0);
}
TEST(DiagnosticReport, HistoricalErrorsNeverRaiseComputerAttention) {
    QJsonObject host;
    EXPECT_EQ(diagnosticSeverity(host), 0);
    proto::system_info::DiagnosticsReport r;
    r.add_checks()->set_state(proto::system_info::DiagnosticCheck::UNKNOWN);
    for (unsigned level = 1; level <= 4; ++level) {
        auto* event = r.add_events();
        event->set_record_id(level);
        event->set_provider("Schannel"); event->set_event_id(36887); event->set_level(level);
    }
    for (unsigned id : {1116u, 1118u}) {
        auto* event = r.add_events();
        event->set_record_id(id);
        event->set_provider("Microsoft-Windows-Windows Defender");
        event->set_event_id(id); event->set_level(2);
    }
    host.insert(QStringLiteral("pages"), QJsonArray{diagnosticPage(r)});
    EXPECT_EQ(diagnosticSeverity(host), 0);
    EXPECT_TRUE(diagnosticAttentionText(host).isEmpty());
    EXPECT_EQ(diagnosticEvents(host).size(), 6); // The journal remains available.
    r.mutable_checks(0)->set_state(proto::system_info::DiagnosticCheck::OK);
    host.insert(QStringLiteral("pages"), QJsonArray{diagnosticPage(r)});
    EXPECT_EQ(diagnosticSeverity(host), 1);
}
TEST(DiagnosticReport, AttentionNamesOnlyHealthWarningsAndClearsAfterRecovery) {
    proto::system_info::DiagnosticsReport r;
    auto* check = r.add_checks(); check->set_key("system_disk");
    check->set_state(proto::system_info::DiagnosticCheck::WARNING);
    check->set_value(5ULL << 30); check->set_total(100ULL << 30);
    auto* event = r.add_events(); event->set_message("Historical error text"); event->set_level(1);
    QJsonObject host{{QStringLiteral("pages"), QJsonArray{diagnosticPage(r)}}};
    EXPECT_EQ(diagnosticSeverity(host), 2);
    EXPECT_TRUE(diagnosticAttentionText(host).contains(QStringLiteral("Windows disk")));
    EXPECT_FALSE(diagnosticAttentionText(host).contains(QStringLiteral("Historical error")));
    check->set_state(proto::system_info::DiagnosticCheck::CRITICAL);
    host.insert(QStringLiteral("pages"), QJsonArray{diagnosticPage(r)});
    EXPECT_EQ(diagnosticSeverity(host), 3);
    host.insert(QStringLiteral("showing_previous_observations"), true);
    EXPECT_TRUE(diagnosticAttentionText(host).contains(QStringLiteral("Previous observations")));
    check->set_state(proto::system_info::DiagnosticCheck::OK);
    host.insert(QStringLiteral("pages"), QJsonArray{diagnosticPage(r)});
    EXPECT_EQ(diagnosticSeverity(host), 1);
    EXPECT_TRUE(diagnosticAttentionText(host).isEmpty());
}
TEST(DiagnosticReport, RepeatedDeniedAttemptsAreNotPreviousObservations) {
    proto::system_info::DiagnosticsReport denied;
    denied.set_status(proto::system_info::DiagnosticsReport::ACCESS_DENIED);
    QJsonObject attempt;
    attempt.insert(QStringLiteral("pages"), QJsonArray{diagnosticPage(denied)});
    const auto first = diagnosticMergeAttempt({}, attempt);
    const auto second = diagnosticMergeAttempt(first, attempt);
    EXPECT_FALSE(first.value(QStringLiteral("showing_previous_observations")).toBool());
    EXPECT_FALSE(second.value(QStringLiteral("showing_previous_observations")).toBool());
}
TEST(DiagnosticReport, FailedAttemptKeepsSuccessfulObservationWithOriginalDate) {
    proto::system_info::DiagnosticsReport good, unavailable;
    good.set_status(proto::system_info::DiagnosticsReport::SUCCESS);
    good.set_collected_at(123);
    unavailable.set_status(proto::system_info::DiagnosticsReport::UNAVAILABLE);
    QJsonObject previous, attempt;
    previous.insert(QStringLiteral("pages"), QJsonArray{diagnosticPage(good)});
    attempt.insert(QStringLiteral("pages"), QJsonArray{diagnosticPage(unavailable)});
    attempt.insert(QStringLiteral("attempted_at_utc"), QStringLiteral("456"));
    const auto result = diagnosticMergeAttempt(previous, attempt);
    EXPECT_TRUE(result.value(QStringLiteral("showing_previous_observations")).toBool());
    EXPECT_EQ(result.value(QStringLiteral("pages")), previous.value(QStringLiteral("pages")));
    EXPECT_EQ(result.value(QStringLiteral("attempted_at_utc")).toString(), QStringLiteral("456"));
}
TEST(DiagnosticReport, ExplicitDenialDiscardsPreviousAndPartiallyCollectedObservations) {
    proto::system_info::DiagnosticsReport good, denied;
    good.set_status(proto::system_info::DiagnosticsReport::SUCCESS);
    good.add_checks()->set_key("system_disk"); good.add_events()->set_record_id(10);
    denied.set_status(proto::system_info::DiagnosticsReport::ACCESS_DENIED);
    QJsonObject previous{{QStringLiteral("pages"), QJsonArray{diagnosticPage(good)}}};
    QJsonObject attempt{{QStringLiteral("pages"), QJsonArray{diagnosticPage(good), diagnosticPage(denied)}}};
    const auto result = diagnosticMergeAttempt(previous, attempt);
    EXPECT_FALSE(result.value(QStringLiteral("showing_previous_observations")).toBool());
    EXPECT_TRUE(diagnosticEvents(result).isEmpty()); EXPECT_TRUE(diagnosticChecks(result).isEmpty());
    EXPECT_TRUE(diagnosticDetails(result).contains(QStringLiteral("confirmed Router administrator")));
}
TEST(DiagnosticReport, FreshSuccessReplacesCachedObservation) {
    proto::system_info::DiagnosticsReport old, fresh;
    old.set_status(proto::system_info::DiagnosticsReport::SUCCESS);
    old.set_collected_at(123);
    fresh.set_status(proto::system_info::DiagnosticsReport::SUCCESS);
    fresh.set_collected_at(456);
    QJsonObject previous, attempt;
    previous.insert(QStringLiteral("pages"), QJsonArray{diagnosticPage(old)});
    attempt.insert(QStringLiteral("pages"), QJsonArray{diagnosticPage(fresh)});
    const auto result = diagnosticMergeAttempt(previous, attempt);
    EXPECT_FALSE(result.value(QStringLiteral("showing_previous_observations")).toBool());
    EXPECT_EQ(result.value(QStringLiteral("pages")), attempt.value(QStringLiteral("pages")));
}

TEST(DiagnosticReport, SchannelAlertPayloadControlsGroupingAndExplanation) {
    QJsonObject first{{QStringLiteral("provider"), QStringLiteral("Schannel")},
        {QStringLiteral("event_id"), 36887}, {QStringLiteral("channel"), 1},
        {QStringLiteral("xml"), QStringLiteral("<Event><EventData><Data Name='AlertDesc'>70</Data></EventData></Event>")}};
    auto repeated = first;
    repeated.insert(QStringLiteral("record_id"), QStringLiteral("500"));
    auto different = first;
    different.insert(QStringLiteral("xml"), QStringLiteral("<Event><EventData><Data Name='AlertDesc'>40</Data></EventData></Event>"));
    EXPECT_EQ(diagnosticEventGroupKey(first), diagnosticEventGroupKey(repeated));
    EXPECT_NE(diagnosticEventGroupKey(first), diagnosticEventGroupKey(different));
    EXPECT_TRUE(diagnosticAdvice(first).contains(QStringLiteral("protocol_version")));
    EXPECT_FALSE(diagnosticAdvice(different).contains(QStringLiteral("protocol_version")));
    different.insert(QStringLiteral("provider"), QStringLiteral("Unrelated provider"));
    EXPECT_NE(diagnosticEventGroupKey(first), diagnosticEventGroupKey(different));
    EXPECT_TRUE(diagnosticAdviceSource(different).isEmpty());
}
TEST(DiagnosticReport, PaginatedEventsDeduplicateAndCoverageUsesLastPage) {
    proto::system_info::DiagnosticsReport page;
    page.set_status(proto::system_info::DiagnosticsReport::SUCCESS); page.set_channel(1); page.set_more(true);
    auto* event = page.add_events(); event->set_record_id(42); event->set_time_utc(123); event->set_provider("Schannel"); event->set_event_id(36887);
    QJsonObject host{{QStringLiteral("pages"), QJsonArray{diagnosticPage(page)}}};
    EXPECT_TRUE(diagnosticIncomplete(host));
    auto last = page; last.set_more(false);
    host.insert(QStringLiteral("pages"), QJsonArray{diagnosticPage(page), diagnosticPage(last)});
    EXPECT_EQ(diagnosticEvents(host).size(), 1);
    EXPECT_EQ(diagnosticGroupCount(host), 1);
    EXPECT_FALSE(diagnosticIncomplete(host));
}
TEST(DiagnosticReport, PartialObservationsAreRetainedWithoutPretendingCompleteness) {
    proto::system_info::DiagnosticsReport partial, unavailable;
    partial.set_status(proto::system_info::DiagnosticsReport::UNAVAILABLE);
    partial.add_events()->set_record_id(10);
    unavailable.set_status(proto::system_info::DiagnosticsReport::UNAVAILABLE);
    QJsonObject previous{{QStringLiteral("pages"), QJsonArray{diagnosticPage(partial)}}};
    QJsonObject attempt{{QStringLiteral("pages"), QJsonArray{diagnosticPage(unavailable)}}};
    const auto result = diagnosticMergeAttempt(previous, attempt);
    EXPECT_TRUE(result.value(QStringLiteral("showing_previous_observations")).toBool());
    EXPECT_TRUE(diagnosticIncomplete(result));
    EXPECT_EQ(diagnosticEvents(result).size(), 1);
}
TEST(DiagnosticReport, PrettyXmlAndExportRemainSafeAndUnicodeCorrect) {
    const QString xml = QStringLiteral("<Event><EventData><Data Name='name'>&lt;script&gt;</Data></EventData></Event>");
    EXPECT_TRUE(diagnosticPrettyXml(xml).contains(QLatin1Char('\n')));
    QJsonObject event{{QStringLiteral("provider"), QStringLiteral("RestartManager")}, {QStringLiteral("event_id"), 10010},
        {QStringLiteral("message"), QStringLiteral("<img src=x onerror=bad>")}, {QStringLiteral("xml"), xml}};
    QJsonObject page{{QStringLiteral("events"), QJsonArray{event}}};
    QJsonObject host{{QStringLiteral("name"), QStringLiteral("PC")}, {QStringLiteral("address"), QStringLiteral("1")}, {QStringLiteral("pages"), QJsonArray{page}}};
    const auto html = diagnosticHtml(QJsonObject{{QStringLiteral("computers"), QJsonArray{host}}});
    EXPECT_TRUE(html.contains(QString::fromUtf8("PC \xe2\x80\x94 1")));
    EXPECT_TRUE(html.contains(QStringLiteral("&lt;img")));
    EXPECT_FALSE(html.contains(QStringLiteral("<img")));
    EXPECT_TRUE(html.contains(QStringLiteral("<summary>XML</summary>")));
}
TEST(DiagnosticReport, UnknownVolumesAndInterruptedCleanupDoNotLookLikeZeroResults) {
    QJsonObject disk{{QStringLiteral("key"), QStringLiteral("system_disk")},
        {QStringLiteral("state"), proto::system_info::DiagnosticCheck::UNKNOWN},
        {QStringLiteral("value"), QStringLiteral("0")}, {QStringLiteral("total"), QStringLiteral("0")}};
    EXPECT_EQ(diagnosticCheckValue(disk), QStringLiteral("Unknown"));
    EXPECT_FALSE(diagnosticCheckDetail(disk).contains(QStringLiteral("0.0 GiB")));
    disk.insert(QStringLiteral("key"), QStringLiteral("shadow_copies"));
    EXPECT_EQ(diagnosticCheckValue(disk), QStringLiteral("Unknown"));
    QJsonObject cleanup{{QStringLiteral("key"), QStringLiteral("cleanup")},
        {QStringLiteral("detail"), QStringLiteral("enabled=1;outcome=4;deleted=0;skipped=0;error=1460")}};
    EXPECT_TRUE(diagnosticCheckDetail(cleanup).contains(QStringLiteral("not known")));
    EXPECT_FALSE(diagnosticCheckDetail(cleanup).contains(QStringLiteral("Deleted files: 0")));
}

TEST(DiagnosticReport, HardwareJsonKeepsInstalledRamPrecisionAndArchitecture) {
    proto::system_info::DiagnosticsReport report;
    report.set_status(proto::system_info::DiagnosticsReport::SUCCESS);
    auto* inventory = report.mutable_inventory();
    inventory->set_collected_at(200);
    inventory->set_cpu_model("Example CPU"); inventory->set_cpu_cores(12); inventory->set_cpu_threads(24);
    inventory->set_ram_bytes(std::numeric_limits<uint64_t>::max()); inventory->set_ram_source("physically_installed");
    inventory->set_os_name("Windows 7 Professional"); inventory->set_os_arch("AMD64");
    const QJsonObject host{{QStringLiteral("pages"), QJsonArray{diagnosticPage(report)}}};
    auto json = diagnosticInventory(host);
    EXPECT_EQ(json.value(QStringLiteral("ram_bytes")).toString(), QStringLiteral("18446744073709551615"));
    EXPECT_EQ(json.value(QStringLiteral("cpu_cores")).toInt(), 12);
    EXPECT_EQ(json.value(QStringLiteral("cpu_threads")).toInt(), 24);
    EXPECT_EQ(diagnosticInventoryValue(json, QStringLiteral("os_arch")), QStringLiteral("x64"));
    EXPECT_FALSE(diagnosticInventoryValue(json, QStringLiteral("ram_bytes")).contains(QStringLiteral("usable")));
    json.insert(QStringLiteral("ram_source"), QStringLiteral("usable_physical_memory"));
    EXPECT_TRUE(diagnosticInventoryValue(json, QStringLiteral("ram_bytes")).endsWith(QStringLiteral("usable")));
    EXPECT_EQ(diagnosticInventoryValue({}, QStringLiteral("ram_bytes")), QStringLiteral("No data"));
    EXPECT_EQ(diagnosticInventoryValue({}, QStringLiteral("cpu_cores")), QStringLiteral("No data"));
}
TEST(DiagnosticReport, VolumeIdentityUsesExactRootAndDistinguishesMissingLabel) {
    proto::system_info::DiagnosticsReport report;
    auto* source = report.mutable_inventory(); source->set_collected_at(200);
    auto* data = source->add_volumes(); data->set_path("C:\\"); data->set_volume_label("Data"); data->set_volume_label_known(true);
    auto* system = source->add_volumes(); system->set_path("D:\\"); system->set_system_volume(true); system->set_volume_label_known(true);
    const auto inventory = diagnosticInventory(QJsonObject{{QStringLiteral("pages"), QJsonArray{diagnosticPage(report)}}});
    EXPECT_EQ(diagnosticVolumeLabel(diagnosticVolume(inventory, QStringLiteral("disk:c:/"))), QStringLiteral("Data"));
    EXPECT_EQ(diagnosticVolume(inventory, QStringLiteral("system_disk")).value(QStringLiteral("path")).toString(), QStringLiteral("D:\\"));
    EXPECT_EQ(diagnosticVolumeLabel(diagnosticVolume(inventory, QStringLiteral("system_disk"))), QStringLiteral("No label"));
    EXPECT_EQ(diagnosticVolumeLabel(diagnosticVolume(inventory, QStringLiteral("disk:E:\\"))), QStringLiteral("Unknown"));
    EXPECT_TRUE(diagnosticVolume(inventory, QStringLiteral("disk:C:\\folder")).isEmpty());
    auto ambiguous = inventory;
    auto volumes = ambiguous.value(QStringLiteral("volumes")).toArray(); volumes.append(volumes.first());
    ambiguous.insert(QStringLiteral("volumes"), volumes);
    EXPECT_TRUE(diagnosticVolume(ambiguous, QStringLiteral("disk:C:\\")).isEmpty());
}
TEST(DiagnosticReport, MediaRequiresCompleteSingleDiskMappingAndDriverEvidence) {
    QJsonObject disk{{QStringLiteral("device_number"), 2}, {QStringLiteral("model"), QStringLiteral("Model with SSD in its name")},
        {QStringLiteral("media"), proto::InventoryDisk::SSD}, {QStringLiteral("media_evidence"), QStringLiteral("NVMe bus")}};
    QJsonObject inventory{{QStringLiteral("disks"), QJsonArray{disk}}};
    QJsonObject volume{{QStringLiteral("disk_numbers"), QJsonArray{2}}};
    EXPECT_EQ(diagnosticVolumeMedia(inventory, volume), QStringLiteral("Unknown"));
    volume.insert(QStringLiteral("disk_mapping_complete"), true);
    EXPECT_EQ(diagnosticVolumeMedia(inventory, volume), QStringLiteral("SSD"));
    disk.insert(QStringLiteral("media"), proto::InventoryDisk::HDD);
    inventory.insert(QStringLiteral("disks"), QJsonArray{disk});
    EXPECT_EQ(diagnosticVolumeMedia(inventory, volume), QStringLiteral("HDD"));
    disk.insert(QStringLiteral("media_evidence"), QString());
    inventory.insert(QStringLiteral("disks"), QJsonArray{disk});
    EXPECT_EQ(diagnosticVolumeMedia(inventory, volume), QStringLiteral("Unknown"));
    disk.insert(QStringLiteral("bus_type"), 8); // RAID model strings do not establish media type.
    disk.insert(QStringLiteral("media"), proto::InventoryDisk::UNKNOWN);
    disk.insert(QStringLiteral("media_evidence"), QStringLiteral("RAID: underlying media unknown"));
    inventory.insert(QStringLiteral("disks"), QJsonArray{disk});
    EXPECT_EQ(diagnosticVolumeMedia(inventory, volume), QStringLiteral("Unknown"));
    volume.insert(QStringLiteral("disk_numbers"), QJsonArray{2, 3});
    EXPECT_EQ(diagnosticVolumeMedia(inventory, volume), QStringLiteral("Multiple disks"));
    volume.insert(QStringLiteral("disk_numbers"), QJsonArray{2.5});
    EXPECT_EQ(diagnosticVolumeMedia(inventory, volume), QStringLiteral("Unknown"));
    volume.insert(QStringLiteral("disk_numbers"), QJsonArray{2});
    disk.insert(QStringLiteral("media"), proto::InventoryDisk::SSD);
    inventory.insert(QStringLiteral("disks"), QJsonArray{disk, disk});
    EXPECT_EQ(diagnosticVolumeMedia(inventory, volume), QStringLiteral("Unknown"));
}
TEST(DiagnosticReport, HardwarePersistsOnTemporaryFailureButIsPurgedOnDenial) {
    proto::system_info::DiagnosticsReport good, unavailable, denied;
    good.set_status(proto::system_info::DiagnosticsReport::UNAVAILABLE); // Partial hardware alone is still an observation.
    good.mutable_inventory()->set_collected_at(200); good.mutable_inventory()->set_cpu_model("Example");
    unavailable.set_status(proto::system_info::DiagnosticsReport::UNAVAILABLE);
    denied.set_status(proto::system_info::DiagnosticsReport::ACCESS_DENIED);
    *denied.mutable_inventory() = good.inventory(); // Even a malformed denial must not export inventory.
    const QJsonObject previous{{QStringLiteral("pages"), QJsonArray{diagnosticPage(good)}}};
    const auto failure = diagnosticMergeAttempt(previous, QJsonObject{{QStringLiteral("pages"), QJsonArray{diagnosticPage(unavailable)}}});
    EXPECT_TRUE(failure.value(QStringLiteral("showing_previous_observations")).toBool());
    EXPECT_EQ(diagnosticInventory(failure).value(QStringLiteral("cpu_model")).toString(), QStringLiteral("Example"));
    const auto rejected = diagnosticMergeAttempt(previous, QJsonObject{{QStringLiteral("pages"), QJsonArray{diagnosticPage(good), diagnosticPage(denied)}}});
    EXPECT_TRUE(diagnosticInventory(rejected).isEmpty());
    for (const auto& page : rejected.value(QStringLiteral("pages")).toArray())
        EXPECT_FALSE(page.toObject().contains(QStringLiteral("inventory")));
}
TEST(DiagnosticReport, HardwareAndVolumeLabelsAreEscapedInStandaloneHtml) {
    proto::system_info::DiagnosticsReport report;
    auto* inventory = report.mutable_inventory(); inventory->set_collected_at(200);
    inventory->set_cpu_model("CPU <script>bad</script>"); inventory->set_cpu_cores(4); inventory->set_cpu_threads(8);
    inventory->set_ram_bytes(16ULL << 30); inventory->set_ram_source("physically_installed");
    inventory->set_os_name("Windows 7 Professional"); inventory->set_os_arch("X86");
    auto* volume = inventory->add_volumes(); volume->set_path("C:\\"); volume->set_volume_label("<img src=x>");
    volume->set_volume_label_known(true); volume->set_disk_mapping_complete(true); volume->add_disk_numbers(0);
    volume->set_total_bytes(100ULL << 30); volume->set_free_bytes(25ULL << 30);
    auto* disk = inventory->add_disks(); disk->set_device_number(0); disk->set_media(proto::InventoryDisk::SSD);
    disk->set_media_evidence("StorageDeviceSeekPenaltyProperty");
    const QJsonObject host{{QStringLiteral("pages"), QJsonArray{diagnosticPage(report)}}};
    const auto html = diagnosticHtml(QJsonObject{{QStringLiteral("computers"), QJsonArray{host}}});
    EXPECT_FALSE(html.contains(QStringLiteral("<script>")));
    EXPECT_FALSE(html.contains(QStringLiteral("<img")));
    EXPECT_TRUE(html.contains(QStringLiteral("CPU &lt;script&gt;")));
    EXPECT_TRUE(html.contains(QStringLiteral("&lt;img src=x&gt;")));
    EXPECT_TRUE(html.contains(QStringLiteral("<td>SSD</td>")));
    EXPECT_TRUE(html.contains(QStringLiteral("Windows 7 Professional")));
    EXPECT_TRUE(html.contains(QStringLiteral("<td>x86</td>")));
    EXPECT_TRUE(diagnosticDetails(host).contains(QStringLiteral("cores: 4; threads: 8")));
}

}

namespace console {
TEST(KesNotices, RequireSpecificProductAndUpdateMessage) {
    using namespace host::kes;
    EXPECT_TRUE(provider(L"Kaspersky Endpoint Security for Windows"));
    EXPECT_FALSE(provider(L"Kaspersky Security Center"));
    EXPECT_FALSE(provider(L"Fake Kaspersky Endpoint Security"));
    EXPECT_EQ(classify(L"Обновление модулей программы. Необходимо подтвердить установку"), Notice::Approval);
    EXPECT_EQ(classify(L"Для завершения обновления программы требуется перезагрузка"), Notice::Restart);
    EXPECT_EQ(classify(L"Application update: restart is required"), Notice::Restart);
    EXPECT_EQ(classify(L"Module update: pending approval"), Notice::Approval);
    EXPECT_EQ(classify(L"Application update available"), Notice::Available);
    EXPECT_EQ(classify(L"Installation failed: application update"), Notice::Failed);
    EXPECT_EQ(classify(L"Обновление модулей программы отклонено"), Notice::Declined);
    EXPECT_EQ(classify(L"Application update installed successfully"), Notice::Installed);
    EXPECT_EQ(classify(L"Application update: restart not required"), Notice::None);
    EXPECT_EQ(classify(L"Для обновления программы может потребоваться перезагрузка"), Notice::None);
    EXPECT_EQ(classify(L"Database update: restart required"), Notice::None);
    EXPECT_EQ(classify(L"Обновление баз и модулей программы. Требуется перезагрузка"), Notice::None);
    EXPECT_EQ(classify(L"Требуется перезагрузка"), Notice::None);
    EXPECT_EQ(classify(L"Object: application update pending approval"), Notice::None);
}
TEST(KesNotices, RebootAndOrderSuppressStalePrompts) {
    using namespace host::kes;
    History h;
    h.add({Notice::Restart, 10}, 200, 15);
    h.add({Notice::Approval, 100}, 200, 15);
    h.add({Notice::Installed, 150}, 200, 15);
    h.add({Notice::Approval, 110}, 200, 15);
    h.add({Notice::Restart, 300}, 200, 15);
    EXPECT_EQ(h.update.kind, Notice::Installed);
    EXPECT_EQ(h.restart.time, 0);
    h.add({Notice::Restart, 175}, 200, 15);
    h.add({Notice::Installed, 180}, 200, 15);
    EXPECT_EQ(h.restart.time, 175);
    EXPECT_EQ(h.update.time, 180);
}
TEST(DiagnosticReport, KesNotificationsAreSeparateFromCurrentHealthAndWindowsUpdate) {
    using Check = proto::system_info::DiagnosticCheck;
    proto::system_info::DiagnosticsReport r;
    r.set_status(proto::system_info::DiagnosticsReport::SUCCESS);
    auto* c = r.add_checks(); c->set_key("kes_update"); c->set_detail("approval;partial");
    c->set_value(1798607100); c->set_total(253); c->set_maximum(4);
    auto* uptime = r.add_checks(); uptime->set_key("system_uptime"); uptime->set_value(75*86400+123);
    QJsonObject result;
    result.insert(QStringLiteral("pages"), QJsonArray{diagnosticPage(r)});
    const auto approval = diagnosticCheck(result, QStringLiteral("kes_update"));
    EXPECT_EQ(diagnosticKesSummary(approval, {}), QStringLiteral("Approve?"));
    EXPECT_TRUE(diagnosticCheckDetail(approval).contains(QStringLiteral("approve installation")));
    EXPECT_EQ(diagnosticAction(result).text, QStringLiteral("Check KES approval"));
    EXPECT_TRUE(diagnosticAction(result).detail.contains(QStringLiteral("Kaspersky Event Log")));
    EXPECT_TRUE(diagnosticAction(result).detail.contains(QStringLiteral("event 253")));
    EXPECT_TRUE(diagnosticAction(result).detail.contains(QStringLiteral("incomplete")));
    EXPECT_TRUE(diagnosticAction(result).detail.contains(QStringLiteral("75 d 0 h 2 min")));
    EXPECT_EQ(diagnosticSeverity(result), 0);
    c->set_key("kes_restart"); c->set_detail("restart");
    result.insert(QStringLiteral("pages"), QJsonArray{diagnosticPage(r)});
    const auto restart = diagnosticCheck(result, QStringLiteral("kes_restart"));
    EXPECT_EQ(diagnosticKesSummary({}, restart), QStringLiteral("Restart?"));
    EXPECT_EQ(diagnosticKesSummary(approval, restart), QStringLiteral("Two notices"));
    EXPECT_EQ(diagnosticKesSummary({}, {}), QStringLiteral("No data"));
    EXPECT_TRUE(diagnosticCheckDetail(restart).contains(QStringLiteral("finish updating")));
    EXPECT_EQ(diagnosticAction(result).text, QStringLiteral("Check KES restart"));
    EXPECT_TRUE(diagnosticAction(result).detail.contains(QStringLiteral("Windows Update: No data")));
    result.insert(QStringLiteral("showing_previous_observations"), true);
    EXPECT_EQ(diagnosticAction(result).text, QStringLiteral("Previous data"));
    EXPECT_EQ(diagnosticAction(result).severity, 0);
}
}
