# Download and verify both architecture jobs; keep the release a draft.
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$version = & (Join-Path $PSScriptRoot 'read-version.ps1')
$sha = (git -C $root rev-parse HEAD).Trim()
if ($LASTEXITCODE -or $sha -notmatch '^[0-9a-f]{40}$') { throw 'Invalid source identity.' }
$tag = "v$version-host-console-preview.$env:GITHUB_RUN_NUMBER"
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
    foreach ($product in @('host')) {
        if (!$expected.ContainsKey("aspia-$product-$version-$arch.msi")) { throw "Missing $product $arch" }
    }
}
$lines = foreach ($name in $expected.Keys | Sort-Object) { "$($expected[$name])  $name" }
$lines | Set-Content (Join-Path $files 'SHA256SUMS.txt') -Encoding utf8
$zip = Join-Path $out 'AspiaPlus-2.7.3-Host-Packages.zip'
Compress-Archive -Path (Join-Path $files '*') -DestinationPath $zip -Force
gh release upload $tag --repo $env:GITHUB_REPOSITORY --clobber $zip (Join-Path $files 'SHA256SUMS.txt')
if ($LASTEXITCODE) { throw 'Could not upload verified package ZIP.' }
$notes = Join-Path $out 'release-notes-complete.md'
@"
Aspia+ $version Host from $sha.

Both Windows architectures and all required CI gates passed. Two localized Host MSI packages.
The retained 2.7.2 Host automatically checked, downloaded and silently installed this Host,
using its real service timer on an isolated runner. Configuration was preserved, installed
binary hashes matched and the service restarted. The fixture used loopback HTTP; production
HTTPS and real fleet acceptance are separate checks. Existing 2.7.0/2.7.1 upgrade checks passed.

Console displays the Host's own reported version and retains the last computer name in a
saved address book for offline entries. Existing Preview 27 Router remains compatible.
Console, Router, Relay, Client and Android are not rebuilt. Website design is unchanged.

Draft release. The operator must deploy the verified MSI files and Host XML feeds to the
existing update server. No production server or installed host was modified by this workflow.
"@ | Set-Content $notes -Encoding utf8
gh release edit $tag --repo $env:GITHUB_REPOSITORY --draft=true --prerelease --notes-file $notes
if ($LASTEXITCODE) { throw 'Could not record completed validation.' }
"Verified $tag; both architectures and real automatic 2.7.2 upgrade passed." >> $env:GITHUB_STEP_SUMMARY
