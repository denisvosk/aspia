// Aspia+ update metadata compatibility checks.
#include "common/update_info.h"

#include <gtest/gtest.h>

namespace common {
namespace {

base::ByteArray metadata()
{
    const std::string xml =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<update><version>2.7.3</version><description>Host update</description>"
        "<url>https://updates.example.test/files/host.msi</url></update>\n";
    return base::ByteArray(xml.begin(), xml.end());
}

void expectMetadata(const UpdateInfo& info)
{
    ASSERT_TRUE(info.isValid());
    EXPECT_EQ(u"2.7.3", info.version().toString(3));
    EXPECT_EQ(u"Host update", info.description());
    EXPECT_EQ(u"https://updates.example.test/files/host.msi", info.url());
}

TEST(UpdateInfoTest, OrdinaryXmlCanBeReadTwiceWithoutChangingTheResponse)
{
    const base::ByteArray response = metadata();
    const base::ByteArray original = response;
    expectMetadata(UpdateInfo::fromXml(response));
    EXPECT_EQ(original, response);
    expectMetadata(UpdateInfo::fromXml(response));
    EXPECT_EQ(original, response);
}

TEST(UpdateInfoTest, AcceptsLegacyTerminatedMetadata)
{
    base::ByteArray response = metadata();
    response.push_back(0);
    const base::ByteArray original = response;
    expectMetadata(UpdateInfo::fromXml(response));
    EXPECT_EQ(original, response);
}

TEST(UpdateInfoTest, FullRevisionComparisonRejectsEqualAndOlderBuilds)
{
    const std::string xml = "<update><version>2.7.3.4916</version>"
        "<url>https://updates.example.test/host.msi?build=4916</url></update>";
    const auto info = UpdateInfo::fromXml(base::ByteArray(xml.begin(), xml.end()));
    ASSERT_TRUE(info.isValid());
    EXPECT_EQ(u"2.7.3.4916", info.version().toString(4));
    EXPECT_TRUE(info.version() > base::Version(u"2.7.3.4915"));
    EXPECT_FALSE(info.version() > base::Version(u"2.7.3.4916"));
    EXPECT_FALSE(info.version() > base::Version(u"2.7.3.4917"));
    EXPECT_FALSE(base::Version(u"2.7.3") > info.version());
    EXPECT_TRUE(base::Version(u"2.7.4") > info.version());
}

} // namespace
} // namespace common
