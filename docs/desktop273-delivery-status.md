# Desktop 2.7.3 delivery status

## Shipped checkpoint: 2.7.3.4923

Run 51965965022 passed Windows x86/x64 packaging and the retained Host automatic
upgrade gates. This is a PARTIAL delivery of the agreed administrative console,
not the completed monitoring release. A green build does not establish feature
completeness or interactive acceptance.

Included: the standalone Client saved-points form; opt-in read-only administrative
diagnostics; bounded Windows event queries; Console JSON/HTML report export;
Router role snapshots. Diagnostics requires both enabled Host sources and explicit
Host-account diagnostic/System Information permissions.

## Reported UI defects: source fixes, not yet packaged

- Unicode separators in BOM-less C++ sources could be interpreted using the Windows
  compiler's source code page. Replace them with Unicode escapes.
- Diagnostic report translations used an unrecognized translation wrapper.
  Reproduction with lupdate marked the existing Russian Diagnostics entries vanished.
  Use direct QCoreApplication::translate calls so lupdate preserves the context.
- A repeated denied request falsely claimed to display previous observations.
  Retain/cache-label only an earlier SUCCESS page, keeping its collection timestamp.
- Explain the separate account permissions in denied-response details.
- Label migrated ID-only Client entries as having no saved username.

Local validation: lupdate/lrelease preserve the required Russian messages; modified
literal-bearing C++ files are ASCII-safe; diff whitespace checks pass. Regression
cases for repeated refusal and retained successful observations were added to the
existing C++ report test suite; native compilation/execution remains pending.
The automatic update timer, protocol, account permissions and production feeds
are unchanged. No Windows build is requested by this source commit.

## Agreed functionality still to implement and accept

| Area | Required result | Status in 4923 |
| --- | --- | --- |
| Main computer table | Compact lock/unlock indicator, idle age, optional Windows username, frozen computer-name column | Missing |
| Live monitoring | Toolbar toggle and configurable refresh including 30 seconds; optional traffic/resource columns; lightweight counters independent of expensive event/WMI queries | Missing |
| Host history | Bounded local append-only cyclic records, events plus timing summaries, recoverable chunks, established OS data protection | Missing |
| Synchronization | Incremental pages with independent Console cursors; reads never consume records; explicit retention gaps | Missing for activity history |
| Statistics | Scrollable/zoomable timeline per computer; activity, network traffic, remote-session intervals/roles, login/lock, boot/shutdown events | Missing |
| Reports | Day/week/month summaries with daily detail and explicit missing coverage | Missing for activity history |
| Local Host VSS administration | List disks/snapshots; open a selected snapshot with administrative access; configure per-disk schedules and storage limits | Missing; diagnostics only reads status |

Main monitoring stays in the existing table; only historical statistics gets its
own tab. Android monitoring, site probes and WinDivert remain out of scope.
VSS management is a separate elevated administrative area, not an unprivileged
file browser. Use an OS-managed service/task identity without storing an administrator
password. Reducing a storage limit can delete existing snapshots and needs an explicit
preview/confirmation in that UI. Existing snapshots must never be silently deleted.

Before calling a later package the completed monitoring release, demonstrate the
agreed UI and test two independent Consoles, an offline Host, retention rotation,
weak connections and real native Windows behavior. Record implemented and missing
features in the release response itself, not only inside the archive.
