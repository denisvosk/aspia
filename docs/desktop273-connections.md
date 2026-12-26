# Aspia+ 2.7.3: Client connection form and Router role snapshots

Source checkpoint based on desktop commit `143e6b7e0c4e2e1d0777ebdddc00c3fa0e8977f3`.
This document describes implemented source changes, not a claim that MSI or interactive tests passed.

## Standalone Windows Client

- One main form contains Host ID/address, Host username and password. Filled credentials do not
  open a second authorization dialog. Initial connection progress/errors stay in the main form;
  Cancel stops that attempt. Established session windows retain their existing behavior.
- The normal session selector, settings gear and application menus remain available.
- **My connections** is a selectable list below the form. Selecting a row fills ID and username,
  empties the password and focuses it (a migrated entry without a username focuses username first).
- Entries have no timestamps, counts or last-used ordering. Reconnecting neither duplicates nor
  moves a row. New entries are saved only after successful authentication, when saving is enabled.
- Host passwords are never part of the saved entry or QSettings serialization. Password input is
  cleared when an attempt starts, a target/user changes, or a saved entry is selected.
- List entries contain only scope (Router endpoint/account or direct), address, Host username and
  one-time-password mode. The existing Router credential/settings mechanism is unchanged.
- Same Host IDs under different Router endpoints/accounts stay separate. Direct entries are
  independent of Router choice. Legacy address-only entries are imported once, without guessing
  a username. All data stays under the current Windows user's existing Client settings profile.
- Remove deletes one point; the menu can clear the entire list. The maximum is 50 points. A full
  list never silently discards saved points; connecting still works and displays a saving notice.
- Width is resizable. List height grows to six visible rows, then scrolls vertically. Long rows
  elide with the full text in a tooltip. Height is also reduced for a smaller available screen.
- One-time passwords remain supported for Router Host IDs. Normal Host username/password login,
  direct addresses, all session types, and Console's existing credential flow remain supported.
- No automatic online polling or visit tracking is added to the standalone Client.

## Router, Host and Console

The version stays **2.7.3**, with a Git revision in the fourth component as before.

Router now snapshots the authenticated account's allowed-session bits, derives the operator role,
and includes that role in its Host-only connection offer. The offer metadata is removed before the
Client receives its offer. Relay binaries do not need changes. This metadata is not a substitute
for Host authentication or a new permission to access monitoring data.

The existing Router audit store adds a role column to grants and verified identities in a
transactional, additive migration. Old rows and old grants remain **unknown**, even for an account
named Admin. Incoming Host role/name claims are discarded when saving a Router audit record;
Router resolves identity and role from its own grant table. A subsequent account change or grant
cannot rewrite an already correlated session's role. The snapshot describes the account at Router
authentication time, not a live privilege check or immediate-revocation implementation.

New Hosts retain the trusted Host-offer snapshot on the accepted channel for future local history.
Old Hosts can still echo their existing audit grant, allowing the new Router to enrich that audit
with the stored role. Old Router/direct connections have unknown role. Console's existing session
journal displays a **Role at connection** column; unknown records are not retroactively classified.

## Validation and release gate

Executed in the source workspace:

- Production saved-point policy compiled with g++ and passed its standalone regression test:
  scope separation, duplicate/stable ordering, removal, bounded size/no silent eviction,
  input validation and one-time-password mode.
- Existing release-helper suite: 10 passed, 1 skipped because protoc is unavailable locally.
- Form widget-reference/translation XML checks, workflow YAML parsing and `git diff --check` passed.

Prepared but **not yet executed**:

- Qt QSettings round-trip and field whitelist tests; new form and SessionWindow syntax/moc/uic gate.
- Real Protobuf/SQLite role tests: spoofed claims ignored, role changes cannot rewrite a session,
  old-schema migration, legacy unknown role, new grants surviving Router restart.
- Windows x86/x64 build, MSI extraction/hashes, Router 2.7.0 data-preserving upgrade, Host legacy
  upgrade and real service-timer auto-update from both 2.7.2 and the retained 2.7.3 fixture.

`.github/workflows/desktop273.yml` runs only on its explicit build-request marker in the feature
branch or manual dispatch. The marker is intentionally absent from this checkpoint. It produces
eight MSI packages (Host/Client/Console/Router, two architectures), sources and verified hashes in
a draft release. Temporary delivery/failed-candidate artifacts expire after two days. Existing
dependency caches may be restored; no duplicate cache save is added by this workflow.

Interactive acceptance is still required: correct/wrong password, Enter/Tab, cancel while
connecting, two simultaneous sessions, close during authentication, one-time password, direct
address, saved points under different Routers, removal/restart, 1/6/50 rows, resize and high DPI.

This checkpoint does **not** contain the monitoring collector/timeline. It does not alter Android,
Relay, the existing download site's design, or any production update feed.
