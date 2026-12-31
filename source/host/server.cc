//
// Aspia Project
// Copyright (C) 2016-2024 Dmitry Chapyshev <dmitry@aspia.ru>
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program. If not, see <https://www.gnu.org/licenses/>.
//

#include "host/server.h"
#include "host/monitor_service.h"
#include "host/network_resources_collector.h"
#include "host/cleanup_service.h"
#include "host/update_control.h"
#include "host/manual_update_clock.h"
#include "base/version.h"
#include "base/strings/unicode.h"
#include <algorithm>

#include "base/logging.h"
#include "base/task_runner.h"
#include "base/waitable_timer.h"
#include "base/crypto/random.h"
#include "base/files/base_paths.h"
#include "base/files/file_path_watcher.h"
#include "base/net/tcp_channel.h"
#include "common/update_info.h"
#include "common/update_staging_policy.h"
#include "host/client_session.h"
#include "host/win/updater_launcher.h"

#if defined(OS_WIN)
#include "common/win/installer_path.h"
#include "base/files/file_util.h"
#include "base/net/firewall_manager.h"
#include "base/win/process_util.h"
#include "base/win/scoped_com_initializer.h"
#include <atomic>
#include <chrono>
#include <ctime>
#include <system_error>
#include <thread>
#include <sddl.h>
#include <aclapi.h>
#include <vector>
#endif // defined(OS_WIN)

namespace host {

namespace {

const wchar_t kFirewallRuleName[] = L"Aspia Host Service";
const wchar_t kFirewallRuleDecription[] = L"Allow incoming TCP connections";

#if defined(OS_WIN)
// Called only from the accepted manual UPDATE branch below. UTC keeps the
// computer's existing time zone and daylight saving rules intact.
uint32_t setUpdateUtc(int64_t utc)
{
    constexpr uint64_t kEpochSeconds = 11644473600ULL;
    const uint64_t ticks = (static_cast<uint64_t>(utc) + kEpochSeconds) * 10000000ULL;
    const FILETIME ft{static_cast<DWORD>(ticks), static_cast<DWORD>(ticks >> 32)};
    SYSTEMTIME st{};
    if (!FileTimeToSystemTime(&ft, &st) || !SetSystemTime(&st))
    {
        const DWORD error = GetLastError();
        return error ? error : ERROR_GEN_FAILURE;
    }
    return ERROR_SUCCESS;
}
#endif

} // namespace

#if defined(OS_WIN)
// The installer path is service-owned. All ancestors are pinned against rename,
// and the package remains open read-only until msiexec exits. A service restart
// leaves the in-use package for bounded, age-checked cleanup on a later start.
class UpdateStaging
{
public:
    ~UpdateStaging()
    {
        package_.reset();
        if (!keep_for_installer_ && owned_file_)
            removeFile(path_);
        pins_.clear();
        if (!keep_for_installer_ && created_root_)
            RemoveDirectoryW(root_.c_str()); // Empty directory only; never recursive.
    }

    bool prepare()
    {
        std::filesystem::path program_data;
        if (!base::BasePaths::commonAppData(&program_data) || !program_data.is_absolute() ||
            program_data.native().size() > 512 || program_data != program_data.lexically_normal() ||
            program_data.root_name().native().size() != 2 ||
            GetDriveTypeW(program_data.root_path().c_str()) != DRIVE_FIXED)
            return false;
        auto ancestor = program_data.root_path();
        if (!pinDirectory(ancestor, false)) return false;
        unsigned depth = 0;
        for (const auto& component : program_data.lexically_relative(ancestor))
        {
            if (++depth > 16 || component == L"..") return false;
            ancestor /= component;
            if (!pinDirectory(ancestor, false)) return false;
        }
        root_ = program_data / L"AspiaHostUpdates";
        PSECURITY_DESCRIPTOR descriptor = nullptr;
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"O:BAG:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)", SDDL_REVISION_1, &descriptor, nullptr))
            return false;
        SECURITY_ATTRIBUTES attributes{sizeof(attributes), descriptor, FALSE};
        created_root_ = CreateDirectoryW(root_.c_str(), &attributes) != FALSE;
        const DWORD error = GetLastError();
        LocalFree(descriptor);
        if (!created_root_ && error != ERROR_ALREADY_EXISTS) return false;
        return pinDirectory(root_, true);
    }

    void prune()
    {
        // Only exact owned basenames, private ACLs, regular single-link files and
        // a 24-hour age threshold qualify. Active installers retain a file handle.
        WIN32_FIND_DATAW data{};
        HANDLE search = FindFirstFileW((root_ / L"aspia-host-*.msi").c_str(), &data);
        if (search == INVALID_HANDLE_VALUE) return;
        FILETIME now_file{}; GetSystemTimeAsFileTime(&now_file);
        const uint64_t now = (static_cast<uint64_t>(now_file.dwHighDateTime) << 32) | now_file.dwLowDateTime;
        constexpr uint64_t day = 24ULL * 60 * 60 * 10000000;
        unsigned count = 0;
        do
        {
            if (++count > 64) break;
            const uint64_t modified = (static_cast<uint64_t>(data.ftLastWriteTime.dwHighDateTime) << 32) |
                data.ftLastWriteTime.dwLowDateTime;
            if (common::isOwnedUpdateStagingName(data.cFileName) &&
                !(data.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) &&
                now > modified && now - modified > day)
                removeFile(root_ / data.cFileName);
        } while (FindNextFileW(search, &data));
        FindClose(search);
    }

    bool save(const base::ByteArray& data)
    {
        if (data.empty() || data.size() > 512ULL * 1024 * 1024) return false;
        path_ = root_ / (L"aspia-host-" + base::wideFromUtf8(
            base::toHex(base::Random::byteArray(16))) + L".msi");
        PSECURITY_DESCRIPTOR descriptor = nullptr;
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"O:BAG:BAD:P(A;;FA;;;SY)(A;;FA;;;BA)", SDDL_REVISION_1, &descriptor, nullptr)) return false;
        SECURITY_ATTRIBUTES attributes{sizeof(attributes), descriptor, FALSE};
        base::win::ScopedHandle writer(CreateFileW(path_.c_str(), GENERIC_WRITE | FILE_READ_ATTRIBUTES,
            0, &attributes, CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY, nullptr));
        LocalFree(descriptor);
        if (!writer.isValid()) return false;
        owned_file_ = true;
        BY_HANDLE_FILE_INFORMATION original{};
        DWORD written = 0;
        if (!GetFileInformationByHandle(writer.get(), &original) ||
            !WriteFile(writer.get(), data.data(), static_cast<DWORD>(data.size()), &written, nullptr) ||
            written != data.size() || !FlushFileBuffers(writer.get())) return false;
        writer.reset();
        // The pinned, protected parent closes the namespace gap when reopening.
        package_.reset(CreateFileW(path_.c_str(), GENERIC_READ | READ_CONTROL,
            FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        BY_HANDLE_FILE_INFORMATION actual{};
        return package_.isValid() && regularOwnedFile(package_.get(), &actual) &&
            actual.dwVolumeSerialNumber == original.dwVolumeSerialNumber &&
            actual.nFileIndexHigh == original.nFileIndexHigh && actual.nFileIndexLow == original.nFileIndexLow;
    }

    const std::filesystem::path& path() const { return path_; }
    void installerStarted() { keep_for_installer_ = true; }
    void installerFinished() { keep_for_installer_ = false; }

private:
    static bool trustedSid(PSID sid, bool allow_installer)
    {
        if (IsWellKnownSid(sid, WinLocalSystemSid) || IsWellKnownSid(sid, WinBuiltinAdministratorsSid)) return true;
        if (!allow_installer) return false;
        BYTE installer[SECURITY_MAX_SID_SIZE]{}; DWORD size = sizeof(installer), domain_size = 256;
        wchar_t domain[256]{}; SID_NAME_USE use{};
        return LookupAccountNameW(nullptr, L"NT SERVICE\\TrustedInstaller", installer, &size,
            domain, &domain_size, &use) && EqualSid(sid, installer);
    }

    static bool trustedAcl(HANDLE handle, bool private_object)
    {
        PSID owner = nullptr; PACL dacl = nullptr; PSECURITY_DESCRIPTOR descriptor = nullptr;
        if (GetSecurityInfo(handle, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
            &owner, nullptr, &dacl, nullptr, &descriptor) != ERROR_SUCCESS) return false;
        bool valid = owner && dacl && trustedSid(owner, !private_object);
        SECURITY_DESCRIPTOR_CONTROL control{}; DWORD revision{};
        if (valid && private_object)
            valid = GetSecurityDescriptorControl(descriptor, &control, &revision) && (control & SE_DACL_PROTECTED);
        bool system = false, administrators = false;
        for (DWORD i = 0; valid && i < dacl->AceCount; ++i)
        {
            void* raw = nullptr;
            if (!GetAce(dacl, i, &raw)) { valid = false; break; }
            const auto* header = static_cast<ACE_HEADER*>(raw);
            if (header->AceFlags & INHERIT_ONLY_ACE) continue;
            if (header->AceType != ACCESS_ALLOWED_ACE_TYPE) { valid = false; break; }
            const auto* ace = static_cast<ACCESS_ALLOWED_ACE*>(raw);
            PSID sid = const_cast<DWORD*>(&ace->SidStart);
            if (private_object)
            {
                if (!trustedSid(sid, false)) { valid = false; break; }
                if (IsWellKnownSid(sid, WinLocalSystemSid)) system = (ace->Mask & FILE_ALL_ACCESS) == FILE_ALL_ACCESS;
                if (IsWellKnownSid(sid, WinBuiltinAdministratorsSid)) administrators = (ace->Mask & FILE_ALL_ACCESS) == FILE_ALL_ACCESS;
            }
            else if (!trustedSid(sid, true) &&
                (ace->Mask & (GENERIC_ALL | DELETE | WRITE_DAC | WRITE_OWNER | FILE_DELETE_CHILD)))
                valid = false;
        }
        LocalFree(descriptor);
        return valid && (!private_object || (system && administrators));
    }

    bool pinDirectory(const std::filesystem::path& path, bool private_directory)
    {
        base::win::ScopedHandle handle(CreateFileW(path.c_str(), FILE_LIST_DIRECTORY | READ_CONTROL | FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
            FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        BY_HANDLE_FILE_INFORMATION info{}; wchar_t actual[32768]{};
        if (!handle.isValid() || !GetFileInformationByHandle(handle.get(), &info) ||
            !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
            (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) || !trustedAcl(handle.get(), private_directory)) return false;
        const DWORD length = GetFinalPathNameByHandleW(handle.get(), actual, 32768, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
        const std::wstring expected = L"\\\\?\\" + path.native();
        if (!length || length >= 32768 || CompareStringOrdinal(actual, static_cast<int>(length),
            expected.c_str(), static_cast<int>(expected.size()), TRUE) != CSTR_EQUAL) return false;
        pins_.push_back(std::move(handle));
        return true;
    }

    static bool regularOwnedFile(HANDLE handle, BY_HANDLE_FILE_INFORMATION* info)
    {
        return GetFileInformationByHandle(handle, info) && info->nNumberOfLinks == 1 &&
            !(info->dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) && trustedAcl(handle, true);
    }

    static void removeFile(const std::filesystem::path& path)
    {
        if (!common::isOwnedUpdateStagingName(path.filename().native())) return;
        base::win::ScopedHandle file(CreateFileW(path.c_str(), DELETE | READ_CONTROL | FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
            FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        BY_HANDLE_FILE_INFORMATION info{};
        if (!file.isValid() || !regularOwnedFile(file.get(), &info)) return;
        FILE_DISPOSITION_INFO disposition{TRUE};
        SetFileInformationByHandle(file.get(), FileDispositionInfo, &disposition, sizeof(disposition));
    }

    std::filesystem::path root_, path_;
    std::vector<base::win::ScopedHandle> pins_;
    base::win::ScopedHandle package_;
    bool created_root_ = false, owned_file_ = false, keep_for_installer_ = false;
};

// Keep synchronous filesystem and process creation calls off the router loop.
// The worker owns its input, never calls Server and never waits for msiexec.
class UpdateLaunch
{
public:
    explicit UpdateLaunch(base::ByteArray data)
        : worker_([this, data = std::move(data)]() mutable
          {
              try
              {
                  error_ = launch(std::move(data));
              }
              catch (const std::exception&)
              {
                  error_ = ERROR_GEN_FAILURE;
              }
              if (!process_.isValid())
                  staging_.reset();
              ready_.store(true);
          })
    {
    }

    ~UpdateLaunch()
    {
        cancel();
        worker_.join();
    }

    // Cancellation and the final handoff to Windows compete for one permit.
    // Once handed off, the installer must be allowed to stop this service.
    void cancel() { permitted_.store(false); }
    bool ready() const { return ready_.load(); }

    // Only read the worker's results after ready() has published them.
    DWORD error() const { return error_; }
    HANDLE process() const { return process_.get(); }
    void installerFinished() { staging_->installerFinished(); }

private:
    DWORD launch(base::ByteArray data)
    {
        base::win::ScopedCOMInitializer com;
        if (!com.isSucceeded()) return ERROR_DLL_INIT_FAILED;
        std::filesystem::path executable;
        const DWORD error = common::systemInstallerPath(&executable);
        if (error != ERROR_SUCCESS) return error;

        staging_ = std::make_unique<UpdateStaging>();
        if (!staging_->prepare()) return ERROR_ACCESS_DENIED;
        staging_->prune();
        if (!permitted_) return ERROR_CANCELLED;
        if (!staging_->save(data))
        {
            const DWORD reason = GetLastError();
            return reason ? reason : ERROR_WRITE_FAULT;
        }

        std::wstring command = L"\"" + executable.wstring() + L"\" /i \"" +
            staging_->path().wstring() + L"\" /qn /norestart";
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION process{};
        if (!permitted_.exchange(false)) return ERROR_CANCELLED;
        if (std::chrono::steady_clock::now() >= deadline_) return ERROR_TIMEOUT;
        if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr,
                            FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process))
            return GetLastError();

        CloseHandle(process.hThread);
        process_.reset(process.hProcess);
        staging_->installerStarted();
        return ERROR_SUCCESS;
    }

    const std::chrono::steady_clock::time_point deadline_ =
        std::chrono::steady_clock::now() + std::chrono::minutes(2);
    std::atomic<bool> permitted_{true};
    std::atomic<bool> ready_{false};
    DWORD error_ = ERROR_GEN_FAILURE;
    std::unique_ptr<UpdateStaging> staging_;
    base::win::ScopedHandle process_;
    std::thread worker_;
};
#endif

//--------------------------------------------------------------------------------------------------
Server::Server(std::shared_ptr<base::TaskRunner> task_runner)
    : task_runner_(std::move(task_runner))
{
    LOG(LS_INFO) << "Ctor";
    DCHECK(task_runner_);
}

//--------------------------------------------------------------------------------------------------
Server::~Server()
{
    LOG(LS_INFO) << "Dtor";
    LOG(LS_INFO) << "Stopping the server...";

#if defined(OS_WIN)
    if (update_launch_) update_launch_->cancel();
#endif
    settings_watcher_.reset();
    settings_timer_.reset();
    authenticator_manager_.reset();
    user_session_manager_.reset();
    audit_lifetime_.reset();
    UpdateControl::instance().detach();
    update_timer_.reset();
    update_checker_.reset();
    update_downloader_.reset();
    cleanup_service_.reset();
    MonitorService::instance().stop();
    server_.reset();

    deleteFirewallRules();

    LOG(LS_INFO) << "Server is stopped";
}

//--------------------------------------------------------------------------------------------------
void Server::start()
{
    if (server_)
    {
        DLOG(LS_ERROR) << "An attempt was start an already running server";
        return;
    }

    LOG(LS_INFO) << "Starting the host server";

#if defined(OS_WIN)
    { UpdateStaging stale; if (stale.prepare()) stale.prune(); }
#endif

    std::filesystem::path settings_file = settings_.filePath();
    LOG(LS_INFO) << "Configuration file path: " << settings_file;

    std::error_code ignored_code;
    if (!std::filesystem::exists(settings_file, ignored_code))
    {
        LOG(LS_ERROR) << "Configuration file does not exist";
    }

    UpdateControl::instance().attach(task_runner_, audit_lifetime_,
        [this](const proto::system_info::HostUpdateRequest& request) { return controlUpdate(request); });

    update_timer_ = std::make_unique<base::WaitableTimer>(
        base::WaitableTimer::Type::REPEATED, task_runner_);
    update_timer_->start(std::chrono::minutes(5), std::bind(&Server::checkForUpdates, this));

    settings_timer_ = std::make_unique<base::WaitableTimer>(
        base::WaitableTimer::Type::SINGLE_SHOT, task_runner_);
    settings_watcher_ = std::make_unique<base::FilePathWatcher>(task_runner_);
    if (!settings_watcher_->watch(settings_file, false,
        [this](const std::filesystem::path& path, bool error)
        {
            if (error)
            {
                updateConfiguration(path, true);
                return;
            }

            // Truncation, data and close may each signal. Read the final version
            // once; this timer never runs in the absence of a change.
            settings_timer_->stop();
            settings_timer_->start(std::chrono::milliseconds(150),
                [this, path]() { updateConfiguration(path, false); });
        }))
    {
        LOG(LS_ERROR) << "Cannot monitor Host configuration changes";
    }

    authenticator_manager_ = std::make_unique<base::ServerAuthenticatorManager>(task_runner_, this);
    authenticator_manager_->setHostVersionCompatibility(true);

    user_session_manager_ = std::make_unique<UserSessionManager>(task_runner_);
    user_session_manager_->start(this);

    reloadUserList();
    MonitorService::instance().setRemoteJournalEnabled(settings_.remoteJournalEnabled());
    MonitorService::instance().setTrafficSplit(settings_.trafficSplitEnabled(), settings_.trafficToolsEnabled(), settings_.trafficCatalogEnabled());
    MonitorService::instance().start();
    cleanup_service_ = std::make_unique<CleanupService>();
    cleanup_service_->start();
    addFirewallRules();

    server_ = std::make_unique<base::TcpServer>();
    server_->start(u"", settings_.tcpPort(), this);

    if (settings_.isRouterEnabled())
    {
        LOG(LS_INFO) << "Router enabled";
        connectToRouter();
    }

    LOG(LS_INFO) << "Host server is started successfully";
}

//--------------------------------------------------------------------------------------------------
void Server::setSessionEvent(base::win::SessionStatus status, base::SessionId session_id)
{
    LOG(LS_INFO) << "Session event (status: " << static_cast<int>(status)
                 << " session_id: " << session_id << ")";

    using Event = proto::system_info::MonitoringEvent;
    Event::Kind kind = Event::UNKNOWN;
    switch (status) {
        case base::win::SessionStatus::SESSION_LOGON: kind = Event::LOGON; break;
        case base::win::SessionStatus::SESSION_LOGOFF: kind = Event::LOGOFF; break;
        case base::win::SessionStatus::SESSION_LOCK: kind = Event::LOCK; break;
        case base::win::SessionStatus::SESSION_UNLOCK: kind = Event::UNLOCK; break;
        default: break;
    }
    if (kind == Event::LOGON || kind == Event::LOGOFF)
        NetworkResourcesCollector::invalidateSnapshots();
    if (kind != Event::UNKNOWN) MonitorService::instance().sessionEvent(kind, session_id);
    if (user_session_manager_)
    {
        user_session_manager_->onUserSessionEvent(status, session_id);
    }
    else
    {
        LOG(LS_ERROR) << "Invalid user session manager";
    }
}

//--------------------------------------------------------------------------------------------------
void Server::setPowerEvent(uint32_t power_event)
{
#if defined(OS_WIN)
    LOG(LS_INFO) << "Power event: " << power_event;

    switch (power_event)
    {
        case PBT_APMSUSPEND:
        {
            MonitorService::instance().sessionEvent(proto::system_info::MonitoringEvent::SUSPEND, 0);
            disconnectFromRouter();
        }
        break;

        case PBT_APMRESUMEAUTOMATIC:
        {
            MonitorService::instance().sessionEvent(proto::system_info::MonitoringEvent::RESUME, 0);
            if (settings_.isRouterEnabled())
            {
                LOG(LS_INFO) << "Router enabled";
                connectToRouter();
            }
        }
        break;

        default:
            // Ignore other events.
            break;
    }
#endif // defined(OS_WIN)
}

//--------------------------------------------------------------------------------------------------
void Server::onNewConnection(std::unique_ptr<base::TcpChannel> channel)
{
    LOG(LS_INFO) << "New DIRECT connection";
    startAuthentication(std::move(channel));
}

//--------------------------------------------------------------------------------------------------
void Server::onRouterStateChanged(const proto::internal::RouterState& router_state)
{
    LOG(LS_INFO) << "Router state changed";
    user_session_manager_->onRouterStateChanged(router_state);
}

//--------------------------------------------------------------------------------------------------
void Server::onHostIdAssigned(const std::string& session_name, base::HostId host_id)
{
    LOG(LS_INFO) << "New host ID assigned: " << host_id << " ('" << session_name << "')";
    user_session_manager_->onHostIdChanged(session_name, host_id);
}

//--------------------------------------------------------------------------------------------------
void Server::onClientConnected(std::unique_ptr<base::TcpChannel> channel)
{
    LOG(LS_INFO) << "New RELAY connection";
    startAuthentication(std::move(channel));
}

//--------------------------------------------------------------------------------------------------
void Server::onNewSession(base::ServerAuthenticatorManager::SessionInfo&& session_info)
{
    LOG(LS_INFO) << "New client session";

    bool channel_id_support = (session_info.version >= base::Version::kVersion_2_6_0);
    if (channel_id_support)
        session_info.channel->setChannelIdSupport(true);

    LOG(LS_INFO) << "Channel ID supported: " << (channel_id_support ? "YES" : "NO");

    const base::Version& host_version = base::Version::kCurrentFullVersion;
    if (host_version > session_info.version)
    {
        LOG(LS_INFO) << "Older client session (host: " << host_version.toString()
                      << " client: " << session_info.version.toString() << ")";
    }

    // The channel's origin was captured before authentication began. Router settings may
    // already have changed while the authenticator was waiting for the peer.
    const std::string audit_router_identity = session_info.channel->auditRouterIdentity();
    const auto administrative_token = session_info.channel->administrativeToken();
    const auto administrative_host_id = session_info.channel->hostId();
    std::unique_ptr<ClientSession> session = ClientSession::create(
        static_cast<proto::SessionType>(session_info.session_type),
        std::move(session_info.channel),
        task_runner_);

    if (session)
    {
        session->setClientVersion(session_info.version);
        session->setComputerName(session_info.computer_name);
        session->setDisplayName(session_info.display_name);
        session->setUserName(session_info.user_name);
        session->setAuthenticatedUser(std::move(session_info.authenticated_user));
        session->setAllowedSessionTypes(session_info.allowed_session_types);
        if (!audit_router_identity.empty())
        {
            std::weak_ptr<int> lifetime = audit_lifetime_;
            session->setAdministrativeAuthorizer([this, lifetime, audit_router_identity,
                administrative_token, administrative_host_id](ClientSession::AuthorizationCallback callback)
            {
                if (!lifetime.lock() || !router_controller_ ||
                    router_controller_->auditIdentity() != audit_router_identity)
                { callback(false); return; }
                router_controller_->authorizeAdministrativeAccess(
                    administrative_host_id, administrative_token, std::move(callback));
            });
            session->setAuditCallback([this, lifetime, audit_router_identity](proto::SessionAuditRecord record)
            {
                if (!lifetime.lock() || !router_controller_)
                    return;
                // Reconnect/resume may replace a controller for the same identity. A different
                // Router must never receive this session's old Host ID or correlation grant.
                if (router_controller_->auditIdentity() != audit_router_identity)
                {
                    LOG(LS_INFO) << "Skipping session audit after Router identity change";
                    return;
                }
                router_controller_->recordAudit(std::move(record));
            });
        }
    }
    else
    {
        LOG(LS_ERROR) << "Invalid client session";
        return;
    }

    if (user_session_manager_)
    {
        user_session_manager_->onClientSession(std::move(session));
    }
    else
    {
        LOG(LS_ERROR) << "Invalid user session manager";
    }
}

//--------------------------------------------------------------------------------------------------
void Server::onHostIdRequest(const std::string& session_name)
{
    if (!router_controller_)
    {
        LOG(LS_ERROR) << "No router controller";
        return;
    }

    LOG(LS_INFO) << "New host ID request for session name: '" << session_name << "'";
    router_controller_->hostIdRequest(session_name);
}

//--------------------------------------------------------------------------------------------------
void Server::onResetHostId(base::HostId host_id)
{
    if (!router_controller_)
    {
        LOG(LS_ERROR) << "No router controller";
        return;
    }

    LOG(LS_INFO) << "Reset host ID for: " << host_id;
    router_controller_->resetHostId(host_id);
}

//--------------------------------------------------------------------------------------------------
void Server::onUserListChanged()
{
    LOG(LS_INFO) << "User list changed";
    reloadUserList();
}

//--------------------------------------------------------------------------------------------------
void Server::setUpdateStatus(proto::system_info::HostUpdateReport::Status status,
    const char* error, uint32_t native_error)
{
    update_status_.set_status(status);
    update_status_.set_error_code(error);
    update_status_.set_native_error(native_error);
    update_status_.set_changed_at(std::time(nullptr));
}

void Server::refreshUpdateProcess()
{
#if defined(OS_WIN)
    using Report = proto::system_info::HostUpdateReport;
    if (!update_launch_ || !update_launch_->ready()) return;

    if (!update_launch_->process())
    {
        const DWORD error = update_launch_->error();
        LOG(LS_ERROR) << "Update preparation or launch failed: " << error;
        setUpdateStatus(Report::FAILED, error == ERROR_CANCELLED ? "disabled" :
            "installer_start_failed", error);
        update_launch_.reset();
        return;
    }

    DWORD exit_code = STILL_ACTIVE;
    if (GetExitCodeProcess(update_launch_->process(), &exit_code) && exit_code != STILL_ACTIVE)
    {
        update_launch_->installerFinished();
        update_launch_.reset();
        // Confirm the version only after reconnecting, not just on successful launch.
        setUpdateStatus(exit_code == ERROR_SUCCESS || exit_code == ERROR_SUCCESS_REBOOT_REQUIRED ?
            Report::INSTALLER_FINISHED : Report::FAILED, "installer_exit", exit_code);
    }
    else if (update_status_.status() != Report::INSTALLING)
        setUpdateStatus(Report::INSTALLING);
#endif
}

proto::system_info::HostUpdateReport Server::controlUpdate(const proto::system_info::HostUpdateRequest& request)
{
    update_status_.set_current_version(base::utf8FromUtf16(base::Version::kCurrentFullVersion.toString(4)));
    refreshUpdateProcess();
#if defined(OS_WIN)
    using Report = proto::system_info::HostUpdateReport;
    if (request.action() == proto::system_info::HostUpdateRequest::UPDATE &&
        !update_checker_ && !update_downloader_ && !update_launch_)
    {
        // RouterController records the authorized Router's UTC before dispatch
        // and invalidates it on disconnect. The request itself contains no time.
        const auto sample = MonitorService::instance().routerClock();
        const int64_t before = std::time(nullptr);
        const auto clock = manual_update_clock::synchronize(sample, GetTickCount64(), before, setUpdateUtc);
        if (clock.adjusted)
            LOG(LS_INFO) << "Manual Host update corrected UTC: " << before << " -> " << clock.reference_utc;
        else if (!clock.reference_utc || clock.error)
            LOG(LS_ERROR) << "Manual Host update could not sync UTC: reference="
                          << clock.reference_utc << ", error=" << clock.error;

        // Even a legacy Router without UTC can still update a correctly timed PC.
        // Preserve normal HTTPS validation and keep the two results independent.
        beginUpdate(true);
        auto report = update_status_;
        report.set_clock_status(!clock.reference_utc ? Report::CLOCK_NO_REFERENCE :
            clock.error ? Report::CLOCK_FAILED : clock.adjusted ? Report::CLOCK_ADJUSTED : Report::CLOCK_IN_SYNC);
        report.set_clock_error(clock.error);
        return report;
    }
    // A poll or competing UPDATE must never claim another operator's correction.
    auto report = update_status_;
    report.set_clock_status(Report::CLOCK_READY);
    return report;
#else
    setUpdateStatus(proto::system_info::HostUpdateReport::UNAVAILABLE);
    return update_status_;
#endif
}

void Server::onUpdateCheckedFinished(const base::ByteArray& result)
{
    using Report = proto::system_info::HostUpdateReport;
    if (!manual_update_ && !settings_.isAutoUpdateEnabled()) setUpdateStatus(Report::FAILED, "disabled");
    else if (result.empty()) setUpdateStatus(Report::FAILED, "check_failed");
    else
    {
        const auto info = common::UpdateInfo::fromXml(result);
        if (!info.isValid()) setUpdateStatus(Report::FAILED, "invalid_manifest");
        else if (!info.version().isValid() && info.url().empty())
            setUpdateStatus(Report::UP_TO_DATE); // Legacy server's valid <update/> response.
        else if (!info.version().isValid()) setUpdateStatus(Report::FAILED, "invalid_manifest");
        else if (info.version() > base::Version::kCurrentFullVersion)
        {
            if (info.url().empty()) setUpdateStatus(Report::FAILED, "invalid_manifest");
            else
            {
                update_status_.set_available_version(base::utf8FromUtf16(info.version().toString(4)));
                setUpdateStatus(Report::DOWNLOADING);
                update_downloader_ = std::make_unique<common::HttpFileDownloader>();
                update_downloader_->setSecureTransportRequired(manual_update_);
                update_downloader_->start(info.url(), task_runner_, this);
            }
        }
        else setUpdateStatus(Report::UP_TO_DATE);
    }
    task_runner_->deleteSoon(std::move(update_checker_));
}

void Server::onFileDownloaderError(int error_code)
{
    LOG(LS_ERROR) << "Unable to download update: " << error_code;
    setUpdateStatus(proto::system_info::HostUpdateReport::FAILED, "download_failed", error_code);
    task_runner_->deleteSoon(std::move(update_downloader_));
}

void Server::onFileDownloaderCompleted()
{
    using Report = proto::system_info::HostUpdateReport;
    if (!manual_update_ && !settings_.isAutoUpdateEnabled())
    {
        setUpdateStatus(Report::FAILED, "disabled");
        task_runner_->deleteSoon(std::move(update_downloader_)); return;
    }
#if defined(OS_WIN)
    update_status_.set_progress(100);
    try
    {
        update_launch_ = std::make_unique<UpdateLaunch>(update_downloader_->takeData());
    }
    catch (const std::system_error& error)
    {
        LOG(LS_ERROR) << "Cannot start update worker: " << error.what();
        setUpdateStatus(Report::FAILED, "installer_start_failed",
            error.code().category() == std::system_category() ?
                static_cast<DWORD>(error.code().value()) : ERROR_NO_SYSTEM_RESOURCES);
    }
#endif
    task_runner_->deleteSoon(std::move(update_downloader_));
}

void Server::onFileDownloaderProgress(int percentage)
{
    update_status_.set_progress(static_cast<uint32_t>(std::clamp(percentage, 0, 100)));
}

//--------------------------------------------------------------------------------------------------
void Server::startAuthentication(std::unique_ptr<base::TcpChannel> channel)
{
    LOG(LS_INFO) << "Start authentication";

    // Set this local-only scope before ownership passes to the authenticator. An empty
    // scope stays unaudited if a Router is enabled while authentication is in progress.
    channel->setAuditRouterIdentity(router_controller_ ?
        router_controller_->auditIdentity() : std::string());

    static const size_t kReadBufferSize = 1 * 1024 * 1024; // 1 Mb.

    channel->setReadBufferSize(kReadBufferSize);
    channel->setNoDelay(true);

    if (authenticator_manager_)
    {
        authenticator_manager_->addNewChannel(std::move(channel));
    }
    else
    {
        LOG(LS_ERROR) << "Invalid authenticator manager";
    }
}

//--------------------------------------------------------------------------------------------------
void Server::addFirewallRules()
{
#if defined(OS_WIN)
    std::filesystem::path file_path;
    if (!base::BasePaths::currentExecFile(&file_path))
    {
        LOG(LS_ERROR) << "currentExecFile failed";
        return;
    }

    base::FirewallManager firewall(file_path);
    if (!firewall.isValid())
    {
        LOG(LS_ERROR) << "Invalid firewall manager";
        return;
    }

    uint16_t tcp_port = settings_.tcpPort();

    if (!firewall.addTcpRule(kFirewallRuleName, kFirewallRuleDecription, tcp_port))
    {
        LOG(LS_ERROR) << "Unable to add firewall rule";
        return;
    }

    LOG(LS_INFO) << "Rule is added to the firewall (TCP " << tcp_port << ")";
#endif // defined(OS_WIN)
}

//--------------------------------------------------------------------------------------------------
void Server::deleteFirewallRules()
{
#if defined(OS_WIN)
    std::filesystem::path file_path;
    if (!base::BasePaths::currentExecFile(&file_path))
    {
        LOG(LS_ERROR) << "currentExecFile failed";
        return;
    }

    base::FirewallManager firewall(file_path);
    if (!firewall.isValid())
    {
        LOG(LS_ERROR) << "Invalid firewall manager";
        return;
    }

    LOG(LS_INFO) << "Delete firewall rule";
    firewall.deleteRuleByName(kFirewallRuleName);
#endif // defined(OS_WIN)
}

//--------------------------------------------------------------------------------------------------
void Server::updateConfiguration(const std::filesystem::path& path, bool error)
{
    if (!error)
    {
        DCHECK_EQ(path, settings_.filePath());
        if (!settings_.reloadIfChanged())
            return;

        LOG(LS_INFO) << "Host configuration changed";
#if defined(OS_WIN)
        if (!manual_update_ && update_launch_ && !settings_.isAutoUpdateEnabled())
            update_launch_->cancel();
#endif
        MonitorService::instance().setRemoteJournalEnabled(settings_.remoteJournalEnabled());
        MonitorService::instance().setTrafficSplit(settings_.trafficSplitEnabled(), settings_.trafficToolsEnabled(), settings_.trafficCatalogEnabled());

        // Apply settings for user sessions BEFORE reloading the user list.
        user_session_manager_->onSettingsChanged();

        // Reload user lists.
        reloadUserList();

        // If a controller instance already exists.
        if (router_controller_)
        {
            LOG(LS_INFO) << "Has router controller";

            if (settings_.isRouterEnabled())
            {
                LOG(LS_INFO) << "Router enabled";

                // Check if the connection parameters have changed.
                if (router_controller_->address() != settings_.routerAddress() ||
                    router_controller_->port() != settings_.routerPort() ||
                    router_controller_->publicKey() != settings_.routerPublicKey())
                {
                    // Reconnect to the router with new parameters.
                    LOG(LS_INFO) << "Router parameters have changed";
                    connectToRouter();
                }
                else
                {
                    LOG(LS_INFO) << "Router parameters without changes";
                }
            }
            else
            {
                // Destroy the controller.
                LOG(LS_INFO) << "The router is now disabled";
                router_controller_.reset();

                proto::internal::RouterState router_state;
                router_state.set_state(proto::internal::RouterState::DISABLED);
                user_session_manager_->onRouterStateChanged(router_state);
            }
        }
        else
        {
            LOG(LS_INFO) << "No router controller";

            if (settings_.isRouterEnabled())
            {
                LOG(LS_INFO) << "Router enabled";
                connectToRouter();
            }
        }
    }
    else
    {
        LOG(LS_ERROR) << "Host configuration watcher failed";
    }
}

//--------------------------------------------------------------------------------------------------
void Server::reloadUserList()
{
    LOG(LS_INFO) << "Reloading user list";

    // Read the list of regular users.
    std::unique_ptr<base::UserList> user_list = settings_.userList();

    // Add a list of one-time users to the list of regular users.
    user_list->merge(*user_session_manager_->userList());

    if (user_list->seedKey().empty())
    {
        LOG(LS_ERROR) << "Empty seed key for user list";
    }

    // Updating the list of users.
    authenticator_manager_->setUserList(std::move(user_list));
}

//--------------------------------------------------------------------------------------------------
void Server::connectToRouter()
{
    LOG(LS_INFO) << "Connecting to router...";

    // Destroy the previous instance.
    router_controller_.reset();

    // Fill the connection parameters.
    RouterController::RouterInfo router_info;
    router_info.address = settings_.routerAddress();
    router_info.port = settings_.routerPort();
    router_info.public_key = settings_.routerPublicKey();

    // Connect to the router.
    router_controller_ = std::make_unique<RouterController>(task_runner_);
    router_controller_->start(router_info, this);
}

//--------------------------------------------------------------------------------------------------
void Server::disconnectFromRouter()
{
    LOG(LS_INFO) << "Disconnect from router";
    NetworkResourcesCollector::invalidateSnapshots();

    if (router_controller_)
    {
        router_controller_.reset();
        LOG(LS_INFO) << "Disconnected from router";
    }
    else
    {
        LOG(LS_INFO) << "No router controller";
    }
}

//--------------------------------------------------------------------------------------------------
void Server::checkForUpdates()
{
#if defined(OS_WIN)
    refreshUpdateProcess();
    if (!settings_.isAutoUpdateEnabled() || update_checker_ || update_downloader_ || update_launch_) return;
    int64_t last_timepoint = settings_.lastUpdateCheck();
    int64_t current_timepoint = std::time(nullptr);

    LOG(LS_INFO) << "Last timepoint: " << last_timepoint << ", current: " << current_timepoint;

    int64_t time_diff = current_timepoint - last_timepoint;
    if (time_diff <= 0)
    {
        settings_.setLastUpdateCheck(current_timepoint);
        return;
    }

    static const int64_t kSecondsPerMinute = 60;
    static const int64_t kMinutesPerHour = 60;
    static const int64_t kHoursPerDay = 24;

    int64_t days = time_diff / kSecondsPerMinute / kMinutesPerHour / kHoursPerDay;
    if (days < 1)
        return;

    if (days < settings_.updateCheckFrequency())
    {
        LOG(LS_INFO) << "Not enough time has elapsed since the previous check for updates";
        return;
    }

    settings_.setLastUpdateCheck(current_timepoint);

    beginUpdate(false);
#endif // defined(OS_WIN)
}

void Server::beginUpdate(bool manual)
{
    manual_update_ = manual;
    update_status_.Clear();
    update_status_.set_current_version(base::utf8FromUtf16(base::Version::kCurrentFullVersion.toString(4)));
    setUpdateStatus(proto::system_info::HostUpdateReport::CHECKING);
    update_checker_ = std::make_unique<common::UpdateChecker>();
    update_checker_->setSecureTransportRequired(manual);
    update_checker_->setUpdateServer(settings_.updateServer());
    update_checker_->setPackageName(u"host");
    update_checker_->start(task_runner_, this);
}

proto::HostStatus Server::hostStatus(base::HostId host_id) const
{
    return user_session_manager_ ? user_session_manager_->hostStatus(host_id) : proto::HostStatus();
}

} // namespace host
