# Console-only candidates. This script does not publish releases or update feeds.
param([ValidateSet('x86','x64')][string]$Arch = 'x86')
$ErrorActionPreference = 'Stop'
$packageArch = if ($Arch -eq 'x64') { 'x86_64' } else { 'x86' }
$root = Split-Path $PSScriptRoot -Parent
$bin = Join-Path $root 'builds/ninja-multi-vcpkg-ci/Release'
$out = Join-Path $root 'preview'
$delivery = Join-Path $root 'console-delivery'
New-Item -ItemType Directory -Force $out, $delivery | Out-Null
if (@(Get-ChildItem $delivery -Force).Count) { throw 'Console delivery directory must be empty.' }
$version = & (Join-Path $PSScriptRoot 'read-version.ps1')
$sha = (git -C $root rev-parse HEAD).Trim()
if ($LASTEXITCODE -or $sha -notmatch '^[0-9a-f]{40}$') { throw 'Cannot resolve source commit.' }
$revision = (git -C $root rev-list --count HEAD).Trim()
if ($LASTEXITCODE -or $revision -notmatch '^[1-9][0-9]*$') { throw 'Cannot resolve Console revision.' }
if ($env:GITHUB_RUN_ID -notmatch '^[1-9][0-9]*$') { throw 'Missing workflow run identity.' }
$fullVersion = "$version.$revision"
$exe = Join-Path $bin 'aspia_console.exe'
if ((Get-Item $exe).VersionInfo.FileVersion -ne $fullVersion) { throw "Console binary version does not match $fullVersion." }

function Run-Native([string]$exe, [string[]]$arguments) {
    & $exe @arguments
    if ($LASTEXITCODE -ne 0) { throw "$exe failed with exit code $LASTEXITCODE" }
}

# Verify the actual PE machine field, not just the architecture in its filename.
$reader = [System.IO.BinaryReader]::new([System.IO.File]::OpenRead($exe))
try {
    if ($reader.ReadUInt16() -ne 0x5a4d) { throw 'Console has no DOS executable header.' }
    $reader.BaseStream.Position = 0x3c
    $peOffset = $reader.ReadInt32()
    if ($peOffset -lt 0x40 -or $peOffset -gt $reader.BaseStream.Length - 6) { throw 'Invalid PE header offset.' }
    $reader.BaseStream.Position = $peOffset
    if ($reader.ReadUInt32() -ne 0x4550) { throw 'Console has no PE executable header.' }
    $machine = $reader.ReadUInt16()
    $expectedMachine = if ($Arch -eq 'x64') { 0x8664 } else { 0x14c }
    if ($machine -ne $expectedMachine) { throw "Console PE architecture mismatch: $machine." }
} finally { $reader.Dispose() }

$env:ASPIA_VERSION = $version
$env:ASPIA_BIN_DIR = $bin
$wixBin = Split-Path (Get-Command candle.exe).Source
$sdkScript = Get-ChildItem "${env:ProgramFiles(x86)}/Windows Kits/10/bin/*/x86/wisubstg.vbs" | Sort-Object FullName -Descending | Select-Object -First 1
if (!$sdkScript) { throw 'Windows SDK MSI scripts (wisubstg.vbs) not installed.' }
$sdk = $sdkScript.DirectoryName
# Match installer/build.cmd: sv-fi is not one of its shipped WiX cultures.
$installerCultures = @(
    'en-us', 'cs-cz', 'da-dk', 'de-de', 'el-gr', 'es-es', 'fr-fr', 'he-il',
    'hu-hu', 'it-it', 'ja-jp', 'ko-kr', 'nl-nl', 'nb-no', 'pl-pl', 'pt-br',
    'pt-pt', 'ru-ru', 'sv-se', 'tr-tr', 'uk-ua', 'zh-cn', 'zh-tw'
)
$msi = Join-Path $out "aspia-console-$version-$packageArch.msi"
$object = Join-Path $out 'console.wixobj'
Push-Location (Join-Path $root 'installer')
try {
    Run-Native "$wixBin/candle.exe" @('-nologo', '-out', $object, '-arch', $Arch, '-ext', 'WixUtilExtension', '-ext', 'WixUIExtension', 'console.wxs')
    Run-Native "$wixBin/light.exe" @('-nologo', '-sval', '-out', $msi, '-cultures:en-us', '-ext', 'WixUtilExtension', '-ext', 'WixUIExtension', '-loc', 'translations/console.en-us.wxl', $object)
    $languages = @('1033')
    foreach ($culture in $installerCultures) {
        if ($culture -eq 'en-us') { continue }
        $translation = Join-Path (Get-Location).Path "translations/console.$culture.wxl"
        if (!(Test-Path $translation)) { throw "Missing installer translation: $translation" }
        $lcid = [System.Globalization.CultureInfo]::GetCultureInfo($culture).LCID
        $localized = Join-Path $out "console-$culture.msi"
        $transform = Join-Path $out "console-$culture.mst"
        Write-Host "Linking Console MSI ($Arch, $culture)"
        Run-Native "$wixBin/light.exe" @('-nologo', '-sval', '-out', $localized, "-cultures:$culture", '-ext', 'WixUtilExtension', '-ext', 'WixUIExtension', '-loc', $translation, $object)
        Run-Native "$wixBin/torch.exe" @('-nologo', '-p', '-t', 'language', $msi, $localized, '-out', $transform)
        Run-Native 'cscript.exe' @('//nologo', "$sdk/wisubstg.vbs", $msi, $transform, "$lcid")
        $languages += "$lcid"
    }
    Run-Native 'cscript.exe' @('//nologo', "$sdk/wilangid.vbs", $msi, 'Package', (($languages + '0') -join ','))
} finally { Pop-Location }

# Administrative extraction verifies the cabinet without installing any product.
$extract = Join-Path $out 'extract-console'
if (Test-Path $extract) { throw 'Console extraction directory already exists.' }
$log = Join-Path $out 'extract-console.log'
$p = Start-Process msiexec.exe -ArgumentList @('/a', "`"$msi`"", '/qn', "TARGETDIR=`"$extract`"", '/l*v', "`"$log`"") -Wait -PassThru
if ($p.ExitCode -notin 0,3010) { throw "Console MSI extraction failed: $($p.ExitCode)" }
$executables = @(Get-ChildItem $extract -Recurse -File | Where-Object { $_.Extension -in '.exe','.dll' })
if ($executables.Count -ne 1 -or $executables[0].Name -ne 'aspia_console.exe') { throw 'Unexpected Console MSI executable payload.' }
if ((Get-FileHash $exe -Algorithm SHA256).Hash -ne (Get-FileHash $executables[0].FullName -Algorithm SHA256).Hash) { throw 'Console MSI content mismatch.' }

Copy-Item $msi $delivery
Copy-Item $exe (Join-Path $delivery "aspia_console-$packageArch.exe")
Run-Native 'git' @('-C', $root, 'archive', '--format=zip', "--output=$delivery/aspia-console-$fullVersion-source.zip", $sha)
Copy-Item (Join-Path $root 'LICENSE.md') $delivery
@"
# Aspia+ Console $fullVersion

Console-only test delivery from commit $sha.
The MSI includes all 23 existing installer languages. The executable is the same
payload extracted and checked from that MSI. Both architectures include matching source.

Host, Router and standalone Client installers were not rebuilt. Install this Console
alongside the existing Host and Router versions. No website or live update feed changed.
Automated tests and package checks passed; interactive Windows acceptance is still required.
"@ | Set-Content (Join-Path $delivery 'README-Console.md') -Encoding utf8
[ordered]@{
    product='console'; version=$version; full_version=$fullVersion; architecture=$packageArch;
    source_commit=$sha; workflow_run_id=$env:GITHUB_RUN_ID;
    msi_sha256=(Get-FileHash $msi -Algorithm SHA256).Hash.ToLower();
    exe_sha256=(Get-FileHash $exe -Algorithm SHA256).Hash.ToLower();
    validation=@('linux-audit-and-console-syntax','console-model-report-and-visual-tests','supporting-native-tests','localized-msi-extraction-and-hashes','binary-full-version-and-architecture');
    interactive_acceptance='not_performed'
} | ConvertTo-Json -Depth 5 | Set-Content (Join-Path $delivery "build-info-$packageArch.json") -Encoding utf8
$assets = @(Get-ChildItem $delivery -File | Sort-Object Name)
$hashes = foreach ($asset in $assets) { "{0}  {1}" -f (Get-FileHash $asset.FullName -Algorithm SHA256).Hash.ToLower(), $asset.Name }
$hashes | Set-Content (Join-Path $delivery "SHA256SUMS-$packageArch.txt") -Encoding utf8
"Console $fullVersion ($packageArch): localized MSI extracted, payload hashes and PE architecture verified. Host, Router and standalone Client were not rebuilt." >> $env:GITHUB_STEP_SUMMARY
