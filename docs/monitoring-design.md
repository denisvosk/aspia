# Windows monitoring: agreed scope and implementation handoff

Status: Host collection, journal transport, Console timeline and application traffic
reports are implemented in the Windows branch. Mobile monitoring is
excluded. Keep current remote-desktop behavior and Windows 7 compatibility. All components remain
on the 2.7.3 line with increasing fourth-component revision numbers.

## Architecture

1. Host collects locally while Console is absent. Lightweight counters are sampled approximately
   every five seconds into RAM; minute aggregates and events are written by a bounded IO worker.
2. Console separately requests current snapshots and incremental history through an authenticated
   existing Aspia connection. No new listening port or Relay change is planned. Every reader has
   its own durable journal-ID/sequence cursor; retries deduplicate and never delete Host history.
3. Router's new role snapshot distinguishes an authenticated Router administrator from an ordinary
   account at connection time. Older/direct/unverified sessions remain unknown. Router and Relay
   do not become a new telemetry store. The pre-existing session audit remains in place.
4. New monitoring access must have an explicit server-side authorization check after Host login.
   Do not trust a client-supplied role, a username spelled Admin, a display name, or historical
   audit metadata as a permission. Resolve the exact permission/UI migration before enabling reads.
5. Console saves its own archive. With neither Console nor an always-on collector running, there
   is no central archive; offline phases are reconciled on the next authenticated pull within
   Host retention. A future collector can reuse the same incremental API without changing retention.

## Metrics and meaning

- Per interactive Windows session: sampled input/observation bitmasks and idle age. Last-input APIs
  are session-specific: sample inside the user-session agent, not the LocalSystem service desktop.
- CPU mean/peak, RAM used; active adapter RX/TX byte deltas and maximum five-second rate per minute.
- C: free/total space approximately every five minutes, including measurement age.
- Events: login/logout, lock/unlock, boot, orderly shutdown, requested restart, unclean shutdown,
  sleep/wake, Host update, accepted Aspia remote session start/end.
- Unknown/unobserved time is a gap, never fabricated inactivity. Injected remote input can count.
  Input records contain no keystrokes, mouse positions, screenshots or browsing history.
  Application monitoring is a separate ETW feature described below.
- Input is not proof of a person's presence/productivity; reading or a conference can have no input.
  NIC counters cover all network traffic. ETW provides a separate directional breakdown.
  No payload inspection, blocking or WinDivert is needed for this report.
- Event logs may distinguish a requested restart from later boot after shutdown. Do not infer a
  restart reason from a short outage, or classify a connection failure as a powered-off computer.

## Statistics synchronization

A timeline archive belongs to the Windows profile, endpoint and Host/Router
usernames. Attach matching pages before the group poll. A current Router admin
sign-in may unlock saved points and events without a reachable Host. Never
populate live metrics from disk. Ignore callbacks for changed groups, credentials
and revoked scopes. A failed connection is distinct from an explicit denial.

Persist the journal ID, lower time bound and sequence with the corresponding
compressed pages. Only the last piece of a split page carries the final cursor.
Drain accepted writes on normal close. Keep the existing time bound on reconnect
even if Day now starts later (subject to 35-day local retention). On widening,
retain a known sequence interval and request the missing prefix and new tail.
Skip the interval only for a matching journal and valid bounds. The fields are
optional: legacy Hosts may replay records and Console deduplicates by sequence.
Do not advance a durable cursor past a failed write.

## Finding a busy PC and application

- Under **Computers / Monitoring**, sort on WAN receive or send, then hover to see
  independent leaders by PID (including process start time in the internal grouping).
  LAN and other private subnets have their own columns. The toolbar estimates
  group WAN in decimal Mbit/s, excluding stale, missing and incomplete results;
  duplicate endpoint keys count once. This is not a synchronized router counter.
- Columns and leaders use the last completed ETW interval (about 5 seconds),
  not the time between Console polls. Only a live request ranks PIDs. A tooltip
  compares this with up to 12 intervals weighted by observed time (about 1 min).
  Only counters are retained for comparison; adapter changes and gaps reset
  that window. No process enumeration or new sampling timer is added.
  No names or PIDs from this live response enter the Console archive.
- **Statistics / Application traffic** reads only the selected machine. It uses
  an independent authenticated request on open, selection, period change or
  manual refresh. The local table sorts on raw byte counts. Total includes WAN,
  LAN and other private networks, both directions. Bars use the largest visible
  row for the chosen metric. Filtering and sorting do not contact the Host.
- Last five minutes: only completed intervals in RAM, up to 64 samples with 64
  EXEs per sample. Today, 7 and 30 local calendar days include the current
  partial day. Each interval belongs to the day of its end. Daily totals use
  up to 256 case-folded EXE basenames, each up to 112 UTF-8 bytes. Identical
  names merge even across versions and paths. These are traffic groups, not
  verified publisher identities. Overflow and unattributed bytes have their own
  rows. Only selected tracks have a minute-by-minute history.
- Daily storage is separate from the main journal: 30 rotating DPAPI-protected
  slots of at most 64 KiB each, saved about every five minutes and at day change
  or clean shutdown. A crash can lose the unsaved interval. Old slot generations
  are ignored. The Host reduces the selected period before sending at most 256
  named rows plus overflow and unresolved (64 KiB message limit).
- Application attribution requires Host catalog permission. Old Hosts do not
  supply these reports. SMB can appear as System. Only physical Ethernet and
  Wi-Fi addresses are classified. A private server reached via a site router
  can appear under Other; a VPN on the PC may expose only the outer tunnel.
  Browser totals cannot identify an individual tab, website or document.
  Traffic volume alone cannot diagnose latency, packet loss or malicious activity.

## Binary local history

Use a versioned framed binary container with existing Protobuf payloads, not JSON per sample.
Independent bounded blocks carry markers, header/body lengths, journal identity/sequence, UTC range,
boot identity/monotonic duration and integrity information. Validate all lengths before allocation.
Recovery must find intact later blocks after damage and ignore a truncated final block. Corruption
framing/checksums are not confidentiality or authentication.

Protect independent blocks with Windows DPAPI under the Host service identity, with a restricted
data-directory ACL. Avoid machine-wide DPAPI scope. Do not invent encryption. Host decrypts only
after authorization and sends records through Aspia's established protected channel. Console stores
its own protected archive. Raw Host ciphertext is not intended to be copied to another machine as
an export. Local administrators controlling the Host are not excluded by this protection.

Host retention target: **90 days, at most 128 MiB including journal/index/temp overhead**. Rotate at day
boundaries or 2 MiB segments, delete whole oldest segments. Sparse metadata/index and incremental
reads must avoid reading or rewriting a month's log on every sample. Periodic buffered flush, bounded
queue and a separate IO worker; disk-full suspends writes without stalling remote control. Include
visible gaps and resume information. Keep sequence monotonic across service/OS restarts; use a new
journal identity after reset. Clock corrections must not break elapsed-time accounting or retention.

Before release: test truncated writes, corrupt block/header/length, later-block recovery, index
rebuild, cursor retry/dedup, oldest-retained cursor loss, retention with clock rollback, disk full,
multiple readers and authorization denial. Measure actual encrypted sizes and CPU/IO overhead.

## Console current view

Keep optional columns in the existing address-book table. Freeze the friendly computer-name column
on horizontal scroll. A toolbar monitoring toggle and refresh spinner control current polling;
default five seconds, bounded concurrency and transfer rates, staggered requests. Preserve existing
column visibility/order/width settings and show stale values with age.

Compact session lock/unlock indicator, idle age, optional Windows user, CPU/RAM/C: free and RX/TX.
Color may indicate recent input, but lock state and input inactivity remain distinct concepts.
No separate live-monitoring tab. No uncontrolled background polling from the simple Client.

## Statistics tab and reports

History has its own Console tab. Fixed computer names/IDs at left, one shared time scale across rows;
drag to pan, Ctrl-wheel zoom at pointer, hour/day/week/month presets, range control and crosshair.

- Upper strip: green observed input/activity periods; configurable gap-joining threshold (default
  five minutes, alternatives 2/10/15). Raw masks remain available to recalculate. Do not automatically
  append the entire inactivity threshold to the final input when a long gap follows.
- Remote-session strip: blue verified Router administrator, purple ordinary verified account,
  gray dashed unknown. Colored outlines/light fills stay readable on white; icons/text distinguish
  roles as well. Parallel connections have separate subtracks. An open idle session is not activity.
- Lower strip: orange network graph, distinguish RX and TX; optional logarithmic scale so large LAN
  transfers do not flatten smaller traffic. Label units and the scale explicitly.
- Event marks: login/open lock, lock/closed lock, logout/power-off, boot/restart and abnormal shutdown
  use distinct symbols and tooltips in addition to green/red/gray/blue. Aggregate markers at broad
  zoom; show exact timestamps/values and coverage in a detail area in the same tab.
- Separate management report/export: day/week/month totals with daily detail, estimated input
  periods, gaps/coverage, network totals and restart events. No employee ranking or productivity score.

## Related outstanding acceptance

Android Mobile 16's editor keyboard-inset fix was built on `fix/mobile16-book-editor`
(run 51796014365, successful); real-phone acceptance is still needed. Do not add monitoring there
or rebuild it merely for this Windows work. Existing site design and revision-aware Host updating
must remain unchanged when the new Windows packages are eventually deployed.


## Added diagnostic checkpoint and separate follow-ups

See `diagnostics-v1.md` for the opt-in read-only Host/Console diagnostic source increment
and its explicit limitations. It does not implement this document's continuous activity/
network history or timeline. Production MSI builds remain separate from source progress.
See `admin-operations-backlog.md` for guarded mass operations and `network-resources-design.md`
for the Windows-server Open files / Configured connections tab and planned XLSX export.

Multiple Consoles are independent readers. A Console's download/acknowledgement never removes
or marks Host telemetry as globally consumed. Per-Console local bookmarks include Host identity,
source and log generation; Host retention is exclusively age/size based. Signal explicit gaps
when an offline Console requests records that have already rotated out.
