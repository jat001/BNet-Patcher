param(
    [switch]$RequireLocalBaseline,
    [string]$AppDirectory = '',
    [string]$OutputDirectory = '',
    [ValidateSet('zh-CN', 'en-US')]
    [string]$UiLanguage = 'zh-CN'
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$build = Join-Path $root 'build'
$appSource = $(if ($AppDirectory) { $AppDirectory } else { Join-Path $build 'app' })
if (-not (Test-Path (Join-Path $appSource 'BNet-Patcher.exe'))) { throw 'Build the WinUI Release application first.' }
if (@(Get-Process BNet-Patcher -ErrorAction SilentlyContinue).Count -gt 0) {
    throw 'A BNet-Patcher process is already running; close it before running tray smoke.'
}

$smoke = $(if ($OutputDirectory) { $OutputDirectory } else { Join-Path $build 'test-output\tray-smoke' })
Remove-Item $smoke -Recurse -Force -ErrorAction SilentlyContinue
New-Item $smoke -ItemType Directory -Force | Out-Null
# Copy the exact staged application directory to prove it is self-contained (given shared Runtime).
Copy-Item (Join-Path $appSource '*') $smoke -Recurse -Force
$exe = Join-Path $smoke 'BNet-Patcher.exe'

foreach ($required in @(
    'BNet-Patcher.exe',
    'agent-hook-x86.dll',
    'Microsoft.WindowsAppRuntime.Bootstrap.dll',
    'App.xbf',
    'MainWindow.xbf',
    'BNet-Patcher.pri',
    'signatures\agent-9922.json'
)) {
    if (-not (Test-Path (Join-Path $smoke $required))) { throw "Staged app directory is missing: $required" }
}

$settingsJson = @"
{
  "schema_version": 1,
  "protection_enabled": false,
  "launch_at_login": false,
  "scan_interval_ms": 500,
  "log_maximum_bytes": 1048576,
  "log_retained_files": 3,
  "ui_language": "$UiLanguage"
}
"@
[System.IO.File]::WriteAllText((Join-Path $smoke 'settings.json'), $settingsJson, [System.Text.UTF8Encoding]::new($false))

function From-CodePoints([int[]]$codes) {
    return -join ($codes | ForEach-Object { [char]$_ })
}

if ($UiLanguage -eq 'en-US') {
    $pausedPhrase = 'Protection is paused'
    $productHeaderText = 'Product'
    $expectedLangSelected = 'English'
} else {
    $pausedPhrase = From-CodePoints @(0x4FDD, 0x62A4, 0x5DF2, 0x6682, 0x505C)
    $productHeaderText = From-CodePoints @(0x4EA7, 0x54C1)
    $expectedLangSelected = From-CodePoints @(0x7B80, 0x4F53, 0x4E2D, 0x6587)
}
$localeWordZh = From-CodePoints @(0x8BED, 0x8A00)

Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
using System.Text;

namespace BnpWinUiSmoke
{
    public struct RECT { public int Left, Top, Right, Bottom; }
    [StructLayout(LayoutKind.Sequential)]
    public struct NOTIFYICONIDENTIFIER { public uint cbSize; public IntPtr hWnd; public uint uID; public Guid guidItem; }

    public static class Native
    {
        public delegate bool EnumProc(IntPtr hWnd, IntPtr lParam);
        [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc cb, IntPtr lParam);
        [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr hWnd, out uint pid);
        [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern int GetClassName(IntPtr hWnd, StringBuilder sb, int max);
        [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern IntPtr FindWindow(string className, string windowName);
        [DllImport("user32.dll")] public static extern bool IsWindow(IntPtr window);
        [DllImport("user32.dll")] public static extern IntPtr SendMessage(IntPtr hWnd, uint message, IntPtr wParam, IntPtr lParam);
        [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr hWnd, uint message, IntPtr wParam, IntPtr lParam);
        [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr window);
        [DllImport("user32.dll")] public static extern long GetWindowLongPtr(IntPtr window, int index);
        [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr hWnd, IntPtr after, int x, int y, int cx, int cy, uint flags);
        [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr hWnd, out RECT rect);
        [DllImport("user32.dll")] public static extern IntPtr GetWindowDpiAwarenessContext(IntPtr hWnd);
        [DllImport("user32.dll")] public static extern IntPtr SetThreadDpiAwarenessContext(IntPtr dpiContext);
        [DllImport("user32.dll")] public static extern int GetAwarenessFromDpiAwarenessContext(IntPtr context);
        [DllImport("user32.dll")] public static extern uint GetDpiForWindow(IntPtr hWnd);
        [DllImport("shell32.dll")] public static extern int Shell_NotifyIconGetRect(ref NOTIFYICONIDENTIFIER id, out RECT rect);

        public static IntPtr FindStatusWindow(uint targetPid)
        {
            IntPtr found = IntPtr.Zero;
            EnumWindows((h, l) => {
                uint p; GetWindowThreadProcessId(h, out p);
                if (p == targetPid) {
                    var sb = new StringBuilder(256);
                    GetClassName(h, sb, 256);
                    if (sb.ToString() == "WinUIDesktopWin32WindowClass") { found = h; return false; }
                }
                return true;
            }, IntPtr.Zero);
            return found;
        }

        public static bool CheckTrayIcon(IntPtr trayWindow, out RECT rect)
        {
            NOTIFYICONIDENTIFIER id = new NOTIFYICONIDENTIFIER();
            id.cbSize = (uint)Marshal.SizeOf(typeof(NOTIFYICONIDENTIFIER));
            id.hWnd = trayWindow;
            id.uID = 1;
            int hr = Shell_NotifyIconGetRect(ref id, out rect);
            return hr == 0 && (rect.Right - rect.Left) > 0 && (rect.Bottom - rect.Top) > 0;
        }
    }
}
'@

# Make Win32 SetWindowPos/GetWindowRect use physical pixels on the Per-Monitor V2 target window in both pwsh and powershell 5.1.
[void][BnpWinUiSmoke.Native]::SetThreadDpiAwarenessContext([System.IntPtr]::new(-4))

# UI Automation snapshot runs in a child PowerShell process. Default platform is pwsh when installed;
# fall back to inbox Windows PowerShell (which also has UIAutomationClient and supports this script).
# Uses AutomationIds and JSON-escaped strings so non-ASCII text round-trips losslessly.
$uiaScript = Join-Path $smoke 'uia-snapshot.ps1'
$uiaCode = @'
param([long]$Hwnd, [string]$OutFile)
$ErrorActionPreference = 'Stop'
Add-Type -TypeDefinition 'using System; using System.Runtime.InteropServices; public static class UiaDpi { [DllImport("user32.dll")] public static extern IntPtr SetThreadDpiAwarenessContext(IntPtr ctx); }'
[void][UiaDpi]::SetThreadDpiAwarenessContext([System.IntPtr]::new(-4))
Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes
$root = [System.Windows.Automation.AutomationElement]::FromHandle([IntPtr]$Hwnd)
if ($null -eq $root) { throw 'AutomationElement root is null.' }
$all = $root.FindAll([System.Windows.Automation.TreeScope]::Descendants, [System.Windows.Automation.Condition]::TrueCondition)
$headers = @{}
$headerIds = @('Header_Product', 'Header_Kind', 'Header_Region', 'Header_Version', 'Header_Status', 'Header_Error')
$rows = @()
$buttons = @()
$texts = @{}
$textIds = @('AgentStatusText', 'LastRefreshText', 'FooterNoteText', 'OverallSummaryText', 'AccountFeedbackText')
$languageSelected = ''
foreach ($el in $all) {
    $aid = $el.Current.AutomationId
    if ($aid -eq 'UiLanguageComboBox') {
        try {
            $sp = $el.GetCurrentPattern([System.Windows.Automation.SelectionPattern]::Pattern)
            $selItems = $sp.Current.GetSelection()
            if ($selItems.Count -gt 0) { $languageSelected = $selItems[0].Current.Name } else { $languageSelected = 'EMPTY' }
        } catch { $languageSelected = 'ERROR' }
    }
    if ($headerIds -contains $aid) {
        $r = $el.Current.BoundingRectangle
        $headers[$aid] = @{ x = [double]$r.X; right = [double]$r.Right; width = [double]$r.Width; name = $el.Current.Name }
    }
    if ($aid -like 'ProductRow_*') { $rows += $aid }
    if ($el.Current.ControlType -eq [System.Windows.Automation.ControlType]::Button) {
        $buttons += @{ id = $aid; name = $el.Current.Name }
    }
    if ($textIds -contains $aid) { $texts[$aid] = $el.Current.Name }
}
$rootRect = $root.Current.BoundingRectangle
$result = [ordered]@{
    RootX = [double]$rootRect.X
    RootWidth = [double]$rootRect.Width
    RootRight = [double]$rootRect.Right
    Headers = $headers
    Rows = @($rows | Sort-Object)
    Buttons = @($buttons)
    Texts = $texts
    LanguageSelected = $languageSelected
}
$json = $result | ConvertTo-Json -Depth 5
[System.IO.File]::WriteAllText($OutFile, $json, [System.Text.UTF8Encoding]::new($false))
'@
[System.IO.File]::WriteAllText($uiaScript, $uiaCode, [System.Text.UTF8Encoding]::new($true))

function Get-PreferredPowerShellHost {
    $pwshCmd = Get-Command pwsh -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($null -ne $pwshCmd -and (Test-Path -LiteralPath $pwshCmd.Source -PathType Leaf)) {
        return $pwshCmd.Source
    }
    $inboxPowerShell = Join-Path ${env:SystemRoot} 'System32\WindowsPowerShell\v1.0\powershell.exe'
    if (Test-Path -LiteralPath $inboxPowerShell -PathType Leaf) { return $inboxPowerShell }
    return 'powershell.exe'
}
$powerShellHost = Get-PreferredPowerShellHost

function Get-UiSnapshot([IntPtr]$statusWindow, [string]$tag) {
    $outFile = Join-Path $smoke "uia-$tag.json"
    & $powerShellHost -NoProfile -ExecutionPolicy Bypass -File $uiaScript -Hwnd $statusWindow.ToInt64() -OutFile $outFile
    if ($LASTEXITCODE -ne 0 -or -not (Test-Path $outFile)) { throw "UIA snapshot failed for $tag" }
    return ([System.IO.File]::ReadAllText($outFile, [System.Text.Encoding]::UTF8) | ConvertFrom-Json)
}

function Assert-UiSnapshot($snap, [string]$tag, [int]$expectedProducts) {
    $headerNames = @($snap.Headers.PSObject.Properties | ForEach-Object { $_.Name })
    if ($headerNames.Count -ne 6) { throw "$tag header count is $($headerNames.Count), expected 6." }
    if ($snap.Headers.Header_Product.name -ne $productHeaderText) { throw "$tag Product header text mismatch." }
    if ($snap.Texts.AgentStatusText -notlike 'Agent*') { throw "$tag AgentStatusText not populated: $($snap.Texts.AgentStatusText)" }
    if ([string]::IsNullOrWhiteSpace($snap.Texts.LastRefreshText)) { throw "$tag LastRefreshText is empty." }
    if ($snap.Texts.FooterNoteText -notlike "*$pausedPhrase*") { throw "$tag paused footer note not visible." }
    if ([string]::IsNullOrWhiteSpace($snap.Texts.AccountFeedbackText)) { throw "$tag AccountFeedbackText is empty." }
    if ($snap.LanguageSelected -ne $expectedLangSelected) { throw "$tag UiLanguageComboBox selection mismatch: '$($snap.LanguageSelected)'" }

    $buttonIds = @($snap.Buttons | ForEach-Object { $_.id } | Sort-Object)
    $expectedButtons = @('AccountCaptureButton', 'AccountDeleteButton', 'AccountSwitchButton', 'LogsButton', 'PauseButton', 'RescanButton', 'StartupButton') | Sort-Object
    if (($buttonIds -join ',') -ne ($expectedButtons -join ',')) {
        throw "$tag unexpected button set: $($buttonIds -join ',')"
    }
    foreach ($button in $snap.Buttons) {
        if ($button.name -like "*$localeWordZh*" -or $button.name -like '*language*') {
            throw "$tag button exposes locale-management text: $($button.name)"
        }
    }

    if ($expectedProducts -gt 0 -and @($snap.Rows).Count -ne $expectedProducts) {
        throw "$tag expected $expectedProducts product rows, got $(@($snap.Rows).Count)."
    }
    foreach ($prop in $snap.Headers.PSObject.Properties) {
        $h = $prop.Value
        if ($h.width -le 0) { throw "$tag header $($prop.Name) has non-positive width." }
        if (($h.right - $snap.RootX) -gt ($snap.RootWidth + 4)) {
            throw "$tag header $($prop.Name) overflows root width ($($h.right - $snap.RootX) > $($snap.RootWidth))."
        }
    }
}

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
            try { $state = Get-Content $statePath -Raw -Encoding UTF8 | ConvertFrom-Json } catch { $state = $null }
            if ($state -and $state.products) { $ready = $true; break }
        }
        if ($process.HasExited) { throw "Tray process exited early: $($process.ExitCode)" }
        Start-Sleep -Milliseconds 100
    }
    if (-not $ready) { throw 'WinUI tray did not produce a populated state file.' }

    $status = [IntPtr]::Zero
    for ($i = 0; $i -lt 50 -and $status -eq [IntPtr]::Zero; ++$i) {
        $status = [BnpWinUiSmoke.Native]::FindStatusWindow([uint32]$process.Id)
        Start-Sleep -Milliseconds 100
    }
    $tray = [BnpWinUiSmoke.Native]::FindWindow('BNet-Patcher.MessageWindow', 'BNet-Patcher')
    if ($tray -eq [IntPtr]::Zero) { throw 'Tray message window was not created.' }
    if ($status -eq [IntPtr]::Zero) { throw 'WinUI status window was not created.' }

    if (-not $state.paused -or $state.overall -ne 'gray' -or $state.agent.status -ne 'paused') {
        throw 'Isolated tray did not remain paused.'
    }
    if ($RequireLocalBaseline -and $state.products.Count -ne 6) {
        throw "Expected 6 products in tray state, got $($state.products.Count)."
    }
    if (@($state.products | Where-Object status -eq 'protected').Count -ne 0) {
        throw 'Paused smoke test unexpectedly reported a protected product.'
    }

    $trayRect = New-Object BnpWinUiSmoke.RECT
    if (-not [BnpWinUiSmoke.Native]::CheckTrayIcon($tray, [ref]$trayRect)) {
        throw 'Tray icon is not registered with the Windows shell notification area.'
    }

    $windowStyle = [BnpWinUiSmoke.Native]::GetWindowLongPtr($status, -16)
    $thickFrame = ($windowStyle -band 0x00040000) -ne 0
    $maximizeBox = ($windowStyle -band 0x00010000) -ne 0
    if (-not $thickFrame -or -not $maximizeBox) { throw "Window is not resizable (style=0x$($windowStyle.ToString('X')))." }
    $dpiAwareness = [BnpWinUiSmoke.Native]::GetAwarenessFromDpiAwarenessContext(
        [BnpWinUiSmoke.Native]::GetWindowDpiAwarenessContext($status))
    $windowDpi = [BnpWinUiSmoke.Native]::GetDpiForWindow($status)
    if ($dpiAwareness -ne 2 -or $windowDpi -lt 96) {
        throw "Window is not per-monitor DPI aware (awareness=$dpiAwareness, dpi=$windowDpi)."
    }

    # Tray single click via async posted callback opens the window.
    [void][BnpWinUiSmoke.Native]::PostMessage($tray, 0x8001, [IntPtr]1, [IntPtr]0x0202)
    $visible = $false
    for ($i = 0; $i -lt 30 -and -not $visible; ++$i) {
        Start-Sleep -Milliseconds 100
        $visible = [BnpWinUiSmoke.Native]::IsWindowVisible($status)
    }
    if (-not $visible) { throw 'Tray single-click callback did not open the WinUI window.' }

    # Resize to narrow width and inspect responsive columns via UIA.
    # SetWindowPos/GetWindowRect use physical pixels on a per-monitor-aware window; convert to DIP for checks.
    $dpiScale = [double]$windowDpi / 96.0
    [void][BnpWinUiSmoke.Native]::SetWindowPos($status, [IntPtr]::Zero, 80, 60, [int][math]::Round(960 * $dpiScale), [int][math]::Round(680 * $dpiScale), 0x0050)
    Start-Sleep -Milliseconds 700
    $rNarrow = New-Object BnpWinUiSmoke.RECT
    [void][BnpWinUiSmoke.Native]::GetWindowRect($status, [ref]$rNarrow)
    $narrowW = ($rNarrow.Right - $rNarrow.Left) / $dpiScale
    $narrowH = ($rNarrow.Bottom - $rNarrow.Top) / $dpiScale
    if ([math]::Abs($narrowW - 960) -gt 4 -or [math]::Abs($narrowH - 680) -gt 4) {
        throw "Window resize to 960x680 DIP did not apply (actual ${narrowW}x${narrowH} DIP)."
    }
    $expectedRows = $(if ($RequireLocalBaseline) { 6 } else { 0 })
    $snapNarrow = Get-UiSnapshot $status 'narrow'
    Assert-UiSnapshot $snapNarrow 'narrow' $expectedRows

    # Resize wider and verify columns scale proportionally with the window.
    [void][BnpWinUiSmoke.Native]::SetWindowPos($status, [IntPtr]::Zero, 80, 60, [int][math]::Round(1360 * $dpiScale), [int][math]::Round(900 * $dpiScale), 0x0050)
    Start-Sleep -Milliseconds 700
    $rWide = New-Object BnpWinUiSmoke.RECT
    [void][BnpWinUiSmoke.Native]::GetWindowRect($status, [ref]$rWide)
    $wideW = ($rWide.Right - $rWide.Left) / $dpiScale
    $wideH = ($rWide.Bottom - $rWide.Top) / $dpiScale
    if ([math]::Abs($wideW - 1360) -gt 4 -or [math]::Abs($wideH - 900) -gt 4) {
        throw "Window resize to 1360x900 DIP did not apply (actual ${wideW}x${wideH} DIP)."
    }
    $snapWide = Get-UiSnapshot $status 'wide'
    Assert-UiSnapshot $snapWide 'wide' $expectedRows

    $narrowStatusRelX = $snapNarrow.Headers.Header_Status.x - $snapNarrow.RootX
    $wideStatusRelX = $snapWide.Headers.Header_Status.x - $snapWide.RootX
    $narrowErrorRelX = $snapNarrow.Headers.Header_Error.x - $snapNarrow.RootX
    $wideErrorRelX = $snapWide.Headers.Header_Error.x - $snapWide.RootX
    if ($snapWide.RootWidth -le ($snapNarrow.RootWidth + 50) -or
        $wideStatusRelX -le ($narrowStatusRelX + 20) -or $wideErrorRelX -le ($narrowErrorRelX + 20)) {
        throw 'Columns did not expand proportionally when the window was widened.'
    }

    # Minimum size clamp: cannot collapse to tiny dimensions.
    [void][BnpWinUiSmoke.Native]::SetWindowPos($status, [IntPtr]::Zero, 80, 60, [int][math]::Round(300 * $dpiScale), [int][math]::Round(200 * $dpiScale), 0x0050)
    Start-Sleep -Milliseconds 400
    $rMin = New-Object BnpWinUiSmoke.RECT
    [void][BnpWinUiSmoke.Native]::GetWindowRect($status, [ref]$rMin)
    $minW = ($rMin.Right - $rMin.Left) / $dpiScale
    $minH = ($rMin.Bottom - $rMin.Top) / $dpiScale
    if ($minW -lt 715 -or $minH -lt 555) { throw "Minimum size clamp failed (actual ${minW}x${minH} DIP)." }

    # Closing window hides it without quitting the process.
    [void][BnpWinUiSmoke.Native]::SendMessage($status, 0x0010, [IntPtr]::Zero, [IntPtr]::Zero)
    Start-Sleep -Milliseconds 300
    if ([BnpWinUiSmoke.Native]::IsWindowVisible($status)) { throw 'Closing the status window did not hide it.' }
    if ($process.HasExited) { throw 'Closing the status window exited the tray process.' }

    # Second instance exits 0 and focuses the existing window.
    $second = Start-Process -FilePath $exe -WorkingDirectory $smoke -PassThru
    if (-not $second.WaitForExit(8000)) { throw 'Second instance did not exit.' }
    if ($second.ExitCode -ne 0) { throw "Second instance failed: $($second.ExitCode)" }
    for ($i = 0; $i -lt 30 -and -not [BnpWinUiSmoke.Native]::IsWindowVisible($status); ++$i) {
        Start-Sleep -Milliseconds 100
    }
    if (-not [BnpWinUiSmoke.Native]::IsWindowVisible($status)) {
        throw 'Second instance did not focus the existing WinUI window.'
    }

    # Menu commands via posted WM_COMMAND work through WinUI's message pump.
    [void][BnpWinUiSmoke.Native]::SendMessage($status, 0x0010, [IntPtr]::Zero, [IntPtr]::Zero)
    Start-Sleep -Milliseconds 200
    [void][BnpWinUiSmoke.Native]::PostMessage($tray, 0x0111, [IntPtr]1001, [IntPtr]::Zero)
    Start-Sleep -Milliseconds 400
    if (-not [BnpWinUiSmoke.Native]::IsWindowVisible($status)) { throw 'Menu ID_OPEN did not show the window.' }

    [void][BnpWinUiSmoke.Native]::PostMessage($tray, 0x0111, [IntPtr]1007, [IntPtr]::Zero)
    if (-not $process.WaitForExit(10000)) { throw 'Tray did not exit through its menu command.' }
    if ($process.ExitCode -ne 0) { throw "Tray exit code was $($process.ExitCode)." }
    Start-Sleep -Milliseconds 300
    if ([BnpWinUiSmoke.Native]::IsWindow([IntPtr]$tray)) { throw 'Tray message window still exists after exit.' }

    $log = Get-Content (Join-Path $smoke 'logs\bnet-patcher.log') -Raw -Encoding UTF8
    if ($log -match 'agent_attached|product_protected|agent_attach_error') {
        throw 'Paused tray attempted Agent attachment or protection.'
    }
    $startupAfter = (Get-ItemProperty $runKey -Name 'BNet-Patcher' -ErrorAction SilentlyContinue).'BNet-Patcher'
    if ($startupAfter -ne $startupBefore) { throw 'Default startup setting changed the Run registry value.' }

    $resultObject = [PSCustomObject]@{
        UiFramework = 'WinUI 3 (shared Windows App SDK 1.8 Runtime)'
        UiLanguage = $UiLanguage
        UiAutomationHost = (Split-Path -Leaf $powerShellHost)
        Paused = $true
        Products = $state.products.Count
        RowCountInUi = @($snapWide.Rows).Count
        SingleInstance = $true
        TrayIconRegistered = $true
        TrayClickOpensWindow = $true
        CloseHidesWindow = $true
        Resizable = $true
        NarrowSize = "${narrowW}x${narrowH}"
        WideSize = "${wideW}x${wideH}"
        StatusColumnRelativeXDelta = [math]::Round($wideStatusRelX - $narrowStatusRelX, 1)
        MinClampedSize = "${minW}x${minH}"
        DpiAwarenessPerMonitor = $true
        WindowDpi = $windowDpi
        ButtonsChecked = 7
        CleanExit = $true
        AgentAttachAttempts = 0
        StartupRegistryUnchanged = $true
    }
    $resultJson = $resultObject | ConvertTo-Json -Depth 3
    [System.IO.File]::WriteAllText((Join-Path $smoke 'smoke-result.json'), $resultJson, [System.Text.UTF8Encoding]::new($false))
    Write-Output "WinUI tray smoke passed (UI=$UiLanguage): $($state.products.Count) products, resizable/DPI-aware, single instance, clean exit"
} finally {
    foreach ($item in @($second, $process)) {
        if ($item -and -not $item.HasExited) {
            Stop-Process -Id $item.Id -Force -ErrorAction SilentlyContinue
            [void]$item.WaitForExit(2000)
        }
    }
}
exit 0
