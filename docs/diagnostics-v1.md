# Administrative diagnostics — development checkpoint

Status: source prototype on `feature/monitoring-273`; no Windows package or desktop acceptance is implied by this document. Production 2.7.3.4918 is unchanged.

## Included in this increment

* Host settings: six independent opt-in sources, all off by default: antivirus status, antivirus events, OS volume free space, VSS status, System events, Application events. Config keys: `DiagnosticModules`, `DiagnosticDiskPercent` (default 10), `DiagnosticShadowDays` (default 3).
* A separate persistent Host-account flag `DIAGNOSTICS_READ` plus the existing System Information permission. A Router administrator role, a user called Admin, or a one-time password alone grants nothing. The new permission does not remove older System Information capabilities that an account already has.
* Existing authenticated System Information transport, additive protobuf fields, category `diagnostics.v1`; no new port or credentials in report files.
* Recheck account permission and enabled sources before collection and before delivery. The helper has no client-supplied executable, path, shell command, XPath or WQL query.
* A disposable helper inside a kill-on-close job with an inherited-handle allowlist, lower priority, one process-wide collector at a time, 30-second lifetime, 256 MiB process-memory cap and 1 MiB result cap. Native Windows calls do not run on the Host network thread.
* Windows Security Center: registered protection state, aggregate fallback on Windows 7. Inactive Defender does not produce an unprotected alert if another registered antivirus is active and current. Security Center is dynamically loaded by absolute system path so a Windows Server without wscapi.dll can still start Host. Windows Server or failed/unsupported queries produce **unknown**, not healthy.
* The Windows volume's actual free/total bytes; existing VSS snapshots and shared storage limits via read-only WMI. No snapshot creation/deletion/resize or restore is implemented here.
* Fixed native Windows event sources, bounded to 1–35 days, 1–100 records per page, 8 KiB each of message/XML. Source/provider, event ID, record ID, level and UTC timestamp are preserved. System/Application return warnings and errors; Defender includes detection/action events. Optional vendor-specific channels are advertised only when available. Other antivirus products may publish to Application. This is not universal coverage of all vendor threat databases.
* Console: one narrow health column; warning/critical triangles open an embedded Diagnostics tab for the selected book group. Snapshot and event details, source/ID/text filter, safe provider-specific diagnostic suggestions, group JSON/HTML exports. Recommendations never execute commands or claim to prove a root cause.
* At most two remote requests concurrently; explicit Stop; 20-second connect and 35-second request deadlines; two busy retries; 4 MiB per Host and 32 MiB per collection/cache caps. Optional timer defaults to 15 minutes, minimum 5, and starts disabled. Older history pagination is manual, with an overall 20-page continuation cap per Host.

## Important limits and unfinished work

The new source has **not** passed native Windows or Qt compilation in the current sandbox. The local portable authorization/bounds/provider-rule test passed. Qt serialization/export tests and UI compilation are wired into the cheap pre-Windows CI gate. An isolated installed-Windows-worker smoke was added for opt-out, source denial, full version, disk, AV/VSS status, event bounds and unchanged/restored test settings; it has not run yet. Windows packaging and Host upgrade tests remain mandatory.

This diagnostic increment reads existing Windows logs. It **does not** implement the planned encrypted cyclic activity/CPU/network history, timeline or uninterrupted server collection. Windows controls log retention: a 35-day query cannot recover overwritten events. Older matching history is paginated; repeated quick checks currently fetch a bounded recent subset, not a persistent event-bookmark delta stream. Log-clear/generation-aware incremental synchronization is a follow-up gate before large-scale continuous log monitoring.

Console results are currently held only for the open book/session, capped at 32 MiB with oldest-result eviction. There is no silent disk archive; an administrator explicitly exports a report. Offline attempts retain earlier successful observations with their original collection timestamps. Missing events, stale observations and unavailable sources must never be interpreted as a healthy computer. An antivirus detection in a historical event is not proof of a currently active infection; action event 1117 is not automatically successful remediation.

Security Center does **not** expose antivirus license expiry. The initial license check is explicitly unknown. A read-only vendor adapter must be verified for the actual products and versions before expiry can be reported. Do not infer licensing from enabled protection, inspect arbitrary registry internals, or include keys/activation codes in exported reports.

No automatic remediation, cleanup, mass execution, VSS changes, remote shutdown or ransomware process termination is included. New diagnostics should first be enabled on one pilot PC; this feature branch must not be advertised through the production update feed until native tests and interactive acceptance pass.

## Existing projects evaluated

* [osquery](https://github.com/osquery/osquery): SQL-oriented OS instrumentation and extension framework. Useful reference for schemas and collection semantics; a separately managed runtime is excessive for this first native Qt increment. Its own license file offers Apache-2.0 or GPL-2.0-only; no code was copied into this increment.
* [Velociraptor](https://github.com/Velocidex/velociraptor): centralized forensic collection and query platform. Useful for investigation workflows, but not a drop-in widget or small monitoring library; engine/artifact licenses must be evaluated separately before reuse. No artifacts or engine code were copied.
* [Windows classic samples](https://github.com/microsoft/Windows-classic-samples) and the documented [Windows Event Log API](https://learn.microsoft.com/en-us/windows/win32/wes/windows-event-log-functions): native foundations. This increment uses the APIs directly and adapts Aspia's existing isolated inventory-helper pattern.

## Multiple consoles

Diagnostic reads do not consume, acknowledge, clear or otherwise mark native Windows events.
Each request carries its own reverse cursor; there is no global "already delivered" cursor on
Host, Router or Relay. Independent consoles may request overlapping periods and receive the
same retained events. A busy response is temporary contention, not delivery to another reader.
The Windows smoke rereads an event through an independent helper when matching events exist.
Two actual concurrent consoles still require interactive acceptance after native CI.

For the future cyclic telemetry store, retention must depend only on the configured local
age/size policy, never on any Console acknowledgement. Each Console owns its local resume
cursor scoped to Host identity and log generation/source; a copied address-book GUID must not
turn those into a shared consumer cursor. Return retained bounds and explicit gaps after
rotation/reset, and make repeated reads idempotent. Offline Consoles can retrieve only the
history still retained; no promise of unlimited retention.

## Acceptance checklist

1. Existing Host user and one-time account denied; enabled diagnostic user with System Information allowed; revoked/disabled user denied on later requests and delivery.
2. Missing source, old Host, inaccessible WMI, slow provider and network loss produce bounded explicit failure without freezing remote control.
3. Defender inactive + active third-party antivirus, no registered antivirus, unknown vendor state, Win7 fallback and Windows Server unknown handling.
4. Non-C: Windows volume, no snapshots, old snapshots, partial VSS query, storage GUID association, no VSS mutation.
5. Large event records, missing message DLLs, log rollover/clear during pagination, empty log, unknown provider using a known ID, XML/HTML-like event text.
6. Stop while connecting, stop during native query, book close with queued callbacks, changing groups, cache budget, aliases/inherited Host credentials, denied/offline/stale rows in export.
7. Confirm real Host versions and same-version MSI upgrade behavior using existing gates. No automatic production rollout from a green prototype build.
