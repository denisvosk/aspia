// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#include "host/cleanup_service.h"
#include "host/cleanup_windows.h"
#include "host/system_settings.h"
#include "common/cleanup_policy.h"
#include "base/files/base_paths.h"
#include "base/task_runner.h"
#include "build/build_config.h"

#include <array>
#include <chrono>
#include <cstring>
#include <vector>

#if defined(OS_WIN)
#include "base/win/scoped_object.h"
#include <Windows.h>
#include <sddl.h>
#endif

namespace host {
namespace {

int64_t utcNow()
{
    return std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

#if defined(OS_WIN)
// A separate fixed-size registry value avoids racing the UI's read/modify/write host.json.
// One view is used by both architectures during x86/x64 upgrades. No paths or commands are stored.
constexpr wchar_t kStateKey[] = L"SOFTWARE\\Aspia\\HostCleanup";
constexpr wchar_t kStateValue[] = L"StatusV1";
constexpr size_t kRecordSize = 64;
using Record = std::array<uint8_t, kRecordSize>;

void put(Record* bytes, size_t offset, uint64_t value, size_t length)
{
    for (size_t i = 0; i < length; ++i) (*bytes)[offset + i] = uint8_t(value >> (8 * i));
}
uint64_t get(const Record& bytes, size_t offset, size_t length)
{
    uint64_t result = 0;
    for (size_t i = 0; i < length; ++i) result |= uint64_t(bytes[offset + i]) << (8 * i);
    return result;
}

struct RegistryKey { HKEY value = nullptr; ~RegistryKey() { if (value) RegCloseKey(value); } };
struct SecurityDescriptor {
    PSECURITY_DESCRIPTOR value = nullptr;
    ~SecurityDescriptor() { if (value) LocalFree(value); }
};

bool writeStatus(const CleanupStatus& status)
{
    SecurityDescriptor descriptor;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
        L"D:P(A;;KA;;;SY)(A;;KA;;;BA)", SDDL_REVISION_1, &descriptor.value, nullptr)) return false;
    SECURITY_ATTRIBUTES attributes = { sizeof(attributes), descriptor.value, FALSE };
    RegistryKey key;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, kStateKey, 0, nullptr, 0,
        KEY_SET_VALUE | KEY_WOW64_64KEY, &attributes, &key.value, nullptr) != ERROR_SUCCESS) return false;
    Record record{};
    std::memcpy(record.data(), "ASPCLEAN", 8);
    put(&record, 8, 1, 4);
    put(&record, 12, uint32_t(status.outcome), 4);
    put(&record, 16, uint64_t(status.attempted_at), 8);
    put(&record, 24, uint64_t(status.completed_at), 8);
    put(&record, 32, status.removed_bytes, 8);
    put(&record, 40, status.deleted, 4);
    put(&record, 44, status.skipped, 4);
    put(&record, 48, status.visited, 4);
    put(&record, 52, status.windows_error, 4);
    return RegSetValueExW(key.value, kStateValue, 0, REG_BINARY, record.data(),
        static_cast<DWORD>(record.size())) == ERROR_SUCCESS;
}

bool isLocalSystem()
{
    HANDLE raw = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw)) return false;
    base::win::ScopedHandle token(raw);
    DWORD needed = 0;
    GetTokenInformation(token.get(), TokenUser, nullptr, 0, &needed);
    if (!needed || needed > 65536) return false;
    std::vector<uint8_t> storage(needed);
    if (!GetTokenInformation(token.get(), TokenUser, storage.data(), needed, &needed)) return false;
    return IsWellKnownSid(reinterpret_cast<TOKEN_USER*>(storage.data())->User.Sid, WinLocalSystemSid) != FALSE;
}

CleanupStatus collectIsolated(const std::atomic_bool& stopping, bool manual = false)
{
    static std::atomic_bool busy{false};
    CleanupStatus failure;
    failure.outcome = CleanupStatus::Outcome::FAILED;
    failure.windows_error = ERROR_GEN_FAILURE;
    if (busy.exchange(true)) { failure.windows_error = ERROR_BUSY; return failure; }
    struct Release { std::atomic_bool& flag; ~Release() { flag = false; } } release{busy};
    std::filesystem::path folder;
    if (!base::BasePaths::currentExecDir(&folder)) return failure;
    const auto executable = folder / L"aspia_host_service.exe";
    std::wstring command = L"\"" + executable.native() + L"\" --cleanup-worker";
    if (manual) command += L" --cleanup-manual";
    base::win::ScopedHandle job(CreateJobObjectW(nullptr, nullptr));
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE |
        JOB_OBJECT_LIMIT_PROCESS_MEMORY | JOB_OBJECT_LIMIT_ACTIVE_PROCESS;
    limits.ProcessMemoryLimit = 128 * 1024 * 1024;
    limits.BasicLimitInformation.ActiveProcessLimit = 1;
    if (!job.isValid() || !SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation,
        &limits, sizeof(limits))) return failure;
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process_info{};
    if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, FALSE,
        CREATE_NO_WINDOW | CREATE_SUSPENDED | IDLE_PRIORITY_CLASS, nullptr, folder.c_str(),
        &startup, &process_info)) return failure;
    base::win::ScopedHandle process(process_info.hProcess);
    base::win::ScopedHandle thread(process_info.hThread);
    if (!AssignProcessToJobObject(job.get(), process.get()) || ResumeThread(thread.get()) == DWORD(-1))
    {
        TerminateProcess(process.get(), 1);
        return failure;
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    bool disabled = false;
    unsigned ticks = 0;
    while (!stopping && std::chrono::steady_clock::now() < deadline)
    {
        if (WaitForSingleObject(process.get(), 100) == WAIT_OBJECT_0) {
            DWORD exit_code = 1;
            if (!GetExitCodeProcess(process.get(), &exit_code) || exit_code != 0) {
                failure.windows_error = exit_code == ERROR_BUSY ? ERROR_BUSY : ERROR_GEN_FAILURE;
                return failure;
            }
            return readCleanupStatus();
        }
        if (++ticks % 10 == 0 && !SystemSettings().automaticCleanupEnabled())
        {
            disabled = true;
            break;
        }
    }
    TerminateJobObject(job.get(), 1);
    if (WaitForSingleObject(process.get(), 1000) == WAIT_OBJECT_0)
    {
        auto status = readCleanupStatus();
        if (status.outcome == CleanupStatus::Outcome::RUNNING)
        {
            status.outcome = CleanupStatus::Outcome::FAILED;
            status.completed_at = utcNow();
            status.windows_error = stopping || disabled ? ERROR_OPERATION_ABORTED : ERROR_TIMEOUT;
            writeStatus(status);
        }
    }
    auto final_status = readCleanupStatus();
    if (final_status.outcome == CleanupStatus::Outcome::RUNNING) {
        // Termination may still be pending in a driver: never present that as success.
        final_status.outcome = CleanupStatus::Outcome::FAILED;
        final_status.windows_error = stopping || disabled ? ERROR_OPERATION_ABORTED : ERROR_TIMEOUT;
    }
    return final_status;
}
#endif

} // namespace

CleanupStatus readCleanupStatus()
{
    CleanupStatus status;
#if defined(OS_WIN)
    RegistryKey key;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kStateKey, 0, KEY_QUERY_VALUE | KEY_WOW64_64KEY,
                     &key.value) != ERROR_SUCCESS) return status;
    Record record{};
    DWORD type = 0, size = static_cast<DWORD>(record.size());
    if (RegQueryValueExW(key.value, kStateValue, nullptr, &type, record.data(), &size) != ERROR_SUCCESS ||
        type != REG_BINARY || size != record.size() || std::memcmp(record.data(), "ASPCLEAN", 8) ||
        get(record, 8, 4) != 1 || get(record, 12, 4) > uint32_t(CleanupStatus::Outcome::FAILED)) return status;
    status.outcome = static_cast<CleanupStatus::Outcome>(get(record, 12, 4));
    status.attempted_at = int64_t(get(record, 16, 8));
    status.completed_at = int64_t(get(record, 24, 8));
    status.removed_bytes = get(record, 32, 8);
    status.deleted = uint32_t(get(record, 40, 4));
    status.skipped = uint32_t(get(record, 44, 4));
    status.visited = uint32_t(get(record, 48, 4));
    status.windows_error = uint32_t(get(record, 52, 4));
#endif
    return status;
}

int runCleanupWorkerProcess(bool manual)
{
#if defined(OS_WIN)
    if (!isLocalSystem() || !SystemSettings().automaticCleanupEnabled()) return 1;
    base::win::ScopedHandle single(CreateMutexW(nullptr, FALSE, L"Global\\AspiaHostWeeklyCleanup"));
    if (!single.isValid()) return 1;
    const DWORD wait = WaitForSingleObject(single.get(), 0);
    if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED) return ERROR_BUSY;
    struct Unlock { HANDLE mutex; ~Unlock() { ReleaseMutex(mutex); } } unlock{ single.get() };
    const auto previous = readCleanupStatus();
    if (!manual && !common::cleanup::due(utcNow(), previous.attempted_at)) return 0;
    CleanupStatus status;
    status.attempted_at = utcNow();
    status.outcome = CleanupStatus::Outcome::RUNNING;
    // Persist cadence before touching any file. If persistence fails, do not delete anything.
    if (!writeStatus(status)) return 1;
    SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    const uint64_t now_ticks = (uint64_t(now.dwHighDateTime) << 32) | now.dwLowDateTime;
    cleanup::Result result;
    std::filesystem::path program_data;
    if (base::BasePaths::commonAppData(&program_data))
        cleanup::cleanTree(program_data / L"Microsoft" / L"Diagnosis" / L"ETLLogs", now_ticks, deadline, &result);
    else result.windows_error = ERROR_PATH_NOT_FOUND;
    // Recheck opt-out between roots. A running helper is additionally bounded by its job deadline.
    wchar_t windows_directory[MAX_PATH]{};
    const UINT windows_length = GetSystemWindowsDirectoryW(windows_directory, MAX_PATH);
    if (SystemSettings().automaticCleanupEnabled() && windows_length && windows_length < MAX_PATH)
        cleanup::cleanTree(std::filesystem::path(windows_directory) / L"Temp", now_ticks, deadline, &result);
    else result.limited = true;
    status.completed_at = utcNow();
    status.removed_bytes = result.removed_bytes;
    status.deleted = result.deleted;
    status.skipped = result.skipped;
    status.visited = result.visited;
    status.windows_error = result.windows_error;
    status.outcome = result.limited || result.windows_error ?
        CleanupStatus::Outcome::PARTIAL : CleanupStatus::Outcome::COMPLETED;
    return writeStatus(status) ? 0 : 1;
#else
    return 1;
#endif
}

proto::system_info::CleanupReport cleanupReport()
{
    const auto state = readCleanupStatus();
    proto::system_info::CleanupReport report;
    report.set_status(proto::system_info::CleanupReport::SUCCESS);
    report.set_enabled(SystemSettings().automaticCleanupEnabled());
    report.set_outcome(static_cast<uint32_t>(state.outcome));
    report.set_attempted_at(state.attempted_at);
    report.set_completed_at(state.completed_at);
    report.set_removed_bytes(state.removed_bytes);
    report.set_deleted(state.deleted);
    report.set_skipped(state.skipped);
    report.set_visited(state.visited);
    report.set_windows_error(state.windows_error);
    return report;
}

struct CleanupTask::State {
    std::shared_ptr<base::TaskRunner> runner;
    std::atomic_bool stopping{false};
    std::atomic_bool busy{false};
};
CleanupTask::CleanupTask(std::shared_ptr<base::TaskRunner> runner) : state_(std::make_shared<State>())
{ state_->runner = std::move(runner); }
CleanupTask::~CleanupTask()
{
    state_->stopping = true;
    if (thread_.joinable()) thread_.join();
}
bool CleanupTask::run(std::function<void(proto::system_info::CleanupReport)> callback)
{
    if (!callback || state_->busy.exchange(true)) return false;
    if (thread_.joinable()) thread_.join();
    const auto state = state_;
    try {
        thread_ = std::thread([state, callback = std::move(callback)]() mutable {
            using Report = proto::system_info::CleanupReport;
            Report report;
            try {
#if defined(OS_WIN)
                if (!SystemSettings().automaticCleanupEnabled()) report.set_status(Report::DISABLED);
                else {
                    const auto result = collectIsolated(state->stopping, true);
                    report = cleanupReport();
                    report.set_outcome(static_cast<uint32_t>(result.outcome));
                    report.set_attempted_at(result.attempted_at);
                    report.set_completed_at(result.completed_at);
                    report.set_removed_bytes(result.removed_bytes);
                    report.set_deleted(result.deleted);
                    report.set_skipped(result.skipped);
                    report.set_visited(result.visited);
                    report.set_windows_error(result.windows_error);
                    report.set_status(result.windows_error == ERROR_BUSY ? Report::BUSY :
                        result.outcome == CleanupStatus::Outcome::FAILED ? Report::UNAVAILABLE : Report::SUCCESS);
                }
#else
                report.set_status(Report::UNAVAILABLE);
#endif
            } catch (...) { report.Clear(); report.set_status(Report::UNAVAILABLE); }
            try {
                state->runner->postTask([state, callback = std::move(callback), report = std::move(report)]() mutable {
                    state->busy = false;
                    if (!state->stopping) callback(std::move(report));
                });
            } catch (...) { state->busy = false; }
        });
    } catch (...) { state_->busy = false; return false; }
    return true;
}

CleanupService::~CleanupService() { stop(); }

void CleanupService::start()
{
    if (thread_.joinable()) return;
    stopping_ = false;
    try { thread_ = std::thread([this]() { run(); }); }
    catch (...) { stopping_ = true; }
}

void CleanupService::stop()
{
    stopping_ = true;
    wake_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void CleanupService::run()
{
    // Enabling the option takes effect within a minute; there is no install/upgrade deletion hook.
#if defined(OS_WIN)
    auto next_attempt = std::chrono::steady_clock::now();
#endif
    for (;;)
    {
        std::unique_lock<std::mutex> lock(mutex_);
        if (wake_.wait_for(lock, std::chrono::minutes(1), [this]() { return stopping_.load(); })) return;
        lock.unlock();
        try
        {
#if defined(OS_WIN)
            if (std::chrono::steady_clock::now() < next_attempt || !SystemSettings().automaticCleanupEnabled()) continue;
            if (!common::cleanup::due(utcNow(), readCleanupStatus().attempted_at)) continue;
            // Back off even if helper launch/persistence fails, rather than retrying every minute.
            next_attempt = std::chrono::steady_clock::now() + std::chrono::hours(1);
            collectIsolated(stopping_);
#endif
        }
        catch (...) { /* Cleanup must never take down remote access. Retry is bounded above. */ }
    }
}

} // namespace host
