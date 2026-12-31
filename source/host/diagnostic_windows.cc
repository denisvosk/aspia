// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
// Read-only Windows diagnostics, run only inside the bounded disposable helper.
#include "host/system_settings.h"
#include "host/kes_notifications.h"
#include "host/cleanup_service.h"
#include "host/inventory_collector.h"
#include "build/version.h"
#include "common/diagnostic_policy.h"
#include "base/strings/unicode.h"
#include "base/sys_info.h"
#include "base/win/scoped_com_initializer.h"
#include "proto/system_info.pb.h"
#include <Windows.h>
#include <winevt.h>
#include <wscapi.h>
#include <iwscapi.h>
#include <wuapi.h>
#include <wbemidl.h>
#include <wrl/client.h>
#include <chrono>
#include <functional>
#include <iterator>
#include <map>
#include <string>
#include <vector>
#include <cwctype>

namespace host {
void collectDiskReview(proto::system_info::DiskReview* review, int64_t now);
namespace {
using namespace proto::system_info;
using Microsoft::WRL::ComPtr;
namespace policy = common::diagnostics;
int64_t now() { return std::chrono::system_clock::to_time_t(std::chrono::system_clock::now()); }
std::string utf8(const wchar_t* s) {
    if (!s) return {};
    return base::utf8FromUtf16(std::u16string_view(reinterpret_cast<const char16_t*>(s)));
}
struct EventHandle {
    EVT_HANDLE value = nullptr;
    explicit EventHandle(EVT_HANDLE handle) : value(handle) {}
    ~EventHandle() { if (value) EvtClose(value); }
};
struct Bstr {
    BSTR value;
    explicit Bstr(const wchar_t* text) : value(SysAllocString(text)) {}
    ~Bstr() { SysFreeString(value); }
};
std::wstring property(IWbemClassObject* object, const wchar_t* name) {
    VARIANT value; VariantInit(&value);
    std::wstring result;
    if (SUCCEEDED(object->Get(name, 0, &value, nullptr, nullptr))) {
        VARIANT text; VariantInit(&text);
        if (SUCCEEDED(VariantChangeType(&text, &value, 0, VT_BSTR)) && text.bstrVal)
            result.assign(text.bstrVal, SysStringLen(text.bstrVal));
        VariantClear(&text);
    }
    VariantClear(&value);
    return result;
}
uint64_t unsignedProperty(IWbemClassObject* object, const wchar_t* name) {
    const auto text = property(object, name);
    if (text.empty() || text.front() == L'-') return 0;
    try { size_t length = 0; auto n = std::stoull(text, &length); return length == text.size() ? n : 0; }
    catch (...) { return 0; }
}
bool query(const wchar_t* space, const wchar_t* text,
           const std::function<void(IWbemClassObject*)>& visitor) {
    ComPtr<IWbemLocator> locator;
    if (FAILED(CoCreateInstance(CLSID_WbemLocator, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(locator.GetAddressOf())))) return false;
    ComPtr<IWbemServices> services;
    Bstr ns(space), language(L"WQL"), statement(text);
    if (FAILED(locator->ConnectServer(ns.value, nullptr, nullptr, nullptr, 0, nullptr, nullptr,
                                      services.GetAddressOf()))) return false;
    if (FAILED(CoSetProxyBlanket(services.Get(), RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, nullptr,
        RPC_C_AUTHN_LEVEL_CALL, RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_NONE))) return false;
    ComPtr<IEnumWbemClassObject> enumeration;
    if (FAILED(services->ExecQuery(language.value, statement.value,
        WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY, nullptr,
        enumeration.GetAddressOf()))) return false;
    for (unsigned i = 0; i < 256; ++i) {
        ComPtr<IWbemClassObject> row;
        ULONG returned = 0;
        const HRESULT hr = enumeration->Next(2000, 1, row.GetAddressOf(), &returned);
        if (FAILED(hr) || hr == WBEM_S_TIMEDOUT) return false;
        if (!returned) return true;
        visitor(row.Get());
    }
    return false; // Do not silently call a truncated enumeration complete.
}
DiagnosticCheck* check(DiagnosticsReport* result, const char* key, DiagnosticCheck::State state,
                        const std::string& detail) {
    auto* c = result->add_checks(); c->set_key(key); c->set_state(state); c->set_detail(detail);
    return c;
}
void antivirus(DiagnosticsReport* result) {
    // COM activation is optional: Windows 7 must not acquire a Windows 8 DLL import dependency.
    ComPtr<IWSCProductList> products;
    HRESULT hr = CoCreateInstance(__uuidof(WSCProductList), nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(products.GetAddressOf()));
    if (SUCCEEDED(hr)) hr = products->Initialize(WSC_SECURITY_PROVIDER_ANTIVIRUS);
    LONG count = 0;
    if (SUCCEEDED(hr)) hr = products->get_Count(&count);
    if (SUCCEEDED(hr) && count >= 0 && count <= 64) {
        bool active = false, unknown = false, outdated = false;
        std::string detail;
        for (LONG i = 0; i < count; ++i) {
            ComPtr<IWscProduct> product;
            if (products->get_Item(i, product.GetAddressOf()) != S_OK || !product) { unknown = true; continue; }
            BSTR name = nullptr;
            product->get_ProductName(&name);
            if (!detail.empty()) detail += "; ";
            detail += utf8(name); SysFreeString(name);
            WSC_SECURITY_PRODUCT_STATE state;
            WSC_SECURITY_SIGNATURE_STATUS signatures;
            if (product->get_ProductState(&state) != S_OK) { unknown = true; detail += ": unknown"; continue; }
            if (state == WSC_SECURITY_PRODUCT_STATE_ON) {
                active = true; detail += ": on";
                const HRESULT read = product->get_SignatureStatus(&signatures);
                if (read == S_OK && signatures == WSC_SECURITY_PRODUCT_UP_TO_DATE) {
                    detail += ", current";
                } else if (read == S_OK && signatures == WSC_SECURITY_PRODUCT_OUT_OF_DATE) {
                    outdated = true;
                    detail += ", outdated";
                } else {
                    unknown = true;
                    detail += ", signature status unknown";
                }
            } else detail += ": inactive";
        }
        // Only active providers count. A second, up-to-date product must not hide a warning.
        const auto status = outdated ? DiagnosticCheck::WARNING : unknown ? DiagnosticCheck::UNKNOWN :
            active ? DiagnosticCheck::OK : DiagnosticCheck::CRITICAL;
        check(result, "antivirus_signatures", active ? status : DiagnosticCheck::UNKNOWN, "");
        check(result, "antivirus", status, detail.empty() ? "No antivirus registered with Windows Security Center" : detail);
        return;
    }
    WSC_SECURITY_PROVIDER_HEALTH health = WSC_SECURITY_PROVIDER_HEALTH_NOTMONITORED;
    // Windows Server may not provide Windows Security Center at all. Do not make
    // the Host DLL depend on wscapi.dll loading successfully at process startup.
    using GetHealth = HRESULT (WINAPI*)(DWORD, WSC_SECURITY_PROVIDER_HEALTH*);
    wchar_t system[MAX_PATH] = {};
    HMODULE library = nullptr;
    const UINT length = GetSystemDirectoryW(system, MAX_PATH);
    if (length && length < MAX_PATH) {
        const std::wstring path = std::wstring(system) + L"\\wscapi.dll";
        library = LoadLibraryW(path.c_str());
    }
    const auto get_health = library ? reinterpret_cast<GetHealth>(GetProcAddress(library, "WscGetSecurityProviderHealth")) : nullptr;
    hr = get_health ? get_health(WSC_SECURITY_PROVIDER_ANTIVIRUS, &health) : HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
    if (library) FreeLibrary(library);
    auto status = DiagnosticCheck::UNKNOWN;
    if (hr == S_OK) {
        if (health == WSC_SECURITY_PROVIDER_HEALTH_GOOD) status = DiagnosticCheck::OK;
        if (health == WSC_SECURITY_PROVIDER_HEALTH_POOR) status = DiagnosticCheck::CRITICAL;
        if (health == WSC_SECURITY_PROVIDER_HEALTH_SNOOZE) status = DiagnosticCheck::WARNING;
    }
    check(result, "antivirus_signatures", DiagnosticCheck::UNKNOWN, "");
    check(result, "antivirus", status,
        "Aggregate Windows Security Center status only; detailed product state unavailable. Code " +
        std::to_string(static_cast<unsigned long>(hr)) + "/" + std::to_string(health));
}
void windowsUpdateRestart(DiagnosticsReport* result) {
    // Local Windows Update state only. Does not scan for updates or initiate a restart.
    ComPtr<::ISystemInformation> info;
    VARIANT_BOOL required = VARIANT_FALSE;
    auto state = DiagnosticCheck::UNKNOWN;
    if (CoCreateInstance(__uuidof(::SystemInformation), nullptr, CLSCTX_INPROC_SERVER,
                         IID_PPV_ARGS(info.GetAddressOf())) == S_OK && info &&
        info->get_RebootRequired(&required) == S_OK) {
        if (required == VARIANT_TRUE) state = DiagnosticCheck::WARNING;
        if (required == VARIANT_FALSE) state = DiagnosticCheck::OK;
    }
    check(result, "windows_update_restart", state, "");
}
void disk(DiagnosticsReport* result, int threshold) {
    wchar_t windows[MAX_PATH] = {};
    wchar_t system_volume[MAX_PATH] = {};
    const bool has_system = GetWindowsDirectoryW(windows, MAX_PATH) &&
        GetVolumePathNameW(windows, system_volume, MAX_PATH);
    const auto collect_volume = [&](const wchar_t* volume, const std::string& key) {
        ULARGE_INTEGER available{}, total{}, free{};
        if (!GetDiskFreeSpaceExW(volume, &available, &total, &free) || !total.QuadPart) {
            check(result, key.c_str(), DiagnosticCheck::UNKNOWN, utf8(volume) + " volume data unavailable");
            return;
        }
        const double percent = 100.0 * static_cast<double>(free.QuadPart) / static_cast<double>(total.QuadPart);
        auto* c = check(result, key.c_str(), percent < threshold ? DiagnosticCheck::WARNING : DiagnosticCheck::OK,
                        utf8(volume) + " free space; configured threshold " + std::to_string(threshold) + "%");
        c->set_value(free.QuadPart); c->set_total(total.QuadPart);
    };
    if (has_system) collect_volume(system_volume, "system_disk");
    else check(result, "system_disk", DiagnosticCheck::UNKNOWN, "Cannot query system volume");
    // Only fixed local drive roots: no network mappings, removable media or recursive traversal.
    wchar_t roots[512] = {};
    const DWORD length = GetLogicalDriveStringsW(static_cast<DWORD>(std::size(roots)), roots);
    if (!length || length >= std::size(roots)) return;
    for (const wchar_t* root = roots; *root; root += wcslen(root) + 1) {
        if (GetDriveTypeW(root) != DRIVE_FIXED || (has_system && _wcsicmp(root, system_volume) == 0)) continue;
        collect_volume(root, "disk:" + utf8(root));
    }
}
int64_t wmiTime(const std::wstring& text) {
    if (text.size() != 25 || text[14] != L'.' || (text[21] != L'+' && text[21] != L'-')) return 0;
    for (size_t i = 0; i < text.size(); ++i)
        if (i != 14 && i != 21 && (text[i] < L'0' || text[i] > L'9')) return 0;
    auto n = [&](size_t at, size_t length) { return std::stoi(text.substr(at, length)); };
    SYSTEMTIME time{};
    time.wYear = static_cast<WORD>(n(0,4)); time.wMonth = static_cast<WORD>(n(4,2));
    time.wDay = static_cast<WORD>(n(6,2)); time.wHour = static_cast<WORD>(n(8,2));
    time.wMinute = static_cast<WORD>(n(10,2)); time.wSecond = static_cast<WORD>(n(12,2));
    FILETIME ft{}; if (!SystemTimeToFileTime(&time, &ft)) return 0;
    ULARGE_INTEGER ticks{}; ticks.LowPart = ft.dwLowDateTime; ticks.HighPart = ft.dwHighDateTime;
    if (ticks.QuadPart < 116444736000000000ULL) return 0;
    return static_cast<int64_t>((ticks.QuadPart - 116444736000000000ULL) / 10000000ULL) -
        n(22,3) * 60 * (text[21] == L'+' ? 1 : -1);
}
void shadows(DiagnosticsReport* result, int max_age) {
    uint64_t count = 0; int64_t newest = 0;
    wchar_t windows[MAX_PATH]{}, volume[MAX_PATH]{}, guid[MAX_PATH]{};
    if (!GetWindowsDirectoryW(windows, MAX_PATH) || !GetVolumePathNameW(windows, volume, MAX_PATH) ||
        !GetVolumeNameForVolumeMountPointW(volume, guid, MAX_PATH)) {
        check(result, "shadow_copies", DiagnosticCheck::UNKNOWN, "System volume identity unavailable"); return;
    }
    const bool complete = query(L"ROOT\\CIMV2", L"SELECT ID, VolumeName, InstallDate FROM Win32_ShadowCopy",
        [&](IWbemClassObject* row) {
            if (_wcsicmp(property(row, L"VolumeName").c_str(), guid) != 0) return;
            ++count; newest = (std::max)(newest, wmiTime(property(row, L"InstallDate")));
        });
    const auto state = !complete || (count && !newest) || newest > now() ? DiagnosticCheck::UNKNOWN :
        !count || now() - newest > max_age * 86400LL ? DiagnosticCheck::WARNING : DiagnosticCheck::OK;
    auto* c = check(result, "shadow_copies", state,
        utf8(volume) + ": existing snapshots, not proof of a successful backup schedule; count " + std::to_string(count));
    c->set_value(count); c->set_total(static_cast<uint64_t>(newest));
    // Storage associations are shared with other VSS requesters; this is strictly read-only.
    std::wstring volume_id(guid);
    std::transform(volume_id.begin(), volume_id.end(), volume_id.begin(), towlower);
    const bool storage_complete = query(L"ROOT\\CIMV2", L"SELECT Volume, UsedSpace, AllocatedSpace, MaxSpace FROM Win32_ShadowStorage",
        [&](IWbemClassObject* row) {
            auto association = property(row, L"Volume");
            std::transform(association.begin(), association.end(), association.begin(), towlower);
            const auto start = volume_id.find(L'{');
            const auto end = volume_id.find(L'}');
            if (start == std::wstring::npos || end == std::wstring::npos ||
                association.find(volume_id.substr(start, end - start + 1)) == std::wstring::npos) return;
            auto* storage = check(result, "shadow_storage", DiagnosticCheck::OK, "Used / allocated / maximum bytes");
            storage->set_value(unsignedProperty(row, L"UsedSpace"));
            storage->set_total(unsignedProperty(row, L"AllocatedSpace"));
            storage->set_maximum(unsignedProperty(row, L"MaxSpace"));
        });
    if (!storage_complete) check(result, "shadow_storage", DiagnosticCheck::UNKNOWN, "VSS storage query incomplete");
}
std::wstring renderMessage(EVT_HANDLE event, EVT_HANDLE metadata, bool xml, bool* truncated) {
    DWORD size = 0, properties = 0;
    if (xml) EvtRender(nullptr, event, EvtRenderEventXml, 0, nullptr, &size, &properties);
    else EvtFormatMessage(metadata, event, 0, 0, nullptr, EvtFormatMessageEvent, 0, nullptr, &size);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || !size) return {};
    if (size > 131072) { *truncated = true; return {}; }
    std::vector<wchar_t> buffer(xml ? (size + sizeof(wchar_t) - 1) / sizeof(wchar_t) : size);
    const BOOL ok = xml ? EvtRender(nullptr, event, EvtRenderEventXml, size, buffer.data(), &size, &properties) :
        EvtFormatMessage(metadata, event, 0, 0, nullptr, EvtFormatMessageEvent, size, buffer.data(), &size);
    if (!ok) return {};
    return std::wstring(buffer.data());
}
std::string eventText(EVT_HANDLE event, EVT_HANDLE metadata, bool xml, bool* truncated) {
    auto text = utf8(renderMessage(event, metadata, xml, truncated).c_str());
    if (text.size() > policy::kMaxEventText) {
        size_t end = policy::kMaxEventText;
        while (end && (static_cast<unsigned char>(text[end]) & 0xc0) == 0x80) --end;
        text.resize(end); *truncated = true;
    }
    return text;
}
// The normal warning/error page misses informational update prompts. Limit
// this additional local read independently. Never transmit the message body.
void kesNotifications(DiagnosticsReport* result, uint32_t modules, uint32_t days) {
    const auto timestamp = result->collected_at();
    const auto boot = timestamp - static_cast<int64_t>(GetTickCount64() / 1000);
    bool known = false;
    for (const auto& c : result->checks())
        if (c.key() == "antivirus" && c.detail().find("Kaspersky Endpoint Security") != std::string::npos)
            known = true;
    if (!(modules & policy::kThreats)) {
        if (known) check(result, "kes_update", DiagnosticCheck::DISABLED, "disabled");
        return;
    }
    const auto budget = std::chrono::steady_clock::now() + std::chrono::milliseconds(1250);
    const auto interval = std::to_wstring(policy::days(days) * 86400000ULL);
    EventHandle context(EvtCreateRenderContext(0, nullptr, EvtRenderContextSystem));
    kes::History history;
    bool readable = false;
    std::map<std::wstring, EventHandle> publishers;
    auto read = [&](const wchar_t* channel, unsigned number, const wchar_t* condition) {
        const auto xpath = L"*[System[TimeCreated[timediff(@SystemTime) <= " + interval + L"]" + condition + L"]]";
        EventHandle query_handle(EvtQuery(nullptr, channel, xpath.c_str(), EvtQueryChannelPath | EvtQueryReverseDirection));
        if (!context.value || !query_handle.value) {
            if (number == 4 || known) history.partial = true;
            return;
        }
        if (number == 4) readable = true;
        for (int i = 0; i < 384 && std::chrono::steady_clock::now() < budget; ++i) {
            EVT_HANDLE raw = nullptr;
            DWORD count = 0;
            if (!EvtNext(query_handle.value, 1, &raw, 100, 0, &count)) {
                if (GetLastError() != ERROR_NO_MORE_ITEMS) history.partial = true;
                return;
            }
            EventHandle event(raw);
            DWORD size = 0, props = 0;
            EvtRender(context.value, raw, EvtRenderEventValues, 0, nullptr, &size, &props);
            if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || !size || size > 131072) {
                history.partial = true; continue;
            }
            std::vector<EVT_VARIANT> storage((size + sizeof(EVT_VARIANT) - 1) / sizeof(EVT_VARIANT));
            auto* v = storage.data();
            if (!EvtRender(context.value, raw, EvtRenderEventValues, size, v, &size, &props) ||
                props < EvtSystemPropertyIdEND || v[EvtSystemProviderName].Type != EvtVarTypeString ||
                !v[EvtSystemProviderName].StringVal || v[EvtSystemTimeCreated].Type != EvtVarTypeFileTime ||
                v[EvtSystemEventID].Type != EvtVarTypeUInt16) { history.partial = true; continue; }
            const auto* name = v[EvtSystemProviderName].StringVal;
            if (!kes::provider(name)) continue;
            known = readable = true;
            const auto ticks = v[EvtSystemTimeCreated].FileTimeVal;
            if (ticks < 116444736000000000ULL) continue;
            const auto stamp = static_cast<int64_t>((ticks - 116444736000000000ULL) / 10000000ULL);
            if (stamp > timestamp) { history.partial = true; continue; }
            if (publishers.size() >= 16 && !publishers.count(name)) break;
            auto [entry, added] = publishers.try_emplace(name, nullptr);
            if (added) entry->second.value = EvtOpenPublisherMetadata(nullptr, name, nullptr, 0, 0);
            if (!entry->second.value) { history.partial = true; continue; }
            bool truncated = false;
            const auto message = renderMessage(raw, entry->second.value, false, &truncated);
            if (message.empty() || message.size() > policy::kMaxEventText) { history.partial = true; continue; }
            history.add({kes::classify(message), stamp, v[EvtSystemEventID].UInt16Val, number}, timestamp, boot);
        }
        history.partial = true;
    };
    read(L"Kaspersky Event Log", 4, L"");
    if (modules & policy::kApplication)
        read(L"Application", 2, L" and (Provider[@Name='Kaspersky Endpoint Security'] or "
            L"Provider[@Name='Kaspersky Endpoint Security for Windows'])");
    if (!known && !readable) return;
    auto save = [&](const char* key, const kes::Record& record) {
        const char* code = "unknown";
        switch (record.kind) {
            case kes::Notice::Approval: code = "approval"; break;
            case kes::Notice::Restart: code = "restart"; break;
            case kes::Notice::Installed: code = "installed"; break;
            case kes::Notice::Declined: code = "declined"; break;
            case kes::Notice::Failed: code = "failed"; break;
            case kes::Notice::Available: code = "available"; break;
            default: if (!readable) code = "unavailable"; break;
        }
        auto* c = check(result, key, DiagnosticCheck::UNKNOWN,
                        std::string(code) + (history.partial ? ";partial" : ""));
        c->set_value(static_cast<uint64_t>(record.time));
        c->set_total(record.id);
        c->set_maximum(record.channel);
    };
    // A restart prompt itself supersedes an earlier approval for that update.
    save("kes_update", history.update.kind == kes::Notice::Restart ? kes::Record() : history.update);
    save("kes_restart", history.restart);
}
void events(const DiagnosticsRequest& request, DiagnosticsReport* result) {
    const wchar_t* paths[] = {L"", L"System", L"Application",
        L"Microsoft-Windows-Windows Defender/Operational", L"Kaspersky Event Log"};
    if (request.channel() < 1 || request.channel() > 4) return;
    const auto channel = request.channel();
    const auto interval = policy::days(request.days());
    result->set_channel(channel); result->set_days(interval);
    // Numeric-only query parameters; never execute a peer-supplied XPath or channel path.
    std::wstring filter = L"*[System[TimeCreated[timediff(@SystemTime) <= " +
        std::to_wstring(interval * 86400000ULL) + L"]";
    if (channel <= 2 || channel == 4) filter += L" and (Level=1 or Level=2 or Level=3)";
    if (channel == 3) filter += L" and (Level=1 or Level=2 or Level=3 or EventID=1116 or EventID=1117 or EventID=5000 or EventID=5001)";
    if (request.before_record()) filter += L" and EventRecordID < " + std::to_wstring(request.before_record());
    filter += L"]]";
    EventHandle query_handle(EvtQuery(nullptr, paths[channel], filter.c_str(), EvtQueryChannelPath | EvtQueryReverseDirection));
    if (!query_handle.value) {
        result->set_status(DiagnosticsReport::UNAVAILABLE);
        result->set_note("Channel unavailable or access denied, Windows error " + std::to_string(GetLastError())); return;
    }
    EventHandle log(EvtOpenLog(nullptr, paths[channel], EvtOpenChannelPath));
    if (log.value) {
        EVT_VARIANT v{}; DWORD used = 0;
        if (EvtGetLogInfo(log.value, EvtLogOldestRecordNumber, sizeof(v), &v, &used) &&
            v.Type == EvtVarTypeUInt64) result->set_oldest_record(v.UInt64Val);
    }
    EventHandle context(EvtCreateRenderContext(0, nullptr, EvtRenderContextSystem));
    if (!context.value) { result->set_status(DiagnosticsReport::UNAVAILABLE); return; }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
    // Publisher metadata belongs to this query and is released on return.
    // Page size bounds the number of handles even for disjoint providers.
    std::map<std::wstring,EventHandle> publishers;
    uint32_t i = 0;
    while (i <= policy::limit(request.limit())) {
        if (std::chrono::steady_clock::now() >= deadline) {
            result->set_more(true);
            if (!result->events_size()) result->set_status(DiagnosticsReport::UNAVAILABLE);
            result->set_note("Event query time budget reached; retained events are partial");
            break;
        }
        EVT_HANDLE raw = nullptr; DWORD count = 0;
        if (!EvtNext(query_handle.value, 1, &raw, 200, 0, &count)) {
            const DWORD error = GetLastError();
            if (error == ERROR_TIMEOUT) {
                // A slow native provider may need more than one 200 ms wait. Retry only
                // inside the eight-second source budget, without a hot spin or losing rows.
                Sleep(10);
                continue;
            }
            if (error != ERROR_NO_MORE_ITEMS) {
                result->set_status(DiagnosticsReport::UNAVAILABLE);
                result->set_more(true);
                result->set_note("Partial event query, Windows error " + std::to_string(error));
            }
            break;
        }
        EventHandle event(raw);
        if (i == policy::limit(request.limit()) || result->ByteSizeLong() > 700000 ||
            std::chrono::steady_clock::now() >= deadline) { result->set_more(true); break; }
        DWORD bytes = 0, props = 0;
        EvtRender(context.value, event.value, EvtRenderEventValues, 0, nullptr, &bytes, &props);
        if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || bytes > 131072) {
            result->set_status(DiagnosticsReport::UNAVAILABLE); result->set_note("Event metadata cannot be rendered"); break;
        }
        std::vector<EVT_VARIANT> buffer((bytes + sizeof(EVT_VARIANT) - 1) / sizeof(EVT_VARIANT));
        if (!EvtRender(context.value, event.value, EvtRenderEventValues, bytes, buffer.data(), &bytes, &props) ||
            props <= EvtSystemEventRecordId) { result->set_status(DiagnosticsReport::UNAVAILABLE); break; }
        const auto* v = buffer.data();
        if (v[EvtSystemEventRecordId].Type != EvtVarTypeUInt64 || v[EvtSystemEventID].Type != EvtVarTypeUInt16 ||
            v[EvtSystemProviderName].Type != EvtVarTypeString) {
            result->set_status(DiagnosticsReport::UNAVAILABLE); result->set_note("Unexpected event field types"); break;
        }
        auto* e = result->add_events();
        e->set_record_id(v[EvtSystemEventRecordId].UInt64Val);
        e->set_event_id(v[EvtSystemEventID].UInt16Val);
        e->set_provider(utf8(v[EvtSystemProviderName].StringVal));
        if (v[EvtSystemLevel].Type == EvtVarTypeByte) e->set_level(v[EvtSystemLevel].ByteVal);
        if (v[EvtSystemTimeCreated].Type == EvtVarTypeFileTime &&
            v[EvtSystemTimeCreated].FileTimeVal >= 116444736000000000ULL)
            e->set_time_utc(static_cast<int64_t>((v[EvtSystemTimeCreated].FileTimeVal - 116444736000000000ULL) / 10000000ULL));
        bool truncated = false;
        const auto* provider=v[EvtSystemProviderName].StringVal;
        if(provider && *provider) {
            auto result_entry=publishers.try_emplace(provider,nullptr);
            auto& metadata=result_entry.first->second;
            if(result_entry.second)metadata.value=EvtOpenPublisherMetadata(nullptr,provider,nullptr,0,0);
            if(metadata.value)e->set_message(eventText(event.value,metadata.value,false,&truncated));
        }
        e->set_xml(eventText(event.value, nullptr, true, &truncated));
        e->set_truncated(truncated);
        if (!result->newest_record()) result->set_newest_record(e->record_id());
        result->set_next_before_record(e->record_id());
        ++i;
    }
    if (result->note().empty()) result->set_note("Only retained matching Windows events are available; absence of events does not prove absence of faults.");
}
} // namespace

proto::system_info::DiagnosticsReport collectWindowsDiagnostics(const proto::system_info::DiagnosticsRequest& request) {
    DiagnosticsReport result;
    result.set_collected_at(now()); result.set_computer_name(base::utf8FromUtf16(base::SysInfo::computerName()));
    result.set_host_version(ASPIA_VERSION_STRING); result.set_channel(request.channel());
    SystemSettings settings;
    const auto modules = settings.diagnosticModules(); result.set_enabled_modules(modules);
    if (!modules || (request.channel() && !(modules & policy::channelModule(request.channel())))) {
        result.set_status(DiagnosticsReport::DISABLED); return result;
    }
    result.set_status(DiagnosticsReport::SUCCESS);
    if (request.channel() == policy::kDiskReviewChannel) {
        collectDiskReview(result.mutable_disk_review(), result.collected_at());
        return result;
    }
    base::win::ScopedCOMInitializer com(base::win::ScopedCOMInitializer::kMTA);
    CoInitializeSecurity(nullptr, -1, nullptr, nullptr, RPC_C_AUTHN_LEVEL_DEFAULT,
                         RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_NONE, nullptr);
    if (request.channel()) { events(request, &result); return result; }
    *result.mutable_inventory() = collectDiagnosticInventory((modules & policy::kDisk) != 0);
    if (modules & policy::kAntivirus) {
        antivirus(&result);
        kesNotifications(&result, modules, request.days());
    }
    if (modules & policy::kSystem) {
        windowsUpdateRestart(&result);
        check(&result, "system_uptime", DiagnosticCheck::OK, "")->set_value(GetTickCount64() / 1000);
        result.add_event_channels(1);
    }
    if (modules & policy::kApplication) result.add_event_channels(2);
    if (modules & policy::kThreats) {
        const wchar_t* optional_channels[] = {L"Microsoft-Windows-Windows Defender/Operational", L"Kaspersky Event Log"};
        for (int i = 0; i < 2; ++i) {
            EventHandle channel(EvtOpenChannelConfig(nullptr, optional_channels[i], 0));
            if (channel.value) result.add_event_channels(3 + i);
        }
        bool found = false;
        for (const auto channel : result.event_channels()) if (channel >= 3) found = true;
        if (!found) check(&result, "antivirus_events", DiagnosticCheck::UNKNOWN,
            "No supported dedicated antivirus event channel is available. Other products may publish to Application; enable that source separately.");
    }
    if (modules & policy::kDisk) {
        disk(&result, settings.diagnosticDiskPercent());
        const auto status = readCleanupStatus();
        const auto outcome = static_cast<uint32_t>(status.outcome);
        const bool enabled = settings.automaticCleanupEnabled();
        const auto state = !enabled ? DiagnosticCheck::DISABLED :
            status.outcome == CleanupStatus::Outcome::FAILED ? DiagnosticCheck::WARNING :
            status.outcome == CleanupStatus::Outcome::COMPLETED || status.outcome == CleanupStatus::Outcome::PARTIAL ? DiagnosticCheck::OK : DiagnosticCheck::UNKNOWN;
        auto* c = check(&result, "cleanup", state, "enabled=" + std::to_string(enabled ? 1 : 0) +
            ";outcome=" + std::to_string(outcome) + ";deleted=" + std::to_string(status.deleted) +
            ";skipped=" + std::to_string(status.skipped) + ";error=" + std::to_string(status.windows_error));
        c->set_value(status.removed_bytes);
        c->set_total(status.completed_at > 0 ? static_cast<uint64_t>(status.completed_at) : 0);
        c->set_maximum(status.attempted_at > 0 ? static_cast<uint64_t>(status.attempted_at) : 0);
    }
    if (modules & policy::kShadows) shadows(&result, settings.diagnosticShadowDays());
    return result;
}
} // namespace host
