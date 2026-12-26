# Aspia+ 2.7.3: administrative diagnostics and monitoring

This checkpoint builds Host, Console and Router for Windows x86 and x86_64.
The standalone Client hotfix 2.7.3.4925 is a separate delivery. Relay, Android,
clipboard behavior, website layout and the production update feed are unchanged.

## Deployment and access

Update Router first, then Console and Host. The existing transport and ports are
used. An old Router or a direct connection cannot authorize diagnostic/monitoring
reads. Ordinary remote desktop access remains compatible with older components.

Administrative reads require normal Host authentication with System information
session rights **and** current Router administrator authorization. Router issues a
Host-only opaque grant bound to the authenticated account and Host connection;
Host revalidates it through its authenticated Router channel before collection and
before delivery. Disabling/demoting/deleting the Router account invalidates access.
A claimed Client role or a Host administrator password alone does not grant access.
The extra per-Host-account diagnostic permission checkbox has been removed.
Already received Console archives are locally owned records, not authorization to
retrieve more data. Administrators should protect their Windows profile and address book.

Diagnostics sources default on on first policy migration/install. Saving the Host
Diagnostics tab records an explicit source policy; later upgrades preserve source
opt-outs. Weekly cleanup is a separate opt-in setting and defaults off.

## Console layout

The left group tree stays visible for Computers, Diagnostics and Statistics. The
right workspace changes with the selected tool; details are below its computer list.
The first computer-name column remains visible during horizontal scrolling. The
main contextual toolbar contains text-labelled controls for the active tool only.

Computers adds optional lock/state, idle time, CPU, RAM, network receive/send and
Windows user columns. Monitoring starts with an explicit toggle; refresh interval
is adjustable, initially 30 seconds. Data time and failed/stale results are visible.
Lock state and recent input are different signals. Network traffic is shown
separately and is not evidence that a person is working.

Diagnostics shows system disk free space, antivirus status, license availability,
event group counts and collection status per computer. Warning icons use their
own column. Below are grouped/chronological events, fixed disks and collection details.
Event interpretation distinguishes known mappings from an unknown cause. Repeated
records can be grouped; raw XML is formatted/collapsible. JSON/HTML exports retain
source status and bounds. Antivirus licensing is unknown unless the product
exposes a supported source; generic Windows Security Center does not provide it.

Statistics has one aligned time axis, fixed computer names and 64-pixel tracks.
Past is left, current time is right. Input observations, network rates and remote
sessions have separate bands. Administrative Router sessions use a distinct color;
unknown roles/ends remain distinguishable. Pan with drag/Shift+wheel and zoom with
Ctrl+wheel or the scale selector. Day/week/month controls determine the history
range. Missing samples are gaps, never fabricated inactivity. These are technical
observations, not measured productivity or a complete account of a person's work.

## Collection and storage bounds

Host samples lightweight native counters every five seconds in one lower-priority
worker. Keyboard/mouse monitoring records idle timing only, obtained inside the
Windows user session through existing authenticated local IPC. No keys, window
names, document contents, destinations or packet payloads are recorded.

Minute records contain observed/input bit masks, CPU average/peak, RAM and network
byte deltas/peaks. Event records mark session logon/logoff/lock/unlock, sleep/wake,
Host service start/stop and accepted remote sessions. An OS boot is marked only
when observed close to system startup; a service restart is not labelled a reboot.
Abrupt power loss or missing events cannot prove the exact shutdown time/reason.
Physical connected Ethernet/Wi-Fi traffic includes LAN and Internet; virtual/VPN
interfaces are excluded to avoid duplicate totals. This is not Internet-only
attribution or per-process traffic accounting.

Host history is under `%ProgramData%\AspiaMonitoring`, restricted to SYSTEM and
Administrators. Independent framed binary records are protected with Windows DPAPI
under the service identity. Headers contain sequence/time/length and corruption
checks; corruption can be skipped without reading the whole log as text. These
checks detect damage; DPAPI and ACLs provide protection. No custom cryptography.

History rotates by segment (about 2 MiB), with **35 days / 128 MiB** limits, whichever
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

## Optional weekly cleanup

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

## Validation and limits

Required gates include storage recovery/rotation/independent-reader tests, Router
authorization policy tests, monitoring model tests, diagnostic grouping and escaping,
synthetic Windows cleanup tests, native counters/DPAPI smoke, localized MSI extraction
and hash comparison, Router/Host upgrade preservation, automatic Host 2.7.2 upgrade,
and same-2.7.3 revision upgrade with equal-revision no-repeat checks.

Local/offscreen UI and automated tests do not replace interactive acceptance on
Windows 7/10/11, a multi-user terminal server and real fleet networks. CI release
metadata states which gates passed; no interactive acceptance is claimed merely
because a package compiled. Before fleet deployment, check a representative Host,
Router role revocation, two separate Consoles, restart/cache restore and stale data.

Not included: VSS creation/scheduling/browser, arbitrary or mass remote commands,
SMART/temperature/process monitoring, Internet-only traffic accounting, external
service probes, mobile monitoring, clipboard/session bridging or website redesign.
