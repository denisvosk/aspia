// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#include "host/network_resources_collector.h"
#include "host/network_resource_snapshot.h"
#include <mutex>

#include "base/command_line.h"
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
bool networkResourcesPathSelfTest();
proto::system_info::NetworkResourcesReport collectWindowsNetworkResources(const proto::system_info::NetworkResourcesRequest& request);
namespace {
std::atomic_bool helper_busy{false};
std::mutex snapshot_mutex;
NetworkResourceSnapshot snapshots;
using ResourceClock=NetworkResourceSnapshot::Clock;
size_t helperLimit(const proto::system_info::NetworkResourcesRequest& request) {
    return request.page_snapshot()?4*1024*1024+4096:512*1024;
}
proto::system_info::NetworkResourcesReport collectInProcess(const proto::system_info::NetworkResourcesRequest& request, const std::atomic_bool& alive)
{
    bool expected = false;
    if (!helper_busy.compare_exchange_strong(expected, true)) {
        proto::system_info::NetworkResourcesReport busy;
        busy.set_status(proto::system_info::NetworkResourcesReport::BUSY);
        return busy;
    }
    struct Release { ~Release() { helper_busy = false; } } release;
    std::filesystem::path folder;
    if (!base::BasePaths::currentExecDir(&folder))
        return {};
    const std::wstring executable = (folder / L"aspia_host_service.exe").native();
    std::wstring command = L"\"" + executable + L"\" --network-resources-stdout";
    const auto request_bytes=request.SerializeAsString();
    if(request_bytes.size()>8192) return {};
    SECURITY_ATTRIBUTES security = {sizeof(security), nullptr, TRUE};
    HANDLE child_input=nullptr, parent_input=nullptr;
    if(!CreatePipe(&child_input,&parent_input,&security,32768)) return {};
    base::win::ScopedHandle request_read(child_input), request_write(parent_input);
    if(!SetHandleInformation(request_write.get(),HANDLE_FLAG_INHERIT,0)) return {};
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
    HANDLE inherited[] = {output.get(), null_handle.get(), request_read.get()};
    if (!UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited,
                                   sizeof(inherited), nullptr, nullptr))
    {
        DeleteProcThreadAttributeList(list);
        return {};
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
        return {};
    base::win::ScopedHandle process(process_info.hProcess);
    base::win::ScopedHandle thread(process_info.hThread);
    if (!AssignProcessToJobObject(job.get(), process.get()) || ResumeThread(thread.get()) == DWORD(-1))
    {
        TerminateProcess(process.get(), 1);
        return {};
    }
    output.reset(); request_read.reset();
    const uint32_t request_length=static_cast<uint32_t>(request_bytes.size());
    DWORD written=0;
    if(!WriteFile(request_write.get(),&request_length,sizeof(request_length),&written,nullptr)||written!=sizeof(request_length)||
       !WriteFile(request_write.get(),request_bytes.data(),request_length,&written,nullptr)||written!=request_length) {
        TerminateJobObject(job.get(),1); return {};
    }
    request_write.reset();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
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
            if (available > helperLimit(request) || bytes.size() + available > helperLimit(request))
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
    proto::system_info::NetworkResourcesReport snapshot;
    if (!snapshot.ParseFromString(bytes) || snapshot.collected_at() <= 0 || snapshot.computer_name().empty())
        return {};
    return snapshot;
}

// Each page uses a new authenticated connection. Keep a single service-owned
// snapshot for that operator, never a recurring worker or any data on disk.
NetworkResourceSnapshot::Report collectPage(NetworkResourceSnapshot::Request request,
    const NetworkResourceSnapshot::Owner& owner,const std::atomic_bool& alive,
    const std::shared_ptr<base::TaskRunner>& runner) {
    using Cache=NetworkResourceSnapshot;
    if(!request.page_snapshot() || owner.first.empty() || owner.second.empty() ||
       request.file_servers_size() || request.action()!=Cache::Request::SNAPSHOT) {
        if(request.snapshot_id())return Cache::stale();
        request.clear_page_snapshot();
        return collectInProcess(request,alive);
    }
    static std::atomic_bool scanning{false};
    if(request.cursor()) {
        std::lock_guard<std::mutex> lock(snapshot_mutex);
        return snapshots.next(owner,request,ResourceClock::now());
    }
    if(request.snapshot_id())return Cache::stale();
    if(scanning.exchange(true)) {
        Cache::Report busy;busy.set_status(Cache::Report::BUSY);return busy;
    }
    struct ReleaseScan {~ReleaseScan(){scanning=false;}} release;
    const auto start=ResourceClock::now();
    uint64_t generation;
    {
        std::lock_guard<std::mutex> lock(snapshot_mutex);
        bool read_names=true;
        generation=snapshots.begin(owner,request.refresh_accounts(),start,&read_names);
        request.set_refresh_accounts(read_names);
    }
    auto data=collectInProcess(request,alive);
    if(!alive)return {};
    Cache::Report page;
    {
        std::lock_guard<std::mutex> lock(snapshot_mutex);
        page=snapshots.complete(generation,std::move(data),request,start,ResourceClock::now());
    }
    auto expire=[] {
        std::lock_guard<std::mutex> lock(snapshot_mutex);
        snapshots.expire(ResourceClock::now());
    };
    if(page.more())runner->postDelayedTask(expire,Cache::kFilesLifetime+std::chrono::seconds(1));
    if(request.refresh_accounts() && page.accounts_complete())
        runner->postDelayedTask(expire,Cache::kNamesLifetime+std::chrono::seconds(1));
    return page;
}

} // namespace
#endif
int runNetworkResourcesCollectorProcess() {
#if defined(OS_WIN)
    auto readExact=[](void* data,DWORD size) {
        while(size) {DWORD n=0;if(!ReadFile(GetStdHandle(STD_INPUT_HANDLE),data,size,&n,nullptr)||!n)return false;
            data=static_cast<char*>(data)+n;size-=n;}
        return true;
    };
    uint32_t size=0;
    if(!readExact(&size,sizeof(size))||size>8192) return 1;
    std::string bytes_in(size,'\0');
    if(!readExact(bytes_in.data(),size)) return 1;
    proto::system_info::NetworkResourcesRequest request;
    if(!request.ParseFromString(bytes_in)) return 1;
    const auto report = collectWindowsNetworkResources(request);
    const std::string bytes = report.SerializeAsString();
    if (bytes.empty() || bytes.size() > helperLimit(request)) return 1;
    DWORD written = 0;
    return WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), bytes.data(), static_cast<DWORD>(bytes.size()),
                     &written, nullptr) && written == bytes.size() ? 0 : 1;
#else
    return 1;
#endif
}
int runNetworkResourcesSelfTest() {
#if defined(OS_WIN)
    using Request=proto::system_info::NetworkResourcesRequest;
    using Report=proto::system_info::NetworkResourcesReport;
    if(!networkResourcesPathSelfTest())return 5;
    std::atomic_bool alive{true};Request snapshot;snapshot.set_limit(1);
    const auto report=collectInProcess(snapshot,alive);
    if((report.status()!=Report::SUCCESS&&report.status()!=Report::PARTIAL)||
       !report.local_handles()||!report.files_available()||report.files_size()>1||report.accounts_size()>512||report.ByteSizeLong()>512*1024)return 1;
    // These malformed CLOSE_FILE requests are rejected before any native close API.
    // Never create or close a real share, connection, application or file in this probe.
    for(int case_id=0;case_id<4;++case_id) {
        Request invalid;invalid.set_action(Request::CLOSE_FILE);
        auto* file=invalid.mutable_close_file();file->set_backend(2);file->set_client_known(true);
        file->set_path("C:\\not-a-test-file");file->set_user("test");file->set_client("test");
        if(case_id==1){file->set_id(1);file->set_backend(0);}
        if(case_id==2){file->set_id(uint64_t(MAXDWORD)+1);}
        if(case_id==3){file->set_id(1);file->set_client_known(false);}
        if(collectInProcess(invalid,alive).status()!=Report::STALE)return 2;
    }
    Request excessive_servers;
    for(int i=0;i<65;++i)excessive_servers.add_file_servers("files");
    if(collectInProcess(excessive_servers,alive).status()!=Report::UNAVAILABLE)return 3;
    Request long_server;long_server.add_file_servers(std::string(256,'a'));
    if(collectInProcess(long_server,alive).status()!=Report::UNAVAILABLE)return 4;
    std::cout<<"network-resources-native: passed (bounded metadata and invalid-close rejection)"<<std::endl;
    return 0;
#else
    return 1;
#endif
}
struct NetworkResourcesCollector::State
{
    std::shared_ptr<base::TaskRunner> runner;
    std::atomic_bool alive{true};
    std::atomic_bool busy{false};
};

NetworkResourcesCollector::NetworkResourcesCollector(std::shared_ptr<base::TaskRunner> task_runner)
    : state_(std::make_shared<State>())
{
    state_->runner = std::move(task_runner);
}

NetworkResourcesCollector::~NetworkResourcesCollector()
{
    state_->alive = false;
    if (worker_.joinable())
        worker_.join();
}

void NetworkResourcesCollector::invalidateSnapshots()
{
#if defined(OS_WIN)
    std::lock_guard<std::mutex> lock(snapshot_mutex);
    snapshots.reset();
#endif
}

bool NetworkResourcesCollector::collect(std::string router_operator, std::string host_user,
                                 const proto::system_info::NetworkResourcesRequest& request,
                                 std::function<void(proto::system_info::NetworkResourcesReport)> callback)
{
    if (!callback || state_->busy.exchange(true))
        return false;
    if (worker_.joinable())
        worker_.join();
    const auto state = state_;
    try
    {
        worker_ = std::thread([state, request, router_operator=std::move(router_operator),
                               host_user=std::move(host_user), callback = std::move(callback)]() mutable
        {
            proto::system_info::NetworkResourcesReport snapshot;
            try
            {
#if defined(OS_WIN)
                snapshot = collectPage(request, {router_operator,host_user}, state->alive,state->runner);
#else
                snapshot.set_status(proto::system_info::NetworkResourcesReport::UNAVAILABLE);
#endif
            }
            catch (...)
            {
                snapshot.Clear();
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
