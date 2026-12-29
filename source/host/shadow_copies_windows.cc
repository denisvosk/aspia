// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#include "host/shadow_copies_windows.h"
#include "common/shadow_task_identity.h"
#include "build/build_config.h"
#if defined(OS_WIN)
#include "host/shadow_copies_acl.h"
#include "common/shadow_copies_policy.h"
#include "base/files/base_paths.h"
#include "base/strings/unicode.h"
#include "base/win/process_util.h"
#include "base/win/scoped_com_initializer.h"
#include "base/win/scoped_object.h"
#include <Windows.h>
#include <aclapi.h>
#include <winioctl.h>
#include <sddl.h>
#include <vss.h>
#include <vswriter.h>
#include <vsbackup.h>
#include <vsmgmt.h>
#include <taskschd.h>
#include <wrl/client.h>
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <vector>
namespace host {
namespace {
using namespace proto::system_info;
using Microsoft::WRL::ComPtr;
namespace policy = common::shadow_copies;
constexpr GUID kSystemProvider = {0xb5946137, 0x7b9f, 0x4925, {0xaf,0x80,0x51,0xab,0xd6,0x0b,0x20,0xd5}};
struct Bstr {
    BSTR value = nullptr;
    Bstr() = default;
    explicit Bstr(const wchar_t* text) : value(SysAllocString(text)) {}
    explicit Bstr(const std::wstring& text) : value(SysAllocStringLen(text.data(), static_cast<UINT>(text.size()))) {}
    ~Bstr() { SysFreeString(value); }
    operator BSTR() const { return value; }
    BSTR* out() { return &value; }
    std::wstring str() const { return value ? std::wstring(value, SysStringLen(value)) : std::wstring(); }
};
struct Variant {
    VARIANT value;
    Variant() { VariantInit(&value); }
    explicit Variant(const wchar_t* text) : Variant() { value.vt = VT_BSTR; value.bstrVal = SysAllocString(text); }
    ~Variant() { VariantClear(&value); }
    operator VARIANT() const { return value; }
};
struct Security {
    PSECURITY_DESCRIPTOR value = nullptr;
    ~Security() { if (value) LocalFree(value); }
};
struct Handles {
    std::vector<HANDLE> values;
    ~Handles() { for (HANDLE handle : values) if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle); }
};
std::string utf8(const wchar_t* text) { return text ? base::utf8FromWide(text) : std::string(); }
std::wstring wide(const std::string& text) { return base::wideFromUtf8(text); }
int64_t now() { return std::chrono::system_clock::to_time_t(std::chrono::system_clock::now()); }
std::string guidText(const GUID& guid) {
    wchar_t text[40]{};
    if (!StringFromGUID2(guid, text, 40)) return {};
    return policy::canonicalGuid(utf8(text));
}
std::string volumeId(const wchar_t* text) {
    const auto value = utf8(text);
    if (value.size() != 49 || value.substr(0, 10) != "\\\\?\\Volume" || value.back() != '\\') return {};
    return policy::canonicalGuid(value.substr(10, 38));
}
HRESULT failure(ShadowCopiesReport* report, const char* code, HRESULT error) {
    report->set_status(error == E_ACCESSDENIED || error == HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED) ?
        ShadowCopiesReport::ACCESS_DENIED : ShadowCopiesReport::FAILED);
    report->set_error_code(code); report->set_native_error(static_cast<uint32_t>(error));
    return error;
}
HRESULT initializeVss(ComPtr<IVssBackupComponents>* backup, LONG context) {
    HRESULT hr = CreateVssBackupComponents(backup->GetAddressOf());
    if (SUCCEEDED(hr)) hr = (*backup)->InitializeForBackup();
    if (SUCCEEDED(hr)) hr = (*backup)->SetContext(context);
    return hr;
}
bool equal(const std::wstring& a, const std::wstring& b) {
    return CompareStringOrdinal(a.c_str(), static_cast<int>(a.size()), b.c_str(), static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}
// VSS has no reliable creator-application field. Record only our successful CREATE
// results. Shared 64-bit registry view survives Host upgrades and x86/x64 switches.
constexpr wchar_t kOriginsKey[] = L"SOFTWARE\\Aspia\\ShadowCopyOrigins";
struct OriginKey {
    HKEY value = nullptr;
    ~OriginKey() { if (value) RegCloseKey(value); }
};
LSTATUS recordOrigin(const std::string& snapshot, const std::string& volume) {
    if (!policy::guid(snapshot) || !policy::guid(volume)) return ERROR_INVALID_DATA;
    Security security;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
        L"O:BAG:BAD:P(A;;KA;;;SY)(A;;KA;;;BA)", SDDL_REVISION_1, &security.value, nullptr)) return GetLastError();
    SECURITY_ATTRIBUTES attributes{sizeof(attributes), security.value, FALSE};
    OriginKey key;
    LSTATUS result = RegCreateKeyExW(HKEY_LOCAL_MACHINE, kOriginsKey, 0, nullptr, 0,
        KEY_SET_VALUE | KEY_WOW64_64KEY, &attributes, &key.value, nullptr);
    if (result != ERROR_SUCCESS) return result;
    const auto data = wide(policy::canonicalGuid(volume));
    return RegSetValueExW(key.value, wide(snapshot).c_str(), 0, REG_SZ,
        reinterpret_cast<const BYTE*>(data.c_str()), static_cast<DWORD>((data.size() + 1) * sizeof(wchar_t)));
}
void applyOrigins(ShadowCopiesReport* report, bool complete) {
    OriginKey key;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kOriginsKey, 0,
        KEY_QUERY_VALUE | KEY_WOW64_64KEY, &key.value) != ERROR_SUCCESS) return;
    std::set<std::string> present;
    for (auto& snapshot : *report->mutable_snapshots()) {
        present.insert(snapshot.id());
        wchar_t data[39]{}; DWORD type = 0, size = sizeof(data);
        if (RegQueryValueExW(key.value, wide(snapshot.id()).c_str(), nullptr, &type,
            reinterpret_cast<BYTE*>(data), &size) == ERROR_SUCCESS &&
            type == REG_SZ && size == sizeof(data) && data[38] == 0 &&
            policy::canonicalGuid(utf8(data)) == snapshot.volume_id())
            snapshot.set_origin(ShadowCopyEntry::ASPIA);
    }
    if (!complete) return; // A partial VSS list must never discard provenance.
    // Prune only our GUID metadata for copies VSS no longer lists, never snapshots.
    OriginKey writable;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kOriginsKey, 0,
        KEY_QUERY_VALUE | KEY_SET_VALUE | KEY_WOW64_64KEY, &writable.value) != ERROR_SUCCESS) return;
    DWORD index = 0;
    for (int attempt = 0; attempt < 65536; ++attempt) {
        wchar_t name[40]{}; DWORD size = 40;
        const auto result = RegEnumValueW(writable.value, index, name, &size, nullptr, nullptr, nullptr, nullptr);
        if (result == ERROR_NO_MORE_ITEMS) break;
        if (result != ERROR_SUCCESS) { if (result == ERROR_MORE_DATA) { ++index; continue; } break; }
        const auto id = policy::canonicalGuid(utf8(name));
        if (!id.empty() && !present.count(id) && RegDeleteValueW(writable.value, name) == ERROR_SUCCESS) continue;
        ++index;
    }
}
// Scheduler runs only the installed Host service; neither peer nor UI supplies a command/path.
std::wstring installedServicePath() {
    std::filesystem::path folder;
    if (!base::BasePaths::currentExecDir(&folder)) return {};
    const auto expected = (folder / L"aspia_host_service.exe").native();
    SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!manager) return {};
    SC_HANDLE service = OpenServiceW(manager, L"aspia-host-service", SERVICE_QUERY_CONFIG);
    CloseServiceHandle(manager);
    if (!service) return {};
    DWORD size = 0;
    QueryServiceConfigW(service, nullptr, 0, &size);
    if (size < sizeof(QUERY_SERVICE_CONFIGW) || size > 65536) { CloseServiceHandle(service); return {}; }
    std::vector<BYTE> bytes(size);
    auto* config = reinterpret_cast<QUERY_SERVICE_CONFIGW*>(bytes.data());
    const bool success = QueryServiceConfigW(service, config, size, &size) != FALSE;
    std::wstring path = success && config->lpBinaryPathName ? config->lpBinaryPathName : L"";
    CloseServiceHandle(service);
    if (path.size() > 2 && path.front() == L'"' && path.back() == L'"') path = path.substr(1, path.size() - 2);
    return equal(path, expected) ? expected : std::wstring();
}
#define SHADOW_TRY(expression) do { hr = (expression); if (FAILED(hr)) return hr; } while (false)
using policy::kTaskDescription;
bool isLocalSystem(const std::wstring& user) {
    if (equal(user, L"SYSTEM") || equal(user, L"S-1-5-18")) return true;
    // Compare only to the local, well-known SID's localized spelling.
    BYTE sid[SECURITY_MAX_SID_SIZE]{}; DWORD size = sizeof(sid);
    wchar_t name[256]{}, domain[256]{}; DWORD n = 256, d = 256; SID_NAME_USE use{};
    if (!CreateWellKnownSid(WinLocalSystemSid, nullptr, sid, &size) ||
        !LookupAccountSidW(nullptr, sid, name, &n, domain, &d, &use)) return false;
    return equal(user, name) || equal(user, std::wstring(domain) + L"\\" + name);
}
struct Scheduler {
    const char* stage = "schedule_unavailable";
    ComPtr<ITaskService> service;
    ComPtr<ITaskFolder> folder;
    std::wstring executable;
    HRESULT initialization = E_FAIL;
    HRESULT initialize(bool create) {
        executable = installedServicePath();
        if (executable.empty()) return initialization = HRESULT_FROM_WIN32(ERROR_BAD_PATHNAME);
        HRESULT hr;
        SHADOW_TRY(CoCreateInstance(CLSID_TaskScheduler, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(service.GetAddressOf())));
        SHADOW_TRY(service->Connect(Variant(), Variant(), Variant(), Variant()));
        hr = service->GetFolder(Bstr(L"\\Aspia\\ShadowCopies"), folder.GetAddressOf());
        if ((hr == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) || hr == HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND)) && create) {
            ComPtr<ITaskFolder> root, parent;
            SHADOW_TRY(service->GetFolder(Bstr(L"\\"), root.GetAddressOf()));
            hr = service->GetFolder(Bstr(L"\\Aspia"), parent.GetAddressOf());
            if (hr == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) || hr == HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND))
                hr = root->CreateFolder(Bstr(L"Aspia"), Variant(L"O:BAG:BAD:P(A;;FA;;;SY)(A;;FA;;;BA)"), parent.GetAddressOf());
            if (FAILED(hr)) return initialization = hr;
            hr = parent->CreateFolder(Bstr(L"ShadowCopies"), Variant(L"O:BAG:BAD:P(A;;FA;;;SY)(A;;FA;;;BA)"), folder.GetAddressOf());
        }
        if (!create && (hr == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) || hr == HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND))) hr = S_OK;
        return initialization = hr;
    }
    HRESULT ownTask(const std::string& id, ComPtr<IRegisteredTask>* registered, ComPtr<ITaskDefinition>* definition,
        unsigned* hour, unsigned* minute) {
        stage = "schedule_unavailable";
        if (FAILED(initialization)) return initialization;
        if (!folder) return S_FALSE;
        HRESULT hr = folder->GetTask(Bstr(wide(id)), registered->GetAddressOf());
        if (hr == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND)) return S_FALSE;
        if (FAILED(hr)) return hr;
        stage = "schedule_identity";
        SHADOW_TRY((*registered)->get_Definition(definition->GetAddressOf()));
        ComPtr<IRegistrationInfo> registration; Bstr uri;
        SHADOW_TRY((*definition)->get_RegistrationInfo(registration.GetAddressOf()));
        SHADOW_TRY(registration->get_URI(uri.out()));
        // The Scheduler may store the task's folder path in RegistrationInfo.URI.
        // Verify the full marker and action even when the legacy URI is normalized.
        Bstr author, description, actual;
        SHADOW_TRY(registration->get_Author(author.out()));
        SHADOW_TRY(registration->get_Description(description.out()));
        SHADOW_TRY((*registered)->get_Path(actual.out()));
        if (!policy::taskIdentity(wide(id), actual.str(), uri.str(), author.str(), description.str()))
            return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
        stage = "schedule_account";
        ComPtr<IPrincipal> principal; Bstr user; TASK_LOGON_TYPE logon;
        SHADOW_TRY((*definition)->get_Principal(principal.GetAddressOf()));
        SHADOW_TRY(principal->get_UserId(user.out())); SHADOW_TRY(principal->get_LogonType(&logon));
        if (!isLocalSystem(user.str()) || logon != TASK_LOGON_SERVICE_ACCOUNT)
            return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
        stage = "schedule_action";
        ComPtr<IActionCollection> actions; LONG count = 0;
        SHADOW_TRY((*definition)->get_Actions(actions.GetAddressOf())); SHADOW_TRY(actions->get_Count(&count));
        if (count != 1) return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
        ComPtr<IAction> action; ComPtr<IExecAction> exec; Bstr path, arguments;
        SHADOW_TRY(actions->get_Item(1, action.GetAddressOf())); SHADOW_TRY(action.As(&exec));
        SHADOW_TRY(exec->get_Path(path.out())); SHADOW_TRY(exec->get_Arguments(arguments.out()));
        if (!equal(path.str(), executable) || arguments.str() != L"--shadow-copy-create=" + wide(id)) return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
        stage = "schedule_trigger";
        ComPtr<ITriggerCollection> triggers; ComPtr<ITrigger> trigger; ComPtr<IDailyTrigger> daily;
        SHADOW_TRY((*definition)->get_Triggers(triggers.GetAddressOf())); SHADOW_TRY(triggers->get_Count(&count));
        if (count != 1) return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
        SHADOW_TRY(triggers->get_Item(1, trigger.GetAddressOf())); SHADOW_TRY(trigger.As(&daily));
        short days = 0; Bstr boundary; SHADOW_TRY(daily->get_DaysInterval(&days)); SHADOW_TRY(daily->get_StartBoundary(boundary.out()));
        if (days != 1 || !policy::dailyTime(utf8(boundary.value), hour, minute)) return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
        ComPtr<IRepetitionPattern> repetition; Bstr repeat_interval, repeat_duration;
        SHADOW_TRY(daily->get_Repetition(repetition.GetAddressOf()));
        SHADOW_TRY(repetition->get_Interval(repeat_interval.out())); SHADOW_TRY(repetition->get_Duration(repeat_duration.out()));
        if (!repeat_interval.str().empty() || !repeat_duration.str().empty()) return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
        return S_OK;
    }
    static std::string taskDate(DATE value) {
        SYSTEMTIME time{}; if (value <= 0 || !VariantTimeToSystemTime(value, &time)) return {};
        wchar_t text[32]{}; swprintf_s(text, L"%04u-%02u-%02u %02u:%02u:%02u", time.wYear, time.wMonth, time.wDay, time.wHour, time.wMinute, time.wSecond);
        return utf8(text);
    }
    void read(ShadowCopyVolume* volume) {
        ComPtr<IRegisteredTask> task; ComPtr<ITaskDefinition> definition; unsigned hour = 0, minute = 0;
        const HRESULT hr = ownTask(volume->id(), &task, &definition, &hour, &minute);
        const auto fail = [&](HRESULT error) {
            volume->set_error_code(stage);
            volume->set_native_error(static_cast<uint32_t>(error));
        };
        if (FAILED(hr)) return fail(hr);
        if (hr == S_FALSE) { volume->set_schedule_known(true); return; }
        stage = "schedule_settings";
        VARIANT_BOOL enabled = VARIANT_FALSE, catch_up = VARIANT_FALSE;
        ComPtr<ITaskSettings> settings;
        HRESULT result_hr = task->get_Enabled(&enabled);
        if (SUCCEEDED(result_hr)) result_hr = definition->get_Settings(settings.GetAddressOf());
        if (SUCCEEDED(result_hr)) result_hr = settings->get_StartWhenAvailable(&catch_up);
        if (FAILED(result_hr)) return fail(result_hr);
        volume->set_schedule_known(true);
        volume->set_catch_up(catch_up != VARIANT_FALSE);
        volume->set_schedule_present(true); volume->set_schedule_enabled(enabled != VARIANT_FALSE);
        volume->set_hour(hour); volume->set_minute(minute);
        DATE date = 0;
        if (SUCCEEDED(task->get_NextRunTime(&date))) volume->set_next_run_local(taskDate(date));
        if (SUCCEEDED(task->get_LastRunTime(&date))) volume->set_last_run_local(taskDate(date));
        LONG result = 0;
        if (SUCCEEDED(task->get_LastTaskResult(&result))) { volume->set_schedule_last_result_known(true); volume->set_schedule_last_result(static_cast<uint32_t>(result)); }
    }
    HRESULT change(const ShadowCopiesRequest& request) {
        const auto id = policy::canonicalGuid(request.volume_id());
        ComPtr<IRegisteredTask> previous; ComPtr<ITaskDefinition> old_definition; unsigned hour = 0, minute = 0;
        HRESULT hr = ownTask(id, &previous, &old_definition, &hour, &minute);
        if (FAILED(hr)) return hr;
        if (request.action() == ShadowCopiesRequest::DELETE_SCHEDULE)
            return hr == S_FALSE ? S_OK : folder->DeleteTask(Bstr(wide(id)), 0);
        // Disabling touches only our verified task. It never deletes snapshots or Windows tasks.
        if (!request.enabled()) return hr == S_FALSE ? S_OK : previous->put_Enabled(VARIANT_FALSE);
        ComPtr<ITaskDefinition> task; SHADOW_TRY(service->NewTask(0, task.GetAddressOf()));
        ComPtr<IRegistrationInfo> registration; SHADOW_TRY(task->get_RegistrationInfo(registration.GetAddressOf()));
        SHADOW_TRY(registration->put_Author(Bstr(L"Aspia+")));
        SHADOW_TRY(registration->put_URI(Bstr(policy::taskPath(wide(id)))));
        SHADOW_TRY(registration->put_Description(Bstr(kTaskDescription)));
        ComPtr<IPrincipal> principal; SHADOW_TRY(task->get_Principal(principal.GetAddressOf()));
        SHADOW_TRY(principal->put_UserId(Bstr(L"SYSTEM"))); SHADOW_TRY(principal->put_LogonType(TASK_LOGON_SERVICE_ACCOUNT));
        SHADOW_TRY(principal->put_RunLevel(TASK_RUNLEVEL_HIGHEST));
        ComPtr<ITaskSettings> settings; SHADOW_TRY(task->get_Settings(settings.GetAddressOf()));
        SHADOW_TRY(settings->put_Enabled(VARIANT_TRUE)); SHADOW_TRY(settings->put_MultipleInstances(TASK_INSTANCES_IGNORE_NEW));
        SHADOW_TRY(settings->put_ExecutionTimeLimit(Bstr(L"PT3M"))); SHADOW_TRY(settings->put_StartWhenAvailable(request.catch_up() ? VARIANT_TRUE : VARIANT_FALSE));
        SHADOW_TRY(settings->put_DisallowStartIfOnBatteries(VARIANT_FALSE)); SHADOW_TRY(settings->put_StopIfGoingOnBatteries(VARIANT_FALSE));
        ComPtr<ITriggerCollection> triggers; ComPtr<ITrigger> trigger; ComPtr<IDailyTrigger> daily;
        SHADOW_TRY(task->get_Triggers(triggers.GetAddressOf())); SHADOW_TRY(triggers->Create(TASK_TRIGGER_DAILY, trigger.GetAddressOf()));
        SHADOW_TRY(trigger.As(&daily)); SHADOW_TRY(daily->put_DaysInterval(1));
        wchar_t boundary[32]{}; swprintf_s(boundary, L"2000-01-01T%02u:%02u:00", request.hour(), request.minute());
        SHADOW_TRY(daily->put_StartBoundary(Bstr(boundary))); SHADOW_TRY(daily->put_Enabled(VARIANT_TRUE));
        ComPtr<IActionCollection> actions; ComPtr<IAction> action; ComPtr<IExecAction> exec;
        SHADOW_TRY(task->get_Actions(actions.GetAddressOf())); SHADOW_TRY(actions->Create(TASK_ACTION_EXEC, action.GetAddressOf()));
        SHADOW_TRY(action.As(&exec)); SHADOW_TRY(exec->put_Path(Bstr(executable)));
        SHADOW_TRY(exec->put_Arguments(Bstr(L"--shadow-copy-create=" + wide(id))));
        SHADOW_TRY(exec->put_WorkingDirectory(Bstr(std::filesystem::path(executable).parent_path().native())));
        ComPtr<IRegisteredTask> registered;
        return folder->RegisterTaskDefinition(Bstr(wide(id)), task.Get(), previous ? TASK_UPDATE : TASK_CREATE,
            Variant(L"SYSTEM"), Variant(), TASK_LOGON_SERVICE_ACCOUNT,
            Variant(L"O:BAG:BAD:P(A;;FA;;;SY)(A;;FA;;;BA)"), registered.GetAddressOf());
    }
};
#undef SHADOW_TRY
bool trustedOwner(HANDLE handle, bool private_directory, PSID allowed_reader = nullptr) {
    PSID owner = nullptr; PACL dacl = nullptr; Security security;
    if (GetSecurityInfo(handle, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
        &owner, nullptr, &dacl, nullptr, &security.value) != ERROR_SUCCESS || !owner || !dacl) return false;
    bool trusted = IsWellKnownSid(owner, WinLocalSystemSid) || IsWellKnownSid(owner, WinBuiltinAdministratorsSid);
    if (!trusted && !private_directory) {
        BYTE sid[SECURITY_MAX_SID_SIZE]{}; DWORD size = sizeof(sid), domain_size = 256; wchar_t domain[256]{}; SID_NAME_USE use{};
        trusted = LookupAccountNameW(nullptr, L"NT SERVICE\\TrustedInstaller", sid, &size, domain, &domain_size, &use) && EqualSid(owner, sid);
    }
    if (!trusted) return false;
    if (!private_directory) return true;
    SECURITY_DESCRIPTOR_CONTROL control{}; DWORD revision{};
    if (!GetSecurityDescriptorControl(security.value, &control, &revision) || !(control & SE_DACL_PROTECTED)) return false;
    return shadow_copies::trustedPrivateDacl(dacl, allowed_reader);
}
bool pinDirectory(const std::filesystem::path& path, Handles* handles, bool private_directory, PSID allowed_reader = nullptr) {
    base::win::ScopedHandle handle(CreateFileW(path.c_str(), FILE_LIST_DIRECTORY | READ_CONTROL | FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    BY_HANDLE_FILE_INFORMATION info{}; wchar_t actual[32768]{};
    if (!handle.isValid() || !GetFileInformationByHandle(handle.get(), &info) || !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
        (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) || !trustedOwner(handle.get(), private_directory, allowed_reader)) return false;
    const DWORD length = GetFinalPathNameByHandleW(handle.get(), actual, 32768, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (!length || length >= 32768 || !equal(actual, L"\\\\?\\" + path.lexically_normal().native())) return false;
    handles->values.push_back(handle.release()); return true;
}
bool makePrivateDirectory(const std::filesystem::path& path, const std::wstring& sddl, Handles* handles, PSID reader = nullptr) {
    Security security;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &security.value, nullptr)) return false;
    SECURITY_ATTRIBUTES attributes{sizeof(attributes), security.value, FALSE};
    if (!CreateDirectoryW(path.c_str(), &attributes) && GetLastError() != ERROR_ALREADY_EXISTS) return false;
    return pinDirectory(path, handles, true, reader);
}
DWORD previousVersionStatus(wchar_t drive, const wchar_t* path, const char*& stage) {
    const auto probe = [path]() -> DWORD {
        const DWORD attributes = GetFileAttributesW(path);
        if (attributes == INVALID_FILE_ATTRIBUTES) return GetLastError();
        return (attributes & FILE_ATTRIBUTE_DIRECTORY) ? ERROR_SUCCESS : ERROR_DIRECTORY;
    };
    if (probe() == ERROR_SUCCESS) return ERROR_SUCCESS;
    stage = "SMB";

    // The local SMB server may not know about a new VSS snapshot until
    // Explorer enumerates Previous Versions. Refresh only this drive's share.
    wchar_t share[32]{};
    swprintf_s(share, L"\\\\localhost\\%c$\\", drive);
    base::win::ScopedHandle root(CreateFileW(share, GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    if (!root.isValid()) return GetLastError();
    stage = "FSCTL_SRV_ENUMERATE_SNAPSHOTS";

    // [MS-SMB2] 3.3.5.15.1: on Windows only the 16-byte size query
    // refreshes the list. VSS already supplied the exact UTC token.
    constexpr DWORD enumerateSnapshots = 0x00144064; // FSCTL_SRV_ENUMERATE_SNAPSHOTS
    DWORD header[4]{}, returned = 0;
    if (!DeviceIoControl(root.get(), enumerateSnapshots, nullptr, 0,
                         header, sizeof(header), &returned, nullptr)) {
        const auto error = GetLastError();
        if (error != ERROR_MORE_DATA) return error;
    }
    stage = "@GMT";
    return probe();
}

struct BrowseFolder {
    Handles pinned;
    std::vector<BYTE> bytes;
    PSID user = nullptr;
    std::filesystem::path folder;
    std::wstring sddl;
};
HRESULT prepareFolder(BrowseFolder& context, bool create, ShadowCopiesReport* report) {
    const auto fail = [report](const char* stage, HRESULT error = E_ACCESSDENIED) {
        if (report) report->set_error_code(stage);
        return error;
    };
    // Pin ordinary ancestors and keep every namespace handle open until link creation completes.
    std::filesystem::path program_data;
    if (!base::BasePaths::commonAppData(&program_data) || !program_data.is_absolute() ||
        program_data.root_name().native().size() != 2 || GetDriveTypeW(program_data.root_path().c_str()) != DRIVE_FIXED) return fail("browse_data_path");
    auto& pinned = context.pinned; auto ancestor = program_data.root_path();
    if (!pinDirectory(ancestor, &pinned, false)) return fail("browse_ancestor_permissions");
    for (const auto& component : program_data.lexically_relative(ancestor)) {
        ancestor /= component; if (!pinDirectory(ancestor, &pinned, false)) return fail("browse_ancestor_permissions");
    }
    const auto root = program_data / L"AspiaShadowCopies";
    if (create ? !makePrivateDirectory(root, L"O:BAG:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)", &pinned) : !pinDirectory(root, &pinned, true)) return fail("browse_root_permissions");
    base::win::ScopedHandle token; DWORD size = 0;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, token.recieve())) return HRESULT_FROM_WIN32(GetLastError());
    GetTokenInformation(token.get(), TokenUser, nullptr, 0, &size);
    if (!size || size > 65536) return fail("browse_user_token");
    auto& bytes = context.bytes; bytes.resize(size);
    if (!GetTokenInformation(token.get(), TokenUser, bytes.data(), size, &size)) return fail("browse_user_token", HRESULT_FROM_WIN32(GetLastError()));
    PSID user = context.user = reinterpret_cast<TOKEN_USER*>(bytes.data())->User.Sid;
    // OPEN_LOCAL is never useful in the service's SYSTEM session and is not accepted remotely.
    if (IsWellKnownSid(user, WinLocalSystemSid)) return fail("browse_system_session");
    LPWSTR sid_raw = nullptr;
    if (!ConvertSidToStringSidW(user, &sid_raw)) return fail("browse_user_sid", HRESULT_FROM_WIN32(GetLastError()));
    const std::wstring sid(sid_raw); LocalFree(sid_raw);
    const auto& folder = context.folder = root / sid;
    const auto& sddl = context.sddl = L"O:BAG:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;GRGX;;;" + sid + L")";
    if (create ? !makePrivateDirectory(folder, sddl, &pinned, user) : !pinDirectory(folder, &pinned, true, user)) return fail("browse_user_folder_permissions");
    return S_OK;
}
// Read the substitute name from the link itself. Never traverse the target.
std::string browseTarget(HANDLE handle, PSID user, ULONGLONG* created) {
    BY_HANDLE_FILE_INFORMATION info{};
    constexpr DWORD required = FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT;
    if (!GetFileInformationByHandle(handle, &info) || (info.dwFileAttributes & required) != required ||
        !trustedOwner(handle, true, user)) return {};
    struct SymlinkData {
        DWORD tag;
        WORD length, reserved, offset, bytes, display_offset, display_bytes;
        DWORD flags;
        wchar_t path[8192];
    } data{};
    constexpr DWORD header = offsetof(SymlinkData, path);
    static_assert(header == 20);
    DWORD size = 0;
    if (!DeviceIoControl(handle, FSCTL_GET_REPARSE_POINT, nullptr, 0, &data,
            MAXIMUM_REPARSE_DATA_BUFFER_SIZE, &size, nullptr) ||
        size < header || data.tag != IO_REPARSE_TAG_SYMLINK || data.flags ||
        data.length != size - 8 || data.offset % 2 || data.bytes % 2 ||
        data.offset + DWORD(data.bytes) > size - header) return {};
    *created = (ULONGLONG(info.ftCreationTime.dwHighDateTime) << 32) | info.ftCreationTime.dwLowDateTime;
    const std::wstring target(data.path + data.offset / 2, data.bytes / 2);
    return policy::browseLinkDevice(base::utf8FromWide(target));
}
using SnapshotTimes = std::map<std::string, ULONGLONG>;
HRESULT browseNames(const BrowseFolder& context, std::vector<std::wstring>& names) {
    WIN32_FIND_DATAW entry{};
    HANDLE search = FindFirstFileW((context.folder / L"*").c_str(), &entry);
    if (search == INVALID_HANDLE_VALUE) {
        const auto error = GetLastError();
        return error == ERROR_FILE_NOT_FOUND ? S_OK : HRESULT_FROM_WIN32(error);
    }
    struct Close { HANDLE h; ~Close() { FindClose(h); } } close{search};
    do {
        if (!wcscmp(entry.cFileName, L".") || !wcscmp(entry.cFileName, L"..")) continue;
        if (names.size() >= 1024) return HRESULT_FROM_WIN32(ERROR_TOO_MANY_NAMES);
        names.emplace_back(entry.cFileName);
    } while (FindNextFileW(search, &entry));
    const auto error = GetLastError();
    if (error != ERROR_NO_MORE_FILES) return HRESULT_FROM_WIN32(error);
    // Dated names sort before the former {GUID} format.
    std::sort(names.begin(), names.end());
    return S_OK;
}
void pruneBrowseLinks(const SnapshotTimes& live) {
    BrowseFolder context;
    if (FAILED(prepareFolder(context, false, nullptr))) return;
    std::vector<std::wstring> names;
    if (FAILED(browseNames(context, names))) return;
    std::set<std::string> kept;
    for (const auto& name : names) {
        if (!policy::browseLinkName(utf8(name.c_str()))) continue;
        base::win::ScopedHandle link(CreateFileW((context.folder / name).c_str(),
            DELETE | READ_CONTROL | FILE_READ_ATTRIBUTES, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
            FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr));
        if (!link.isValid()) continue;
        ULONGLONG created = 0;
        const auto target = browseTarget(link.get(), context.user, &created);
        if (target.empty() || !created) continue;
        const auto it = live.find(target);
        if (it != live.end() && created >= it->second && kept.insert(target).second) continue;
        // Mark only the inspected link for deletion, never its target. Busy
        // links or denied deletions can be retried on the next local refresh.
        FILE_DISPOSITION_INFO disposition{TRUE};
        SetFileInformationByHandle(link.get(), FileDispositionInfo, &disposition, sizeof(disposition));
    }
}
HRESULT browseSnapshot(IVssBackupComponents* backup, const ShadowCopiesRequest& request, ShadowCopiesReport* report) {
    const auto fail = [report](const char* stage, HRESULT error = E_ACCESSDENIED) {
        report->set_error_code(stage); return error;
    };
    GUID id{};
    if (FAILED(CLSIDFromString(wide(request.snapshot_id()).c_str(), &id))) return fail("browse_invalid_snapshot", E_INVALIDARG);
    VSS_SNAPSHOT_PROP property{};
    HRESULT hr = backup->GetSnapshotProperties(id, &property);
    if (FAILED(hr)) return fail("browse_snapshot_properties", hr);
    struct FreeSnapshot { VSS_SNAPSHOT_PROP* value; ~FreeSnapshot() { VssFreeSnapshotProperties(value); } } free{&property};
    const auto device = utf8(property.m_pwszSnapshotDeviceObject);
    if (volumeId(property.m_pwszOriginalVolumeName) != policy::canonicalGuid(request.volume_id()) ||
        !(property.m_lSnapshotAttributes & VSS_VOLSNAP_ATTR_CLIENT_ACCESSIBLE) || !policy::snapshotDevice(device)) return fail("browse_snapshot_not_accessible");
    BrowseFolder context;
    hr = prepareFolder(context, true, report);
    if (FAILED(hr)) return hr;
    const auto& folder = context.folder;
    const auto& sddl = context.sddl;
    PSID user = context.user;
    FILETIME utc_file{}, local_file{}; ULARGE_INTEGER stamp{}; stamp.QuadPart = property.m_tsCreationTimestamp;
    utc_file.dwLowDateTime = stamp.LowPart; utc_file.dwHighDateTime = stamp.HighPart;
    SYSTEMTIME utc{}, local_time{}; FileTimeToSystemTime(&utc_file, &utc);
    FileTimeToLocalFileTime(&utc_file, &local_file); FileTimeToSystemTime(&local_file, &local_time);
    wchar_t paths[32768]{}; DWORD needed = 0; wchar_t drive = L'_';
    if (GetVolumePathNamesForVolumeNameW(property.m_pwszOriginalVolumeName, paths, 32768, &needed))
        for (const wchar_t* path = paths; *path; path += wcslen(path) + 1)
            if (wcslen(path) == 3 && path[1] == L':' && path[2] == L'\\') { drive = path[0]; break; }
    if (drive != L'_') {
        wchar_t native[128]{};
        swprintf_s(native, L"\\\\localhost\\%c$\\@GMT-%04u.%02u.%02u-%02u.%02u.%02u\\", drive,
            utc.wYear, utc.wMonth, utc.wDay, utc.wHour, utc.wMinute, utc.wSecond);
        const char* stage = "@GMT";
        const DWORD error = previousVersionStatus(drive, native, stage);
        if (!error) {
            report->set_local_explorer_path(utf8(native)); return S_OK;
        }
        report->set_local_gmt_error(error);
        report->set_local_gmt_stage(stage);
    }
    std::vector<std::wstring> names;
    hr = browseNames(context, names);
    if (FAILED(hr)) return fail("browse_link_list", hr);
    for (const auto& name : names) {
        if (!policy::browseLinkName(utf8(name.c_str()))) continue;
        const auto existing = folder / name;
        base::win::ScopedHandle handle(CreateFileW(existing.c_str(), READ_CONTROL | FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr));
        ULONGLONG created = 0;
        if (handle.isValid() && browseTarget(handle.get(), user, &created) == device && created >= stamp.QuadPart) {
            report->set_local_explorer_path(base::utf8FromWide(existing.native()));
            return S_OK;
        }
    }
    if (names.size() >= 256) return fail("browse_link_limit", HRESULT_FROM_WIN32(ERROR_TOO_MANY_NAMES));
    GUID unique{}; if (FAILED(CoCreateGuid(&unique))) return fail("browse_unique_link", E_FAIL);
    wchar_t friendly[64]{};
    swprintf_s(friendly, L"%c_%04u-%02u-%02u_%02u-%02u-%02u_", drive,
        local_time.wYear, local_time.wMonth, local_time.wDay, local_time.wHour, local_time.wMinute, local_time.wSecond);
    const auto link = folder / (std::wstring(friendly) + wide(guidText(unique).substr(1, 8)));
    const auto target = wide(device) + L"\\";
    // The local user's filtered Explorer token must never own this link: owners
    // can rewrite a DACL. Set only this helper thread's default owner to Admins
    // before creation, then give that user read/execute through the protected ACL.
    if (!ImpersonateSelf(SecurityImpersonation)) return HRESULT_FROM_WIN32(GetLastError());
    struct Revert { ~Revert() { RevertToSelf(); } } revert;
    base::win::ScopedHandle thread_token;
    if (!OpenThreadToken(GetCurrentThread(), TOKEN_ADJUST_DEFAULT | TOKEN_QUERY, TRUE, thread_token.recieve()))
        return HRESULT_FROM_WIN32(GetLastError());
    BYTE administrator[SECURITY_MAX_SID_SIZE]{}; DWORD administrator_size = sizeof(administrator);
    if (!CreateWellKnownSid(WinBuiltinAdministratorsSid, nullptr, administrator, &administrator_size)) return fail("browse_owner_sid", HRESULT_FROM_WIN32(GetLastError()));
    TOKEN_OWNER owner{administrator};
    if (!SetTokenInformation(thread_token.get(), TokenOwner, &owner, sizeof(owner))) return HRESULT_FROM_WIN32(GetLastError());
    if (!CreateSymbolicLinkW(link.c_str(), target.c_str(), SYMBOLIC_LINK_FLAG_DIRECTORY)) return fail("browse_create_link", HRESULT_FROM_WIN32(GetLastError()));
    base::win::ScopedHandle link_handle(CreateFileW(link.c_str(), READ_CONTROL | WRITE_DAC | FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    Security link_security; PACL link_dacl = nullptr; BOOL present = FALSE, defaulted = FALSE;
    if (!link_handle.isValid() || !ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &link_security.value, nullptr) ||
        !GetSecurityDescriptorDacl(link_security.value, &present, &link_dacl, &defaulted) || !present || !link_dacl ||
        SetSecurityInfo(link_handle.get(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
            nullptr, nullptr, link_dacl, nullptr) != ERROR_SUCCESS || !trustedOwner(link_handle.get(), true, user)) return fail("browse_link_permissions");
    report->set_local_explorer_path(base::utf8FromWide(link.native()));
    return S_OK;
}
void storage(IVssDifferentialSoftwareSnapshotMgmt* management, ShadowCopyVolume* volume) {
    if (!management) return;
    const auto path = wide(policy::volumePath(volume->id()));
    ComPtr<IVssEnumMgmtObject> entries;
    HRESULT hr = management->QueryDiffAreasForVolume(const_cast<wchar_t*>(path.c_str()), entries.GetAddressOf());
    if (hr == VSS_E_OBJECT_NOT_FOUND) { volume->set_storage_known(true); volume->set_limit_editable(true); return; }
    if (FAILED(hr) || !entries) return;
    uint64_t used = 0, allocated = 0, maximum = 0; bool unlimited = false, complete = false; unsigned associations = 0;
    for (unsigned i = 0; i < 128; ++i) {
        VSS_MGMT_OBJECT_PROP object{}; ULONG fetched = 0;
        hr = entries->Next(1, &object, &fetched);
        if (FAILED(hr)) break;
        if (!fetched) { complete = true; break; }
        if (object.Type != VSS_MGMT_OBJECT_DIFF_AREA) break;
        const auto& area = object.Obj.DiffArea;
        bool valid = volumeId(area.m_pwszVolumeName) == volume->id() && area.m_llUsedDiffSpace >= 0 && area.m_llAllocatedDiffSpace >= 0 &&
            (area.m_llMaximumDiffSpace >= 0 || area.m_llMaximumDiffSpace == -1);
        if (valid && (static_cast<uint64_t>(area.m_llUsedDiffSpace) > std::numeric_limits<uint64_t>::max() - used ||
            static_cast<uint64_t>(area.m_llAllocatedDiffSpace) > std::numeric_limits<uint64_t>::max() - allocated ||
            (area.m_llMaximumDiffSpace >= 0 && static_cast<uint64_t>(area.m_llMaximumDiffSpace) > std::numeric_limits<uint64_t>::max() - maximum))) valid = false;
        if (valid) {
            ++associations; volume->set_storage_volume_id(volumeId(area.m_pwszDiffAreaVolumeName));
            used += static_cast<uint64_t>(area.m_llUsedDiffSpace); allocated += static_cast<uint64_t>(area.m_llAllocatedDiffSpace);
            if (area.m_llMaximumDiffSpace == -1) unlimited = true; else maximum += static_cast<uint64_t>(area.m_llMaximumDiffSpace);
        }
        CoTaskMemFree(area.m_pwszVolumeName); CoTaskMemFree(area.m_pwszDiffAreaVolumeName);
        if (!valid) break;
        if (hr == S_FALSE) { complete = true; break; }
    }
    if (complete) {
        volume->set_storage_known(true); volume->set_used_bytes(used); volume->set_allocated_bytes(allocated);
        volume->set_maximum_bytes(maximum); volume->set_unlimited(unlimited);
        volume->set_limit_editable(associations <= 1 && (associations == 0 || policy::guid(volume->storage_volume_id())));
    }
}
HRESULT changeLimit(const ShadowCopiesRequest& request) {
    ComPtr<IVssSnapshotMgmt> management; ComPtr<IVssDifferentialSoftwareSnapshotMgmt> differential;
    HRESULT hr = CoCreateInstance(CLSID_VssSnapshotMgmt, nullptr, CLSCTX_ALL, IID_PPV_ARGS(management.GetAddressOf()));
    if (FAILED(hr)) return hr;
    hr = management->GetProviderMgmtInterface(kSystemProvider, __uuidof(IVssDifferentialSoftwareSnapshotMgmt), reinterpret_cast<IUnknown**>(differential.GetAddressOf()));
    if (FAILED(hr)) return hr;
    ShadowCopyVolume volume; volume.set_id(policy::canonicalGuid(request.volume_id())); storage(differential.Get(), &volume);
    if (!volume.storage_known() || !volume.limit_editable()) return HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
    if ((volume.unlimited() || (volume.maximum_bytes() && request.maximum_bytes() < volume.maximum_bytes())) && !request.allow_shrink())
        return E_INVALIDARG;
    const auto source = wide(policy::volumePath(volume.id()));
    const auto destination = wide(policy::volumePath(volume.storage_volume_id().empty() ? volume.id() : volume.storage_volume_id()));
    ULARGE_INTEGER total{};
    if (!GetDiskFreeSpaceExW(destination.c_str(), nullptr, &total, nullptr)) return HRESULT_FROM_WIN32(GetLastError());
    if (request.maximum_bytes() > total.QuadPart) return E_INVALIDARG;
    return differential->ChangeDiffAreaMaximumSize(const_cast<wchar_t*>(source.c_str()),
        const_cast<wchar_t*>(destination.c_str()), static_cast<LONGLONG>(request.maximum_bytes()));
}
void listVolumes(Scheduler* scheduler, ShadowCopiesReport* report) {
    // Enumerate with ALL, but probe the same creation context used by Create now.
    // Providers can report different capabilities for different contexts.
    ComPtr<IVssBackupComponents> creation;
    const HRESULT creation_hr = initializeVss(&creation, VSS_CTX_CLIENT_ACCESSIBLE);
    ComPtr<IVssSnapshotMgmt> management; ComPtr<IVssDifferentialSoftwareSnapshotMgmt> differential;
    if (SUCCEEDED(CoCreateInstance(CLSID_VssSnapshotMgmt, nullptr, CLSCTX_ALL, IID_PPV_ARGS(management.GetAddressOf()))))
        management->GetProviderMgmtInterface(kSystemProvider, __uuidof(IVssDifferentialSoftwareSnapshotMgmt),
            reinterpret_cast<IUnknown**>(differential.GetAddressOf()));
    wchar_t name[1024]{}; HANDLE search = FindFirstVolumeW(name, 1024);
    if (search == INVALID_HANDLE_VALUE) { failure(report, "volumes_unavailable", HRESULT_FROM_WIN32(GetLastError())); return; }
    do {
        const auto id = volumeId(name);
        if (id.empty() || GetDriveTypeW(name) != DRIVE_FIXED) continue;
        if (report->volumes_size() >= policy::kMaxVolumes) { report->set_truncated(true); break; }
        auto* volume = report->add_volumes(); volume->set_id(id);
        wchar_t label[261]{}, file_system[64]{};
        if (GetVolumeInformationW(name, label, 261, nullptr, nullptr, nullptr, file_system, 64)) {
            volume->set_label(utf8(label)); volume->set_label_known(true); volume->set_file_system(utf8(file_system));
        }
        DWORD needed = 0; wchar_t paths[32768]{};
        if (GetVolumePathNamesForVolumeNameW(name, paths, 32768, &needed) && needed <= 32768)
            for (const auto* path = paths; *path; path += wcslen(path) + 1) volume->add_paths(utf8(path));
        ULARGE_INTEGER total{}, free{};
        if (GetDiskFreeSpaceExW(name, nullptr, &total, &free)) volume->set_capacity_bytes(total.QuadPart);
        BOOL supported = FALSE;
        HRESULT support_hr = creation_hr;
        if (SUCCEEDED(creation_hr) && volume->label_known() &&
            SUCCEEDED(support_hr = creation->IsVolumeSupported(kSystemProvider, name, &supported))) {
            volume->set_support_known(true); volume->set_supported(supported != FALSE && _wcsicmp(file_system, L"NTFS") == 0);
        }
        volume->set_support_error(FAILED(support_hr) ? static_cast<uint32_t>(support_hr) : 0);
        storage(differential.Get(), volume); scheduler->read(volume);
    } while (FindNextVolumeW(search, name, 1024));
    const DWORD last_error = GetLastError(); FindVolumeClose(search);
    if (!report->truncated() && last_error != ERROR_NO_MORE_FILES) report->set_truncated(true);
}
void listSnapshots(IVssBackupComponents* backup, ShadowCopiesReport* report, bool local_list) {
    SnapshotTimes live;
    bool can_prune = local_list && report->status() == ShadowCopiesReport::SUCCESS && !report->truncated();
    ComPtr<IVssEnumObject> entries;
    HRESULT hr = backup->Query(GUID_NULL, VSS_OBJECT_NONE, VSS_OBJECT_SNAPSHOT, entries.GetAddressOf());
    if (hr == S_FALSE) { for (auto& volume : *report->mutable_volumes()) volume.set_snapshots_known(true); applyOrigins(report, true); if (can_prune) pruneBrowseLinks(live); return; }
    if (FAILED(hr) || !entries) { report->set_status(ShadowCopiesReport::PARTIAL); report->set_error_code("snapshots_unavailable"); report->set_native_error(static_cast<uint32_t>(hr)); return; }
    bool complete = false;
    for (int i = 0; i <= policy::kMaxSnapshots; ++i) {
        VSS_OBJECT_PROP object{}; ULONG fetched = 0;
        hr = entries->Next(1, &object, &fetched);
        if (FAILED(hr)) break;
        if (!fetched) { complete = true; break; }
        if (object.Type != VSS_OBJECT_SNAPSHOT) break;
        auto& snapshot = object.Obj.Snap;
        const auto id = guidText(snapshot.m_SnapshotId), volume_id = volumeId(snapshot.m_pwszOriginalVolumeName);
        if (i == policy::kMaxSnapshots) { VssFreeSnapshotProperties(&snapshot); report->set_truncated(true); break; }
        const auto target = utf8(snapshot.m_pwszSnapshotDeviceObject);
        if (id.empty() || volume_id.empty() || !policy::snapshotDevice(target) || snapshot.m_tsCreationTimestamp <= 0 ||
            !live.emplace(target, snapshot.m_tsCreationTimestamp).second) can_prune = false;
        if (!id.empty() && !volume_id.empty()) {
            auto* entry = report->add_snapshots(); entry->set_id(id); entry->set_volume_id(volume_id);
            constexpr int64_t epoch = 116444736000000000LL;
            if (snapshot.m_tsCreationTimestamp >= epoch) entry->set_created_at((snapshot.m_tsCreationTimestamp - epoch) / 10000000);
            entry->set_client_accessible((snapshot.m_lSnapshotAttributes & VSS_VOLSNAP_ATTR_CLIENT_ACCESSIBLE) != 0);
            entry->set_writers_involved((snapshot.m_lSnapshotAttributes & VSS_VOLSNAP_ATTR_NO_WRITERS) == 0);
            entry->set_local_browse_supported(entry->client_accessible() && policy::snapshotDevice(utf8(snapshot.m_pwszSnapshotDeviceObject)));
            for (auto& volume : *report->mutable_volumes()) if (volume.id() == volume_id) volume.set_snapshot_count(volume.snapshot_count() + 1);
        }
        VssFreeSnapshotProperties(&snapshot);
        if (hr == S_FALSE) { complete = true; break; }
    }
    if (complete) for (auto& volume : *report->mutable_volumes()) volume.set_snapshots_known(true);
    else { report->set_status(ShadowCopiesReport::PARTIAL); report->set_error_code("snapshots_incomplete"); }
    applyOrigins(report, complete);
    if (complete && can_prune && !report->truncated()) pruneBrowseLinks(live);
}
HRESULT createSnapshot(const std::string& id, ShadowCopiesReport* report) {
    ComPtr<IVssBackupComponents> backup;
    HRESULT hr = initializeVss(&backup, VSS_CTX_CLIENT_ACCESSIBLE);
    if (FAILED(hr)) return hr;
    const auto volume = wide(policy::volumePath(id)); BOOL supported = FALSE;
    hr = backup->IsVolumeSupported(kSystemProvider, const_cast<wchar_t*>(volume.c_str()), &supported);
    if (FAILED(hr) || !supported) return FAILED(hr) ? hr : VSS_E_VOLUME_NOT_SUPPORTED;
    hr = backup->SetBackupState(FALSE, FALSE, VSS_BT_COPY, FALSE);
    VSS_ID set{}, snapshot{};
    if (SUCCEEDED(hr)) hr = backup->StartSnapshotSet(&set);
    if (SUCCEEDED(hr)) hr = backup->AddToSnapshotSet(const_cast<wchar_t*>(volume.c_str()), kSystemProvider, &snapshot);
    ComPtr<IVssAsync> operation;
    if (SUCCEEDED(hr)) hr = backup->DoSnapshotSet(operation.GetAddressOf());
    if (FAILED(hr)) return hr;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(150);
    while (std::chrono::steady_clock::now() < deadline) {
        HRESULT state = VSS_S_ASYNC_PENDING;
        hr = operation->QueryStatus(&state, nullptr);
        if (FAILED(hr)) { report->set_mutation_outcome_unknown(true); return hr; }
        if (state == VSS_S_ASYNC_FINISHED || state == S_OK) {
            report->set_created_snapshot_id(guidText(snapshot));
            const auto saved = recordOrigin(report->created_snapshot_id(), id);
            if (saved != ERROR_SUCCESS) {
                // Creation itself succeeded: never invite a duplicate CREATE retry.
                report->set_status(ShadowCopiesReport::PARTIAL);
                report->set_error_code("origin_record_failed"); report->set_native_error(saved);
            }
            return S_OK;
        }
        if (state != VSS_S_ASYNC_PENDING) return state == VSS_S_ASYNC_CANCELLED ? HRESULT_FROM_WIN32(ERROR_CANCELLED) : FAILED(state) ? state : E_UNEXPECTED;
        operation->Wait(200);
    }
    // Cancellation is advisory: report uncertainty, never automatic retry or cleanup of snapshots.
    operation->Cancel(); report->set_mutation_outcome_unknown(true);
    return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
}
} // namespace
ShadowCopiesReport collectWindowsShadowCopies(const ShadowCopiesRequest& request) {
    ShadowCopiesReport report; report.set_collected_at(now());
    if (!policy::valid(request, true)) { report.set_status(ShadowCopiesReport::INVALID_REQUEST); report.set_error_code("invalid_request"); return report; }
    if (!base::win::isProcessElevated()) { report.set_status(ShadowCopiesReport::ACCESS_DENIED); report.set_error_code("elevation_required"); return report; }
    base::win::ScopedCOMInitializer com(base::win::ScopedCOMInitializer::kMTA);
    if (!com.isSucceeded()) { failure(&report, "com_unavailable", E_FAIL); return report; }
    CoInitializeSecurity(nullptr, -1, nullptr, nullptr, RPC_C_AUTHN_LEVEL_PKT_PRIVACY, RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_NONE, nullptr);
    Security security;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"O:BAG:BAD:P(A;;GA;;;SY)(A;;GA;;;BA)", SDDL_REVISION_1, &security.value, nullptr)) {
        failure(&report, "lock_unavailable", HRESULT_FROM_WIN32(GetLastError())); return report;
    }
    SECURITY_ATTRIBUTES attributes{sizeof(attributes), security.value, FALSE};
    base::win::ScopedHandle mutex(CreateMutexW(&attributes, FALSE, L"Global\\AspiaShadowCopiesV1"));
    if (!mutex.isValid()) { failure(&report, "lock_unavailable", HRESULT_FROM_WIN32(GetLastError())); return report; }
    const auto lock = WaitForSingleObject(mutex.get(), 0);
    if (lock != WAIT_OBJECT_0 && lock != WAIT_ABANDONED) { report.set_status(ShadowCopiesReport::BUSY); report.set_error_code("busy"); return report; }
    struct Unlock { HANDLE value; ~Unlock() { ReleaseMutex(value); } } unlock{mutex.get()};
    ComPtr<IVssBackupComponents> backup;
    HRESULT hr = initializeVss(&backup, VSS_CTX_ALL);
    if (FAILED(hr)) { failure(&report, "vss_unavailable", hr); return report; }
    report.set_status(ShadowCopiesReport::SUCCESS);
    Scheduler scheduler; scheduler.initialization = scheduler.initialize(request.action() == ShadowCopiesRequest::SET_SCHEDULE && request.enabled());
    if (request.action() == ShadowCopiesRequest::OPEN_LOCAL) {
        hr = browseSnapshot(backup.Get(), request, &report);
        if (FAILED(hr)) {
            const std::string code = report.error_code().empty() ? "browse_failed" : report.error_code();
            failure(&report, code.c_str(), hr);
        }
        return report;
    }
    if (request.action() != ShadowCopiesRequest::LIST) {
        const auto volume = wide(policy::volumePath(request.volume_id())); wchar_t filesystem[64]{};
        if (GetDriveTypeW(volume.c_str()) != DRIVE_FIXED || !GetVolumeInformationW(volume.c_str(), nullptr, 0, nullptr, nullptr, nullptr, filesystem, 64) || _wcsicmp(filesystem, L"NTFS")) {
            failure(&report, "volume_unavailable", HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED)); return report;
        }
        if (request.action() == ShadowCopiesRequest::CREATE) hr = createSnapshot(request.volume_id(), &report);
        else if (request.action() == ShadowCopiesRequest::SET_LIMIT) hr = changeLimit(request);
        else hr = scheduler.change(request);
        if (FAILED(hr)) { failure(&report, request.action() == ShadowCopiesRequest::CREATE ? "create_failed" : request.action() == ShadowCopiesRequest::SET_LIMIT ? "limit_failed" : "schedule_failed", hr); return report; }
        report.set_operation_completed(true);
    }
    listVolumes(&scheduler, &report);
    if (report.status() == ShadowCopiesReport::FAILED || report.status() == ShadowCopiesReport::ACCESS_DENIED) {
        if (report.operation_completed()) report.set_status(ShadowCopiesReport::PARTIAL);
        return report;
    }
    listSnapshots(backup.Get(), &report, request.action() == ShadowCopiesRequest::LIST);
    // Schedule read-back failures are distinct from a failed VSS create.
    const auto action = request.action();
    if (action == ShadowCopiesRequest::SET_SCHEDULE || action == ShadowCopiesRequest::DELETE_SCHEDULE) {
        if (!policy::confirmedSchedule(request, report)) {
            report.set_status(ShadowCopiesReport::PARTIAL);
            report.set_operation_completed(false);
            report.set_mutation_outcome_unknown(true);
            report.set_error_code("schedule_not_verified");
        }
    } else if (action == ShadowCopiesRequest::LIST) {
        for (const auto& v : report.volumes()) if (!v.schedule_known()) {
            report.set_status(ShadowCopiesReport::PARTIAL);
            break;
        }
    }
    if (report.truncated() && report.status() == ShadowCopiesReport::SUCCESS) report.set_status(ShadowCopiesReport::PARTIAL);
    return report;
}
} // namespace host

#else
namespace host {
proto::system_info::ShadowCopiesReport collectWindowsShadowCopies(
    const proto::system_info::ShadowCopiesRequest&) {
    proto::system_info::ShadowCopiesReport report;
    report.set_status(proto::system_info::ShadowCopiesReport::UNAVAILABLE);
    return report;
}
}
#endif
