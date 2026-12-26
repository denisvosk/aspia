# Network resources tab — Windows servers

User-confirmed environment: Windows / Windows Server file servers.

Goal: find which workstation has a file open under a given network account, including when one account is shared by several workstations. Secondary use: export server/account mappings to Excel. No passwords or credential blobs are required.

Separate **Network resources** tab with two clearly distinct views:

1. **Open files**: actual server-side SMB handles, collected on demand on the file server. Columns: server, file/share, network account, client computer/address, correlated Aspia entry/ID, observation time. Search by account, server, file or workstation. Refresh / Go to computer / Export XLSX.
2. **Configured connections**: client-side mappings/saved server-account metadata, labelled connected/saved/unknown. Saved entries do not prove an active connection or an open file. Scope and Windows user context must be explicit; service SYSTEM's CurrentUser is not the employee. Persist/export target name, user name and source only; never credential secret fields.

Existing source foundation: `host/system_info.cc::fillOpenFilesInfo`, `base/net/open_files_enumerator.cc` and `proto/system_info.proto::OpenFiles` already expose server-local file ID, path, network user and lock count via NetFileEnum. They do **not** include the client machine identity; do not invent that from the user name.

For supported Windows servers, [Get-SmbOpenFile / MSFT_SmbOpenFile](https://learn.microsoft.com/en-us/powershell/module/smbshare/get-smbopenfile) supplies ClientComputerName, ClientUserName, file and session identifiers. Prefer the native CIM source in an isolated read-only helper rather than launching arbitrary PowerShell. Detect unsupported servers explicitly; legacy NetFileEnum remains partial data, not full attribution.

Query each configured file server once; do not query it from every workstation. Use an explicitly authorized Host account on that server or a separately configured authenticated management connector. Being a router admin does not automatically confer file-server administration rights.

Correlate returned address/name with dated Aspia inventory. NAT, VPN, DHCP changes, duplicate names and shared accounts can make the match ambiguous; show candidates/unknown instead of assigning a file to the wrong PC. An open handle does not necessarily prove active editing or an exclusive lock.

XLSX report: one row per observed handle/mapping, explicit source, timestamp, coverage and unavailable servers/workstations; filterable header. Preserve account strings as text and protect formula interpretation. Never embed credentials. No force-close or disconnect button in the initial release.

Status: design/backlog only. This tab and XLSX export are not part of the current diagnostics source increment.
