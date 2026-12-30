// SPDX-License-Identifier: GPL-3.0-or-later
#include "host/disk_cleanup.h"
#include <iostream>

int main() {
    using namespace host::disk_review;
    const auto size = 14 * MiB;
    Index index;
    index.files = {{L"A\\CD\\one", size, 1}, {L"A\\CD\\two", size, 1},
                   {L"B\\CD\\one", size, 1}, {L"B\\CD\\two", size, 1},
                   {L"C\\CD\\one", size, 1}, {L"C\\CD\\renamed", size, 1}};
    index.folders = {{{L"A", 2*size, 1, 2}, 0}, {{L"A\\CD", 2*size, 1, 2}, 0},
                     {{L"B", 2*size, 1, 2}, 2}, {{L"B\\CD", 2*size, 1, 2}, 2},
                     {{L"C", 2*size, 1, 2}, 4}};
    index.groupFolders();
    if (index.results.size() != 1 || index.results.front().rows.size() != 2 ||
        index.results.front().rows.front().path.size() != 1) return 1;
    index.results.clear();
    index.groupFiles([](const Entry& a, const Entry& b) {
        return a.path.substr(1) == b.path.substr(1) ? Match::Equal : Match::Different;
    });
    if (index.results.size() != 2 || index.results[0].kind != Kind::Duplicate ||
        index.results[0].rows.size() != 3 || index.results[1].rows.size() != 2) return 2;
    index.results.clear();
    index.groupFiles([](const Entry&, const Entry&) { return Match::Unchecked; });
    if (!index.limited || index.results.size() != 1 || index.results[0].kind != Kind::SameSize) return 3;
    if (!isPhoto({L"IMG_001.HEIC", size, 1}) || isPhoto({L"IMG.JPG.txt", size, 1})) return 4;
    if (category({L"file.MOV", size, 1}, 10) != Kind::Video ||
        category({L"file.7z", size, 1}, 10) != Kind::Archive ||
        category({L"file.doc", size, 1}, 4*365*86400) != Kind::Old) return 5;
    std::cout << "Disk review grouping, nested folders, uncertain comparisons and file types: passed\n";
    constexpr auto gb = Volume::GiB;
    Volume disk{L'C', 12 * gb, 120 * gb};
    if (disk.level(10)) return 6;
    --disk.available;
    if (disk.level(10) != 1) return 7;
    disk.available = 2 * gb;
    if (disk.level(10) != 2) return 8;
    disk.total = 1024 * gb;
    disk.available = 90 * gb;
    if (disk.level(10)) return 9;
    disk.available = 15 * gb;
    if (disk.level(10)) return 10;
    disk.available = 5 * gb;
    if (disk.level(10) != 1) return 11;
    --disk.available;
    if (disk.level(10) != 2 || Volume{}.level(10)) return 12;

    Reminder r;
    constexpr int64_t day = Reminder::day;
    if (!r.due(1, day, 9 * gb)) return 13;
    r.checked(1, day, 9 * gb);
    if (r.due(1, day + 30, 7 * gb) || r.due(1, 3 * day, 9 * gb) ||
        !r.due(1, 3 * day, 8 * gb) || !r.due(1, 8 * day, 9 * gb)) return 14;
    r.notified(1, 8 * day, 8 * gb);
    if (r.due(1, 50 * day, 6 * gb)) return 15;
    r.snoozed_until = 15 * day;
    if (r.due(1, 15 * day - 1, 7 * gb) || !r.due(1, 15 * day, 7 * gb) ||
        !r.due(2, 8 * day + 1, 2 * gb)) return 16;
    r.muted = true;
    if (r.due(2, 9 * day, 2 * gb)) return 17;
    r.muted = false;
    r.notified(2, 9 * day, 2 * gb);
    if (r.due(1, 20 * day, 8 * gb) || r.due(2, 20 * day, gb)) return 18;
    disk.available = 16 * gb;
    if (disk.recovered(10)) return 19;
    disk.available = 18 * gb;
    if (!disk.recovered(10)) return 20;
    r.recover();
    if (!r.due(1, 20 * day, 9 * gb)) return 21;

    Entry f{L"A", 400 * MiB, 1};
    std::vector<Group> uncertain{{Kind::SameSize, {f, f}}, {Kind::SimilarFolder, {f, f}},
        {Kind::Photos, {f}}, {Kind::Video, {f}}, {Kind::Duplicate, {f, f}}};
    LocalReview no;
    no.take(uncertain);
    if (no.useful()) return 22;
    std::vector<Group> exact{{Kind::Duplicate, {f, f, f}}};
    LocalReview yes;
    yes.take(exact);
    if (!yes.useful() || yes.sizes.at(Kind::Duplicate) != 800 * MiB) return 23;
    std::cout << "Disk thresholds, snooze, escalation, recovery and useful suggestions: passed\n";
}
