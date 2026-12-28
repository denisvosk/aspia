# Draft experimental packages, never an automatic-update publication.
param([ValidateSet('x64')][string]$Arch = 'x64')
$ErrorActionPreference = 'Stop'
$packageArch = 'x86_64'
$root = Split-Path $PSScriptRoot -Parent
$bin = Join-Path $root 'builds/ninja-multi-vcpkg-ci/Release'
$out = Join-Path $root 'preview'
if ($env:GITHUB_REF -ne 'refs/heads/lab/traffic-273-windivert') { throw 'Pilot branch only.' }
if ($env:GITHUB_ACTIONS -ne 'true' -or !$env:RUNNER_TEMP) { throw 'Disposable GitHub runner required.' }
New-Item -ItemType Directory -Force $out | Out-Null
$tree = Join-Path $root 'builds/ninja-multi-vcpkg-ci/source/host'
$flow = Join-Path $tree 'pilot/Release/network'
$stage = Join-Path $bin 'network'
New-Item -ItemType Directory -Force $stage | Out-Null
$payload = @('aspia-network.exe','WinDivert.dll','WinDivert64.sys','WinDivert-LICENSE.txt')
foreach ($item in $payload[0..2]) { Copy-Item (Join-Path $flow $item) $stage -Force }
$license = Get-ChildItem (Join-Path $tree 'windivert-pilot') -File -Recurse -Filter 'LICENSE*' | Select-Object -First 1
if (!$license) { throw 'Missing SDK license' }
Copy-Item $license.FullName (Join-Path $stage $payload[3]) -Force
$signature = Get-AuthenticodeSignature (Join-Path $stage 'WinDivert64.sys')
if ($signature.Status -ne 'Valid') { throw "Driver signature verification failed: $($signature.Status)" }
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
    foreach ($product in @('host', 'console')) {
        $base = Join-Path $out "aspia-$product-$version-$packageArch.msi"
        $object = Join-Path $out "$product.wixobj"
        Run-Native "$wixBin/candle.exe" @('-nologo', '-out', $object, '-arch', $Arch, '-dTrafficPilot=1', '-ext', 'WixUtilExtension', '-ext', 'WixUIExtension', "$product.wxs")
        Write-Host "Linking $product MSI ($Arch, en-us)"
        Run-Native "$wixBin/light.exe" @('-nologo', '-sval', '-out', $base, '-cultures:en-us', '-ext', 'WixUtilExtension', '-ext', 'WixUIExtension', '-loc', "translations/$product.en-us.wxl", $object)
        $languages = @('1033')
        $cultures = $installerCultures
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
        foreach ($item in $payload) {
            $files = @(Get-ChildItem $extract -File -Recurse -Filter $item)
            if ($product -eq 'host') {
                if ($files.Count -ne 1 -or $files[0].Directory.Name -ne 'network' -or
                    (Get-FileHash $files[0].FullName).Hash -ne (Get-FileHash (Join-Path $stage $item)).Hash) { throw "Missing or mismatched pilot file: $item" }
            } elseif ($files.Count) { throw "Unexpected network file in Console: $item" }
        }
        if (!$executables.Count) { throw "$product MSI has no program files" }
        foreach ($file in $executables) {
            $built = if ($payload -contains $file.Name) { Join-Path $stage $file.Name } else { Join-Path $bin $file.Name }
            if (!(Test-Path $built) -or (Get-FileHash $built).Hash -ne (Get-FileHash $file.FullName).Hash) {
                throw "MSI content mismatch: $($file.Name)"
            }
        }
    }
} finally { Pop-Location }

$hostMsi = Join-Path $out "aspia-host-$version-$packageArch.msi"
& (Join-Path $PSScriptRoot 'test-host-upgrade.ps1') -NewMsi $hostMsi -Arch $Arch -ExpectedVersion $version -TestDiagnostics
$candidateSha = (git -C $root rev-parse HEAD).Trim()
if ($LASTEXITCODE -or $candidateSha -notmatch '^[0-9a-f]{40}$') { throw 'Cannot resolve candidate identity.' }
$candidateHashes = [ordered]@{}
foreach ($product in @('host', 'console')) {
    $name = "aspia-$product-$version-$packageArch.msi"
    $candidateHashes[$name] = (Get-FileHash (Join-Path $out $name) -Algorithm SHA256).Hash.ToLower()
}
[ordered]@{ version=$version; architecture=$packageArch; source_commit=$candidateSha; workflow_run_id=$env:GITHUB_RUN_ID; status='candidate awaiting automatic upgrade gate'; msi_sha256=$candidateHashes } | ConvertTo-Json -Depth 5 | Set-Content (Join-Path $out "candidate-info-$packageArch.json") -Encoding utf8
$revision = (git -C $root rev-list --count HEAD).Trim()
if ($LASTEXITCODE -or $revision -notmatch '^[1-9][0-9]*$') { throw 'Cannot resolve Host revision.' }
$fullVersion = "$version.$revision"
& (Join-Path $PSScriptRoot 'test-host-auto-upgrade.ps1') -NewMsi $hostMsi -Arch $Arch -ExpectedVersion $version -ExpectedFullVersion $fullVersion
& (Join-Path $PSScriptRoot 'test-host-auto-upgrade.ps1') -NewMsi $hostMsi -Arch $Arch -ExpectedVersion $version -ExpectedFullVersion $fullVersion -PreviousVersion '2.7.3'
$delivery = Join-Path $root 'delivery'
New-Item -ItemType Directory $delivery | Out-Null
foreach ($product in @('host', 'console')) {
    $package = "aspia-$product-$version-$packageArch.msi"
    Copy-Item (Join-Path $out $package) (Join-Path $delivery "aspia-$product-$fullVersion-TRAFFIC-WINDIVERT-PILOT-x64.msi")
}
Copy-Item (Join-Path $bin 'aspia_console.exe') (Join-Path $delivery "aspia_console-$fullVersion-TRAFFIC-WINDIVERT-PILOT-x64.exe")
Copy-Item (Join-Path $root 'ci/flow-pilot-readme.txt') (Join-Path $delivery 'README.txt')
Copy-Item (Join-Path $root 'LICENSE.md') $delivery
Copy-Item (Join-Path $stage $payload[3]) $delivery
[ordered]@{
  version=$fullVersion; architecture=$packageArch; source_commit=$candidateSha
  workflow_run_id=$env:GITHUB_RUN_ID; purpose='test only, not for updates'
  driver='WinDivert 2.2.2-A'; mode='passive traffic comparison'; setting='TrafficWinDivertPilot'
  enabled_by_default=$false; live_driver_test=$false
} | ConvertTo-Json | Set-Content "$delivery/build-info.json" -Encoding utf8
$lines = foreach ($asset in (Get-ChildItem $delivery -File | Sort-Object Name)) {
    "{0}  {1}" -f (Get-FileHash $asset.FullName -Algorithm SHA256).Hash.ToLower(), $asset.Name
}
$lines | Set-Content "$delivery/SHA256SUMS.txt" -Encoding utf8
