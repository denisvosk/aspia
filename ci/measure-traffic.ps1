# Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
# Manual, Windows PowerShell 5.1. No service/config changes or packet capture.
# Use the same workload in all three phases. For a separate idle run, leave the PC alone.
#Requires -Version 5.1
#Requires -RunAsAdministrator
param([ValidateRange(30,1800)][int]$Seconds = 120)

$ErrorActionPreference = 'Stop'
$cpuCount = [Environment]::ProcessorCount
$checkTrace = [Environment]::OSVersion.Version -ge [Version]'6.2'
function Read-CpuSample {
    Get-CimInstance -ClassName Win32_PerfRawData_PerfOS_Processor -Filter "Name='_Total'"
}
function Test-AspiaTrace {
    $sessions = & "$env:SystemRoot\System32\logman.exe" query -ets
    if ($LASTEXITCODE -ne 0) { throw 'Cannot query ETW sessions.' }
    return [bool]($sessions -match '^\s*AspiaPlus-Traffic\s+')
}
function Measure-Phase([string]$Label, [bool]$Enabled) {
    $null = Read-Host "Set Host > Diagnostics > ETW to $Label, apply, then press Enter"
    Start-Sleep -Seconds 10
    if ($checkTrace -and ((Test-AspiaTrace) -ne $Enabled)) {
        throw 'ETW state differs from requested phase. Check Host settings and logs.'
    }
    $service = Get-CimInstance -ClassName Win32_Service -Filter "Name='aspia-host-service'"
    if ($service.State -ne 'Running') { throw 'Aspia Host service is not running.' }
    $process = Get-Process -Id $service.ProcessId
    $peakMiB = 0.0
    $totalMiB = 0.0
    $samples = 0
    $before = Read-CpuSample
    $startCpu = $process.TotalProcessorTime.TotalSeconds
    $timer = [Diagnostics.Stopwatch]::StartNew()
    Write-Host "Start the workload now ($Seconds s)."
    while ($timer.Elapsed.TotalSeconds -lt $Seconds) {
        Start-Sleep -Seconds 1
        $process.Refresh()
        if ($process.HasExited) { throw 'Host exited during the test.' }
        $memory = $process.WorkingSet64 / 1MB
        $peakMiB = [Math]::Max($peakMiB, $memory)
        $totalMiB += $memory
        ++$samples
    }
    $cpuSeconds = $process.TotalProcessorTime.TotalSeconds - $startCpu
    $elapsed = $timer.Elapsed.TotalSeconds
    $after = Read-CpuSample
    if ($checkTrace -and ((Test-AspiaTrace) -ne $Enabled)) {
        throw 'ETW state changed during the test. Discard this phase.'
    }
    # The raw CPU counter is inverse-timer idle time, in 100 ns units.
    $ticks = [long]$after.Timestamp_Sys100NS - [long]$before.Timestamp_Sys100NS
    $idle = [long]$after.PercentProcessorTime - [long]$before.PercentProcessorTime
    if ($ticks -le 0 -or $idle -lt 0 -or $idle -gt $ticks) { throw 'Invalid system CPU counters.' }
    [pscustomobject]@{
        Phase = $Label
        HostCPUPercent = [Math]::Round(100 * $cpuSeconds / $elapsed / $cpuCount, 3)
        SystemCPUPercent = [Math]::Round(100 * (1 - $idle / $ticks), 2)
        HostAvgMiB = [Math]::Round($totalMiB / $samples, 1)
        HostPeakMiB = [Math]::Round($peakMiB, 1)
    }
}
if (-not $checkTrace) {
    Write-Host 'Windows 7: verify ETW coverage manually in Console. Kernel logger ownership is not checked.'
}
$results = @(
    Measure-Phase 'OFF' $false
    Measure-Phase 'ON' $true
    Measure-Phase 'OFF' $false
)
$results | Format-Table -AutoSize
