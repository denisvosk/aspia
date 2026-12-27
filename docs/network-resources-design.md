# Network resources — workstation collection

Current implementation collects outgoing network file/folder handles in local Windows
processes, inside a disposable bounded helper. No file-server enumeration or remote
server administrative credentials. No file content read, original handle close or
file deletion. Legacy CLOSE_FILE requests are rejected.

Rows belong directly to the queried workstation. Show UNC server/path, Windows
process owner, program and PID. Saved network logins and active mappings are separate
metadata from logged-on user sessions; credential secrets are never inspected/sent.
Server filters derive from observed paths and account targets. IP/hostname aliases
are not guessed. Old Host server-side rows are suppressed by the new Console.

Native system handle enumeration is a compatibility-sensitive API. Driver blocking,
protected processes and enumeration limits yield partial observations. Memory-mapped
or already-closed documents may be absent although visible in an application. A local
handle does not prove a live server handle or diagnose a disconnected/stale handle.
Test real Word/Excel/Explorer UNC scenarios on Windows 7 and 10 before broad rollout.
