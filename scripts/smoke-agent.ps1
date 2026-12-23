param(
    [string]$AgentPath = 'C:\ProgramData\Battle.net\Agent\Agent.9922\Agent.exe',
    [switch]$EarlyAttach,
    [switch]$CrashController
)
if ($CrashController) { $EarlyAttach = $true }

# Research-only smoke: starts a temporary Agent without Battle.net or WoW.
# Agent itself may persist normal product.db metadata; this script never restores official files.

$ErrorActionPreference = 'Stop'
$blocked = @(Get-Process Battle.net,Agent,Wow,WowClassic -ErrorAction SilentlyContinue)
if ($blocked.Count) { throw 'Battle.net, Agent, or WoW is already running; isolated Agent smoke is refused.' }
if (-not (Test-Path $AgentPath)) { throw "Agent sample not found: $AgentPath" }
$root = Split-Path -Parent $PSScriptRoot
$build = Join-Path $root 'build\native'
if ($EarlyAttach) { $smokeName = 'agent-smoke-native-early' } else { $smokeName = 'agent-smoke-native-late' }
$smoke = Join-Path $build "test-output\$smokeName"
Remove-Item $smoke -Recurse -Force -ErrorAction SilentlyContinue
New-Item $smoke -ItemType Directory -Force | Out-Null
$exe = Join-Path $smoke 'BNet-Patcher.exe'
$appSource = Join-Path $build 'app'
if (-not (Test-Path (Join-Path $appSource 'BNet-Patcher.exe'))) { throw 'Build the WinUI application first.' }
Copy-Item (Join-Path $appSource '*') $smoke -Recurse -Force
$settingsJson = @'
{
  "schema_version": 1,
  "protection_enabled": true,
  "launch_at_login": false,
  "scan_interval_ms": 50,
  "log_maximum_bytes": 1048576,
  "log_retained_files": 3
}
'@
# Use .NET UTF8Encoding(false) instead of Set-Content -Encoding utf8NoBOM (unsupported in Windows PowerShell 5.1).
[System.IO.File]::WriteAllText((Join-Path $smoke 'settings.json'), $settingsJson, [System.Text.UTF8Encoding]::new($false))

Add-Type -Namespace BnpAgentSmoke -Name Native -MemberDefinition @'
[DllImport("user32.dll", CharSet = CharSet.Unicode)]
public static extern IntPtr FindWindow(string className, string windowName);
[DllImport("user32.dll", CharSet = CharSet.Unicode)]
public static extern IntPtr SendMessage(IntPtr window, uint message, IntPtr wParam, IntPtr lParam);
'@

$runKey = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run'
$startupBefore = (Get-ItemProperty $runKey -Name 'BNet-Patcher' -ErrorAction SilentlyContinue).'BNet-Patcher'
$agent = $null
$tray = $null
$productDatabase = Join-Path $env:ProgramData 'Battle.net\Agent\product.db'
Copy-Item $productDatabase (Join-Path $smoke 'product.db.before') -Force
try {
    if (-not $EarlyAttach) {
        $agent = Start-Process -FilePath $AgentPath -ArgumentList '--session=bnet-patcher-native-smoke' -PassThru
        Start-Sleep -Seconds 2
        $agent.Refresh()
        if ($agent.HasExited) { throw "Temporary Agent exited before late attach: $($agent.ExitCode)" }
    }
    $tray = Start-Process -FilePath $exe -WorkingDirectory $smoke -PassThru
    $statePath = Join-Path $smoke 'state\state.json'
    $state = $null
    if ($EarlyAttach) {
        for ($i = 0; $i -lt 100; ++$i) {
            if (Test-Path $statePath) {
                try { $state = Get-Content $statePath -Raw -Encoding UTF8 | ConvertFrom-Json } catch { $state = $null }
                if ($state -and $state.agent.status -eq 'not_running' -and $state.products.Count -eq 6) { break }
            }
            Start-Sleep -Milliseconds 100
        }
        if (-not $state -or $state.agent.status -ne 'not_running' -or $state.products.Count -ne 6) {
            throw 'Controller did not become ready before the temporary Agent was started.'
        }
        $agent = Start-Process -FilePath $AgentPath -ArgumentList '--session=bnet-patcher-native-smoke' -PassThru
    }
    $ready = $false
    for ($i = 0; $i -lt 200; ++$i) {
        if (Test-Path $statePath) {
            try { $state = Get-Content $statePath -Raw -Encoding UTF8 | ConvertFrom-Json } catch { $state = $null }
            if ($state) {
                if ($state.agent.status -eq 'error' -or $state.agent.status -eq 'unsupported') {
                    throw "Native Agent attach failed: $($state.agent.status) / $($state.error)"
                }
                if ($state.agent.status -eq 'attached' -and $state.agent.pid -eq $agent.Id -and $state.products.Count -eq 6) {
                    $ready = $true
                    break
                }
            }
        }
        if ($tray.HasExited) { throw "Tray exited during Agent attach: $($tray.ExitCode)" }
        $agent.Refresh()
        if ($agent.HasExited) { throw 'Temporary Agent exited during attach.' }
        Start-Sleep -Milliseconds 100
    }
    if (-not $ready) { throw 'Native Agent did not become ready.' }
    if ($EarlyAttach) {
        for ($i = 0; $i -lt 100; ++$i) {
            $state = Get-Content $statePath -Raw -Encoding UTF8 | ConvertFrom-Json
            if (@($state.products | Where-Object status -eq 'protected').Count -eq 2) { break }
            if ($state.agent.status -eq 'error' -or @($state.products | Where-Object status -eq 'error').Count) {
                throw "Early native protection reported an error: $($state.error)"
            }
            $agent.Refresh()
            if ($agent.HasExited) { throw 'Temporary Agent exited during early protection.' }
            Start-Sleep -Milliseconds 100
        }
        if (@($state.products | Where-Object status -eq 'protected').Count -ne 2) {
            throw 'Early attach did not observe both CN products protected.'
        }
    } else {
        Start-Sleep -Seconds 2
    }
    $state = Get-Content $statePath -Raw -Encoding UTF8 | ConvertFrom-Json
    if ($state.agent.status -ne 'attached') { throw "Native Agent state regressed: $($state.agent.status) / $($state.error)" }
    $records = @(Get-Content (Join-Path $smoke 'logs\bnet-patcher.log') -Encoding UTF8 | ForEach-Object { $_ | ConvertFrom-Json })
    if (@($records | Where-Object event -in @('agent_session_error', 'product_hook_error', 'agent_attach_error')).Count) {
        throw 'The native hook reported an attach, script, or product error.'
    }
    $protectionEvents = @($records | Where-Object event -eq 'product_protected')
    if ($EarlyAttach) {
        if ($state.agent.native.root_calls -lt 31 -or $state.agent.native.root_target_calls -ne 2) {
            throw 'Early protection did not observe both target products at the root parser.'
        }
    }
    if ($CrashController) {
        Stop-Process -Id $tray.Id -Force
        [void]$tray.WaitForExit(5000)
        Start-Sleep -Milliseconds 1500
        $agent.Refresh()
        if ($agent.HasExited) { throw 'Agent exited after the controller crash watchdog ran.' }
        Remove-Item $statePath -Force -ErrorAction SilentlyContinue
        $tray = Start-Process -FilePath $exe -WorkingDirectory $smoke -PassThru
        $replacementReady = $false
        for ($i = 0; $i -lt 150; ++$i) {
            if (Test-Path $statePath) {
                try { $state = Get-Content $statePath -Raw -Encoding UTF8 | ConvertFrom-Json } catch { $state = $null }
                if ($state -and $state.agent.status -eq 'error') {
                    throw "Replacement controller failed after watchdog cleanup: $($state.error)"
                }
                if ($state -and $state.agent.status -eq 'attached' -and $state.agent.pid -eq $agent.Id) {
                    $replacementReady = $true
                    break
                }
            }
            Start-Sleep -Milliseconds 100
        }
        if (-not $replacementReady) { throw 'Replacement controller did not attach after watchdog cleanup.' }
        Start-Sleep -Milliseconds 500
        $state = Get-Content $statePath -Raw -Encoding UTF8 | ConvertFrom-Json
    }
    $trayWindow = [BnpAgentSmoke.Native]::FindWindow('BNet-Patcher.MessageWindow', 'BNet-Patcher')
    if ($trayWindow -eq [IntPtr]::Zero) { throw 'Tray window not found for detach test.' }
    [void][BnpAgentSmoke.Native]::SendMessage($trayWindow, 0x0111, [IntPtr]1007, [IntPtr]::Zero)
    if (-not $tray.WaitForExit(10000)) { throw 'Tray did not exit and detach cleanly.' }
    $agent.Refresh()
    if ($agent.HasExited) { throw 'Agent exited when the tray detached.' }
    $startupAfter = (Get-ItemProperty $runKey -Name 'BNet-Patcher' -ErrorAction SilentlyContinue).'BNet-Patcher'
    if ($startupAfter -ne $startupBefore) { throw 'Agent smoke changed the Run registry value.' }
    if ($CrashController) {
        $modeName = 'early-controller-crash'
    } elseif ($EarlyAttach) {
        $modeName = 'early-attach'
    } else {
        $modeName = 'late-attach'
    }
    $resultJson = [PSCustomObject]@{
        Mode = $modeName
        AgentPid = $agent.Id
        AgentVersion = $state.agent.version
        AgentSha256 = $state.agent.sha256
        Ready = $true
        CleanDetach = $true
        AgentSurvivedDetach = $true
        ControllerCrashRecovered = [bool]$CrashController
        ProtectedCount = @($state.products | Where-Object status -eq 'protected').Count
        WaitingCount = @($state.products | Where-Object status -eq 'waiting').Count
        ProtectionLayers = @($protectionEvents | ForEach-Object { "$($_.uid):$($_.layer)" })
        StartupRegistryUnchanged = $true
    } | ConvertTo-Json -Depth 4
    $resultPath = Join-Path $smoke 'agent-smoke-result.json'
    [System.IO.File]::WriteAllText($resultPath, $resultJson, [System.Text.UTF8Encoding]::new($false))
    Get-Content $resultPath -Raw -Encoding UTF8
} finally {
    if ($tray -and -not $tray.HasExited) {
        $window = [BnpAgentSmoke.Native]::FindWindow('BNet-Patcher.MessageWindow', 'BNet-Patcher')
        if ($window -ne [IntPtr]::Zero) { [void][BnpAgentSmoke.Native]::SendMessage($window, 0x0111, [IntPtr]1007, [IntPtr]::Zero) }
        if (-not $tray.WaitForExit(2000)) { Stop-Process -Id $tray.Id -Force -ErrorAction SilentlyContinue }
    }
    if ($agent) {
        $agent.Refresh()
        if (-not $agent.HasExited) {
            Stop-Process -Id $agent.Id -Force -ErrorAction SilentlyContinue
            [void]$agent.WaitForExit(5000)
        }
    }
    Copy-Item $productDatabase (Join-Path $smoke 'product.db.after') -Force
    $databaseBeforeHash = (Get-FileHash (Join-Path $smoke 'product.db.before') -Algorithm SHA256).Hash.ToLowerInvariant()
    $databaseAfterHash = (Get-FileHash (Join-Path $smoke 'product.db.after') -Algorithm SHA256).Hash.ToLowerInvariant()
    $hashJson = [PSCustomObject]@{
        BeforeSha256 = $databaseBeforeHash
        AfterSha256 = $databaseAfterHash
        ByteIdentical = ($databaseBeforeHash -eq $databaseAfterHash)
        Note = 'Agent may save its own metadata; no official database is restored by this test.'
    } | ConvertTo-Json
    [System.IO.File]::WriteAllText((Join-Path $smoke 'product-db-hashes.json'), $hashJson, [System.Text.UTF8Encoding]::new($false))
    Remove-Item (Join-Path $build 'agent-smoke-agent.pid') -Force -ErrorAction SilentlyContinue
    Remove-Item $exe -Force -ErrorAction SilentlyContinue
}
exit 0
