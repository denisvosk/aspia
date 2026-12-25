# Inspect the installed, unchanged 2.7.2 service on a disposable runner.
# No compilation and no candidate installation; only the start of the MSI request is probed.
$ErrorActionPreference = 'Stop'
if ($env:GITHUB_ACTIONS -ne 'true' -or !$env:RUNNER_TEMP) { throw 'Disposable runner required.' }
$root = Split-Path $PSScriptRoot -Parent
$out = Join-Path $root 'updater-diagnostic'
$work = Join-Path $env:RUNNER_TEMP 'aspia-updater-diagnostic'
New-Item -ItemType Directory -Force $out,$work | Out-Null
$oldName = 'aspia-host-2.7.2-x86_64.msi'
gh release download 'v2.7.2-audit-inventory-preview.25' --repo $env:GITHUB_REPOSITORY --pattern $oldName --dir $work --clobber
if ($LASTEXITCODE) { throw 'Could not download the retained 2.7.2 Host.' }
$old = Join-Path $work $oldName
if ((Get-FileHash $old -Algorithm SHA256).Hash.ToLower() -ne 'caf143a0401f0da6c9aa8febf018bc9b4396f2761d380ddd691abf8d0c14bced') { throw 'Retained Host checksum mismatch.' }
$ready = Join-Path $work 'ready.json'
$requests = Join-Path $out 'requests.jsonl'
$fixture = Join-Path $PSScriptRoot 'host-update-fixture.py'
$python = (Get-Command python.exe).Source
$server = $null
$started = [DateTime]::UtcNow
try {
    # Match the preceding upgrade gate's retained configuration, using only
    # already-built, hash-pinned packages. No candidate source is compiled.
    $original = Join-Path $work 'aspia-host-2.7.0-x86_64.msi'
    Invoke-WebRequest 'https://github.com/dchapyshev/aspia/releases/download/v2.7.0/aspia-host-2.7.0-x86_64.msi' -OutFile $original
    if ((Get-FileHash $original -Algorithm SHA256).Hash.ToLower() -ne '8ba2a5dbb716edfb7bbd72483163111f9efd6e978ae0f81a0769842970331d5d') { throw 'Original Host checksum mismatch.' }
    gh release download 'v2.7.1-clipboard-preview.20' --repo $env:GITHUB_REPOSITORY --pattern 'aspia-host-2.7.1-x86_64.msi' --dir $work --clobber
    if ($LASTEXITCODE) { throw 'Cannot obtain retained preview20.' }
    $previous = Join-Path $work 'aspia-host-2.7.1-x86_64.msi'
    if ((Get-FileHash $previous -Algorithm SHA256).Hash.ToLower() -ne 'ece4cdb9a1b669cce65af3603e23cd852fbf85eb2c3206231114a4cf989637d6') { throw 'Preview20 checksum mismatch.' }
    function Invoke-Setup([string]$verb, [string]$path) {
        $p = Start-Process msiexec.exe -ArgumentList @($verb, "`"$path`"", '/qn', '/norestart') -Wait -PassThru
        if ($p.ExitCode -ne 0) { throw "Previous-state setup failed: $($p.ExitCode)" }
    }
    Invoke-Setup '/i' $original
    (Get-Service aspia-host-service).WaitForStatus('Running', [TimeSpan]::FromSeconds(30))
    Stop-Service aspia-host-service
    $configPath = Join-Path $env:ProgramData 'aspia/host.json'
    $seed = if (Test-Path $configPath) { Get-Content $configPath -Raw | ConvertFrom-Json -AsHashtable } else { @{} }
    $seed['PreviewUpgradeTest'] = [Guid]::NewGuid().ToString()
    $seed['RouterEnabled'] = $false
    $seed['RouterAddress'] = '127.0.0.1'
    $seed['UpdateServer'] = 'https://updates.invalid.test'
    $seed['AutoUpdateEnabled'] = $false
    $seed['LastUpdateCheck'] = [DateTimeOffset]::UtcNow.ToUnixTimeSeconds()
    New-Item -ItemType Directory -Force (Split-Path $configPath) | Out-Null
    $seed | ConvertTo-Json -Depth 30 | Set-Content $configPath -Encoding utf8
    Start-Service aspia-host-service
    Invoke-Setup '/i' $old
    Invoke-Setup '/x' $old
    Invoke-Setup '/i' $previous
    Invoke-Setup '/i' $old
    Invoke-Setup '/x' $old
    Write-Host 'Prepared retained configuration through 2.7.0 and preview20 upgrades using published 2.7.2 packages.'
    $server = Start-Process $python -ArgumentList @("`"$fixture`"", '--msi', "`"$old`"", '--arch', 'x86_64', '--version', '2.7.3', '--ready', "`"$ready`"", '--requests', "`"$requests`"", '--probe-only') -PassThru -RedirectStandardError (Join-Path $out 'fixture-stderr.log')
    $deadline = [DateTime]::UtcNow.AddSeconds(20)
    while (!(Test-Path $ready)) {
        if ($server.HasExited -or [DateTime]::UtcNow -gt $deadline) { throw 'Fixture failed to start.' }
        Start-Sleep -Milliseconds 200
    }
    $origin = (Get-Content $ready -Raw | ConvertFrom-Json).origin
    $p = Start-Process msiexec.exe -ArgumentList @('/i', "`"$old`"", '/qn', '/norestart') -Wait -PassThru
    if ($p.ExitCode -ne 0) { throw "Old Host installation failed: $($p.ExitCode)" }
    (Get-Service aspia-host-service).WaitForStatus('Running', [TimeSpan]::FromSeconds(30))
    Stop-Service aspia-host-service
    $configPath = Join-Path $env:ProgramData 'aspia/host.json'
    $config = if (Test-Path $configPath) { Get-Content $configPath -Raw | ConvertFrom-Json -AsHashtable } else { @{} }
    $config['RouterEnabled'] = 'false'
    $config['RouterAddress'] = '127.0.0.1'
    $config['UpdateServer'] = $origin
    $config['AutoUpdateEnabled'] = 'true'
    $config['UpdateCheckFrequency'] = '1'
    $config['LastUpdateCheck'] = '0'
    $config['AutoUpgradeSentinel'] = [Guid]::NewGuid().ToString()
    $config | ConvertTo-Json -Depth 30 | Set-Content $configPath -Encoding utf8
    Start-Service aspia-host-service
    Write-Host 'Unchanged 2.7.2 service: waiting for its five-minute timer; no MSI payload will be delivered.'
    $deadline = [DateTime]::UtcNow.AddMinutes(6)
    $metadataSeenAt = $null
    $downloadRequested = $false
    while ([DateTime]::UtcNow -lt $deadline) {
        if (Test-Path $requests) {
            $observed = @(Get-Content $requests | Where-Object { $_ } | ForEach-Object { ConvertFrom-Json $_ })
            if ($observed | Where-Object { $_.path -eq '/host.msi' }) { $downloadRequested = $true; break }
            if (!$metadataSeenAt -and ($observed | Where-Object { $_.path -eq '/update.php' })) { $metadataSeenAt = [DateTime]::UtcNow }
        }
        if ($metadataSeenAt -and ([DateTime]::UtcNow - $metadataSeenAt).TotalSeconds -gt 15) { break }
        Start-Sleep -Seconds 1
    }
    [ordered]@{ previous_host='2.7.2-preview25'; architecture='x86_64'; metadata_requested=($null -ne $metadataSeenAt); msi_requested=$downloadRequested; upgrade_performed=$false; elapsed_seconds=[int]([DateTime]::UtcNow - $started).TotalSeconds } | ConvertTo-Json | Tee-Object -FilePath (Join-Path $out 'result.json')
} finally {
    # Stop the service before closing the withheld download, and flush its log.
    $service = Get-Service aspia-host-service -ErrorAction SilentlyContinue
    if ($service -and $service.Status -ne 'Stopped') { Stop-Service aspia-host-service -ErrorAction Continue }
    if ($server) { Stop-Process -Id $server.Id -ErrorAction SilentlyContinue }
    $logDirs = @((Join-Path $env:WINDIR 'Temp/aspia'), (Join-Path $env:TEMP 'aspia'), (Join-Path $env:ProgramData 'aspia'))
    $trace = foreach ($dir in $logDirs) {
        if (Test-Path $dir) {
            foreach ($file in Get-ChildItem $dir -File -Filter '*.log' -Recurse | Where-Object { $_.LastWriteTimeUtc -ge $started }) {
                # Exclude the environment dump, credentials and unrelated desktop activity.
                $lines = @(Get-Content $file.FullName | Select-String -Pattern 'server\.cc|update_checker\.cc|update_info\.cc|http_file_downloader\.cc|Version:|Git commit:')
                if ($lines.Count) { "FILE: $($file.Name)"; $lines | ForEach-Object { $_.Line } }
            }
        }
    }
    $trace | Set-Content (Join-Path $out 'service-update-trace.log') -Encoding utf8
    $trace | Select-Object -Last 100 | Write-Host
    if (Test-Path $requests) { Get-Content $requests | Write-Host }
    $p = Start-Process msiexec.exe -ArgumentList @('/x', "`"$old`"", '/qn', '/norestart') -Wait -PassThru
    if ($p.ExitCode -notin 0,1605,3010) { Write-Warning "Cleanup MSI exit code: $($p.ExitCode)" }
}
