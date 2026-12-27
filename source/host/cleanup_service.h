// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef HOST_CLEANUP_SERVICE_H
#define HOST_CLEANUP_SERVICE_H
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>
#include <functional>
#include <memory>
#include "proto/system_info.pb.h"
namespace base { class TaskRunner; }

namespace host {

struct CleanupStatus {
    enum class Outcome : uint32_t { NEVER = 0, RUNNING = 1, COMPLETED = 2, PARTIAL = 3, FAILED = 4 };
    int64_t attempted_at = 0;
    int64_t completed_at = 0;
    uint64_t removed_bytes = 0; // Logical size of deleted files, not a promise of physical space reclaimed.
    uint32_t deleted = 0;
    uint32_t skipped = 0;
    uint32_t visited = 0;
    uint32_t windows_error = 0;
    Outcome outcome = Outcome::NEVER;
};

// Read-only, bounded status read. No Host configuration is written by background maintenance.
CleanupStatus readCleanupStatus();
int runCleanupWorkerProcess(bool manual = false);
proto::system_info::CleanupReport cleanupReport();

// One asynchronous, fixed-root manual run. Destruction cancels the bounded worker.
class CleanupTask final {
public:
    explicit CleanupTask(std::shared_ptr<base::TaskRunner> runner);
    ~CleanupTask();
    bool run(std::function<void(proto::system_info::CleanupReport)> callback);
private:
    struct State;
    std::shared_ptr<State> state_;
    std::thread thread_;
};

class CleanupService final {
public:
    CleanupService() = default;
    ~CleanupService();
    void start();
    void stop();
private:
    void run();
    std::atomic_bool stopping_{false};
    std::mutex mutex_;
    std::condition_variable wake_;
    std::thread thread_;
    CleanupService(const CleanupService&) = delete;
    CleanupService& operator=(const CleanupService&) = delete;
};

} // namespace host
#endif
