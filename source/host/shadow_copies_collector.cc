// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#include "host/shadow_copies_collector.h"
#include "host/shadow_copies_windows.h"
#include "common/shadow_copies_policy.h"
#include "base/command_line.h"
#include "base/task_runner.h"
#include "base/strings/unicode.h"
#include "base/files/base_paths.h"
#include "build/build_config.h"
#include <atomic>
#include <chrono>
#include <vector>
#include <sstream>
#if defined(OS_WIN)
#include "base/win/scoped_object.h"
#include <Windows.h>
#endif
namespace host {
#if defined(OS_WIN)
proto::system_info::ShadowCopiesReport collectWindowsShadowCopies(const proto::system_info::ShadowCopiesRequest& request);
namespace {
std::atomic_bool helper_busy{false};
proto::system_info::ShadowCopiesReport collectInProcess(const proto::system_info::ShadowCopiesRequest& request, const std::atomic_bool& alive)
{
    bool expected = false;
    if (!helper_busy.compare_exchange_strong(expected, true)) {
        proto::system_info::ShadowCopiesReport busy;
        busy.set_status(proto::system_info::ShadowCopiesReport::BUSY);
        return busy;
    }
    struct Release { ~Release() { helper_busy = false; } } release;
    std::filesystem::path folder;
    if (!base::BasePaths::currentExecDir(&folder))
        return {};
    const std::wstring executable = (folder / L"aspia_host_service.exe").native();
    const auto encoded = common::shadow_copies::encode(request);
    if (encoded.empty()) return {};
    std::wstring command = L"\"" + executable + L"\" --shadow-copies-stdout=" +
        std::wstring(encoded.begin(), encoded.end());
    SECURITY_ATTRIBUTES security = {sizeof(security), nullptr, TRUE};
    HANDLE read_pipe = nullptr;
    HANDLE write_pipe = nullptr;
    if (!CreatePipe(&read_pipe, &write_pipe, &security, 0))
        return {};
    base::win::ScopedHandle input(read_pipe);
    base::win::ScopedHandle output(write_pipe);
    if (!SetHandleInformation(input.get(), HANDLE_FLAG_INHERIT, 0))
        return {};
    base::win::ScopedHandle null_handle(CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE, &security, OPEN_EXISTING, 0, nullptr));
    if (!null_handle.isValid())
        return {};
    base::win::ScopedHandle job(CreateJobObjectW(nullptr, nullptr));
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_PROCESS_MEMORY;
    limits.ProcessMemoryLimit = 256 * 1024 * 1024;
    if (!job.isValid() || !SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation,
                                                  &limits, sizeof(limits)))
        return {};
    SIZE_T attribute_size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attribute_size);
    std::vector<uint8_t> attributes(attribute_size);
    auto list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.data());
    if (!InitializeProcThreadAttributeList(list, 1, 0, &attribute_size))
        return {};
    HANDLE inherited[] = {output.get(), null_handle.get()};
    if (!UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited,
                                   sizeof(inherited), nullptr, nullptr))
    {
        DeleteProcThreadAttributeList(list);
        return {};
    }
    STARTUPINFOEXW startup = {};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = null_handle.get();
    startup.StartupInfo.hStdError = null_handle.get();
    startup.StartupInfo.hStdOutput = output.get();
    startup.lpAttributeList = list;
    PROCESS_INFORMATION process_info = {};
    const BOOL created = CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, TRUE,
        EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW | CREATE_SUSPENDED | BELOW_NORMAL_PRIORITY_CLASS,
        nullptr, folder.c_str(), &startup.StartupInfo, &process_info);
    DeleteProcThreadAttributeList(list);
    if (!created)
        return {};
    base::win::ScopedHandle process(process_info.hProcess);
    base::win::ScopedHandle thread(process_info.hThread);
    if (!AssignProcessToJobObject(job.get(), process.get()) || ResumeThread(thread.get()) == DWORD(-1))
    {
        TerminateProcess(process.get(), 1);
        return {};
    }
    output.reset();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(common::shadow_copies::timeoutSeconds(request));
    std::string bytes;
    bool completed = false;
    while (alive && std::chrono::steady_clock::now() < deadline)
    {
        DWORD available = 0;
        if (!PeekNamedPipe(input.get(), nullptr, 0, nullptr, &available, nullptr))
        {
            if (GetLastError() != ERROR_BROKEN_PIPE)
                break;
            completed = WaitForSingleObject(process.get(), 100) == WAIT_OBJECT_0;
            break;
        }
        if (available)
        {
            if (available > common::shadow_copies::kMaxResponseBytes || bytes.size() + available > common::shadow_copies::kMaxResponseBytes)
                break;
            const size_t position = bytes.size();
            bytes.resize(position + available);
            DWORD read = 0;
            if (!ReadFile(input.get(), bytes.data() + position, available, &read, nullptr))
                break;
            bytes.resize(position + read);
            continue;
        }
        if (WaitForSingleObject(process.get(), 100) == WAIT_OBJECT_0)
        {
            // Drain data written just before exit on the next pass.
            if (PeekNamedPipe(input.get(), nullptr, 0, nullptr, &available, nullptr) && available)
                continue;
            completed = true;
            break;
        }
    }
    DWORD exit_code = 1;
    if (!completed || !GetExitCodeProcess(process.get(), &exit_code) || exit_code != 0)
    {
        TerminateJobObject(job.get(), 1);
        // No unbounded wait for a driver-stuck helper. Closing the job also requests termination.
        WaitForSingleObject(process.get(), 1000);
        return {};
    }
    proto::system_info::ShadowCopiesReport snapshot;
    if (!snapshot.ParseFromString(bytes) || snapshot.collected_at() <= 0)
        return {};
    return snapshot;
}

} // namespace
#endif
int runShadowCopiesCollectorProcess() {
#if defined(OS_WIN)
    const auto value = base::utf8FromUtf16(base::CommandLine::forCurrentProcess()->switchValue(u"shadow-copies-stdout"));
    proto::system_info::ShadowCopiesRequest request;
    if (!common::shadow_copies::decode(value, &request)) return 1;
    const auto report = collectWindowsShadowCopies(request);
    const std::string bytes = report.SerializeAsString();
    if (bytes.empty() || bytes.size() > common::shadow_copies::kMaxResponseBytes) return 1;
    DWORD written = 0;
    return WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), bytes.data(), static_cast<DWORD>(bytes.size()),
        &written, nullptr) && written == bytes.size() ? 0 : 1;
#else
    return 1;
#endif
}
int runScheduledShadowCopyCreate() {
#if defined(OS_WIN)
    const auto id = base::utf8FromUtf16(base::CommandLine::forCurrentProcess()->switchValue(u"shadow-copy-create"));
    proto::system_info::ShadowCopiesRequest request;
    request.set_action(proto::system_info::ShadowCopiesRequest::CREATE); request.set_volume_id(id);
    if (!common::shadow_copies::valid(request, false)) return 1;
    const auto report = collectWindowsShadowCopies(request);
    return report.status() == proto::system_info::ShadowCopiesReport::SUCCESS ? 0 : 1;
#else
    return 1;
#endif
}
int runShadowCopiesSelfTest() {
    namespace policy = common::shadow_copies;
    using R = proto::system_info::ShadowCopiesRequest;
    const std::string id = "{01234567-89ab-cdef-0123-456789abcdef}";
    R request, parsed;
    if (!policy::valid(request, false) || !policy::decode(policy::encode(request), &parsed)) return 1;
    request.set_action(R::SET_SCHEDULE); request.set_volume_id(id); request.set_enabled(true);
    request.set_hour(23); request.set_minute(59);
    if (!policy::valid(request, false) || !policy::decode(policy::encode(request), &parsed) || parsed.SerializeAsString() != request.SerializeAsString()) return 1;
    request.set_hour(24); if (policy::valid(request, false)) return 1;
    request.Clear(); request.set_action(R::OPEN_LOCAL); request.set_volume_id(id); request.set_snapshot_id(id);
    if (policy::valid(request, false) || !policy::valid(request, true)) return 1;
    if (policy::guid("C:\\") || policy::guid(id + " --anything") || policy::decode("0g", &parsed) ||
        policy::snapshotDevice("\\\\?\\GLOBALROOT\\Device\\HarddiskVolumeShadowCopy1\\..")) return 1;
    return 0;
}
struct ShadowCopiesCollector::State
{
    std::shared_ptr<base::TaskRunner> runner;
    std::atomic_bool alive{true};
    std::atomic_bool busy{false};
};

ShadowCopiesCollector::ShadowCopiesCollector(std::shared_ptr<base::TaskRunner> task_runner)
    : state_(std::make_shared<State>())
{
    state_->runner = std::move(task_runner);
}

ShadowCopiesCollector::~ShadowCopiesCollector()
{
    state_->alive = false;
    if (worker_.joinable())
        worker_.join();
}

bool ShadowCopiesCollector::collect(const proto::system_info::ShadowCopiesRequest& request,
                                 std::function<void(proto::system_info::ShadowCopiesReport)> callback)
{
    if (!callback || !common::shadow_copies::valid(request, true) || state_->busy.exchange(true))
        return false;
    if (worker_.joinable())
        worker_.join();
    const auto state = state_;
    try
    {
        worker_ = std::thread([state, request, callback = std::move(callback)]() mutable
        {
            proto::system_info::ShadowCopiesReport snapshot;
            try
            {
#if defined(OS_WIN)
                snapshot = collectInProcess(request, state->alive);
#else
                snapshot.set_status(proto::system_info::ShadowCopiesReport::UNAVAILABLE);
#endif
            }
            catch (...)
            {
                snapshot.Clear();
            }
            if (snapshot.status() == proto::system_info::ShadowCopiesReport::UNKNOWN) {
                snapshot = common::shadow_copies::helperFailure(request);
            }
            try
            {
                state->runner->postTask([state, snapshot = std::move(snapshot), callback = std::move(callback)]() mutable
                {
                    state->busy = false;
                    if (state->alive)
                        callback(std::move(snapshot));
                });
            }
            catch (...)
            {
                state->busy = false;
            }
        });
    }
    catch (...)
    {
        state_->busy = false;
        return false;
    }
    return true;
}

} // namespace host
