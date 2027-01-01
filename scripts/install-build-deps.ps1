<#
.SYNOPSIS
Checks this project's build dependencies and installs only the missing ones after confirmation.

.DESCRIPTION
Dependency detection and missing-dependency installation only; never builds the project or installs
Windows App SDK or game language packs.
Rules:
  1. A dependency is satisfied when its required files/tools exist; satisfied items are never reinstalled.
  2. Missing components use non-Optional/non-Recommended catalog closures with subset deduplication and
     applicability filtering (productArch, machineArch, installed languages) matching VS Installer.
  3. Modifies the best existing VS instance; if no VS instance exists, installs Visual Studio Build Tools
     to its official default path (no --installPath).
  4. Asks y/yes by default; -Yes (or -Y) skips the prompt. -DryRun prints the plan and makes no changes.
  5. Never modifies the user's VS installation without confirmation or force-kills installer processes.
  6. Default host is pwsh (PowerShell 7+); Windows PowerShell 5.1 is also supported.
  7. Shares checks and closure logic with build.ps1 via scripts/build-deps-common.ps1.
  8. Automatic UAC elevation: only the installer process is elevated (via runas) when the current
     process is not already elevated. Checks, -DryRun and cancelling never request UAC.
All script output is English-only.

.PARAMETER Yes
Skips the Y/N confirmation prompt. Alias: -Y.

.PARAMETER DryRun
Only checks dependencies and prints the minimal installation plan without prompting, downloading or installing.

.PARAMETER InstallerDirectory
Optional Visual Studio Installer directory (defaults to C:\Program Files (x86)\Microsoft Visual Studio\Installer).

.PARAMETER PackagesMetadataDirectory
Optional VS package metadata directory (defaults to %ProgramData%\Microsoft\VisualStudio\Packages).

.PARAMETER WindowsKitsRoot
Optional Windows Kits 10 root (defaults to %ProgramFiles(x86)%\Windows Kits\10).

.EXAMPLE
pwsh -ExecutionPolicy Bypass -File .\scripts\install-build-deps.ps1
Checks missing dependencies, lists the plan and asks before installing in pwsh.

.EXAMPLE
pwsh -File .\scripts\install-build-deps.ps1 -Yes
Installs missing dependencies without prompting in pwsh.

.EXAMPLE
powershell.exe -ExecutionPolicy Bypass -File .\scripts\install-build-deps.ps1 -DryRun
Previews missing dependencies and the install plan in Windows PowerShell 5.1 without changes.
#>
[CmdletBinding()]
param(
    [Alias('Y')]
    [switch]$Yes,

    [switch]$DryRun,

    [string]$InstallerDirectory = '',

    [string]$PackagesMetadataDirectory = '',

    [string]$WindowsKitsRoot = ''
)

$ErrorActionPreference = 'Stop'

# Dependency checks and instance discovery are shared with build.ps1 via build-deps-common.ps1.
$commonDepsScript = Join-Path $PSScriptRoot 'build-deps-common.ps1'
if (-not (Test-Path -LiteralPath $commonDepsScript -PathType Leaf)) {
    throw "Shared build dependency helper not found: $commonDepsScript"
}
. $commonDepsScript

# ---------------- Main logic ----------------

$depDirs = Resolve-BuildDepsDirectories `
    -InstallerDirectory $InstallerDirectory `
    -PackagesMetadataDirectory $PackagesMetadataDirectory `
    -WindowsKitsRoot $WindowsKitsRoot
$defaultInstallerDir = $depDirs.DefaultInstallerDirectory
$InstallerDirectory = $depDirs.InstallerDirectory
$packagesRoot = $depDirs.PackagesRoot
$resolvedWindowsKitsRoot = $depDirs.WindowsKitsRoot

$setupExe = Join-Path $InstallerDirectory 'setup.exe'
$vswhereExe = Join-Path $InstallerDirectory 'vswhere.exe'
$hasInstaller = Test-Path -LiteralPath $setupExe -PathType Leaf

# Discover installed VS instances (shared helper, including BuildTools via -products *).
$instances = @(Get-InstalledVsInstances -InstallerDirectory $InstallerDirectory -PackagesRoot $packagesRoot)

Write-Output '=== Build Dependency Check ==='
Write-Output ("VS Installer: " + $(if ($hasInstaller) { 'Installed' } else { "Not found ($InstallerDirectory)" }))
if ($instances.Count -gt 0) {
    Write-Output "Visual Studio instances ($($instances.Count)):"
    foreach ($ip in $instances) { Write-Output "  - $ip" }
} else {
    Write-Output 'Visual Studio instances: 0'
}

# Evaluate dependencies on all existing instances (or plan Build Tools if none).
$mode = ''
$targetInstPath = ''
$instanceDeps = $null

if ($instances.Count -gt 0) {
    $best = Select-BestVsInstance -Instances $instances -WindowsKitsRoot $resolvedWindowsKitsRoot
    $bestInst = $best.Path
    $bestDeps = $best.Dependencies

    $satisfyingPath = Find-SatisfyingInstancePath -Instances $instances -PreferredPath '' -WindowsKitsRoot $resolvedWindowsKitsRoot
    if (-not [string]::IsNullOrWhiteSpace($satisfyingPath)) {
        Write-Output ''
        Write-Output "Build dependencies are ready: $satisfyingPath"
        if ($DryRun) { Write-Output '[DryRun] No changes were made.' }
        exit 0
    }

    $mode = 'modify'
    $targetInstPath = $bestInst
    $instanceDeps = $bestDeps
} else {
    $mode = 'buildtools'
}

# Print only missing items; satisfied items add noise.
Write-Output ''
$missingItems = New-Object 'System.Collections.Generic.List[object]'
if ($mode -eq 'modify') {
    Write-Output "Target instance: $targetInstPath"
    Write-Output 'Missing dependencies:'
    foreach ($d in $instanceDeps) {
        if ($d.Satisfied) { continue }
        Write-Output ("  - {0}: {1}" -f $d.Label, $d.MissingDetail)
        $missingItems.Add($d)
    }
} else {
    Write-Output 'Target: install Visual Studio Build Tools (default location)'
    Write-Output 'Components to install:'
    # Build Tools default closure (without Optional/Recommended) already provides MSBuild and NuGet.
    foreach ($d in (Get-DependencyDefinitions)) {
        if ($d.Key -eq 'msbuild' -or $d.Key -eq 'nuget') { continue }
        Write-Output ("  - " + $d.Label)
        $missingItems.Add($d)
    }
    if (-not $hasInstaller) {
        Write-Output '  - Visual Studio Installer (via official Bootstrapper)'
    }
}

# Build candidate root IDs from missing items.
$candidateIds = New-Object 'System.Collections.Generic.List[string]'
foreach ($mi in $missingItems) {
    foreach ($cid in $mi.CandidateIds) {
        if (-not $candidateIds.Contains($cid)) { $candidateIds.Add($cid) }
    }
}

# Locate the target instance's state metadata directory (for baseline and applicability filtering).
$instStateDir = ''
if ($mode -eq 'modify' -and -not [string]::IsNullOrWhiteSpace($targetInstPath)) {
    foreach ($sf in @(Get-ChildItem -Path (Join-Path $packagesRoot '_Instances\*\state.json') -ErrorAction SilentlyContinue)) {
        try {
            $st = Read-JsonFast $sf.FullName
            $ip = [string](Get-JsonProp $st 'installationPath')
            if ([string]::Equals($ip.TrimEnd('\'), $targetInstPath.TrimEnd('\'), [System.StringComparison]::OrdinalIgnoreCase)) {
                $instStateDir = $sf.DirectoryName
                break
            }
        } catch { }
    }
}
$applicability = Get-PackageApplicabilityContext -StateDirectory $instStateDir

# Load catalog to compute minimal non-optional closure plan and incremental download estimate.
$catalogMap = $null
$baselineIds = New-OrdinalSet
$channelUri = 'https://aka.ms/vs/18/stable/channel'

if (Test-Path -LiteralPath (Join-Path $packagesRoot '_Channels') -PathType Container) {
    $channelDirs = @(Get-ChildItem -LiteralPath (Join-Path $packagesRoot '_Channels') -Directory -ErrorAction SilentlyContinue | Sort-Object LastWriteTime -Descending)
    foreach ($cd in $channelDirs) {
        $cmFile = Join-Path $cd.FullName 'channelManifest.json'
        if (Test-Path -LiteralPath $cmFile -PathType Leaf) {
            try {
                $cmObj = Read-JsonFast $cmFile
                $u = [string](Get-JsonProp $cmObj 'updateUri')
                if (-not [string]::IsNullOrWhiteSpace($u)) { $channelUri = $u; break }
            } catch { }
        }
    }
    foreach ($cd in $channelDirs) {
        $catFile = Join-Path $cd.FullName 'catalog.json'
        if (Test-Path -LiteralPath $catFile -PathType Leaf) {
            try {
                $catalogMap = Initialize-CatalogMap (Read-JsonFast $catFile) -Applicability $applicability
                break
            } catch { }
        }
    }
}

if ($null -eq $catalogMap -and $mode -eq 'modify' -and -not [string]::IsNullOrWhiteSpace($instStateDir)) {
    # Fallback to instance-local catalog if channel catalog not cached.
    $instCat = Join-Path $instStateDir 'catalog.json'
    if (Test-Path -LiteralPath $instCat -PathType Leaf) {
        try {
            $catalogMap = Initialize-CatalogMap (Read-JsonFast $instCat) -Applicability $applicability
        } catch { }
    }
}

$plan = $null
if ($mode -eq 'modify') {
    if (-not [string]::IsNullOrWhiteSpace($instStateDir)) {
        $spFile = Join-Path $instStateDir 'state.packages.json'
        if (Test-Path -LiteralPath $spFile -PathType Leaf) {
            try {
                $sp = Read-JsonFast $spFile
                foreach ($p in @(Get-JsonProp $sp 'packages')) {
                    $pkgId = [string](Get-JsonProp $p 'id')
                    if ($pkgId) { [void]$baselineIds.Add($pkgId) }
                }
            } catch { }
        }
    }
    # If baseline metadata missing, treat as empty set (never drops needed roots).
    if ($null -ne $catalogMap) {
        $plan = Resolve-ComponentPlan -CandidateIds $candidateIds.ToArray() -BaselineIds $baselineIds -DepsMap $catalogMap.Deps -SizesMap $catalogMap.Sizes
    }
} else {
    # Build Tools new install: baseline closure of default Build Tools (no Optional, no Recommended).
    if ($null -ne $catalogMap -and $catalogMap.Pkgs.ContainsKey('Microsoft.VisualStudio.Product.BuildTools')) {
        $baselineIds = Get-PackageClosure -RootIds @('Microsoft.VisualStudio.Product.BuildTools') -DepsMap $catalogMap.Deps
        $plan = Resolve-ComponentPlan -CandidateIds $candidateIds.ToArray() -BaselineIds $baselineIds -DepsMap $catalogMap.Deps -SizesMap $catalogMap.Sizes
    } else {
        $rootList = @($candidateIds.ToArray() | Select-Object -Unique)
        $plan = [pscustomobject]@{
            RootIds = $rootList
            NewPackageIds = @()
            NewPackageCount = 0
            EstimatedDownloadBytes = [int64]0
        }
    }
}

# Fallback if catalog was unavailable for modify mode.
if ($null -eq $plan) {
    $plan = [pscustomobject]@{
        RootIds = @($candidateIds.ToArray() | Select-Object -Unique)
        NewPackageIds = @()
        NewPackageCount = 0
        EstimatedDownloadBytes = [int64]0
    }
}

$selectedRootIds = @($plan.RootIds)
Write-Output ''
Write-Output "Root components to install ($($selectedRootIds.Count)):"
# Print component IDs (canonical ASCII) instead of locale-dependent catalog titles.
foreach ($rid in $selectedRootIds) {
    Write-Output ("  - " + $rid)
}
if ($plan.NewPackageCount -gt 0) {
    $mib = [math]::Round($plan.EstimatedDownloadBytes / 1MB, 2)
    Write-Output ("Estimated additional download: about {0} packages, {1} MiB" -f $plan.NewPackageCount, $mib)
} else {
    Write-Output 'Estimated additional download: resolved online by the installer'
}

# Compute the exact argument list that would be passed to Microsoft's installer.
if ($mode -eq 'modify') {
    $plannedArgs = @('modify', '--installPath', $targetInstPath, '--passive', '--norestart')
} elseif ($hasInstaller) {
    $plannedArgs = @('install', '--productId', 'Microsoft.VisualStudio.Product.BuildTools', '--channelUri', $channelUri, '--passive', '--norestart')
} else {
    $plannedArgs = @('--passive', '--norestart', '--wait')
}
foreach ($rid in $selectedRootIds) { $plannedArgs += @('--add', $rid) }

if ($DryRun) {
    Write-Output ''
    if ($mode -ne 'buildtools' -or $hasInstaller) {
        Write-Output ("[DryRun] setup.exe " + (ConvertTo-NativeArgString -Arguments $plannedArgs))
    } else {
        Write-Output ("[DryRun] vs_BuildTools.exe " + (ConvertTo-NativeArgString -Arguments $plannedArgs))
    }
    exit 0
}

# Interactive confirmation unless -Yes bypasses it.
if (-not $Yes) {
    Write-Output ''
    $answer = ''
    try {
        $answer = Read-Host 'Install the missing dependencies above? [y/N]'
    } catch {
        Write-Output 'Could not read interactive input (pass -Yes to skip confirmation). Installation cancelled.'
        exit 2
    }
    $normalized = ''
    if ($null -ne $answer) { $normalized = $answer.Trim().ToLowerInvariant() }
    if ($normalized -ne 'y' -and $normalized -ne 'yes') {
        Write-Output 'Installation cancelled.'
        exit 2
    }
} else {
    Write-Output ''
    Write-Output 'Starting dependency installation...'
}

# Refuse to run concurrently with another VS Installer session.
$runningSetup = @(Get-Process -Name setup, vs_installer -ErrorAction SilentlyContinue)
if ($runningSetup.Count -gt 0) {
    Write-Output 'Visual Studio Installer is currently running. Close it and try again.'
    exit 1
}

$ProgressPreference = 'SilentlyContinue'
$exitCode = 0
$argsList = $plannedArgs

if ($mode -eq 'modify') {
    Write-Output ''
    Write-Output ("Running: setup.exe " + (ConvertTo-NativeArgString -Arguments $argsList))
    $exitCode = Invoke-SetupProcess -FilePath $setupExe -Arguments $argsList -Elevate
} elseif ($hasInstaller) {
    # Existing VS Installer, no instances: install Build Tools with official default path (no --installPath).
    Write-Output ''
    Write-Output ("Running: setup.exe " + (ConvertTo-NativeArgString -Arguments $argsList))
    $exitCode = Invoke-SetupProcess -FilePath $setupExe -Arguments $argsList -Elevate
} else {
    # Bare machine without VS Installer: download official Build Tools bootstrapper (default path, --wait supported by bootstrapper).
    $btUrl = 'https://aka.ms/vs/18/stable/vs_BuildTools.exe'
    $btDir = Join-Path $env:TEMP 'bnp-build-deps-bootstrap'
    New-Item -ItemType Directory -Force -Path $btDir | Out-Null
    $btExe = Join-Path $btDir 'vs_BuildTools.exe'
    Write-Output ''
    Write-Output "Downloading Build Tools Bootstrapper: $btUrl"
    try {
        Invoke-WebRequest -Uri $btUrl -OutFile $btExe -UseBasicParsing -TimeoutSec 300
    } catch {
        Write-Output ("Bootstrapper download failed: " + $_.Exception.Message)
        exit 1
    }
    $sig = Get-AuthenticodeSignature -FilePath $btExe -ErrorAction SilentlyContinue
    if ($null -eq $sig -or $sig.Status -ne 'Valid' -or $sig.SignerCertificate.Subject -notmatch 'Microsoft') {
        Write-Output 'Bootstrapper Microsoft digital signature verification failed. Aborted.'
        exit 1
    }
    Write-Output ("Running: vs_BuildTools.exe " + (ConvertTo-NativeArgString -Arguments $argsList))
    $exitCode = Invoke-SetupProcess -FilePath $btExe -Arguments $argsList -Elevate
}

if ($exitCode -eq 1223) {
    Write-Output ''
    Write-Output 'Installation aborted: administrator elevation (UAC) was cancelled or denied. The installer did not run.'
    exit 1
}

Write-Output ("Installer exit code: {0}. Verifying dependencies..." -f $exitCode)

# Post-install verification with polling (handles self-update respawn and background child setup processes).
$preferred = $targetInstPath
$timeoutSeconds = 1200
$deadline = (Get-Date).AddSeconds($timeoutSeconds)
$okPath = Find-SatisfyingInstancePath -Instances @($preferred) -PreferredPath $preferred -WindowsKitsRoot $resolvedWindowsKitsRoot

while ([string]::IsNullOrWhiteSpace($okPath) -and (Get-Date) -lt $deadline) {
    Start-Sleep -Seconds 5
    $currentInstances = New-Object 'System.Collections.Generic.List[string]'
    $vswhereNow = Join-Path $InstallerDirectory 'vswhere.exe'
    if (-not (Test-Path -LiteralPath $vswhereNow -PathType Leaf)) {
        $vswhereNow = Join-Path $defaultInstallerDir 'vswhere.exe'
    }
    if (Test-Path -LiteralPath $vswhereNow -PathType Leaf) {
        try {
            foreach ($line in @(& $vswhereNow -products * -property installationPath 2>$null)) {
                $p = ([string]$line).Trim()
                if ($p -and (Test-Path -LiteralPath $p -PathType Container) -and (-not $currentInstances.Contains($p))) {
                    $currentInstances.Add($p)
                }
            }
        } catch { }
    }
    if ($mode -eq 'modify' -and -not [string]::IsNullOrWhiteSpace($preferred) -and -not $currentInstances.Contains($preferred)) {
        $currentInstances.Add($preferred)
    }
    $okPath = Find-SatisfyingInstancePath -Instances $currentInstances -PreferredPath $preferred -WindowsKitsRoot $resolvedWindowsKitsRoot
    if ([string]::IsNullOrWhiteSpace($okPath)) {
        $activeInstaller = @(Get-Process -Name setup, vs_installer, vs_buildtools -ErrorAction SilentlyContinue)
        if ($activeInstaller.Count -eq 0) {
            # No installer process left and files still missing: one short grace check for late-spawning processes, then stop.
            Start-Sleep -Seconds 5
            $stillNone = @(Get-Process -Name setup, vs_installer, vs_buildtools -ErrorAction SilentlyContinue)
            if ($stillNone.Count -eq 0) { break }
        }
    }
}

if (-not [string]::IsNullOrWhiteSpace($okPath)) {
    Write-Output ''
    Write-Output "Build dependencies are ready: $okPath"
    Write-Output 'Build command: pwsh -File .\scripts\build.ps1 -Configuration Release'
    exit 0
}

Write-Output ''
Write-Output ("Installation did not complete (exit code {0}); dependency check still fails." -f $exitCode)
if ($mode -eq 'modify') {
    $afterDeps = Test-InstanceDependencies -InstPath $targetInstPath -WindowsKitsRoot $resolvedWindowsKitsRoot
    Write-Output 'Still missing:'
    foreach ($d in $afterDeps) {
        if (-not $d.Satisfied) { Write-Output ("  - {0} ({1})" -f $d.Label, $d.MissingDetail) }
    }
}
$recentLogs = @(Get-ChildItem -Path (Join-Path $env:TEMP 'dd_*.log') -ErrorAction SilentlyContinue | Sort-Object LastWriteTime -Descending | Select-Object -First 5)
if ($recentLogs.Count -gt 0) {
    Write-Output 'Recent installer logs:'
    foreach ($lf in $recentLogs) { Write-Output ("  - " + $lf.FullName) }
}
exit 1
