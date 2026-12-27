# Assemble only the two verified Console artifacts from this workflow run.
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$version = & (Join-Path $PSScriptRoot 'read-version.ps1')
$sha = (git -C $root rev-parse HEAD).Trim()
if ($LASTEXITCODE -or $sha -notmatch '^[0-9a-f]{40}$') { throw 'Invalid source identity.' }
$revision = (git -C $root rev-list --count HEAD).Trim()
if ($LASTEXITCODE -or $revision -notmatch '^[1-9][0-9]*$') { throw 'Invalid source revision.' }
if ($env:GITHUB_RUN_ID -notmatch '^[1-9][0-9]*$') { throw 'Missing workflow run identity.' }
$fullVersion = "$version.$revision"
$out = Join-Path $root 'delivery'
$files = Join-Path $out 'console-packages'
New-Item -ItemType Directory -Force $files | Out-Null
if (@(Get-ChildItem $files -Force).Count) { throw 'Final Console package directory must be empty.' }
$expected = @{}
foreach ($arch in 'x86','x64') {
    $packageArch = if ($arch -eq 'x64') { 'x86_64' } else { 'x86' }
    $candidate = Join-Path $root "console-candidates/aspia-console273-$arch"
    $info = Get-Content (Join-Path $candidate "build-info-$packageArch.json") -Raw | ConvertFrom-Json
    if ($info.product -ne 'console' -or $info.version -ne $version -or $info.full_version -ne $fullVersion -or $info.architecture -ne $packageArch -or $info.source_commit -ne $sha -or $info.workflow_run_id -ne $env:GITHUB_RUN_ID) { throw "Build provenance mismatch: $arch" }
    $required = @(
        "aspia-console-$version-$packageArch.msi", "aspia_console-$packageArch.exe",
        "aspia-console-$fullVersion-source.zip", 'LICENSE.md', 'README-Console.md',
        "build-info-$packageArch.json"
    )
    $manifest = "SHA256SUMS-$packageArch.txt"
    $actualFiles = @(Get-ChildItem $candidate -File | ForEach-Object { $_.Name })
    if (@(Compare-Object ($required + $manifest | Sort-Object) ($actualFiles | Sort-Object)).Count -or @(Get-ChildItem $candidate -Directory).Count) { throw "Unexpected or missing artifact files: $arch" }
    $seen = @{}
    foreach ($line in Get-Content (Join-Path $candidate $manifest)) {
        if ($line -notmatch '^([a-f0-9]{64})  ([A-Za-z0-9_.-]+)$') { throw 'Invalid checksum format.' }
        $hash,$name = $Matches[1],$Matches[2]
        if ($name -notin $required -or $seen.ContainsKey($name)) { throw "Unexpected or duplicate checksum: $name" }
        $seen[$name] = $hash
        if ((Get-FileHash (Join-Path $candidate $name) -Algorithm SHA256).Hash.ToLower() -ne $hash) { throw "Checksum mismatch: $name" }
        if ($expected.ContainsKey($name) -and $expected[$name] -ne $hash) { throw "Architecture mismatch: $name" }
        $expected[$name] = $hash
    }
    if ($seen.Count -ne $required.Count) { throw "Incomplete checksum manifest: $arch" }
    if ($seen["aspia-console-$version-$packageArch.msi"] -ne $info.msi_sha256 -or $seen["aspia_console-$packageArch.exe"] -ne $info.exe_sha256) { throw "Build-info checksum mismatch: $arch" }
    $exe = Join-Path $candidate "aspia_console-$packageArch.exe"
    if ((Get-Item $exe).VersionInfo.FileVersion -ne $fullVersion) { throw "Binary full version mismatch: $arch" }
    $expected[$manifest] = (Get-FileHash (Join-Path $candidate $manifest) -Algorithm SHA256).Hash.ToLower()
    foreach ($name in $required + $manifest) { Copy-Item (Join-Path $candidate $name) $files -Force }
}
$lines = foreach ($name in $expected.Keys | Sort-Object) { "$($expected[$name])  $name" }
$lines | Set-Content (Join-Path $files 'SHA256SUMS.txt') -Encoding utf8
$zip = Join-Path $out 'AspiaPlus-2.7.3-Console-Packages.zip'
Compress-Archive -Path (Join-Path $files '*') -DestinationPath $zip -Force
"Verified Console $fullVersion, source $sha, run $env:GITHUB_RUN_ID. Both localized architecture packages and all delivery checksums match. No release or update feed was modified." >> $env:GITHUB_STEP_SUMMARY
