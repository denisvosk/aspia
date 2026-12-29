// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#include "base/log_retention.h"

#include <fstream>
#include <iostream>
#include <stdexcept>

namespace fs = std::filesystem;
namespace policy = base::log_retention;

static void require(bool valid, const char* message)
{
    if (!valid) throw std::runtime_error(message);
}

int main()
{
    const auto now = fs::file_time_type::clock::now();
    const auto root = fs::temp_directory_path() /
        ("aspia-log-test-" + std::to_string(now.time_since_epoch().count()));
    if (!fs::create_directory(root)) return 1;
    int result = 0;
    try
    {
        const auto make = [&](const std::string& name, unsigned mib, int days)
        {
            const auto path = root / name;
            std::ofstream(path, std::ios::binary).close();
            fs::resize_file(path, mib * policy::kMiB);
            fs::last_write_time(path, now - std::chrono::hours(24 * days));
            return path;
        };

        const auto active = make("aspia_console-20261229-100000.000.0.log", 0, 20);
        const auto foreign = make("router-audit.db3-wal", 0, 100);
        const auto other = make("aspia_router-20261201-100000.123.0.log", 1, 25);
        const auto invalid = make("aspia_console-anything.log", 0, 99);
        const auto dump = make("aspia_console-20261220-100000.123.dmp", 7, 9);
        const auto expired = make("aspia_console-20261201-100000.123.1.log", 1, 20);
        const auto first = make("aspia_console-20261227-100000.123.1.log", 2, 2);
        for (int i = 0; i < 15; ++i)
            make("aspia_console-20261228-100000.123." + std::to_string(i) + ".log", 2, 1);

        const auto hard = root / "aspia_console-20261201-100000.123.7.log";
        fs::create_hard_link(foreign, hard);
        std::error_code ec;
        const auto link = root / "aspia_console-20261201-100000.123.8.log";
        fs::create_symlink(foreign, link, ec);
        const bool linked = !ec;

        policy::prune(root, active, "aspia_console", 14, 2 * policy::kMiB);
        require(fs::exists(active) && fs::exists(dump), "active or unexpired dump removed");
        require(fs::exists(other) && fs::exists(foreign) && fs::exists(invalid), "foreign data lost");
        require(fs::exists(hard) && (!linked || fs::is_symlink(link)), "link removed");
        require(!fs::exists(expired) && !fs::exists(first), "age or size quota failed");
        require(fs::exists(root / "aspia_console-20261228-100000.123.0.log"), "over-pruned");

        const auto host = make("aspia_host_service-20261229-100000.100.0.log", 0, 0);
        const auto tray = make("aspia_host-20261226-100000.100.0.log", 0, 3);
        for (int i = 0; i < 127; ++i)
            make("aspia_desktop_agent-20261227-100000.100." + std::to_string(i) + ".log", 0, 2);
        policy::prune(root, host, "aspia_host_service", 14, 2 * policy::kMiB);
        require(!fs::exists(tray) && fs::exists(host), "shared Host count limit failed");

        const auto client = make("aspia_client-20261229-100000.100.0.log", 0, 0);
        const auto oldest = make("aspia_client-20261228-100000.100.1.log", 2, 1);
        for (int i = 0; i < 7; ++i)
            make("aspia_client-20261229-100001.123." + std::to_string(i) + ".log", 2, 0);
        policy::prune(root, client, "aspia_client", 0, 2 * policy::kMiB);
        require(!fs::exists(oldest) && fs::exists(client), "client quota failed");
    }
    catch (const std::exception& e)
    {
        std::cerr << e.what() << '\n';
        result = 1;
    }
    fs::remove_all(root);
    return result;
}
