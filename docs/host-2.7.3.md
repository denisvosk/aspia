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
