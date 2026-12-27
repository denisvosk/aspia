// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#include "host/network_diagnostics_collector.h"

#include "base/command_line.h"
#include "common/network_diagnostics_policy.h"
#include "base/task_runner.h"
#include "base/strings/unicode.h"
#include "base/files/base_paths.h"
#include "build/build_config.h"
#include <chrono>
#include <vector>
#include <sstream>
#include <iostream>
#if defined(OS_WIN)
#include "base/win/scoped_object.h"
#include <Windows.h>
#endif
namespace host {
#if defined(OS_WIN)
proto::system_info::NetworkDiagnosticsReport collectWindowsNetworkDiagnostics(const proto::system_info::NetworkDiagnosticsRequest& request);
namespace {
std::atomic_bool helper_busy{false};
proto::system_info::NetworkDiagnosticsReport unavailable(const char* detail)
{
    proto::system_info::NetworkDiagnosticsReport report;
    report.set_status(proto::system_info::NetworkDiagnosticsReport::UNAVAILABLE);
    report.add_notes(detail);
    return report;
}
proto::system_info::NetworkDiagnosticsReport collectInProcess(const proto::system_info::NetworkDiagnosticsRequest& request, const std::atomic_bool& alive)
{
    bool expected = false;
    if (!helper_busy.compare_exchange_strong(expected, true)) {
        proto::system_info::NetworkDiagnosticsReport busy;
        busy.set_status(proto::system_info::NetworkDiagnosticsReport::BUSY);
        return busy;
    }
    struct Release { ~Release() { helper_busy = false; } } release;
    std::filesystem::path folder;
    if (!base::BasePaths::currentExecDir(&folder))
        return unavailable("Host executable directory is unavailable");
    const std::wstring executable = (folder / L"aspia_host_service.exe").native();
    std::wstring command = L"\"" + executable + L"\" --network-diagnostics-stdout";
    const auto request_bytes=request.SerializeAsString();
    if(request_bytes.size()>common::network_diagnostics::kMaxRequestBytes) return unavailable("Network diagnostic request exceeds its size limit");
    SECURITY_ATTRIBUTES security = {sizeof(security), nullptr, TRUE};
    HANDLE child_input=nullptr, parent_input=nullptr;
    if(!CreatePipe(&child_input,&parent_input,&security,32768)) return unavailable("Cannot create diagnostic request pipe");
    base::win::ScopedHandle request_read(child_input), request_write(parent_input);
    if(!SetHandleInformation(request_write.get(),HANDLE_FLAG_INHERIT,0)) return unavailable("Cannot restrict diagnostic request pipe");
    HANDLE read_pipe = nullptr;
    HANDLE write_pipe = nullptr;
    if (!CreatePipe(&read_pipe, &write_pipe, &security, 0))
        return unavailable("Cannot create diagnostic response pipe");
    base::win::ScopedHandle input(read_pipe);
    base::win::ScopedHandle output(write_pipe);
    if (!SetHandleInformation(input.get(), HANDLE_FLAG_INHERIT, 0))
        return unavailable("Cannot restrict diagnostic response pipe");
    base::win::ScopedHandle null_handle(CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE, &security, OPEN_EXISTING, 0, nullptr));
    if (!null_handle.isValid())
        return unavailable("Cannot configure diagnostic helper standard handles");
    base::win::ScopedHandle job(CreateJobObjectW(nullptr, nullptr));
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_PROCESS_MEMORY;
    limits.ProcessMemoryLimit = 256 * 1024 * 1024;
    if (!job.isValid() || !SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation,
                                                  &limits, sizeof(limits)))
        return unavailable("Cannot create bounded diagnostic process job");
    SIZE_T attribute_size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attribute_size);
    std::vector<uint8_t> attributes(attribute_size);
    auto list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.data());
    if (!InitializeProcThreadAttributeList(list, 1, 0, &attribute_size))
        return unavailable("Cannot initialize diagnostic handle allowlist");
    HANDLE inherited[] = {output.get(), null_handle.get(), request_read.get()};
    if (!UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited,
                                   sizeof(inherited), nullptr, nullptr))
    {
        DeleteProcThreadAttributeList(list);
        return unavailable("Cannot restrict diagnostic helper inherited handles");
    }
    STARTUPINFOEXW startup = {};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = request_read.get();
    startup.StartupInfo.hStdError = null_handle.get();
    startup.StartupInfo.hStdOutput = output.get();
    startup.lpAttributeList = list;
    PROCESS_INFORMATION process_info = {};
    const BOOL created = CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, TRUE,
        EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW | CREATE_SUSPENDED | BELOW_NORMAL_PRIORITY_CLASS,
        nullptr, folder.c_str(), &startup.StartupInfo, &process_info);
    DeleteProcThreadAttributeList(list);
    if (!created)
        return unavailable("Cannot start diagnostic helper process");
    base::win::ScopedHandle process(process_info.hProcess);
    base::win::ScopedHandle thread(process_info.hThread);
    if (!AssignProcessToJobObject(job.get(), process.get()) || ResumeThread(thread.get()) == DWORD(-1))
    {
        TerminateProcess(process.get(), 1);
        return unavailable("Cannot constrain or resume diagnostic helper process");
    }
    output.reset(); request_read.reset();
    const uint32_t request_length=static_cast<uint32_t>(request_bytes.size());
    DWORD written=0;
    if(!WriteFile(request_write.get(),&request_length,sizeof(request_length),&written,nullptr)||written!=sizeof(request_length)||
       !WriteFile(request_write.get(),request_bytes.data(),request_length,&written,nullptr)||written!=request_length) {
        TerminateJobObject(job.get(),1); return unavailable("Cannot send diagnostic helper request");
    }
    request_write.reset();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(common::network_diagnostics::kHelperSeconds);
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
            if (available > common::network_diagnostics::kMaxResponseBytes || bytes.size() + available > common::network_diagnostics::kMaxResponseBytes)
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
        proto::system_info::NetworkDiagnosticsReport failed;
        failed.set_status(alive ? proto::system_info::NetworkDiagnosticsReport::UNAVAILABLE :
            proto::system_info::NetworkDiagnosticsReport::CANCELLED);
        failed.add_notes(alive ? "Network test helper failed or timed out" : "Network test cancelled");
        return failed;
    }
    proto::system_info::NetworkDiagnosticsReport snapshot;
    if (!snapshot.ParseFromString(bytes) || snapshot.collected_at() <= 0 || snapshot.computer_name().empty())
        return unavailable("Diagnostic helper returned an invalid response");
    return snapshot;
}

} // namespace
#endif
int runNetworkDiagnosticsCollectorProcess() {
#if defined(OS_WIN)
    auto readExact=[](void* data,DWORD size) {
        while(size) {DWORD n=0;if(!ReadFile(GetStdHandle(STD_INPUT_HANDLE),data,size,&n,nullptr)||!n)return false;
            data=static_cast<char*>(data)+n;size-=n;}
        return true;
    };
    uint32_t size=0;
    if(!readExact(&size,sizeof(size))||size>common::network_diagnostics::kMaxRequestBytes) return 1;
    std::string bytes_in(size,'\0');
    if(!readExact(bytes_in.data(),size)) return 1;
    proto::system_info::NetworkDiagnosticsRequest request;
    if(!request.ParseFromString(bytes_in)) return 1;
    const auto report = collectWindowsNetworkDiagnostics(request);
    const std::string bytes = report.SerializeAsString();
    if (bytes.empty() || bytes.size() > common::network_diagnostics::kMaxResponseBytes) return 1;
    DWORD written = 0;
    return WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), bytes.data(), static_cast<DWORD>(bytes.size()),
                     &written, nullptr) && written == bytes.size() ? 0 : 1;
#else
    return 1;
#endif
}
#if defined(OS_WIN)
int runWindowsNetworkDiagnosticsSelfTest();
#endif
int runNetworkDiagnosticsSelfTest() {
#if defined(OS_WIN)
    return runWindowsNetworkDiagnosticsSelfTest();
#else
    return 1;
#endif
}
struct NetworkDiagnosticsCollector::State
{
    std::shared_ptr<base::TaskRunner> runner;
    std::atomic_bool alive{true};
    std::atomic_bool busy{false};
};

NetworkDiagnosticsCollector::NetworkDiagnosticsCollector(std::shared_ptr<base::TaskRunner> task_runner)
    : state_(std::make_shared<State>())
{
    state_->runner = std::move(task_runner);
}

NetworkDiagnosticsCollector::~NetworkDiagnosticsCollector()
{
    state_->alive = false;
    if (worker_.joinable())
        worker_.join();
}

bool NetworkDiagnosticsCollector::collect(const proto::system_info::NetworkDiagnosticsRequest& request,
                                 std::function<void(proto::system_info::NetworkDiagnosticsReport)> callback)
{
    if (!callback || state_->busy.exchange(true))
        return false;
    if (worker_.joinable())
        worker_.join();
    const auto state = state_;
    try
    {
        worker_ = std::thread([state, request, callback = std::move(callback)]() mutable
        {
            proto::system_info::NetworkDiagnosticsReport snapshot;
            try
            {
#if defined(OS_WIN)
                snapshot = collectInProcess(request, state->alive);
#else
                snapshot.set_status(proto::system_info::NetworkDiagnosticsReport::UNAVAILABLE);
#endif
            }
            catch (...)
            {
                snapshot.Clear();
                snapshot.set_status(proto::system_info::NetworkDiagnosticsReport::UNAVAILABLE);
                snapshot.add_notes("Network diagnostic collection failed");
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
