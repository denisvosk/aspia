// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#include "common/cleanup_policy.h"
#include <cstdlib>
#include <iostream>

namespace {
void require(bool condition, const char* description)
{
    if (!condition) { std::cerr << description << '\n'; std::exit(1); }
}
}

int main()
{
    using namespace common::cleanup;
    constexpr int64_t now_seconds = 2000000000;
    require(due(now_seconds, 0), "First enabled run must be due");
    require(!due(now_seconds, now_seconds - kIntervalSeconds + 1), "Never run early");
    require(due(now_seconds, now_seconds - kIntervalSeconds), "Weekly boundary");
    require(!due(now_seconds, now_seconds + 60), "Clock rollback must not trigger cleanup");
    require(!due(0, 0) && !due(now_seconds, -1), "Invalid times must fail closed");

    constexpr uint64_t now_ticks = 134000000000000000;
    FileFacts old;
    old.created = old.modified = old.changed = now_ticks - kMinimumAgeTicks;
    old.bytes = 4096;
    require(eligible(old, now_ticks, 4096), "Old closed regular file at boundary");
    require(!eligible(old, now_ticks, 4095), "Logical deletion budget");
    auto file = old; file.modified += 1;
    require(!eligible(file, now_ticks, 4096), "Recent writes must survive");
    file = old; file.created = now_ticks;
    require(!eligible(file, now_ticks, 4096), "Old timestamp on a new file must survive");
    file = old; file.changed = now_ticks;
    require(!eligible(file, now_ticks, 4096), "Recently renamed/relinked file must survive");
    file = old; file.changed = now_ticks + 1;
    require(!eligible(file, now_ticks, 4096), "Future timestamps must survive");
    file = old; file.changed = 0;
    require(!eligible(file, now_ticks, 4096), "Unknown timestamps must survive");
    file = old; file.links = 2;
    require(!eligible(file, now_ticks, 4096), "Hard links must survive");
    file = old; file.links = 0;
    require(!eligible(file, now_ticks, 4096), "Unknown link count must survive");
    file = old; file.directory = true;
    require(!eligible(file, now_ticks, 4096), "Directories must survive");
    file = old; file.reparse_point = true;
    require(!eligible(file, now_ticks, 4096), "Reparse points must survive");
    file = old; file.read_only = true;
    require(!eligible(file, now_ticks, 4096), "Read-only files must survive");
    file = old; file.system = true;
    require(!eligible(file, now_ticks, 4096), "System files must survive");
    file = old; file.offline = true;
    require(!eligible(file, now_ticks, 4096), "Offline files must not be recalled");
    std::cout << "Cleanup retention, schedule and exclusion policy passed\n";
}
