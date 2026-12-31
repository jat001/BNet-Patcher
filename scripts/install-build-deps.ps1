<#
.SYNOPSIS
检测本项目的构建依赖（VS Installer + 至少一个 VS 实例 + 最小必需组件），提示缺失项并按需安装。

.DESCRIPTION
只做依赖检测与缺失依赖安装，不编译项目、不安装/下载任何 Windows App SDK 或游戏语言包。
检测原则：
  1. 以“文件是否存在/工具是否可用”判定每项依赖是否已满足，只要文件已具备就绝不重复安装对应组件
     （例如官方 C++ XAML targets 已通过其它方式装好时，不会重复安装 MSIX targets 组）。
  2. 对需要补装的组件，结合安装器 catalog 的非 Optional/非 Recommended 依赖闭包做差集与子集去重：
     闭包展开时按目标实例的 productArch、本机兼容 machineArch 与已安装语言过滤 catalog 中的架构/语言变体，
     与微软安装器的适用性过滤保持一致，不会把本机不适用的 ARM64 或其它语言资源包算进预估新增下载；
     闭包已被其他已选根组件或已安装包覆盖的候选根不再重复传给安装器。
  3. 有现成 VS 实例时，在现有实例上只补缺失部分，不新建实例。
     没有任何 VS 实例时，安装微软官方 Visual Studio Build Tools（官方默认路径，不传 --installPath）。
  4. 默认交互询问是否安装，用户输入 y/yes 才执行；传入 -Yes（或 -Y）可绕过询问直接安装缺失项。
  5. 脚本自身绝不修改用户的 VS 安装（除非用户确认安装），也不会在后台强杀安装器进程。
  6. 默认平台为 pwsh（PowerShell 7+），同时完整兼容 Windows PowerShell 5.1（powershell.exe）。
  7. 依赖检测函数、实例发现与闭包计算放在 scripts/build-deps-common.ps1，与 build.ps1 构建前检查共享同一实现。

.PARAMETER Yes
跳过脚本的 Y/N 确认询问，直接通过微软官方安装器安装检测到的缺失依赖。别名：-Y。

.PARAMETER DryRun
只执行检测和安装计划计算（含待安装根组件列表与预估增量下载量），不询问、不下载、不安装任何内容。

.PARAMETER InstallerDirectory
可选：指定 Visual Studio Installer 所在目录（默认自动使用 C:\Program Files (x86)\Microsoft Visual Studio\Installer）。

.PARAMETER PackagesMetadataDirectory
可选：指定 Visual Studio 实例元数据目录（默认 %ProgramData%\Microsoft\VisualStudio\Packages），用于读取实例已安装包集合与通道 catalog 以计算最小闭包。

.PARAMETER WindowsKitsRoot
可选：指定 Windows Kits 10 根目录（默认 %ProgramFiles(x86)%\Windows Kits\10），用于检测 SDK 头文件、x64 库与 UAP 元数据。

.EXAMPLE
pwsh -ExecutionPolicy Bypass -File .\scripts\install-build-deps.ps1
在默认平台 pwsh 中检测缺失依赖，列出清单并询问是否安装。

.EXAMPLE
pwsh -File .\scripts\install-build-deps.ps1 -Yes
在 pwsh 中检测到缺失依赖后直接安装，不询问。

.EXAMPLE
powershell.exe -ExecutionPolicy Bypass -File .\scripts\install-build-deps.ps1 -DryRun
在 Windows PowerShell 5.1 中只查看缺失依赖与最小安装计划，不做任何修改（脚本同样兼容 5.1）。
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

Write-Output '=== 构建依赖检测 ==='
Write-Output ("VS Installer: " + $(if ($hasInstaller) { '已安装' } else { "未找到（$InstallerDirectory）" }))
if ($instances.Count -gt 0) {
    Write-Output "VS 实例（$($instances.Count) 个）："
    foreach ($ip in $instances) { Write-Output "  - $ip" }
} else {
    Write-Output 'VS 实例: 0'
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
        Write-Output "构建依赖已就绪：$satisfyingPath"
        if ($DryRun) { Write-Output '[DryRun] 未做任何更改。' }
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
    Write-Output "目标实例: $targetInstPath"
    Write-Output '缺失依赖：'
    foreach ($d in $instanceDeps) {
        if ($d.Satisfied) { continue }
        Write-Output ("  - {0}：{1}" -f $d.Label, $d.MissingDetail)
        $missingItems.Add($d)
    }
} else {
    Write-Output '目标：安装 Visual Studio Build Tools（默认路径）'
    Write-Output '待补组件：'
    # Build Tools default closure (without Optional/Recommended) already provides MSBuild and NuGet.
    foreach ($d in (Get-DependencyDefinitions)) {
        if ($d.Key -eq 'msbuild' -or $d.Key -eq 'nuget') { continue }
        Write-Output ("  - " + $d.Label)
        $missingItems.Add($d)
    }
    if (-not $hasInstaller) {
        Write-Output '  - Visual Studio Installer（经官方 Bootstrapper 安装）'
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
Write-Output "待安装根组件（$($selectedRootIds.Count) 个）："
foreach ($rid in $selectedRootIds) {
    $t = $rid
    if ($null -ne $catalogMap -and $catalogMap.Titles.ContainsKey($rid)) { $t = $catalogMap.Titles[$rid] }
    if ($t -ne $rid) { Write-Output ("  - {0} ({1})" -f $t, $rid) } else { Write-Output ("  - " + $t) }
}
if ($plan.NewPackageCount -gt 0) {
    $mib = [math]::Round($plan.EstimatedDownloadBytes / 1MB, 2)
    Write-Output ("预估新增下载: 约 {0} 个包、{1} MiB" -f $plan.NewPackageCount, $mib)
} else {
    Write-Output '预估新增下载: 由安装器在线解析'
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
        $answer = Read-Host '是否安装以上缺失依赖？[y/N]'
    } catch {
        Write-Output '无法读取交互输入（未传入 -Yes），已取消安装。'
        exit 2
    }
    $normalized = ''
    if ($null -ne $answer) { $normalized = $answer.Trim().ToLowerInvariant() }
    if ($normalized -ne 'y' -and $normalized -ne 'yes') {
        Write-Output '已取消安装。'
        exit 2
    }
} else {
    Write-Output ''
    Write-Output '开始安装缺失依赖…'
}

# Refuse to run concurrently with another VS Installer session.
$runningSetup = @(Get-Process -Name setup, vs_installer -ErrorAction SilentlyContinue)
if ($runningSetup.Count -gt 0) {
    Write-Output 'Visual Studio Installer 正在运行，请关闭后重试。'
    exit 1
}

$ProgressPreference = 'SilentlyContinue'
$exitCode = 0
$argsList = $plannedArgs

if ($mode -eq 'modify') {
    Write-Output ''
    Write-Output ("正在执行: setup.exe " + (ConvertTo-NativeArgString -Arguments $argsList))
    $exitCode = Invoke-SetupProcess -FilePath $setupExe -Arguments $argsList
} elseif ($hasInstaller) {
    # Existing VS Installer, no instances: install Build Tools with official default path (no --installPath).
    Write-Output ''
    Write-Output ("正在执行: setup.exe " + (ConvertTo-NativeArgString -Arguments $argsList))
    $exitCode = Invoke-SetupProcess -FilePath $setupExe -Arguments $argsList
} else {
    # Bare machine without VS Installer: download official Build Tools bootstrapper (default path, --wait supported by bootstrapper).
    $btUrl = 'https://aka.ms/vs/18/stable/vs_BuildTools.exe'
    $btDir = Join-Path $env:TEMP 'bnp-build-deps-bootstrap'
    New-Item -ItemType Directory -Force -Path $btDir | Out-Null
    $btExe = Join-Path $btDir 'vs_BuildTools.exe'
    Write-Output ''
    Write-Output "下载 Build Tools Bootstrapper: $btUrl"
    try {
        Invoke-WebRequest -Uri $btUrl -OutFile $btExe -UseBasicParsing -TimeoutSec 300
    } catch {
        Write-Output ("Bootstrapper 下载失败: " + $_.Exception.Message)
        exit 1
    }
    $sig = Get-AuthenticodeSignature -FilePath $btExe -ErrorAction SilentlyContinue
    if ($null -eq $sig -or $sig.Status -ne 'Valid' -or $sig.SignerCertificate.Subject -notmatch 'Microsoft') {
        Write-Output 'Bootstrapper 微软数字签名验证失败，已中止。'
        exit 1
    }
    Write-Output ("正在执行: vs_BuildTools.exe " + (ConvertTo-NativeArgString -Arguments $argsList))
    $exitCode = Invoke-SetupProcess -FilePath $btExe -Arguments $argsList
}

Write-Output ("安装器返回码: {0}，正在校验依赖文件…" -f $exitCode)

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
    Write-Output "构建依赖已就绪：$okPath"
    Write-Output '构建命令: pwsh -File .\scripts\build.ps1 -Configuration Release'
    exit 0
}

Write-Output ''
Write-Output ("安装未完成（返回码 {0}），依赖自检未通过。" -f $exitCode)
if ($mode -eq 'modify') {
    $afterDeps = Test-InstanceDependencies -InstPath $targetInstPath -WindowsKitsRoot $resolvedWindowsKitsRoot
    Write-Output '仍缺失：'
    foreach ($d in $afterDeps) {
        if (-not $d.Satisfied) { Write-Output ("  - {0}（{1}）" -f $d.Label, $d.MissingDetail) }
    }
}
$recentLogs = @(Get-ChildItem -Path (Join-Path $env:TEMP 'dd_*.log') -ErrorAction SilentlyContinue | Sort-Object LastWriteTime -Descending | Select-Object -First 5)
if ($recentLogs.Count -gt 0) {
    Write-Output '近期安装日志：'
    foreach ($lf in $recentLogs) { Write-Output ("  - " + $lf.FullName) }
}
exit 1
