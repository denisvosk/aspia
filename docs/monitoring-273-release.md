# Aspia+ 2.7.3: next test release

This source checkpoint targets Host, Console and Router for Windows x86 and x86_64.
Windows builds, installed-package checks and interactive acceptance are still required;
the changes below are not a statement that those checks have already passed.
The standalone Client hotfix 2.7.3.4925 is a separate delivery. Relay, Android,
clipboard behavior, website layout and the production update feed are unchanged.

## Deployment and access

The compatibility floor for ordinary connections is Aspia 2.7.0. Router, Relay,
Host, Client and Console must remain independently upgradable. Upgrading Router
first is only a recommendation for enabling new monitoring features. The
existing transport and ports are used. An old Router or a direct connection cannot authorize diagnostic/monitoring
reads. The Router maintenance compatibility fix negotiates the advertised 2.7
protocol version for older 2.7 peers without granting new permissions. Version-selection
helper tests cover this rule; opening Router management with an actual old 2.7.2
Console still needs Windows acceptance. Compatibility across other version families
is not claimed.

Additive changes only: keep old message fields, types, enum numbers and defaults.
Enable new behavior only after support has been established. Missing authorization
is never a positive grant. The wire test runs offline against the 16 original
schema files in `ci/compat-270` (upstream-2.7, commit
`488a77e13dc0c0ee07e4a6838e6ae400ae0c1c7f`). Do not regenerate them from HEAD.
Run `python ci/test-live-status-wire.py` with grpcio-tools installed.

Wire checks do not replace mixed-version acceptance. Test each old/new
Router + Relay pairing with both Host versions, from both standalone Client and
Console versions. Verify registration, same ID after reconnect, status, relay
connection, first frame, input, disconnect and refused password. Also open Router
management in the old Console. Unsupported monitoring must leave ordinary
desktop access usable. Use a test address book and check old entries after saving.

Administrative reads require normal Host authentication with System information
session rights **and** current Router administrator authorization. Router issues a
Host-only opaque grant bound to the authenticated account and Host connection;
Host revalidates it through its authenticated Router channel before collection and
before delivery. Disabling/demoting/deleting the Router account invalidates access.
A claimed Client role or a Host administrator password alone does not grant access.
The extra per-Host-account diagnostic permission checkbox has been removed.
Saved Console history and inventory are scoped to the Router account. Inventory
still needs its own fresh authorization. Statistics can also open saved timeline
pages for an unreachable PC after a fresh Router administrator login for the
matching address book group. This only unlocks previously received local data;
it does not authorize Host requests or provide current readings. Direct targets
and a cold start with both Host and Router unavailable still require verification.
An explicit monitoring denial clears that scope; archive generations prevent
revoked pages from reappearing after restart. Windows caches
use DPAPI. Legacy plaintext inventory caches are not imported; their files are retained
because that format does not identify an account owner. Previously exported reports
cannot be recalled. Protect the Windows profile and address book.

Diagnostics sources default on on first policy migration/install. Saving the Host
Diagnostics tab records an explicit source policy; later upgrades preserve source
opt-outs. Weekly cleanup defaults on when no saved setting exists; explicit off choices remain off.

## Console layout

Computers is permanent. Diagnostics, Statistics, Network resources and Network diagnostics open from
the Tools menu as closable tabs. The left group tree stays visible for every tool;
its width and the splitter position are restored after restarting the Console. The
right workspace changes with the selected tool; details are below its computer list.
The first computer-name column remains visible during horizontal scrolling. The
main contextual toolbar contains text-labelled controls for the active tool only.

Computers adds optional lock/state, idle time, CPU, RAM, network receive/send and
Windows user columns. Monitoring starts with an explicit toggle; refresh interval
is adjustable from one second, initially 30 seconds. Open/closed lock icons show
desktop state, with elapsed time since an observed transition; unknown transition
times are not invented. Data time and failed/stale results are visible.
The activity column advances time since the last observed input while the sample is fresh, and shows inactivity after ten minutes. Unavailable or stale input is shown as no data. Lock state and recent input are different signals. Network traffic is shown
separately and is not evidence that a person is working.

Diagnostics shows CPU model, physical cores/threads, installed RAM, Windows version
and architecture, as well as system disk, size/free space, antivirus status, license availability,
event group counts and collection status per computer. Warning icons use their
own column. Below are grouped/chronological events, fixed disks and collection details.
Event interpretation distinguishes known mappings from an unknown cause. Repeated
records can be grouped; event filters stay inside the Events area. Raw XML is
formatted/collapsible. Disks use table rows with separate Disk, Fill, Size and Free
cells: the fill bar has occupied and empty portions and turns red at low space.
Volume labels and media type are included. SSD/HDD requires verified physical-volume
mapping; unknown and multi-disk layouts are not guessed.
Sizes use familiar MB/GB/TB labels. JSON/HTML exports retain
source status and bounds. Antivirus licensing is unknown unless the product
exposes a supported source; generic Windows Security Center does not provide it.

Statistics uses one Console time axis and fixed Computer / ID / Activity columns.
Double-click a row or use Connect in the context menu, even if the Computers list
has no current selection. The selected session type and address-book settings apply.
Activity shows hh:mm:ss of observed five-second input slots in the visible range.
Click the heading to sort, highest first; unknown values stay last either way.
Intervals are clipped and merged before counting. Hover to see observation coverage.

The vertical wheel scrolls computers over both names and tracks at any zoom.
Shift+wheel pans time (up for later, down for earlier). Horizontal scrolling
and dragging also pan time.
Ctrl+wheel zooms smoothly around the pointer from one minute to the selected
history horizon. Day/week/month and scale presets still jump directly.
Alt+wheel or the height slider changes track height (26–112 px, default 32).
The −/+ buttons step by 8 px and repeat while held. Click the pixel value to
restore 32 px. The controls keep the selected track in view when it is visible.
Pink vertical markers show observed clock steps; the pink band marks sampled
periods with a clock offset of at least 30 seconds. Hover for both readings.
Clock changes below the graph lists the selected computer's changes in view.
Input observations, network rates and remote sessions have separate bands.
Administrative Router sessions use a distinct color; unknown roles/ends remain
distinguishable. The selected computer has larger summary figures below the tracks; its
additional network-detail graph is collapsed initially. Missing samples are gaps,
never fabricated inactivity. These are technical
observations, not measured productivity or a complete account of a person's work.

## Network resources

Refresh list requests a new local network-handle scan on each online or unknown
workstation in the selected group, starting with the selected computer. There is
no recurring file scan, server-side enumeration or handle closure. A previous
result is a dated observation, not proof that the file is still open.

Switching groups does not restart or redirect the original sweep. Stop cancels it.
The Console keeps a bounded in-memory cache per address book (32 MiB cost budget).
The current group's results, selection, search and server filter are restored on
return. The visible list and matrix export use the current group only. Results
are removed on denied access, changed connection credentials or directory removal.
A transport failure leaves the prior snapshot labeled with its original receipt.

An updated Host can serve consecutive pages from one scan to the same authenticated
operator, with fresh authorization checks per page. The continuation expires after
two minutes or the final page. Local file-server account names may be reused for
up to five minutes, independently of files. Windows logon/logoff invalidates this
cache. Refresh files and accounts bypasses it. Older Hosts retain legacy paging.
No credentials or file contents are persisted by this cache.

Diagnostics displays the inventory as soon as it arrives, with event logs explicitly
marked as loading. Event channels retain their limits. The interval between request
starts includes collection time, with no trailing delay after a computer finishes.

## Network diagnostics

The separate closable tab provides link type/speed, local addresses, gateway/server
ping and packet loss, LAN receive/send and download from the configured update server.
Settings can be inherited from the group or set for one computer. Parameter refresh
does not transfer test files. Tests are explicit and sequential, for selected computers
or the displayed list; Stop, closing or hiding the tab cancels its request and queue.
CSV and HTML reports preserve sources, timestamps and partial/unavailable outcomes.
The zoomable map represents known subnets and logical connections, not discovered
switch ports or physical wiring.

LAN tests use one accessible file server in the active physical IPv4 subnet, using
the logged-on Windows user's permissions. A preferred UNC share or known share mapping
may supply the candidate. DFS and routed/WAN fallbacks are excluded. Test data uses a
unique create-new file under Aspia-NetTest with delete-on-close; transfer work is bounded
to about three seconds and 256 MiB per direction. Readback is unbuffered and checked.
This measures the SMB/storage path, not an isolated theoretical link capacity.

The optional Internet test downloads network-test.bin from the Host's configured
custom HTTPS update server, at most 32 MiB/10 seconds, without a third-party service,
redirect or authentication fallback. A local destination is labelled local. No upload
test is claimed. The server asset generator is in ops/network-test; production website
content has not been deployed by this change.

## Host update and shadow copies

The computer context menu can request Update Host. The command accepts no remote URL,
file path or installer options: it uses the Host's configured server and normal MSI
update flow. A manual request works when automatic updates are disabled without
changing that preference. Manual downloads require verified HTTPS. The package is
staged in protected ProgramData/AspiaHostUpdates, created exclusively and held against
replacement through installation. Status distinguishes transfer, installer completion
and a version confirmed after reconnect. The mutating command is never replayed on
reconnect. Closing its status window does not cancel an accepted installation.

**Windows clock during manual updates.** Keep the Router computer's clock accurate.
When an administrator clicks Update and the Host accepts a new update, the Host
compares its clock with the authenticated Router's UTC before the first HTTPS
request. It corrects differences over five seconds in either direction, preserving
the time zone. The correction remains in effect even if the installed version is
current or the update fails. Opening the dialog, polling, reconnecting, requesting
an already active update and scheduled updates do not set the clock.

The Console reports the clock result separately from the update. If Router time
is missing, invalid or over five seconds old, or Windows refuses the correction,
the Host still tries the configured server with normal HTTPS validation.
The Host must already have this change for a correction to take place. A newer
Console alone cannot correct the clock on a legacy Host. Older Consoles can
trigger the same manual update but do not display the clock result.

Diagnostics includes a Shadow copies tab that opens management for the selected PC.
It lists copies and per-volume shared storage usage/limit, supports Create now and an
Aspia-owned daily local-time schedule. Disabling the schedule preserves existing copies
and does not modify Windows or other software's tasks. The task lives under
\Aspia\ShadowCopies\{volume-guid}. Read-back accepts both the legacy Aspia URI
and the path returned by Windows, verifying the markers, account, action and
trigger. An unverified task cannot be replaced or deleted. Check the displayed
stage and HRESULT; a missing task is a distinct state. The storage limit is
independent; reducing it can remove older copies, including Windows copies.

The local Host menu/tray also opens Shadow copies with Windows administrator/UAC and
the configured Host settings password. A selected client-accessible copy can be opened
read-only in Explorer via the local @GMT share or a protected fallback link.
The fallback message gives the SMB stage and Win32 error. Remote requests cannot invoke that
local browse action. Remote listing and changes require current Router administrator
authorization plus the authenticated Host account's System information permission.
VSS is local recovery history and does not replace a separate backup.

## Router user session counters

The Router Users list adds last successful desktop session, total in the retained
journal and the last 30 days. Only confirmed desktop-control/view sessions count;
monitoring, file transfer and failed attempts do not. Identity is the authenticated
Router login attached to the audit record, never a caller-provided display name.
The tooltip states the source and first retained record. History is associated with
the login name: renamed/reused accounts do not have a guaranteed continuous identity.
An unavailable journal or old Router displays unknown rather than invented zeroes.

## Collection and storage bounds

Host samples lightweight native counters every five seconds in one lower-priority
worker. Keyboard/mouse monitoring records idle timing only, obtained inside the
Windows user session through existing authenticated local IPC. No keys, window
names, document contents, destinations or packet payloads are recorded.

Minute records contain observed/input bit masks, CPU average/peak, RAM and network
byte deltas/peaks. Event records mark session logon/logoff/lock/unlock, sleep/wake,
Host service start/stop, observed Windows shutdown and accepted remote sessions.
The shutdown marker does not distinguish power-off from restart. An OS boot is marked only
when observed close to system startup; a service restart is not labelled a reboot.
Abrupt power loss or missing events cannot prove the exact shutdown time/reason.
A clock change marker compares consecutive UTC readings against Windows uptime
while the Host service is running (step of at least 30 seconds in either direction).
It records both readings and the estimated step, not who changed the time or why.
The chart uses elapsed time from service start and keeps the original system time.
Only records from the current service run can be aligned to the Console when the
Host already started with incorrect time. A reboot or service gap is not a clock event.
Older Hosts support receipt-based freshness but cannot supply clock markers.
Updated Routers include their UTC timestamp with successful administrative
checks. Host pairs this with uptime, estimates only within the prior ten seconds
or the next five minutes, and discards it on disconnect. The diagnostic overview
uses paired readings at delivery. The clock-offset column identifies Router or
Console; for an older Router or absent reference, the Console uses receipt time.
Older Hosts report collection rather than delivery time. All offsets are estimates;
check the reference clock and allow for transit delay. Monitoring never queries
external NTP servers or adjusts the OS clock. Differences over five minutes are highlighted in red.
The timeline stays in Console coordinates regardless of the comparison source;
a pink band is accompanied by the first observed Host reading if space permits.
Idle time uses elapsed ticks, independent of Host wall-clock and Router changes.

Physical connected Ethernet/Wi-Fi traffic includes LAN and Internet; virtual/VPN
interfaces are excluded to avoid duplicate totals. These adapter totals remain
the source for the live rates and the detailed graph.

Host Settings → Diagnostics → Measure LAN and Internet traffic (ETW) is **on by
default** in the standard build. An explicit saved choice wins on upgrade. The
trace aggregates TCP/UDP bytes on the workstation. No packet content, endpoints,
usernames or process identifiers are included in the traffic log. LAN means
on-link by physical interface prefix. WAN estimates public
peers. Other private subnets are separate (not proof of a VPN). Tunnelling, proxies,
protocol overhead, offload and ETW loss can cause differences from adapter totals.
On Windows 7 an occupied kernel logger prevents this optional trace from starting.
Existing trace sessions are never taken over. Turning the counter off leaves the
normal adapter counters and service health measurements available.

Host Settings → Diagnostics → Record traffic for remote access tools is a separate
opt-in, effective only with the counter on. The live view and JSON count observed
traffic for six families: AnyDesk, RustDesk, TeamViewer, RuDesktop, Kontur and
RuDesk. Process names and embedded version strings are hints, not verified
publishers or proof of a remote session. A silent process need not be reported.
No process snapshot walk is needed for ETW attribution. Short-lived or protected
processes and unresolved PID generations can leave gaps.

Console → Statistics → Network applications collects a single pool from the
whole open address book, including subgroups. It uses the existing Router admin
check, two concurrent requests at most and a 90 s refresh while the list is open.
A group switch does not discard it. Host → Diagnostics → Allow Console to
manage application tracks defaults on with ETW. An explicit local opt-out
is respected. The separate tools checkbox controls the Host diagnostic log.

Select an application and click Record on all PCs. Six recognized remote tool
families are available before discovery. Other programs use case-folded original
EXE names (fallback: file name); this can group unrelated files of the same name.
Expand for versions, exact SHA-256, machines, paths and PIDs. Full digests merge
identical files. Use an exact build for ambiguous names. There are up to 48
name rules and 48 build rules in addition to the six families. Names, PE fields
and categories are not verified publishers. Windows/background is a view filter.
The worker uses a bounded queue and 128 MiB hash limit; snapshots are bounded
to 384 entries and 60 KiB per PC. Totals replace earlier readings, never sum
multiple polls. Earlier entries kept in memory have no stale PID or byte counts.
Paths and PIDs are excluded from the meter JSON and archive.

The rule is saved in Console user settings for this saved book and Router account
(unsaved book: session only). Keep the book open for delivery to offline Hosts:
online notification or a retry sweep every five minutes. The status tooltip lists
per-PC acknowledgements. Hosts save selectors under the protected monitoring
directory using DPAPI and atomic replacement; recording continues without Console.
Uncheck everything and apply to clear. The latest accepted selection wins.
Older Hosts never get a persistent write. An older Console cannot replace a
persistent rule with a legacy 24-hour lease. Local disable pauses recording.
Statistics → Application tracks follows the selected PC and visible time window.
Completed minutes carry up to 32 build/family tracks with five-second activity
bits; late metadata is only backfilled within the still-open minute. A missing
line is not proof of inactivity. Keep-alives and updates count too.

The normal build uses transfer event PIDs. The separate x64 WinDivert pilot
matches packets to locally observed TCP tuples or unambiguous UDP bindings.
The tools are not a second source of bytes to add to LAN/WAN. Neither build
blocks, redirects, injects traffic or records packet contents.

Console → Diagnostics → select one machine → Host log (JSON). This uses the
existing administrative monitoring permission and does not trigger a fleet
scan. The last 360 samples (about 30 minutes) live in bounded memory; up to
three hours of minute aggregates come from the protected journal, within a
256-record read and 240 KiB response budget. Older data and gaps are possible
after a restart. The two resolutions overlap. Use meter_samples for peaks,
minute_samples for trends, and tool_traffic for per-family time series.
Do not interpret missing readings as zero, or add the current reading again.
An individual log includes no list of other running programs.

Host CPU is a percentage of machine capacity for the service, including the
ETW thread. The separate pilot helper has its own CPU and working set. Compare
the same workload with and without the collector using service, helper and
system CPU; driver/kernel overhead cannot be isolated by summing processes.
Private bytes differ from resident memory; process I/O also includes non-disk I/O.
The thread count refreshes once per minute. Event losses and buffer counts
are ETW-only. In the WinDivert pilot, unreported driver drops are possible.
The pilot requires Windows 10+ x64 and explicit activation. The pilot MSI
replaces the Host on one test machine and is excluded from the update channel.

In Statistics, LAN and WAN are sortable received + sent byte estimates for the visible
interval. Hover for other private traffic and measured time. Partial minutes are
prorated; a dash means unavailable and * flags known partial data. No backfill.
Test one workstation first: off → on → off, using the same idle, ordinary work and
large SMB copy workloads. Compare Host and total CPU, working set, responsiveness,
copy time, lost samples and whether the session exits on disable. Do not extrapolate
portable classifier benchmarks to Windows trace or disk/network overhead.

Run `.\ci\measure-traffic.ps1 -Seconds 120` in elevated Windows PowerShell 5.1
from the repository root. Set the checkbox manually when prompted. The script
measures Host CPU (percent of machine capacity), total system CPU including Host,
and Host working set. It does not change settings or generate traffic. Repeat the
same workload for each phase and time the copy separately. The last phase leaves
ETW disabled if the prompts are followed.

Host history is under `%ProgramData%\AspiaMonitoring`, restricted to SYSTEM and
Administrators. Independent framed binary records are protected with Windows DPAPI
under the service identity. Headers contain sequence/time/length and corruption
checks; corruption can be skipped without reading the whole log as text. These
checks detect damage; DPAPI and ACLs provide protection. No custom cryptography.

Host history rotates by segment (about 2 MiB), with **90 days / 128 MiB** limits, whichever
is reached first. It appends small blocks rather than rewriting a large text file.
Service startup rebuilds a bounded index. Busy/unavailable storage does not stop
remote desktop service; clients receive an explicit history-gap/unavailable status.

Each Console has an independent cursor and a protected bounded local archive.
Reading never consumes or acknowledges Host history. Multiple Consoles can read
the same records later. Queries page at most 256 records / about 240 KiB, at most
two Hosts concurrently in a Console, with per-Host/request bounds. Large backfills
continue in later sweeps instead of monopolizing all network connections. The
archive is capped across Hosts, so older local history can rotate out before 35 days.
Router and Relay do not store this monitoring history.

### Checking saved history and polling costs

- Console stores compressed, protected pages under its local application data
  directory in `monitor-history`. Limit: **35 days / 128 MiB shared by all PCs**.
  The Archive label and the last saved record time distinguish saved points from
  current readings. Missing records are never interpreted as zero activity.
- After a Console restart or a break in connectivity, refresh continues from
  the saved position. Widening Day to Week or Month fetches missing older data
  and updates. Older Hosts can resend the overlap; Console merges by sequence.
  A replaced journal or gaps can require resynchronization. Program usage
  summaries are separate, on-demand requests to the selected Host.
- Statistics flags **100 MiB** separately for the local archive and selected Host.
  This is a notice, not an eviction trigger. Host log JSON includes
  `monitoring_storage` with total file bytes, history including tracks, daily
  totals, retained timestamps and retained frames from the last 24 hours.
  Check `partial_24h` before interpreting that figure. It is not disk I/O or
  network traffic. Per-application day totals have 30 rotating slots.
- Hover over the Statistics source/status or Computers network summary to check
  polling bytes. The counter covers closed Aspia monitoring connections including
  authentication, not packet headers, retransmissions or other Console tools.
  When Statistics refreshes at least as often, its current counters also serve
  Computers. Faster live polling still works independently.

## Technical logs (Windows)

The temporary aspia directory is separate from the monitoring journal and SQLite
databases. On opening a log, rotate closed .log files by component, oldest first,
reserving one segment for the writer. Defaults per directory: 14 days, 128 files,
32 MiB for Host including its agents, 32 MiB each for Console, Router and Relay,
16 MiB for Client. The normal segment is about 2 MiB. Open files and failed
removals can temporarily exceed the budget. A matching .dmp is subject only
to age, never charged to the log quota. No recursive cleanup or cross-profile scan.
The existing per-application SQLite queues, Router audit, Windows event logs,
30-day program totals and the Console's 35-day local archive are independent.

Console and Client normally log errors and failures. To trace a problem, set
ASPIA_LOG_LEVEL=0 for that process before launch; restore normal logging after
diagnosis. Host retains informational events, including administrator operations.
A directory notification from a sibling audit database no longer triggers a
Host settings reload or reconstruction of session users.

## Weekly and on-demand cleanup

The Host Diagnostics checkbox enables a weekly bounded helper. It considers only
`%ProgramData%\Microsoft\Diagnosis\ETLLogs` and `%Windows%\Temp`, and only files
whose creation, write and change ages are at least seven days. It skips open files,
reparse points, hard links, read-only/system files and deletes no directories.
It never scans Windows Installer, WinSxS, user profiles or arbitrary remote paths.

Bounds are 20 seconds of scan / 30 seconds process lifetime, 20,000 visited entries,
4,096 deletions and 64 GiB logical bytes per attempt. A partial run is reported as
partial; work can continue on the next scheduled attempt. Last attempt, removed
bytes, skipped count and error status are visible. No credentials are placed in a
scheduled task; the existing Host service launches the restricted helper.

The Diagnostics computer context menu can request the same cleanup immediately,
after confirmation. This requires current Router administrator authorization and
an enabled local cleanup checkbox. It bypasses only the weekly due time, not file
selection or resource limits. No arbitrary path or automatic retry is accepted.
Fresh/migrated settings default on only when the cleanup setting is absent; an
existing saved off choice survives updates. Result counts and native errors remain
available without expanding the Host settings page into a long report.

## Validation and limits

Required gates include storage recovery/rotation/independent-reader tests, Router
authorization policy tests, monitoring model tests, diagnostic grouping and escaping,
synthetic Windows cleanup tests, native counters/DPAPI smoke, localized MSI extraction
and hash comparison, Router/Host upgrade preservation, automatic Host 2.7.2 upgrade,
and same-2.7.3 revision upgrade with equal-revision no-repeat checks. The existing
installed diagnostic smoke also runs the native SMB helper with bounded metadata
collection, malformed-close rejection and metadata-filter limits. It creates or
closes no real share/file and is not an acceptance test of authorized file closure.

Local/offscreen UI and automated tests do not replace interactive acceptance on
Windows 7/10/11, a multi-user terminal server and real fleet networks. CI release
metadata states which gates passed; no interactive acceptance is claimed merely
because a package compiled. Before fleet deployment, check a representative Host,
Router role revocation, two separate Consoles, restart/cache restore and stale data.
Also verify old Console Router management, saved cleanup opt-outs, file-server
account coverage, ambiguous workstation matching and an explicitly approved SMB
closure using a disposable file. No fleet rollout is implied by this test release.

New gates include network-result validation/escaping, scoped-cache revocation,
VSS policy and non-mutating native helper tests, update-dispatch lifetime checks and
Router session-counter migration/deduplication tests. Real SMB throughput, VSS creation,
Task Scheduler behavior, UAC/Explorer and remote manual MSI installation still require
Windows acceptance with disposable test data. See admin-tools-security-review.md for
the security review and its limits.

Not included: VSS deletion/storage resizing, arbitrary or mass remote commands,
SMART/temperature/process monitoring, exact Internet billing, external
service probes, mobile monitoring, clipboard/session bridging or website redesign.

## 2.7.3.4941 compatibility fixes

- Host: accept Windows split effective/inherit-only read-execute ACEs on protected shadow-copy browse links. Continue requiring trusted ownership, protected ACLs, effective SYSTEM/Administrators control and read-only access for the selected local user. Native ACL tests cover the reported Windows 7 shape and reject mutation rights and other readers.
- Host: probe shadow-copy creation support in the CLIENT_ACCESSIBLE context used for creation, independently of ALL-context enumeration. Existing Windows/software snapshots remain visible.
- Host/Console: retain the displayed snapshot list after local browse failures, preserve clearing on authorization failure, and report the browse failure stage. Restore Russian translations of the shared shadow-copy window.
- Console: use explicit Unicode/UTF-8 escapes for network-diagnostics separators and correct the Russian Speed label.
- Update Host on the computer whose snapshots will be opened; update Console for its UI fixes. Router behavior is unchanged by this patch. Windows 7 Explorer opening remains a manual acceptance step after installing this build.


## Checkpoint 4944: shadow storage and workstation network handles

- Host/Console: shadow storage limit in GiB or a percentage of the source volume
  (converted to an explicit byte ceiling). The current storage association is kept;
  if none exists, the source volume is used. Reductions require explicit warning
  acknowledgement and can remove snapshots created by any software. Minimum 1 GiB.
- Schedule controls are independent of the creation-capability probe. One verified
  Aspia task per volume, with daily time, optional missed-start catch-up, next/last
  local run time, last result, and explicit task removal preserving snapshots.
  Existing external tasks are not modified; disable old custom scripts manually.
- Local snapshot browsing prefers an existing localhost administrative share with
  exact UTC @GMT timestamp; fallback link names include drive and local snapshot
  date/time. No share is enabled and no existing ACL is weakened.
- Network resources now enumerate outgoing network file/folder handles in local
  workstation processes. Show UNC server/path, process name/PID and Windows user.
  Saved file-server login metadata is independent of observed mappings; passwords
  are not read or sent. No server Host or server administrative access is needed.
- File-server selection/polling and forced-close commands are removed. A new Console
  suppresses old server-side file rows from legacy Hosts and requests a Host update.
- Native handle enumeration is bounded and isolated. A blocked driver yields partial
  data; protected processes, handle churn, closed or memory-mapped documents can be
  missing. This is a point-in-time handle observation, not a document inventory or
  proof of a server-side connection. No content is read and original handles remain open.
- Update both Host and Console. Validate real UNC files on Windows 7/10 before broad
  rollout; automated tests do not establish coverage for all applications/providers.

- Aspia-created copies are marked blue with an explicit Source column; provenance is persisted by snapshot and volume GUID in protected HKLM metadata. Older unmarked copies stay Unknown.
- Limits change only through Save storage limit, never through daily creation or schedule edits. Windows changes are read back on refresh.
- Network parameters, speed samples and the logical map survive group switching in an authentication-scoped bounded memory cache. Ordinary diagnostics keep up to 128 MiB across groups, independently of the 32 MiB collection budget. These caches do not persist across Console restarts.
