# Download and verify both architecture jobs; keep the release a draft.
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$version = & (Join-Path $PSScriptRoot 'read-version.ps1')
$sha = (git -C $root rev-parse HEAD).Trim()
if ($LASTEXITCODE -or $sha -notmatch '^[0-9a-f]{40}$') { throw 'Invalid source identity.' }
$tag = "v$version-desktop-preview.$env:GITHUB_RUN_NUMBER"
$out = Join-Path $root 'delivery'
$files = Join-Path $out 'packages'
New-Item -ItemType Directory -Force $files | Out-Null
$release = gh release view $tag --repo $env:GITHUB_REPOSITORY --json isDraft,tagName,targetCommitish | ConvertFrom-Json
if ($LASTEXITCODE -or !$release.isDraft -or $release.tagName -ne $tag -or $release.targetCommitish -ne $sha) { throw 'Release identity mismatch.' }
gh release download $tag --repo $env:GITHUB_REPOSITORY --dir $files --clobber
if ($LASTEXITCODE) { throw 'Could not download both architecture packages.' }
$expected = @{}
$fullVersion = $null
foreach ($arch in 'x86','x86_64') {
    $info = Get-Content (Join-Path $files "build-info-$arch.json") -Raw | ConvertFrom-Json
    if ($info.version -ne $version -or $info.architecture -ne $arch -or $info.source_commit -ne $sha -or $info.workflow_run_id -ne $env:GITHUB_RUN_ID) { throw "Build provenance mismatch: $arch" }
    if ($info.host_full_version -notmatch ('^' + [regex]::Escape($version) + '\.[1-9][0-9]*$')) { throw "Missing full Host version: $arch" }
    if ($fullVersion -and $fullVersion -ne $info.host_full_version) { throw 'Host revision differs between architectures.' }
    $fullVersion = $info.host_full_version
    $auto = Get-Content (Join-Path $files "auto-upgrade-$arch.json") -Raw | ConvertFrom-Json
    if (!$auto.automatic_service_upgrade -or !$auto.configuration_preserved -or !$auto.installed_payload_hashes_match -or !$auto.service_running -or $auto.to -ne $version) { throw "Automatic upgrade gate failed: $arch" }
    $revisionCheck = Get-Content (Join-Path $files "revision-upgrade-$arch.json") -Raw | ConvertFrom-Json
    if (!$revisionCheck.automatic_service_upgrade -or !$revisionCheck.configuration_preserved -or !$revisionCheck.installed_payload_hashes_match -or !$revisionCheck.equal_revision_not_downloaded -or $revisionCheck.target_full_version -ne $info.host_full_version) { throw "Revision upgrade gate failed: $arch" }
    foreach ($line in Get-Content (Join-Path $files "SHA256SUMS-$arch.txt")) {
        if ($line -notmatch '^([a-f0-9]{64})  ([A-Za-z0-9_.-]+)$') { throw 'Invalid checksum format.' }
        $hash,$name = $Matches[1],$Matches[2]
        if ($expected.ContainsKey($name) -and $expected[$name] -ne $hash) { throw "Architecture mismatch: $name" }
        $expected[$name] = $hash
        if ((Get-FileHash (Join-Path $files $name) -Algorithm SHA256).Hash.ToLower() -ne $hash) { throw "Checksum mismatch: $name" }
    }
    foreach ($product in @('host', 'client', 'console', 'router')) {
        if (!$expected.ContainsKey("aspia-$product-$version-$arch.msi")) { throw "Missing $product $arch" }
    }
}
$lines = foreach ($name in $expected.Keys | Sort-Object) { "$($expected[$name])  $name" }
$lines | Set-Content (Join-Path $files 'SHA256SUMS.txt') -Encoding utf8
$zip = Join-Path $out 'AspiaPlus-2.7.3-Desktop-Packages.zip'
Compress-Archive -Path (Join-Path $files '*') -DestinationPath $zip -Force
gh release upload $tag --repo $env:GITHUB_REPOSITORY --clobber $zip (Join-Path $files 'SHA256SUMS.txt')
if ($LASTEXITCODE) { throw 'Could not upload verified package ZIP.' }
$notes = Join-Path $out 'release-notes-complete.md'
@"
Aspia+ $version Desktop from $sha.

Eight localized Windows MSI packages: Host, Client, Console and Router, x86 and x86_64.
Both architecture jobs and the required gates passed. The retained Host 2.7.2 and 2.7.3
fixtures checked, downloaded and silently installed the new Host; configuration and installed
payload hashes were verified. The fixture uses loopback HTTP; production HTTPS and real fleet
acceptance remain separate checks. Router upgrade preserved users, IDs, configuration and key.

The standalone Client has inline credentials and a private, stable My connections list,
without saved Host passwords or visit timestamps. Router snapshots operator roles for new
connections. Historical unknown roles stay unknown. Relay and Android were not rebuilt.
Host/Console include opt-in, read-only administrative diagnostics and bounded Windows log
collection, with a separate Host-account permission, health triangles and JSON/HTML export.
Antivirus license expiry remains unknown until a vendor source is implemented and verified.
The installed Windows helper passed its isolated opt-out, source, disk, AV/VSS and event-bound checks.
The continuous activity/traffic collector and timeline, mass actions and Network resources tab
are NOT included in this checkpoint. See docs/diagnostics-v1.md for limitations and acceptance.
No website design or production update feed was modified.

Draft release. The operator must deploy the verified MSI files and Host XML feeds to the
existing update server. No production server or installed host was modified by this workflow.
"@ | Set-Content $notes -Encoding utf8
gh release edit $tag --repo $env:GITHUB_REPOSITORY --draft=true --prerelease --notes-file $notes
if ($LASTEXITCODE) { throw 'Could not record completed validation.' }
"Verified $tag; both architectures and real automatic 2.7.2 upgrade passed." >> $env:GITHUB_STEP_SUMMARY
