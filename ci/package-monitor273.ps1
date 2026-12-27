# Draft experimental packages, never an automatic-update publication.
param([ValidateSet('x86','x64')][string]$Arch = 'x86')
$ErrorActionPreference = 'Stop'
$packageArch = if ($Arch -eq 'x64') { 'x86_64' } else { 'x86' }
$root = Split-Path $PSScriptRoot -Parent
$bin = Join-Path $root 'builds/ninja-multi-vcpkg-ci/Release'
$out = Join-Path $root 'preview'
New-Item -ItemType Directory -Force $out | Out-Null
$version = & (Join-Path $PSScriptRoot 'read-version.ps1')
$env:ASPIA_VERSION = $version
$env:ASPIA_BIN_DIR = $bin
$wixBin = Split-Path (Get-Command candle.exe).Source
$sdkScript = Get-ChildItem "${env:ProgramFiles(x86)}/Windows Kits/10/bin/*/x86/wisubstg.vbs" | Sort-Object FullName -Descending | Select-Object -First 1
if (!$sdkScript) { throw 'Windows SDK MSI scripts (wisubstg.vbs) not installed.' }
$sdk = $sdkScript.DirectoryName
# Match installer/build.cmd from 2.7: sv-fi.wxl exists in the source tree,
# but is not shipped and has no corresponding built-in WiX UI localization.
$installerCultures = @(
    'en-us', 'cs-cz', 'da-dk', 'de-de', 'el-gr', 'es-es', 'fr-fr', 'he-il',
    'hu-hu', 'it-it', 'ja-jp', 'ko-kr', 'nl-nl', 'nb-no', 'pl-pl', 'pt-br',
    'pt-pt', 'ru-ru', 'sv-se', 'tr-tr', 'uk-ua', 'zh-cn', 'zh-tw'
)
function Run-Native([string]$exe, [string[]]$arguments) {
    & $exe @arguments
    if ($LASTEXITCODE -ne 0) { throw "$exe failed with exit code $LASTEXITCODE" }
}
Push-Location (Join-Path $root 'installer')
try {
    foreach ($product in @('host', 'console', 'router')) {
        $base = Join-Path $out "aspia-$product-$version-$packageArch.msi"
        $object = Join-Path $out "$product.wixobj"
        Run-Native "$wixBin/candle.exe" @('-nologo', '-out', $object, '-arch', $Arch, '-ext', 'WixUtilExtension', '-ext', 'WixUIExtension', "$product.wxs")
        Write-Host "Linking $product MSI ($Arch, en-us)"
        Run-Native "$wixBin/light.exe" @('-nologo', '-sval', '-out', $base, '-cultures:en-us', '-ext', 'WixUtilExtension', '-ext', 'WixUIExtension', '-loc', "translations/$product.en-us.wxl", $object)
        $languages = @('1033')
        # Router ships only these two translations in the 2.7 source. Retain all
        # 23 existing cultures for Host and Console without substitution.
        $cultures = if ($product -eq 'router') { @('en-us', 'fr-fr') } else { $installerCultures }
        foreach ($culture in $cultures) {
            if ($culture -eq 'en-us') { continue }
            $translation = Join-Path (Get-Location).Path "translations/$product.$culture.wxl"
            if (!(Test-Path $translation)) { throw "Missing installer translation: $translation" }
            $lcid = [System.Globalization.CultureInfo]::GetCultureInfo($culture).LCID
            $localized = Join-Path $out "$product-$culture.msi"
            $transform = Join-Path $out "$product-$culture.mst"
            Write-Host "Linking $product MSI ($Arch, $culture)"
            Run-Native "$wixBin/light.exe" @('-nologo', '-sval', '-out', $localized, "-cultures:$culture", '-ext', 'WixUtilExtension', '-ext', 'WixUIExtension', '-loc', $translation, $object)
            Run-Native "$wixBin/torch.exe" @('-nologo', '-p', '-t', 'language', $base, $localized, '-out', $transform)
            Run-Native 'cscript.exe' @('//nologo', "$sdk/wisubstg.vbs", $base, $transform, "$lcid")
            $languages += "$lcid"
        }
        Run-Native 'cscript.exe' @('//nologo', "$sdk/wilangid.vbs", $base, 'Package', (($languages + '0') -join ','))
        # Administrative extraction verifies the cabinet and all packaged executables;
        # it does not install a remote-access service on the CI machine.
        $extract = Join-Path $out "extract-$product"
        $log = Join-Path $out "extract-$product.log"
        $p = Start-Process msiexec.exe -ArgumentList @('/a', "`"$base`"", '/qn', "TARGETDIR=`"$extract`"", '/l*v', "`"$log`"") -Wait -PassThru
        if ($p.ExitCode -notin 0,3010) { throw "$product MSI extraction failed: $($p.ExitCode)" }
        $executables = @(Get-ChildItem $extract -Recurse -File | Where-Object { $_.Extension -in '.exe','.dll' })
        if (!$executables.Count) { throw "$product MSI has no program files" }
        foreach ($file in $executables) {
            $built = Join-Path $bin $file.Name
            if (!(Test-Path $built) -or (Get-FileHash $built).Hash -ne (Get-FileHash $file.FullName).Hash) {
                throw "MSI content mismatch: $($file.Name)"
            }
        }
    }
} finally { Pop-Location }

$routerMsi = Join-Path $out "aspia-router-$version-$packageArch.msi"
& (Join-Path $PSScriptRoot 'test-router-upgrade.ps1') -NewMsi $routerMsi -Arch $Arch -ExpectedVersion $version
$hostMsi = Join-Path $out "aspia-host-$version-$packageArch.msi"
& (Join-Path $PSScriptRoot 'test-host-upgrade.ps1') -NewMsi $hostMsi -Arch $Arch -ExpectedVersion $version -TestDiagnostics
$candidateSha = (git -C $root rev-parse HEAD).Trim()
if ($LASTEXITCODE -or $candidateSha -notmatch '^[0-9a-f]{40}$') { throw 'Cannot resolve candidate identity.' }
$candidateHashes = [ordered]@{}
foreach ($product in @('host', 'console', 'router')) {
    $name = "aspia-$product-$version-$packageArch.msi"
    $candidateHashes[$name] = (Get-FileHash (Join-Path $out $name) -Algorithm SHA256).Hash.ToLower()
}
[ordered]@{ version=$version; architecture=$packageArch; source_commit=$candidateSha; workflow_run_id=$env:GITHUB_RUN_ID; status='candidate awaiting automatic upgrade gate'; msi_sha256=$candidateHashes } | ConvertTo-Json -Depth 5 | Set-Content (Join-Path $out "candidate-info-$packageArch.json") -Encoding utf8
$revision = (git -C $root rev-list --count HEAD).Trim()
if ($LASTEXITCODE -or $revision -notmatch '^[1-9][0-9]*$') { throw 'Cannot resolve Host revision.' }
$fullVersion = "$version.$revision"
& (Join-Path $PSScriptRoot 'test-host-auto-upgrade.ps1') -NewMsi $hostMsi -Arch $Arch -ExpectedVersion $version -ExpectedFullVersion $fullVersion
& (Join-Path $PSScriptRoot 'test-host-auto-upgrade.ps1') -NewMsi $hostMsi -Arch $Arch -ExpectedVersion $version -ExpectedFullVersion $fullVersion -PreviousVersion '2.7.3'
$sha = (git -C $root rev-parse HEAD).Trim()
if ($LASTEXITCODE -or $sha -notmatch '^[0-9a-f]{40}$') { throw 'Cannot resolve source commit.' }
Run-Native 'git' @('-C', $root, 'archive', '--format=zip', "--output=$out/aspia-$version-source.zip", $sha)
$revision = (git -C $root rev-list --count HEAD).Trim()
if ($LASTEXITCODE -or $revision -notmatch '^[1-9][0-9]*$') { throw 'Cannot resolve Host build revision.' }
Copy-Item "$root/LICENSE.md" "$out/LICENSE.md"
Copy-Item "$root/docs/monitoring-273-release.md" "$out/README-2.7.3.md"

[ordered]@{
    version=$version; architecture=$packageArch; source_commit=$sha;
    workflow_run_id=$env:GITHUB_RUN_ID;
    host_full_version="$version.$revision";
    validation=@('ctest','monitor-journal-recovery-and-independent-readers','router-current-administrator-policy','router-user-session-statistics','scoped-cache-authorization','network-diagnostics-model-and-native-policy','shadow-copy-policy-and-native-validation','host-update-dispatch-lifetime','bounded-cleanup-synthetic-tree','native-monitor-counters-and-dpapi','monitor-history-model','localized-msi-extraction-and-hashes','router-2.7.0-upgrade-and-data-preservation','host-2.7.0-upgrade','host-preview20-upgrade','installed-host-inventory-worker-protobuf','installed-host-diagnostics-opt-out-bounds-and-read-only','host-2.7.2-automatic-service-upgrade','host-2.7.3-revision-auto-upgrade-and-no-repeat');
    interactive_acceptance='not_performed'
} | ConvertTo-Json -Depth 5 | Set-Content "$out/build-info-$packageArch.json" -Encoding utf8
$assets = @((Get-ChildItem "$out/aspia-*-$version-$packageArch.msi").FullName) + @( "$out/aspia-$version-source.zip", "$out/LICENSE.md", "$out/README-2.7.3.md", "$out/build-info-$packageArch.json", "$out/auto-upgrade-$packageArch.json", "$out/revision-upgrade-$packageArch.json")
$hashes = foreach ($asset in $assets) { "{0}  {1}" -f (Get-FileHash -Algorithm SHA256 $asset).Hash.ToLower(), (Split-Path $asset -Leaf) }
$hashes | Set-Content "$out/SHA256SUMS-$packageArch.txt" -Encoding utf8
$assets += "$out/SHA256SUMS-$packageArch.txt"
$tag = "v$version-monitor-preview.$env:GITHUB_RUN_NUMBER"
'Draft assembly in progress. Wait for both architectures and final verification. No production update feed has been changed.' | Set-Content "$out/release-notes.txt" -Encoding utf8
gh release view $tag --repo $env:GITHUB_REPOSITORY --json id 1>$null 2>$null
if ($LASTEXITCODE) {
    gh release create $tag --repo $env:GITHUB_REPOSITORY --target $sha --draft --prerelease --title "Aspia+ $version Desktop - Diagnostics and monitoring" --notes-file "$out/release-notes.txt"
    if ($LASTEXITCODE) { Run-Native 'gh' @('release','view',$tag,'--repo',$env:GITHUB_REPOSITORY,'--json','id') }
}
$release = gh release view $tag --repo $env:GITHUB_REPOSITORY --json isDraft,targetCommitish,tagName | ConvertFrom-Json
if ($LASTEXITCODE -or !$release.isDraft -or $release.tagName -ne $tag -or $release.targetCommitish -ne $sha) { throw 'Release identity mismatch.' }
Run-Native 'gh' (@('release','upload',$tag,'--repo',$env:GITHUB_REPOSITORY,'--clobber') + $assets)
