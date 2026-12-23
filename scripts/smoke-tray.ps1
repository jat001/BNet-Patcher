param([switch]$RequireLocalBaseline)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$build = Join-Path $root 'build\native'
$sourceExe = Join-Path $build 'BNet-Patcher.exe'
$smoke = Join-Path $build 'test-output\tray-smoke'
Remove-Item $smoke -Recurse -Force -ErrorAction SilentlyContinue
New-Item $smoke -ItemType Directory -Force | Out-Null
$exe = Join-Path $smoke 'BNet-Patcher.exe'
Copy-Item $sourceExe $exe
Copy-Item (Join-Path $build 'agent-hook-x86.dll') (Join-Path $smoke 'agent-hook-x86.dll')
Copy-Item (Join-Path $build 'signatures') (Join-Path $smoke 'signatures') -Recurse
@'
{
  "schema_version": 1,
  "protection_enabled": false,
  "launch_at_login": false,
  "scan_interval_ms": 500,
  "log_maximum_bytes": 1048576,
  "log_retained_files": 3
}
'@ | Set-Content (Join-Path $smoke 'settings.json') -Encoding utf8NoBOM

Add-Type -Namespace BnpSmoke -Name Native -MemberDefinition @'
[DllImport("user32.dll", CharSet = CharSet.Unicode)]
public static extern IntPtr FindWindow(string className, string windowName);
[DllImport("user32.dll", CharSet = CharSet.Unicode)]
public static extern IntPtr SendMessage(IntPtr window, uint message, IntPtr wParam, IntPtr lParam);
[DllImport("user32.dll")]
public static extern bool IsWindowVisible(IntPtr window);
'@

$runKey = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run'
$startupBefore = (Get-ItemProperty $runKey -Name 'BNet-Patcher' -ErrorAction SilentlyContinue).'BNet-Patcher'
$process = $null
$second = $null
try {
    $process = Start-Process -FilePath $exe -WorkingDirectory $smoke -PassThru
    $statePath = Join-Path $smoke 'state\state.json'
    $ready = $false
    for ($i = 0; $i -lt 150; ++$i) {
        if (Test-Path $statePath) {
            try {
                $state = Get-Content $statePath -Raw | ConvertFrom-Json
                if ($state.products) { $ready = $true; break }
            } catch [System.Management.Automation.RuntimeException] { }
        }
        if ($process.HasExited) { throw "Tray process exited early: $($process.ExitCode)" }
        Start-Sleep -Milliseconds 100
    }
    if (-not $ready) { throw 'Tray did not produce a populated state file.' }
    if (-not $state.paused -or $state.overall -ne 'gray' -or $state.agent.status -ne 'paused') {
        throw 'Isolated tray did not remain paused.'
    }
    if ($RequireLocalBaseline -and $state.products.Count -ne 6) {
        throw "Expected 6 products in tray state, got $($state.products.Count)."
    }
    if (@($state.products | Where-Object status -eq 'protected').Count -ne 0) {
        throw 'Paused smoke test unexpectedly reported a protected product.'
    }

    $tray = [BnpSmoke.Native]::FindWindow('BNet-Patcher.MessageWindow', 'BNet-Patcher')
    if ($tray -eq [IntPtr]::Zero) { throw 'Tray message window was not created.' }
    [void][BnpSmoke.Native]::SendMessage($tray, 0x8001, [IntPtr]1, [IntPtr]0x0202)
    $status = [BnpSmoke.Native]::FindWindow('BNet-Patcher.StatusWindow', 'BNet-Patcher 状态')
    if ($status -eq [IntPtr]::Zero -or -not [BnpSmoke.Native]::IsWindowVisible($status)) {
        throw 'Tray single-click handler did not open the status window.'
    }
    [void][BnpSmoke.Native]::SendMessage($status, 0x0010, [IntPtr]::Zero, [IntPtr]::Zero)
    if ([BnpSmoke.Native]::IsWindowVisible($status)) { throw 'Closing the status window did not hide it.' }

    $second = Start-Process -FilePath $exe -WorkingDirectory $smoke -PassThru
    if (-not $second.WaitForExit(5000)) { throw 'Second instance did not exit.' }
    if ($second.ExitCode -ne 0) { throw "Second instance failed: $($second.ExitCode)" }
    for ($i = 0; $i -lt 20 -and -not [BnpSmoke.Native]::IsWindowVisible($status); ++$i) {
        Start-Sleep -Milliseconds 100
    }
    if (-not [BnpSmoke.Native]::IsWindowVisible($status)) {
        throw 'Second instance did not focus the existing status window.'
    }

    [void][BnpSmoke.Native]::SendMessage($tray, 0x0111, [IntPtr]1007, [IntPtr]::Zero)
    if (-not $process.WaitForExit(10000)) { throw 'Tray did not exit through its menu command.' }
    if ($process.ExitCode -ne 0) { throw "Tray exit code was $($process.ExitCode)." }
    $log = Get-Content (Join-Path $smoke 'logs\bnet-patcher.log') -Raw
    if ($log -match 'agent_attached|product_protected|agent_attach_error') {
        throw 'Paused tray attempted Agent attachment or protection.'
    }
    $startupAfter = (Get-ItemProperty $runKey -Name 'BNet-Patcher' -ErrorAction SilentlyContinue).'BNet-Patcher'
    if ($startupAfter -ne $startupBefore) { throw 'Default startup setting changed the Run registry value.' }
    [PSCustomObject]@{
        Paused = $true
        Products = $state.products.Count
        SingleInstance = $true
        StatusWindow = $true
        CleanExit = $true
        AgentAttachAttempts = 0
        StartupRegistryUnchanged = $true
    } | ConvertTo-Json | Set-Content (Join-Path $smoke 'smoke-result.json') -Encoding utf8NoBOM
    Write-Output "Paused tray smoke passed: $($state.products.Count) products; no Agent attachment"
} finally {
    foreach ($item in @($second, $process)) {
        if ($item -and -not $item.HasExited) {
            $item.CloseMainWindow() | Out-Null
            if (-not $item.WaitForExit(1000)) { Stop-Process -Id $item.Id -Force -ErrorAction SilentlyContinue }
        }
    }
    Remove-Item $exe -Force -ErrorAction SilentlyContinue
}
