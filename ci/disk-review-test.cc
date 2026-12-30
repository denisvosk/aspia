// SPDX-License-Identifier: GPL-3.0-or-later
#include "host/disk_review.h"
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
}
