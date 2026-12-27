# Bounded Windows Host cleanup

The Diagnostics tab retains its source checkboxes. Diagnostic source defaults migrate to
enabled under the verified Router-administrator policy; saving the sources records
`DiagnosticPolicyVersion=1`, so subsequent explicit opt-outs survive upgrades.

`AutomaticCleanupEnabled` is **true when the setting is absent** (new installation or an
older Host without this setting). An explicitly saved false remains false on every upgrade;
malformed saved values fail closed. No installer deletion hook is used. The running Host
service checks within a minute, then no more than once per seven days. Missed runs are attempted when the
service is running again. Turning it off interrupts an active helper within approximately
one second (apart from an in-progress kernel filesystem operation).

## Fixed scope

Only these two Windows-resolved local roots are eligible:

* `%ProgramData%\Microsoft\Diagnosis\ETLLogs`
* the system Windows directory's `Temp` subdirectory

The helper accepts no path, command or file mask from a client. It runs only as LocalSystem
and rechecks the local enable flag. A file must have creation, last-write and metadata-change
timestamps at least seven days old. Unknown or future timestamps are ineligible. Each file
is opened exclusively, checked through that handle and deleted through the same handle.
Open files, directories, hardlinks, reparse points, read-only/system/offline files are skipped.
All parent directories are pinned without write/delete sharing; path resolution must agree
with the final handle name. Directory trees containing junctions are not traversed.

Windows Installer, user profile Temp directories, snapshots, event-log databases and
arbitrary folders are outside this policy. No folder is deleted, ownership changed or file
attribute forcibly cleared.

## Resource and scheduling limits

A low-priority child of `aspia_host_service.exe --cleanup-worker` performs deletion inside
a kill-on-close job. No handles are inherited. One global cleanup mutex prevents overlapping
jobs. The scan deadline is 20 seconds and the controlling process deadline is 30 seconds,
with a 128 MiB helper memory limit. A pass visits at most 20,000 entries, deletes at most
4,096 files and 64 GiB of logical file data, traverses at most 256 child directories and
12 nested levels. Reaching a limit produces a partial result. Remaining files wait until
the next weekly pass; the helper does not loop immediately to empty a large tree.

The last attempt is persisted **before** any deletion in a fixed 64-byte registry value
under `HKLM\SOFTWARE\Aspia\HostCleanup`, restricted to SYSTEM and Administrators. Both
architectures use the same registry view. The background task never rewrites `host.json`.
If status persistence fails, deletion does not begin. Clock rollback does not trigger an
extra run. Failed launches back off for at least one hour.

Host settings and administrative diagnostics show the last result and deletion/skip counts.
Reported byte totals are logical sizes of deleted files, not a measurement of physically
reclaimed space. An interrupted helper has incomplete counters and must not claim that
zero files were deleted. The final summary replaces the previous summary; it is not an
unbounded per-file journal.

## Verification

* Portable `ci/cleanup-policy-test.cc` checks weekly scheduling, rollback, file age,
  creation/metadata times, future/unknown dates, hardlinks and exclusion flags.
* Native `ci/cleanup-windows-test.cc` exercises actual Windows handles, old/new/open/read-only
  files, hardlinks, file/directory reparse points, a redirected root and exhausted budgets.
  It operates only in a fresh private temporary test tree. It does not enable production
  cleanup, invoke the production worker or touch either system cleanup root.
* Windows filesystem tests must run elevated (for test symbolic links). Production helper
  isolation, local setting opt-in, service stop, reparse-race resistance and one pilot
  machine still require native release validation; a portable policy pass alone is not
  sufficient evidence that system cleanup is ready to enable fleet-wide.

## Administrative manual cleanup

`cleanup.v1` is an additive SystemInfo request with a single boolean `run`, never a path.
Both status reads and runs require current Router administrator confirmation plus the
normal authenticated Host SystemInfo permission. Manual runs also require the local cleanup
setting to be enabled. They bypass only the weekly schedule; all age, filesystem, resource,
mutex and opt-out rules above remain in force. Per-session requests are rate limited and
there is no queue. The same isolated helper runs at low priority. Disconnecting the session
cancels its helper; disabling cleanup stops it within roughly one second. Status and
logical deletion counts are returned. The authenticated Router operator, Host login,
session identifier and result are written to the Host service log; no passwords or raw
file contents are logged. Returned status is reauthorized before delivery.
