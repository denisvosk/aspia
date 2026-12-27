// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#include "host/monitor_storage_win.h"
#if defined(OS_WIN)
#include <sddl.h>
#include <aclapi.h>
#include <iostream>
#include <string>

namespace host::monitoring_storage {
namespace {
thread_local bool trace_storage_errors = false;
bool storageFailure(int line, DWORD error = GetLastError())
{
    if (trace_storage_errors)
        std::cerr << "Monitoring storage probe: line " << line << ", Windows " << error << std::endl;
    SetLastError(error);
    return false;
}
struct MonitoringHandle {
    HANDLE value = INVALID_HANDLE_VALUE;
    ~MonitoringHandle() { if (value != INVALID_HANDLE_VALUE) CloseHandle(value); }
};
struct MonitoringSecurity {
    PSECURITY_DESCRIPTOR value = nullptr;
    ~MonitoringSecurity() { if (value) LocalFree(value); }
};

// Sharing rules cannot revoke already-open metadata handles. Only tighten a
// legacy ACL when untrusted principals had at most read access to the object.
bool repairableMonitoringAcl(HANDLE handle)
{
    PACL dacl = nullptr;
    MonitoringSecurity security;
    const DWORD error = GetSecurityInfo(handle, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION,
        nullptr, nullptr, &dacl, nullptr, &security.value);
    if (error != ERROR_SUCCESS) return storageFailure(__LINE__, error);
    if (!dacl) return storageFailure(__LINE__, ERROR_ACCESS_DENIED);
    constexpr DWORD mutation = GENERIC_ALL | GENERIC_WRITE | DELETE | WRITE_DAC | WRITE_OWNER |
        FILE_WRITE_DATA | FILE_APPEND_DATA | FILE_WRITE_EA | FILE_WRITE_ATTRIBUTES | FILE_DELETE_CHILD;
    for (DWORD i = 0; i < dacl->AceCount; ++i)
    {
        void* raw = nullptr;
        if (!GetAce(dacl, i, &raw)) return storageFailure(__LINE__);
        const auto* header = static_cast<const ACE_HEADER*>(raw);
        if (header->AceType == ACCESS_DENIED_ACE_TYPE) continue;
        if (header->AceType != ACCESS_ALLOWED_ACE_TYPE)
            return storageFailure(__LINE__, ERROR_ACCESS_DENIED);
        const auto* ace = static_cast<const ACCESS_ALLOWED_ACE*>(raw);
        PSID sid = const_cast<DWORD*>(&ace->SidStart);
        if (!IsWellKnownSid(sid, WinLocalSystemSid) &&
            !IsWellKnownSid(sid, WinBuiltinAdministratorsSid) && (ace->Mask & mutation))
            return storageFailure(__LINE__, ERROR_ACCESS_DENIED);
    }
    return true;
}

bool monitoringPathMatches(HANDLE handle, const std::filesystem::path& path)
{
    wchar_t actual[32768]{};
    const DWORD length = GetFinalPathNameByHandleW(handle, actual, 32768,
        FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (!length || length >= 32768) return storageFailure(__LINE__);
    const std::wstring expected = L"\\\\?\\" + path.lexically_normal().native();
    if (CompareStringOrdinal(actual, -1, expected.c_str(), -1, TRUE) == CSTR_EQUAL) return true;
    if (trace_storage_errors) std::wcerr << L"Storage path mismatch: expected [" << expected
                                       << L"], actual [" << actual << L"]\n";
    return storageFailure(__LINE__, ERROR_ACCESS_DENIED);
}

// Never take ownership of a user-precreated object. A protected DACL is checked as
// well as the owner: restricting just the parent cannot repair protected child ACLs.
bool trustedMonitoringOwner(HANDLE handle, bool* private_acl, bool allow_installer_owner = false)
{
    *private_acl = false;
    PSID owner = nullptr;
    PACL dacl = nullptr;
    MonitoringSecurity security;
    if (GetSecurityInfo(handle, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
        &owner, nullptr, &dacl, nullptr, &security.value) != ERROR_SUCCESS || !owner) return storageFailure(__LINE__);
    bool trusted = IsWellKnownSid(owner, WinLocalSystemSid) || IsWellKnownSid(owner, WinBuiltinAdministratorsSid);
    if (!trusted && allow_installer_owner)
    {
        // System roots can legitimately be owned by Windows Modules Installer. Resolve
        // its local service SID instead of accepting arbitrary user/service owners.
        BYTE sid[SECURITY_MAX_SID_SIZE]{};
        wchar_t domain[256]{};
        DWORD sid_bytes = sizeof(sid), domain_chars = 256;
        SID_NAME_USE use{};
        trusted = LookupAccountNameW(nullptr, L"NT SERVICE\\TrustedInstaller", sid, &sid_bytes,
            domain, &domain_chars, &use) && EqualSid(owner, sid);
    }
    if (!trusted) return storageFailure(__LINE__, ERROR_INVALID_OWNER);
    SECURITY_DESCRIPTOR_CONTROL control = 0;
    DWORD revision = 0;
    if (!dacl || !GetSecurityDescriptorControl(security.value, &control, &revision) ||
        !(control & SE_DACL_PROTECTED)) return true;
    bool system = false, administrators = false;
    for (DWORD i = 0; i < dacl->AceCount; ++i)
    {
        void* raw = nullptr;
        if (!GetAce(dacl, i, &raw)) return true;
        const auto* header = static_cast<const ACE_HEADER*>(raw);
        if (header->AceType != ACCESS_ALLOWED_ACE_TYPE) return true;
        const auto* ace = static_cast<const ACCESS_ALLOWED_ACE*>(raw);
        PSID sid = const_cast<DWORD*>(&ace->SidStart);
        if ((ace->Mask & FILE_ALL_ACCESS) != FILE_ALL_ACCESS || (header->AceFlags & INHERIT_ONLY_ACE)) return true;
        if (IsWellKnownSid(sid, WinLocalSystemSid)) system = true;
        else if (IsWellKnownSid(sid, WinBuiltinAdministratorsSid)) administrators = true;
        else return true;
    }
    *private_acl = system && administrators;
    return true;
}

bool secureMonitoringFile(const std::filesystem::path& path, PACL dacl)
{
    MonitoringHandle file{CreateFileW(path.c_str(), FILE_READ_DATA | READ_CONTROL | FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr)};
    BY_HANDLE_FILE_INFORMATION info{};
    bool private_acl = false;
    if (file.value == INVALID_HANDLE_VALUE || !GetFileInformationByHandle(file.value, &info) ||
        info.nNumberOfLinks != 1 ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
        !monitoringPathMatches(file.value, path) || !trustedMonitoringOwner(file.value, &private_acl)) return storageFailure(__LINE__);
    if (private_acl) return true;
    if (!repairableMonitoringAcl(file.value)) return false;
    // A formerly permissive file may still have an untrusted open reader/writer. Obtain
    // an exclusive handle before repairing its ACL so that handle cannot observe new data.
    // Metadata-only access does not participate in the Windows sharing checks. Request
    // FILE_READ_DATA even though no contents are read, so share mode zero is enforced.
    CloseHandle(file.value);
    file.value = CreateFileW(path.c_str(), FILE_READ_DATA | READ_CONTROL | WRITE_DAC | FILE_READ_ATTRIBUTES,
        0, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file.value == INVALID_HANDLE_VALUE || !GetFileInformationByHandle(file.value, &info) ||
        info.nNumberOfLinks != 1 ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
        !monitoringPathMatches(file.value, path) || !trustedMonitoringOwner(file.value, &private_acl) ||
        !repairableMonitoringAcl(file.value)) return storageFailure(__LINE__);
    if (SetSecurityInfo(file.value, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
        nullptr, nullptr, dacl, nullptr) != ERROR_SUCCESS) return storageFailure(__LINE__);
    return trustedMonitoringOwner(file.value, &private_acl) && private_acl;
}

} // namespace

// Pin all ancestors and the final directory. Only SYSTEM/Admin-owned existing objects
// may be reused; each child must be an ordinary single-link file with a private DACL.
HANDLE openDirectory(const std::filesystem::path& program_data,
                     const std::filesystem::path& path, std::vector<HANDLE>* ancestors)
{
    if (path.parent_path().lexically_normal() != program_data.lexically_normal()) return storageFailure(__LINE__), INVALID_HANDLE_VALUE;
    const auto drive = path.root_name().native();
    if (!path.is_absolute() || drive.size() != 2 || drive[1] != L':' ||
        GetDriveTypeW(path.root_path().c_str()) != DRIVE_FIXED) return storageFailure(__LINE__), INVALID_HANDLE_VALUE;
    std::filesystem::path parent = path.root_path();
    const auto relative = path.parent_path().lexically_relative(parent);
    std::vector<std::filesystem::path> paths{parent};
    for (const auto& part : relative) { parent /= part; paths.push_back(parent); }
    for (const auto& component : paths)
    {
        // FILE_LIST_DIRECTORY makes this a read-access handle for sharing checks;
        // READ_CONTROL/FILE_READ_ATTRIBUTES alone would not pin the directory name.
        MonitoringHandle handle{CreateFileW(component.c_str(), FILE_LIST_DIRECTORY | READ_CONTROL | FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE,
            nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr)};
        BY_HANDLE_FILE_INFORMATION info{};
        bool private_acl = false;
        if (handle.value == INVALID_HANDLE_VALUE || !GetFileInformationByHandle(handle.value, &info) ||
            !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
            !monitoringPathMatches(handle.value, component) ||
            !trustedMonitoringOwner(handle.value, &private_acl, true)) return storageFailure(__LINE__), INVALID_HANDLE_VALUE;
        ancestors->push_back(handle.value); handle.value = INVALID_HANDLE_VALUE;
    }
    MonitoringSecurity security;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
        L"O:BAG:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)", SDDL_REVISION_1, &security.value, nullptr)) return storageFailure(__LINE__), INVALID_HANDLE_VALUE;
    SECURITY_ATTRIBUTES attributes{sizeof(attributes), security.value, FALSE};
    if (!CreateDirectoryW(path.c_str(), &attributes) && GetLastError() != ERROR_ALREADY_EXISTS) return storageFailure(__LINE__), INVALID_HANDLE_VALUE;
    MonitoringHandle directory{CreateFileW(path.c_str(), FILE_LIST_DIRECTORY | READ_CONTROL | WRITE_DAC | FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr)};
    BY_HANDLE_FILE_INFORMATION info{};
    bool private_acl = false;
    BOOL present = FALSE, defaulted = FALSE;
    PACL dacl = nullptr;
    if (directory.value == INVALID_HANDLE_VALUE || !GetFileInformationByHandle(directory.value, &info) ||
        !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
        !monitoringPathMatches(directory.value, path) || !trustedMonitoringOwner(directory.value, &private_acl) ||
        !GetSecurityDescriptorDacl(security.value, &present, &dacl, &defaulted) || !present || !dacl)
        return storageFailure(__LINE__), INVALID_HANDLE_VALUE;
    // Keep this namespace pin continuously: no DELETE share, including during
    // adoption. Restrict writers only while validating/repairing the ACLs.
    // Keeping a read-only share afterwards blocks QSaveFile's atomic rename,
    // whose Windows implementation opens the target directory for FILE_ADD_FILE.
    MonitoringHandle adoption{CreateFileW(path.c_str(), FILE_LIST_DIRECTORY | READ_CONTROL | FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr)};
    BY_HANDLE_FILE_INFORMATION adopted{};
    if (adoption.value == INVALID_HANDLE_VALUE || !GetFileInformationByHandle(adoption.value, &adopted) ||
        adopted.dwVolumeSerialNumber != info.dwVolumeSerialNumber ||
        adopted.nFileIndexHigh != info.nFileIndexHigh || adopted.nFileIndexLow != info.nFileIndexLow ||
        !(adopted.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
        (adopted.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
        !monitoringPathMatches(adoption.value, path) ||
        !trustedMonitoringOwner(adoption.value, &private_acl) ||
        !repairableMonitoringAcl(adoption.value)) return storageFailure(__LINE__), INVALID_HANDLE_VALUE;
    if (SetSecurityInfo(directory.value, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
        nullptr, nullptr, dacl, nullptr) != ERROR_SUCCESS ||
        !trustedMonitoringOwner(directory.value, &private_acl) || !private_acl) return storageFailure(__LINE__), INVALID_HANDLE_VALUE;
    WIN32_FIND_DATAW entry{};
    HANDLE raw = FindFirstFileExW((path / L"*").c_str(), FindExInfoBasic, &entry, FindExSearchNameMatch, nullptr, 0);
    if (raw == INVALID_HANDLE_VALUE)
    {
        if (GetLastError() != ERROR_FILE_NOT_FOUND) return storageFailure(__LINE__), INVALID_HANDLE_VALUE;
    }
    else
    {
        struct Search { HANDLE value; ~Search() { FindClose(value); } } search{raw};
        unsigned entries = 0;
        do
        {
            const std::wstring name(entry.cFileName);
            if (name == L"." || name == L"..") continue;
            if (++entries > 512 || name.find_first_of(L"\\/:") != std::wstring::npos ||
                (entry.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
                !secureMonitoringFile(path / name, dacl)) return storageFailure(__LINE__), INVALID_HANDLE_VALUE;
        } while (FindNextFileW(search.value, &entry));
        if (GetLastError() != ERROR_NO_MORE_FILES) return storageFailure(__LINE__), INVALID_HANDLE_VALUE;
    }
    const HANDLE result = directory.value;
    directory.value = INVALID_HANDLE_VALUE;
    return result;
}
// The native release probe only creates unique private siblings of production data.
// It exercises real Windows ownership/sharing behavior without changing production ACLs.
bool selfTest(const std::filesystem::path& program_data)
{
    struct TraceScope {
        bool previous = trace_storage_errors;
        TraceScope() { trace_storage_errors = true; }
        ~TraceScope() { trace_storage_errors = previous; }
    } trace;
    const auto name = L"AspiaMonitoring-Test-" + std::to_wstring(GetCurrentProcessId()) +
        L"-" + std::to_wstring(GetTickCount64());
    const auto good = program_data / name;
    const auto untrusted = program_data / (name + L"-owner");
    const auto unsafe_acl = program_data / (name + L"-acl");
    const auto child = good / L"state.test";
    const auto alias = good / L"alias.test";
    const auto atomic_temp = good / L"atomic-temp.test";
    const auto atomic_state = good / L"atomic-state.test";
    if (GetFileAttributesW(good.c_str()) != INVALID_FILE_ATTRIBUTES ||
        GetFileAttributesW(untrusted.c_str()) != INVALID_FILE_ATTRIBUTES ||
        GetFileAttributesW(unsafe_acl.c_str()) != INVALID_FILE_ATTRIBUTES) return storageFailure(__LINE__);
    struct RemoveProbe {
        std::filesystem::path good, untrusted, unsafe_acl, child, alias, atomic_temp, atomic_state;
        ~RemoveProbe() {
            DeleteFileW(atomic_temp.c_str()); DeleteFileW(atomic_state.c_str());
            DeleteFileW(alias.c_str()); DeleteFileW(child.c_str());
            RemoveDirectoryW(good.c_str()); RemoveDirectoryW(untrusted.c_str());
            RemoveDirectoryW(unsafe_acl.c_str());
        }
    } remove{good, untrusted, unsafe_acl, child, alias, atomic_temp, atomic_state};
    auto secure = [&program_data](const std::filesystem::path& path) {
        struct Ancestors { std::vector<HANDLE> handles; ~Ancestors() {for(auto h : handles) CloseHandle(h);} } ancestors;
        MonitoringHandle directory{openDirectory(program_data, path, &ancestors.handles)};
        return directory.value != INVALID_HANDLE_VALUE;
    };
    if (!secure(good)) return storageFailure(__LINE__);
    // A pre-existing writer must prevent adoption. Once the ACL is private, the
    // permanent pin permits trusted atomic replacement but still denies deletion.
    {
        MonitoringHandle writer{CreateFileW(good.c_str(), FILE_ADD_FILE,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
            FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr)};
        if (writer.value == INVALID_HANDLE_VALUE || secure(good)) return storageFailure(__LINE__);
    }
    {
        struct Ancestors { std::vector<HANDLE> handles; ~Ancestors() {for(auto h : handles) CloseHandle(h);} } ancestors;
        MonitoringHandle directory{openDirectory(program_data, good, &ancestors.handles)};
        if (directory.value == INVALID_HANDLE_VALUE) return storageFailure(__LINE__);
        {
            MonitoringHandle conflicting{CreateFileW(good.c_str(), DELETE,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr)};
            if (conflicting.value != INVALID_HANDLE_VALUE || GetLastError() != ERROR_SHARING_VIOLATION)
                return storageFailure(__LINE__);
        }
        // Match QSaveFile's native composition: write a sibling, close it, then
        // atomically rename its full path over the final state while the pin lives.
        for (const std::string payload : {std::string("first"), std::string("later")})
        {
            {
                MonitoringHandle file{CreateFileW(atomic_temp.c_str(), GENERIC_WRITE, 0,
                    nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr)};
                DWORD written = 0;
                if (file.value == INVALID_HANDLE_VALUE ||
                    !WriteFile(file.value, payload.data(), static_cast<DWORD>(payload.size()), &written, nullptr) ||
                    written != payload.size() || !FlushFileBuffers(file.value)) return storageFailure(__LINE__);
            }
            if (!MoveFileExW(atomic_temp.c_str(), atomic_state.c_str(),
                MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return storageFailure(__LINE__);
            {
                MonitoringHandle file{CreateFileW(atomic_state.c_str(), GENERIC_READ, FILE_SHARE_READ,
                    nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr)};
                char bytes[8]{}; DWORD read = 0;
                if (file.value == INVALID_HANDLE_VALUE || !ReadFile(file.value, bytes, sizeof(bytes), &read, nullptr) ||
                    read != payload.size() || std::string(bytes, read) != payload) return storageFailure(__LINE__);
            }
        }
        if (!DeleteFileW(atomic_state.c_str())) return storageFailure(__LINE__);

        // A restricting World SID forces a second access check. Disabling BA and
        // privileges prevents the elevated test account from bypassing this DACL.
        MonitoringHandle process_token;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_DUPLICATE | TOKEN_QUERY, &process_token.value))
            return storageFailure(__LINE__);
        BYTE world_sid[SECURITY_MAX_SID_SIZE]{}, admin_sid[SECURITY_MAX_SID_SIZE]{};
        DWORD world_size = sizeof(world_sid), admin_size = sizeof(admin_sid);
        if (!CreateWellKnownSid(WinWorldSid, nullptr, world_sid, &world_size) ||
            !CreateWellKnownSid(WinBuiltinAdministratorsSid, nullptr, admin_sid, &admin_size))
            return storageFailure(__LINE__);
        SID_AND_ATTRIBUTES disabled{admin_sid, 0}, restricted_sid{world_sid, 0};
        MonitoringHandle restricted_token;
        if (!CreateRestrictedToken(process_token.value, DISABLE_MAX_PRIVILEGE, 1, &disabled,
            0, nullptr, 1, &restricted_sid, &restricted_token.value)) return storageFailure(__LINE__);
        struct RevertImpersonation {
            bool active = false;
            ~RevertImpersonation() { if (active) RevertToSelf(); }
        } impersonation;
        if (!ImpersonateLoggedOnUser(restricted_token.value)) return storageFailure(__LINE__);
        impersonation.active = true;
        bool denied = true;
        DWORD failure = ERROR_SUCCESS;
        for (const DWORD access : {DWORD(FILE_ADD_FILE), DWORD(WRITE_DAC), DWORD(FILE_WRITE_ATTRIBUTES)})
        {
            MonitoringHandle file{CreateFileW(good.c_str(), access,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr)};
            const DWORD error = GetLastError();
            if (file.value != INVALID_HANDLE_VALUE || error != ERROR_ACCESS_DENIED)
            {
                denied = false;
                failure = file.value != INVALID_HANDLE_VALUE ? ERROR_PRIVILEGE_NOT_HELD : error;
                break;
            }
        }
        if (!RevertToSelf()) return storageFailure(__LINE__);
        impersonation.active = false;
        if (!denied) return storageFailure(__LINE__, failure);
    }
    {
        // Reject unsafe legacy metadata/data mutation grants instead of trusting
        // that tightening an ACL revokes previously opened untrusted handles.
        MonitoringSecurity unsafe;
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"O:BAG:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;GW;;;WD)",
            SDDL_REVISION_1, &unsafe.value, nullptr)) return storageFailure(__LINE__);
        SECURITY_ATTRIBUTES unsafe_attributes{sizeof(unsafe_attributes), unsafe.value, FALSE};
        if (!CreateDirectoryW(unsafe_acl.c_str(), &unsafe_attributes) || secure(unsafe_acl))
            return storageFailure(__LINE__);
        MonitoringHandle unchanged{CreateFileW(unsafe_acl.c_str(), READ_CONTROL,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
            FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr)};
        // Failed adoption must not silently repair the rejected object.
        if (unchanged.value == INVALID_HANDLE_VALUE || repairableMonitoringAcl(unchanged.value))
            return storageFailure(__LINE__);
    }
    MonitoringSecurity permissive;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
        L"O:BAG:BAD:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;GR;;;WD)", SDDL_REVISION_1, &permissive.value, nullptr)) return storageFailure(__LINE__);
    SECURITY_ATTRIBUTES attributes{sizeof(attributes), permissive.value, FALSE};
    {
        MonitoringHandle file{CreateFileW(child.c_str(), GENERIC_WRITE, 0, &attributes,
            CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr)};
        if (file.value == INVALID_HANDLE_VALUE) return storageFailure(__LINE__);
        DWORD written = 0;
        if (!WriteFile(file.value, "probe", 5, &written, nullptr) || written != 5) return storageFailure(__LINE__);
    }
    {
        MonitoringHandle reader{CreateFileW(child.c_str(), GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr)};
        if (reader.value == INVALID_HANDLE_VALUE) return storageFailure(__LINE__);
        if (secure(good)) {
            std::cerr << "Storage must reject an existing reader before repairing a permissive file ACL" << std::endl;
            return storageFailure(__LINE__, ERROR_SHARING_VIOLATION);
        }
    }
    if (!secure(good)) return storageFailure(__LINE__);
    {
        MonitoringHandle file{CreateFileW(child.c_str(), READ_CONTROL, FILE_SHARE_READ,
            nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr)};
        bool private_acl = false;
        if (file.value == INVALID_HANDLE_VALUE || !trustedMonitoringOwner(file.value, &private_acl) || !private_acl) return storageFailure(__LINE__);
    }
    if (!CreateHardLinkW(alias.c_str(), child.c_str(), nullptr) || secure(good)) return storageFailure(__LINE__);
    if (!DeleteFileW(alias.c_str()) || !secure(good)) return storageFailure(__LINE__);

    // Assign the current individual user as owner only when creating the negative
    // fixture. Existing production objects are never taken over by the service.
    MonitoringHandle token;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token.value)) return storageFailure(__LINE__);
    DWORD needed = 0;
    GetTokenInformation(token.value, TokenUser, nullptr, 0, &needed);
    if (!needed || needed > 65536) return storageFailure(__LINE__);
    std::vector<BYTE> user(needed);
    if (!GetTokenInformation(token.value, TokenUser, user.data(), needed, &needed)) return storageFailure(__LINE__);
    const auto* token_user = reinterpret_cast<const TOKEN_USER*>(user.data());
    if (IsWellKnownSid(token_user->User.Sid, WinLocalSystemSid)) return true; // CI normally runs as an elevated user.
    LPWSTR user_sid = nullptr;
    if (!ConvertSidToStringSidW(token_user->User.Sid, &user_sid)) return storageFailure(__LINE__);
    const std::wstring descriptor = L"O:" + std::wstring(user_sid) + L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)";
    LocalFree(user_sid);
    MonitoringSecurity owned;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(descriptor.c_str(), SDDL_REVISION_1, &owned.value, nullptr)) return storageFailure(__LINE__);
    SECURITY_ATTRIBUTES owner_attributes{sizeof(owner_attributes), owned.value, FALSE};
    if (!CreateDirectoryW(untrusted.c_str(), &owner_attributes) || secure(untrusted)) return storageFailure(__LINE__);
    return true;
}

} // namespace host::monitoring_storage
#endif
