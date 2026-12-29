// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#include "common/shadow_copies_policy.h"
#include <gtest/gtest.h>
namespace common::shadow_copies {
namespace {
constexpr char kVolume[] = "{01234567-89ab-cdef-0123-456789abcdef}";
using R = proto::system_info::ShadowCopiesRequest;
}
TEST(ShadowSchedule, TaskSchedulerRewritesUriButCannotChangeVolumeOrOwner) {
    const std::wstring id = L"{01234567-89ab-cdef-0123-456789abcdef}";
    const auto actual = L"\\Aspia\\ShadowCopies\\" + id;
    const auto old = L"aspia://shadow-copies/v1/" + id.substr(1,36);
    EXPECT_TRUE(taskIdentity(id, actual, actual, L"Aspia+", kTaskDescription));
    EXPECT_TRUE(taskIdentity(id, actual, old, L"Aspia+", kTaskDescription));
    EXPECT_FALSE(taskIdentity(id, actual, old + L"x", L"Aspia+", kTaskDescription));
    EXPECT_FALSE(taskIdentity(id, actual, actual, L"Other", kTaskDescription));
    EXPECT_FALSE(taskIdentity(id, actual, actual, L"Aspia+", L"Another task"));
    EXPECT_FALSE(taskIdentity(id, L"\\Other\\" + id, actual, L"Aspia+", kTaskDescription));
}
TEST(ShadowCopiesPolicy, BrowseLinksOnlyAcceptAspiaNamesAndExactVssTargets) {
    EXPECT_TRUE(browseLinkName(kVolume));
    EXPECT_TRUE(browseLinkName("D_2026-12-28_03-08-36_aaebed4d"));
    EXPECT_FALSE(browseLinkName("D_2026-12-28_03-08-36_xyz12345"));
    EXPECT_FALSE(browseLinkName("D_2026-12-28_03-08-36_aaebed4d.bak"));
    EXPECT_FALSE(browseLinkName("archive"));
    const std::string target="\\??\\GLOBALROOT\\Device\\HarddiskVolumeShadowCopy42";
    EXPECT_EQ(browseLinkDevice(target+"\\"),"\\\\?\\GLOBALROOT\\Device\\HarddiskVolumeShadowCopy42");
    EXPECT_TRUE(browseLinkDevice(target+"\\subdir").empty());
    EXPECT_TRUE(browseLinkDevice("\\??\\C:\\").empty());
    EXPECT_TRUE(browseLinkDevice("\\??\\UNC\\server\\share").empty());
}
TEST(ShadowCopiesPolicy, OnlyCanonicalVolumeIdentifiersCanBecomePaths) {
    EXPECT_TRUE(guid(kVolume));
    EXPECT_EQ(volumePath(kVolume), "\\\\?\\Volume{01234567-89ab-cdef-0123-456789abcdef}\\");
    for (const auto* invalid : {"C:\\", "\\\\server\\share", "{00000000-0000-0000-0000-000000000000}",
        "{01234567-89ab-cdef-0123-456789abcdef}\\..", "01234567-89ab-cdef-0123-456789abcdef", "{01234567-89ab-cdef-0123-456789abcdeg}"}) {
        EXPECT_FALSE(guid(invalid)); EXPECT_TRUE(volumePath(invalid).empty());
    }
}
TEST(ShadowCopiesPolicy, RemoteCannotOpenExplorerOrSmuggleMutationFieldsIntoRead) {
    R request;
    EXPECT_TRUE(valid(request, false));
    request.set_volume_id(kVolume); EXPECT_FALSE(valid(request, false));
    request.set_action(R::OPEN_LOCAL); request.set_snapshot_id(kVolume);
    EXPECT_FALSE(valid(request, false)); EXPECT_TRUE(valid(request, true));
    request.set_enabled(true); EXPECT_FALSE(valid(request, true));
    request.Clear(); request.set_action(static_cast<R::Action>(999)); EXPECT_FALSE(valid(request, true));
}
TEST(ShadowCopiesPolicy, ScheduleTimesAndHelperRoundTripAreBounded) {
    R request, decoded;
    EXPECT_TRUE(decode(encode(request), &decoded)); EXPECT_EQ(decoded.action(), R::LIST);
    request.set_action(R::SET_SCHEDULE); request.set_volume_id(kVolume); request.set_enabled(true);
    request.set_hour(23); request.set_minute(59);
    EXPECT_TRUE(valid(request, false)); EXPECT_TRUE(decode(encode(request), &decoded));
    EXPECT_EQ(request.SerializeAsString(), decoded.SerializeAsString());
    request.set_hour(24); EXPECT_FALSE(valid(request, false));
    request.set_hour(0); request.set_minute(60); EXPECT_FALSE(valid(request, false));
    EXPECT_FALSE(decode("0g", &decoded)); EXPECT_FALSE(decode("0", &decoded));
    EXPECT_FALSE(decode(std::string(kMaxRequestBytes * 2 + 2, '0'), &decoded));
    unsigned hour = 0, minute = 0;
    EXPECT_TRUE(dailyTime("2000-01-01T09:05:00", &hour, &minute)); EXPECT_EQ(hour, 9u); EXPECT_EQ(minute, 5u);
    EXPECT_TRUE(dailyTime("2000-01-01T12:00:00.0000000", &hour, &minute)); EXPECT_EQ(hour, 12u);
    EXPECT_FALSE(dailyTime("2000-01-01T12:00:00.001", &hour, &minute));
    EXPECT_FALSE(dailyTime("2000-01-01T12:00:00.000Z", &hour, &minute));
    EXPECT_FALSE(dailyTime("2000-01-01T24:00:00", &hour, &minute));
    EXPECT_FALSE(dailyTime("2000-01-01T09:05:00;cmd", &hour, &minute));
}
TEST(ShadowCopiesPolicy, DeviceTargetMustBeAnExactSnapshotDevice) {
    EXPECT_TRUE(snapshotDevice("\\\\?\\GLOBALROOT\\Device\\HarddiskVolumeShadowCopy42"));
    EXPECT_FALSE(snapshotDevice("\\\\?\\GLOBALROOT\\Device\\HarddiskVolumeShadowCopy42\\..\\"));
    EXPECT_FALSE(snapshotDevice("\\\\?\\GLOBALROOT\\Device\\HarddiskVolume42"));
    EXPECT_FALSE(snapshotDevice("C:\\Windows"));
}
TEST(ShadowCopiesPolicy, MutationTimeoutDoesNotClaimTheOperationWasUndone) {
    R request;
    EXPECT_FALSE(helperFailure(request).mutation_outcome_unknown());
    request.set_action(R::CREATE); request.set_volume_id(kVolume);
    EXPECT_TRUE(helperFailure(request).mutation_outcome_unknown());
    EXPECT_FALSE(helperFailure(request).operation_completed());
    EXPECT_EQ(timeoutSeconds(request), kCreateTimeoutSeconds);
    request.set_action(R::SET_SCHEDULE); request.set_enabled(false);
    EXPECT_TRUE(helperFailure(request).mutation_outcome_unknown());
    EXPECT_TRUE(valid(request, false));
    EXPECT_EQ(timeoutSeconds(request), kReadTimeoutSeconds);
}
}
namespace common::shadow_copies {
TEST(ShadowCopiesPolicy, LimitCannotBeZeroUnlimitedOrSmuggledIntoOtherActions) {
    R request; request.set_action(R::SET_LIMIT); request.set_volume_id(kVolume);
    EXPECT_FALSE(valid(request, false));
    request.set_maximum_bytes(uint64_t(20) << 30); EXPECT_TRUE(valid(request, false));
    request.set_allow_shrink(true); EXPECT_TRUE(valid(request, false));
    EXPECT_TRUE(helperFailure(request).mutation_outcome_unknown());
    request.set_action(R::CREATE); EXPECT_FALSE(valid(request, false));
    request.Clear(); request.set_action(R::DELETE_SCHEDULE); request.set_volume_id(kVolume);
    EXPECT_TRUE(valid(request, false)); EXPECT_TRUE(mutation(request));
    request.set_catch_up(true); EXPECT_FALSE(valid(request, false));
}
}
