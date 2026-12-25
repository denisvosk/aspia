# Real service timer/download/MSI path, only on a disposable GitHub Windows runner.
param([Parameter(Mandatory=$true)][string]$NewMsi,
      [ValidateSet('x86','x64')][string]$Arch,
      [Parameter(Mandatory=$true)][string]$ExpectedVersion)
$ErrorActionPreference = 'Stop'
$testStarted = [DateTime]::UtcNow
if ($env:GITHUB_ACTIONS -ne 'true' -or !$env:RUNNER_TEMP) { throw 'Disposable GitHub runner required.' }
$root = Split-Path $PSScriptRoot -Parent
$work = Join-Path $env:RUNNER_TEMP 'aspia-real-auto-upgrade'
New-Item -ItemType Directory -Force $work | Out-Null
$packageArch = if ($Arch -eq 'x64') { 'x86_64' } else { 'x86' }
$oldName = "aspia-host-2.7.2-$packageArch.msi"
$oldHash = if ($Arch -eq 'x64') { 'caf143a0401f0da6c9aa8febf018bc9b4396f2761d380ddd691abf8d0c14bced' } else { 'd52ca3a34d7d243be319d79eb625ea4d527239033a2804249c029f1fbba1a0cd' }
gh release download 'v2.7.2-audit-inventory-preview.25' --repo $env:GITHUB_REPOSITORY --pattern $oldName --dir $work --clobber
if ($LASTEXITCODE) { throw 'Could not obtain the retained production 2.7.2 Host.' }
$old = Join-Path $work $oldName
if ((Get-FileHash $old -Algorithm SHA256).Hash.ToLower() -ne $oldHash) { throw 'Retained 2.7.2 Host checksum mismatch.' }
$NewMsi = (Get-Item -LiteralPath $NewMsi).FullName.Replace('/', '\')
$ready = Join-Path $work 'server-ready.json'
$requests = Join-Path $work 'requests.jsonl'
Remove-Item $ready,$requests -ErrorAction SilentlyContinue
$python = (Get-Command python.exe).Source
$fixture = Join-Path $PSScriptRoot 'host-update-fixture.py'
$server = Start-Process $python -ArgumentList @("`"$fixture`"", '--msi', "`"$NewMsi`"", '--arch', $packageArch, '--version', $ExpectedVersion, '--ready', "`"$ready`"", '--requests', "`"$requests`"") -PassThru -RedirectStandardError (Join-Path $work 'server.err.log') -RedirectStandardOutput (Join-Path $work 'server.out.log')
$installed = $old
$configPath = Join-Path $env:ProgramData 'aspia/host.json'
try {
    $deadline = [DateTime]::UtcNow.AddSeconds(20)
    while (!(Test-Path $ready)) {
        if ($server.HasExited -or [DateTime]::UtcNow -gt $deadline) { throw 'Loopback fixture did not start.' }
        Start-Sleep -Milliseconds 200
    }
    $origin = (Get-Content $ready -Raw | ConvertFrom-Json).origin
    $log = Join-Path $work 'install-previous.log'
    $p = Start-Process msiexec.exe -ArgumentList @('/i', "`"$old`"", '/qn', '/norestart', '/l*v', "`"$log`"") -Wait -PassThru
    if ($p.ExitCode -ne 0) { throw "Old Host installation failed: $($p.ExitCode)" }
    (Get-Service aspia-host-service).WaitForStatus('Running', [TimeSpan]::FromSeconds(30))
    Stop-Service aspia-host-service
    $config = Get-Content $configPath -Raw | ConvertFrom-Json -AsHashtable
    $config['RouterEnabled'] = 'false'
    $config['RouterAddress'] = '127.0.0.1'
    $config['UpdateServer'] = $origin
    $config['AutoUpdateEnabled'] = 'true'
    $config['UpdateCheckFrequency'] = '1'
    $config['LastUpdateCheck'] = '0'
    $config['AutoUpgradeSentinel'] = [Guid]::NewGuid().ToString()
    $config | ConvertTo-Json -Depth 30 | Set-Content $configPath -Encoding utf8
    $before = Get-Content $configPath -Raw | ConvertFrom-Json -AsHashtable
    Start-Service aspia-host-service
    $pf = if ($Arch -eq 'x64') { $env:ProgramFiles } else { ${env:ProgramFiles(x86)} }
    $installedDir = Join-Path $pf 'Aspia/Host'
    $serviceExe = Join-Path $installedDir 'aspia_host_service.exe'
    $deadline = [DateTime]::UtcNow.AddMinutes(8)
    $success = $false
    Write-Host 'Waiting for the unmodified 2.7.2 service five-minute timer. No manual MSI upgrade is invoked.'
    while ([DateTime]::UtcNow -lt $deadline) {
        if (Test-Path $serviceExe) {
            $v = (Get-Item $serviceExe).VersionInfo.ProductVersion
            $s = Get-Service aspia-host-service -ErrorAction SilentlyContinue
            if ($v -like "$ExpectedVersion.*" -and $s -and $s.Status -eq 'Running') { $success = $true; break }
        }
        Start-Sleep -Seconds 2
    }
    if (!$success) { throw 'Automatic 2.7.2 upgrade did not complete within eight minutes.' }
    $installed = $NewMsi
    $after = Get-Content $configPath -Raw | ConvertFrom-Json -AsHashtable
    foreach ($key in $before.Keys) {
        if ($key -eq 'LastUpdateCheck') { continue }
        if ((ConvertTo-Json -InputObject $before[$key] -Depth 30 -Compress) -ne (ConvertTo-Json -InputObject $after[$key] -Depth 30 -Compress)) { throw "Automatic upgrade changed configuration: $key" }
    }
    $bin = Join-Path $root 'builds/ninja-multi-vcpkg-ci/Release'
    foreach ($name in 'aspia_host.exe','aspia_host_service.exe','aspia_desktop_agent.exe','aspia_file_transfer_agent.exe','aspia_host_core.dll') {
        if ((Get-FileHash (Join-Path $installedDir $name)).Hash -ne (Get-FileHash (Join-Path $bin $name)).Hash) { throw "Automatic upgrade payload mismatch: $name" }
    }
    $observed = @(Get-Content $requests | ForEach-Object { ConvertFrom-Json $_ })
    if (!($observed | Where-Object { $_.path -eq '/update.php' -and $_.query.version -contains '2.7.2' }) -or !($observed | Where-Object { $_.path -eq '/host.msi' })) { throw 'Missing real service check/download requests.' }
    [ordered]@{ from='2.7.2-preview25'; to=$ExpectedVersion; architecture=$packageArch; automatic_service_upgrade=$true; configuration_preserved=$true; installed_payload_hashes_match=$true; service_running=$true; transport='CI loopback HTTP only; production HTTPS is a separate deployment check' } | ConvertTo-Json | Set-Content (Join-Path $root "preview/auto-upgrade-$packageArch.json") -Encoding utf8
    Write-Host "PASS: automatic Host 2.7.2 -> $ExpectedVersion ($packageArch), exact binaries and preserved configuration."
} catch {
    if (Test-Path $requests) { Get-Content $requests -Tail 15 }
    # Flush the service log before the disposable runner is torn down.
    $service = Get-Service aspia-host-service -ErrorAction SilentlyContinue
    if ($service -and $service.Status -ne 'Stopped') { Stop-Service aspia-host-service -ErrorAction Continue }
    $trace = foreach ($dir in @((Join-Path $env:WINDIR 'Temp/aspia'), (Join-Path $env:TEMP 'aspia'))) {
        if (Test-Path $dir) {
            foreach ($file in Get-ChildItem $dir -File -Filter '*.log' | Where-Object { $_.LastWriteTimeUtc -ge $testStarted }) {
                Get-Content $file.FullName | Select-String -Pattern 'server\.cc|update_checker\.cc|update_info\.cc|http_file_downloader\.cc|Version:|Git commit:' | ForEach-Object { $_.Line }
            }
        }
    }
    $trace | Set-Content (Join-Path $root "preview/auto-upgrade-$packageArch.trace.log") -Encoding utf8
    $trace | Select-Object -Last 100 | Write-Host
    throw
} finally {
    # Avoid another scheduled download even if cleanup follows a failed assertion.
    if (Test-Path $configPath) {
        $cleanup = Get-Content $configPath -Raw | ConvertFrom-Json -AsHashtable
        $cleanup['AutoUpdateEnabled'] = 'false'
        $cleanup | ConvertTo-Json -Depth 30 | Set-Content $configPath -Encoding utf8
    }
    Stop-Process -Id $server.Id -ErrorAction SilentlyContinue
    foreach ($msi in @($NewMsi, $old)) {
        $p = Start-Process msiexec.exe -ArgumentList @('/x', "`"$msi`"", '/qn', '/norestart') -Wait -PassThru
        if ($p.ExitCode -notin 0,1605,3010) { Write-Warning "Cleanup MSI exit code: $($p.ExitCode)" }
    }
}
