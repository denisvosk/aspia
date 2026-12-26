# Administrative operations — agreed design, not executable functionality

The first diagnostic increment is read-only. Keep checklist marks in the address book as operator notes; do not silently reuse old marks as a destructive-operation selection.

Proposed standard operations:

| Operation | Initial boundary |
|---|---|
| Refresh status / collect diagnostics | Read-only; bounded scope, duration and output |
| Update Aspia Host | Existing trusted update pipeline; report actual installed full version |
| Lock desktops | Explicit target sessions, including console/RDP; report no logged-in session separately |
| Restart / shut down | Show target list, warning, delay; graceful default, separately authorized force |
| Clear approved temporary files | Preview eligible bytes, age policy, only approved folders, skip open files and reparse points; ETLLogs separately opt-in |
| Restart a service | Administrator-maintained allowlist, dependencies and stop/start deadlines |
| Check / install certificates | Exact computer/user store and thumbprint, verify new certificate before separately authorized removal of old one |
| Run a PowerShell recipe | Versioned reviewed recipe, explicit identity and parameters; never assume arbitrary scripts support dry-run or rollback |

Never clean `Windows\\Installer` by age or duplicate filename. Deleting shared VSS snapshots, resizing shared VSS storage, resetting networks, terminating processes and disabling antivirus are not routine cleanup actions.

Server-enforced controls needed before any write operation ships:

* A separate Host permission, independent from remote desktop and diagnostics; local administrator enables the module.
* Concrete target preview and confirmation, first one pilot PC, then a small bounded batch. Stop scheduling on failures; operator cancellation stops queued work. Already executed work may not be reversible.
* Job identity and deduplication, freshness/expiry, reconnect-safe status retrieval; do not blindly retry destructive work. On crash between side effect and result persistence report uncertain execution instead of claiming exactly-once guarantees.
* A durable audit record of initiator, approved targets, recipe/version, identity, start/end, result and bounded/redacted stdout/stderr. No passwords, private keys or activation codes in commands/logs/repository.
* SYSTEM can handle machine-level work while desktops are locked. CurrentUser certificate stores/settings require the intended user's context, not the service's own profile. Interactive dialogs/UAC prompts are not a viable unattended execution model.
* Emergency actions still have explicit scope and authorization; they must not silently disconnect every administrator or destroy unsaved work through a stale selection.

Antivirus licensing: universal UI and adapter contract, vendor-specific documented read-only data sources. Initially unknown where unsupported. Supported expiry dates should include product, observation time, active vs reserve license and remaining days; never collect the license key itself.
