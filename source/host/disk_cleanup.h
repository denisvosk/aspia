// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef HOST_DISK_CLEANUP_H
#define HOST_DISK_CLEANUP_H

#include "host/disk_review.h"
#include <atomic>

namespace host::disk_review {

struct Volume {
    wchar_t letter = 0;
    uint64_t available = 0;
    uint64_t total = 0;
    std::wstring label{};
    std::wstring mount{}; // Windows volume GUID path, including the final separator.
    uint32_t serial = 0;
    bool system = false;
    bool removable = false;

    bool sameMedia(const Volume& other) const {
        return letter >= L'A' && letter <= L'Z' && letter == other.letter &&
            total && other.total && !mount.empty() && mount == other.mount && serial == other.serial;
    }
    bool canReview(bool automatic) const {
        return sameMedia(*this) && (!automatic || (system && !removable));
    }

    // Avoid truncating the percentage or overflowing on large volumes.
    bool below(int percent) const {
        return total && available < (total / 100) * percent +
            ((total % 100) * percent + 99) / 100;
    }
    static constexpr uint64_t GiB = 1024 * MiB;
    int level(int threshold) const {
        if (available < 5 * GiB && below(2)) return 2;
        return available < 15 * GiB && below(threshold) ? 1 : 0;
    }
    bool recovered(int threshold) const {
        return total && (available >= 17 * GiB || !below((std::max)(threshold, 2) + 2));
    }
};

// One state per user and profile drive. Level 2 can interrupt a level 1
// snooze once. A dismissed reminder stays dismissed until space recovers.
struct Reminder {
    static constexpr int64_t day = 86400;
    int shown = 0;
    int64_t snoozed_until = 0;
    int checked_level = 0;
    int64_t checked_at = 0;
    uint64_t checked_free = 0;
    bool muted = false;

    bool due(int level, int64_t now, uint64_t available) const {
        if (muted || !level) return false;
        if (level <= shown && (!snoozed_until || now < snoozed_until)) return false;
        if (level > checked_level || now < checked_at) return true;
        const auto elapsed = now - checked_at;
        return elapsed >= 7 * day || (elapsed >= day && checked_free > available &&
            checked_free - available >= Volume::GiB);
    }
    void checked(int level, int64_t now, uint64_t available) {
        checked_level = level;
        checked_at = now;
        checked_free = available;
    }
    void notified(int level, int64_t now, uint64_t available) {
        checked(level, now, available);
        shown = level;
        snoozed_until = 0;
    }
    void recover() {
        shown = 0;
        snoozed_until = 0;
        // Keep the previous check time to avoid oscillations at the boundary.
    }
};

struct LocalReview {
    std::vector<Group> groups;
    std::map<Kind, uint64_t> sizes;
    uint32_t skipped = 0;
    bool limited = false;
    bool unavailable = false;

    void take(std::vector<Group>& candidates) {
        std::stable_sort(candidates.begin(), candidates.end(), [](const Group& a, const Group& b) {
            return a.rows.front().bytes > b.rows.front().bytes;
        });
        std::map<Kind, size_t> counts;
        for (auto& g : candidates) {
            auto& count = counts[g.kind];
            if (count + g.rows.size() > 100) { limited = true; continue; }
            count += g.rows.size();
            // Always retain one instance in the duplicate estimate. Categories
            // may overlap: never add this number to the sizes of videos etc.
            for (size_t i = g.kind == Kind::Duplicate ? 1 : 0; i < g.rows.size(); ++i)
                sizes[g.kind] += g.rows[i].bytes;
            groups.push_back(std::move(g));
        }
    }

    static bool suggestible(Kind kind) {
        return kind != Kind::SimilarFolder && kind != Kind::SameSize;
    }
    bool useful() const {
        uint64_t individual = 0;
        for (const auto& pair : sizes) {
            if (!suggestible(pair.first)) continue;
            if (pair.second >= 512 * MiB) return true;
            if (pair.first != Kind::Duplicate && pair.first != Kind::Photos)
                individual += pair.second;
        }
        return individual >= 512 * MiB;
    }
};

// These functions are used only by the signed-in user's Host window.
// The remote collector has no drive or path argument.
Volume systemVolume();
Volume localVolume(wchar_t letter);
std::vector<Volume> localVolumes();
LocalReview reviewLocalDrive(const Volume& volume, const std::atomic_bool& stop, bool automatic);

} // namespace host::disk_review
#endif
