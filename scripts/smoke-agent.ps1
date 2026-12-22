param(
    [string]$AgentPath = 'C:\ProgramData\Battle.net\Agent\Agent.9922\Agent.exe'
)

# Research-only smoke: starts a temporary Agent without Battle.net or WoW.
# Agent itself may persist normal product.db metadata; this script never restores official files.

$ErrorActionPreference = 'Stop'
$blocked = @(Get-Process Battle.net,Agent,Wow,WowClassic -ErrorAction SilentlyContinue)
if ($blocked.Count) { throw 'Battle.net, Agent, or WoW is already running; isolated Agent smoke is refused.' }
if (-not (Test-Path $AgentPath)) { throw "Agent sample not found: $AgentPath" }
$root = Split-Path -Parent $PSScriptRoot
$build = Join-Path $root 'build'
$smoke = Join-Path $build 'test-output\agent-smoke'
Remove-Item $smoke -Recurse -Force -ErrorAction SilentlyContinue
New-Item $smoke -ItemType Directory -Force | Out-Null
$exe = Join-Path $smoke 'BNet-Patcher.exe'
Copy-Item (Join-Path $build 'BNet-Patcher.exe') $exe
Copy-Item (Join-Path $build 'signatures') (Join-Path $smoke 'signatures') -Recurse
@'
{
  "schema_version": 1,
  "protection_enabled": true,
  "launch_at_login": false,
  "scan_interval_ms": 500,
  "log_maximum_bytes": 1048576,
  "log_retained_files": 3
}
'@ | Set-Content (Join-Path $smoke 'settings.json') -Encoding utf8NoBOM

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
    $agent = Start-Process -FilePath $AgentPath -ArgumentList '--session=bnet-patcher-native-smoke' -PassThru
    Start-Sleep -Seconds 2
    $agent.Refresh()
    if ($agent.HasExited) { throw "Temporary Agent exited before late attach: $($agent.ExitCode)" }
    $tray = Start-Process -FilePath $exe -WorkingDirectory $smoke -PassThru
    $statePath = Join-Path $smoke 'state\state.json'
    $state = $null
    $ready = $false
    for ($i = 0; $i -lt 200; ++$i) {
        if (Test-Path $statePath) {
            try { $state = Get-Content $statePath -Raw | ConvertFrom-Json } catch { $state = $null }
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
    Start-Sleep -Seconds 2
    $state = Get-Content $statePath -Raw | ConvertFrom-Json
    if ($state.agent.status -ne 'attached') { throw "Native Agent state regressed: $($state.agent.status) / $($state.error)" }
    $records = @(Get-Content (Join-Path $smoke 'logs\bnet-patcher.log') | ForEach-Object { $_ | ConvertFrom-Json })
    if (@($records | Where-Object event -in @('agent_script_error', 'product_hook_error', 'agent_attach_error')).Count) {
        throw 'The native hook reported an attach, script, or product error.'
    }
    $trayWindow = [BnpAgentSmoke.Native]::FindWindow('BNet-Patcher.MessageWindow', 'BNet-Patcher')
    if ($trayWindow -eq [IntPtr]::Zero) { throw 'Tray window not found for detach test.' }
    [void][BnpAgentSmoke.Native]::SendMessage($trayWindow, 0x0111, [IntPtr]1007, [IntPtr]::Zero)
    if (-not $tray.WaitForExit(10000)) { throw 'Tray did not exit and detach cleanly.' }
    $agent.Refresh()
    if ($agent.HasExited) { throw 'Agent exited when the tray detached.' }
    $startupAfter = (Get-ItemProperty $runKey -Name 'BNet-Patcher' -ErrorAction SilentlyContinue).'BNet-Patcher'
    if ($startupAfter -ne $startupBefore) { throw 'Agent smoke changed the Run registry value.' }
    $protectionEvents = @($records | Where-Object event -eq 'product_protected')
    [PSCustomObject]@{
        Mode = 'late-attach'
        AgentPid = $agent.Id
        AgentVersion = $state.agent.version
        AgentSha256 = $state.agent.sha256
        Ready = $true
        CleanDetach = $true
        AgentSurvivedDetach = $true
        ProtectedCount = @($state.products | Where-Object status -eq 'protected').Count
        WaitingCount = @($state.products | Where-Object status -eq 'waiting').Count
        ProtectionLayers = @($protectionEvents | ForEach-Object { "$($_.uid):$($_.layer)" })
        StartupRegistryUnchanged = $true
    } | ConvertTo-Json -Depth 4 | Set-Content (Join-Path $smoke 'agent-smoke-result.json') -Encoding utf8NoBOM
    Get-Content (Join-Path $smoke 'agent-smoke-result.json') -Raw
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
    [PSCustomObject]@{
        BeforeSha256 = $databaseBeforeHash
        AfterSha256 = $databaseAfterHash
        ByteIdentical = ($databaseBeforeHash -eq $databaseAfterHash)
        Note = 'Agent may save its own metadata; no official database is restored by this test.'
    } | ConvertTo-Json | Set-Content (Join-Path $smoke 'product-db-hashes.json') -Encoding utf8NoBOM
    Remove-Item (Join-Path $build 'agent-smoke-agent.pid') -Force -ErrorAction SilentlyContinue
    Remove-Item $exe -Force -ErrorAction SilentlyContinue
}
