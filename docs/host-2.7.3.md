# Aspia+ 2.7.3: Host automatic update and Console status

Owner-requested maintenance release based on desktop Preview 27
(`c4d98e817af279bd3afabb3cb57464d1f8f0d845`). Build Host and Console for
Windows x86 and x64 only. Router Preview 27 and Relay 2.7 remain installed.

- Host's binary and MSI version become 2.7.3 so existing 2.7.2 update checkers
  recognize a newer version without changing the installed checker first.
- Console gains **Host version**, reported by the Host binary itself. It is
  not the Console version or a negotiated protocol version. Hosts which do
  not report it show No data. Direct-IP probes do not provide these details.
- The last received computer name is retained in the address book for
  offline entries and across saving/reopening. A changed name marks the
  book modified; save it to retain the observation. Names are associated
  with the entry's address/ID. Live IP/session/version fields are cleared
  when the computer is offline; a cached name does not imply online status.
- The new HostStatus field is forward-compatible through Preview 27 Router's
  protobuf parse/copy/serialize path. No further Router update is required.

The update endpoint must return an XML `update` with version `2.7.3` and an
absolute HTTPS URL for the MSI of the requesting Host's own architecture.
Generate the bytes with `ci/update_metadata.py`: the metadata transport must
retain its final NUL byte for the installed 2.7.2 RapidXML reader. Do not strip
it with a text editor. The retained service trace confirmed that unterminated
responses can be rejected with `Invalid XML ... expected <` after prior MSI
upgrade state. The 2.7.3 reader now owns and terminates its parsing buffer.
Only machines already configured for that endpoint with automatic checks
enabled can update automatically. A higher MSI version does not change
other computers' update settings. The existing daily check waits until at
least 24 hours after LastUpdateCheck, inspected by a five-minute timer.
The old service performs a silent MSI install; the remote session may drop.

CI keeps the existing Linux audit/wire and Windows CTest gates, verifies
localized MSI contents, retains the 2.7.0/2.7.1 upgrade tests, and adds a real
2.7.2 service timer -> download -> silent installation -> service restart
test against a loopback HTTP fixture on disposable Windows runners. This
fixture does not test the operator's production HTTPS certificate. No TLS
verification bypass is added. Interactive fleet acceptance remains separate.

Draft release assets and the prepared update kit do not deploy themselves.
No production address, credentials, config or private key is committed here.
The existing website design must be preserved when updating download links.


## LAN address correction (preview.3)

Host status now includes only connected physical Ethernet/Wi-Fi interfaces with
preferred, non-expired IPv4 addresses. Disconnected, virtual, VPN, loopback and
169.254/16 link-local addresses are excluded. No DHCP requirement: static LAN
addresses are retained. Multiple eligible physical interfaces remain visible.
Console also suppresses link-local/loopback addresses reported by older Hosts.
Protocol and Router are unchanged. Version remains 2.7.3 by request; a Host
already on 2.7.3 will not discover this same-version replacement automatically.
Hosts on 2.7.2 can upgrade normally.


## Full Host version in status

Host now reports kCurrentFullVersion (all four components, e.g. 2.7.3.4915)
through the existing host_version string. The current Console already renders
that string without truncation; Router and Console need no update. The revision
comes from git rev-list --count HEAD, exactly as in the application's About box.
Previously built Hosts cannot expose the missing revision in this status field.
This maintenance delivery builds and packages Host only, for x86 and x64.
Base MSI and update version remains 2.7.3. Already installed 2.7.3 requires a
manual same-version upgrade; 2.7.2 automatic upgrades retain their existing gate.


## Revision-aware Host updates

The Host service compares the server version to its full installed version and
sends all four components in update requests. The manual update dialog also
compares and shows full versions. Publish full numeric versions in Host XML,
retain the legacy trailing NUL, keep the MSI basename stable, and append
?build=REVISION to the download URL to distinguish cached downloads.
The XML revision must match the packaged service binary; publish MSI before XML.
A retained short-version Host can migrate automatically via the full-version
feed. The replacement no longer downloads the same or older revision.
CI validates retained 2.7.2 and 2.7.3 preview.3 upgrades and one subsequent check
against the same full version. This supersedes the earlier manual-update note.
