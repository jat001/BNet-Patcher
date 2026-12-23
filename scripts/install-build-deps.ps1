<#
.SYNOPSIS
检测本项目的构建依赖（VS Installer + 至少一个 VS 实例 + 最小必需组件），提示缺失项并按需安装。

.DESCRIPTION
只做依赖检测与缺失依赖安装，不编译项目、不安装/下载任何 Windows App SDK 或游戏语言包。
检测原则：
  1. 以“文件是否存在/工具是否可用”判定每项依赖是否已满足，只要文件已具备就绝不重复安装对应组件
     （例如官方 C++ XAML targets 已通过其它方式装好时，不会重复安装 MSIX targets 组）。
  2. 对需要补装的组件，结合安装器 catalog 的非 Optional/非 Recommended 依赖闭包做差集与子集去重：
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

.PARAMETER MicrosoftSdksRoot
可选：指定 Microsoft SDKs\Windows Kits\10 根目录（默认 %ProgramFiles(x86)%\Microsoft SDKs\Windows Kits\10），用于检测 VCLibs.Desktop Extension SDK。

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

    [string]$WindowsKitsRoot = '',

    [string]$MicrosoftSdksRoot = ''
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
    -WindowsKitsRoot $WindowsKitsRoot `
    -MicrosoftSdksRoot $MicrosoftSdksRoot
$defaultInstallerDir = $depDirs.DefaultInstallerDirectory
$InstallerDirectory = $depDirs.InstallerDirectory
$packagesRoot = $depDirs.PackagesRoot
$resolvedWindowsKitsRoot = $depDirs.WindowsKitsRoot
$resolvedMicrosoftSdksRoot = $depDirs.MicrosoftSdksRoot

$setupExe = Join-Path $InstallerDirectory 'setup.exe'
$vswhereExe = Join-Path $InstallerDirectory 'vswhere.exe'
$hasInstaller = Test-Path -LiteralPath $setupExe -PathType Leaf

# Discover installed VS instances (shared helper, including BuildTools via -products *).
$instances = @(Get-InstalledVsInstances -InstallerDirectory $InstallerDirectory -PackagesRoot $packagesRoot)

Write-Output '=== BNet-Patcher 构建依赖检测 ==='
Write-Output ("VS Installer: " + $(if ($hasInstaller) { "已安装 ($setupExe)" } else { "缺少（未在 $InstallerDirectory 找到 setup.exe）" }))
if ($instances.Count -gt 0) {
    Write-Output ("已安装 VS 实例数: $($instances.Count)")
    foreach ($ip in $instances) { Write-Output "  - $ip" }
} else {
    Write-Output '已安装 VS 实例数: 0（没有任何 VS 实例）'
}

# Evaluate dependencies on all existing instances (or plan Build Tools if none).
$mode = ''
$targetInstPath = ''
$instanceDeps = $null

if ($instances.Count -gt 0) {
    $best = Select-BestVsInstance -Instances $instances -WindowsKitsRoot $resolvedWindowsKitsRoot -MicrosoftSdksRoot $resolvedMicrosoftSdksRoot
    $bestInst = $best.Path
    $bestDeps = $best.Dependencies

    $satisfyingPath = Find-SatisfyingInstancePath -Instances $instances -PreferredPath '' -WindowsKitsRoot $resolvedWindowsKitsRoot -MicrosoftSdksRoot $resolvedMicrosoftSdksRoot
    if (-not [string]::IsNullOrWhiteSpace($satisfyingPath)) {
        Write-Output ''
        Write-Output "构建依赖已全部就绪（位于 $satisfyingPath），无需安装任何组件。"
        if ($DryRun) { Write-Output '[DryRun] 仅检测，未做任何更改。' }
        exit 0
    }

    $mode = 'modify'
    $targetInstPath = $bestInst
    $instanceDeps = $bestDeps
} else {
    $mode = 'buildtools'
}

# Print dependency checklist for target scope.
Write-Output ''
if ($mode -eq 'modify') {
    Write-Output "目标实例（按需补缺失，不新建实例）: $targetInstPath"
} else {
    Write-Output '目标：安装 Visual Studio Build Tools（官方默认安装路径，不指定 --installPath）'
}

$missingItems = New-Object 'System.Collections.Generic.List[object]'
if ($mode -eq 'modify') {
    foreach ($d in $instanceDeps) {
        $tag = if ($d.Satisfied) { '[已具备]' } else { '[缺少]  ' }
        Write-Output ("  {0} {1}" -f $tag, $d.Label)
        if (-not $d.Satisfied) {
            Write-Output ("         原因: " + $d.MissingDetail)
            $missingItems.Add($d)
        }
    }
} else {
    # When no VS instance exists, Build Tools default closure (without Optional/Recommended) already provides MSBuild and NuGet.
    foreach ($d in (Get-DependencyDefinitions)) {
        $isProvidedByBtDefault = ($d.Key -eq 'msbuild' -or $d.Key -eq 'nuget')
        if ($isProvidedByBtDefault) {
            Write-Output ("  [随 Build Tools 默认环境提供] {0}（无需重复 --add）" -f $d.Label)
        } else {
            Write-Output ("  [缺少]   " + $d.Label + "（将按需安装）")
            $missingItems.Add($d)
        }
    }
    if (-not $hasInstaller) {
        Write-Output '  [缺少]   Visual Studio Installer（将先通过官方 Build Tools Bootstrapper 安装）'
    }
}

# Build candidate root IDs from missing items.
$candidateIds = New-Object 'System.Collections.Generic.List[string]'
foreach ($mi in $missingItems) {
    foreach ($cid in $mi.CandidateIds) {
        if (-not $candidateIds.Contains($cid)) { $candidateIds.Add($cid) }
    }
}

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
                $catalogMap = Initialize-CatalogMap (Read-JsonFast $catFile)
                break
            } catch { }
        }
    }
}

if ($null -eq $catalogMap -and $mode -eq 'modify' -and -not [string]::IsNullOrWhiteSpace($targetInstPath)) {
    # Fallback to instance-local catalog if channel catalog not cached.
    foreach ($sf in @(Get-ChildItem -Path (Join-Path $packagesRoot '_Instances\*\state.json') -ErrorAction SilentlyContinue)) {
        try {
            $st = Read-JsonFast $sf.FullName
            if ([string](Get-JsonProp $st 'installationPath') -eq $targetInstPath) {
                $instCat = Join-Path $sf.DirectoryName 'catalog.json'
                if (Test-Path -LiteralPath $instCat -PathType Leaf) {
                    $catalogMap = Initialize-CatalogMap (Read-JsonFast $instCat)
                }
                break
            }
        } catch { }
    }
}

$plan = $null
if ($mode -eq 'modify') {
    if (-not [string]::IsNullOrWhiteSpace($targetInstPath)) {
        foreach ($sf in @(Get-ChildItem -Path (Join-Path $packagesRoot '_Instances\*\state.json') -ErrorAction SilentlyContinue)) {
            try {
                $st = Read-JsonFast $sf.FullName
                if ([string](Get-JsonProp $st 'installationPath') -eq $targetInstPath) {
                    $spFile = Join-Path $sf.DirectoryName 'state.packages.json'
                    if (Test-Path -LiteralPath $spFile -PathType Leaf) {
                        $sp = Read-JsonFast $spFile
                        foreach ($p in @(Get-JsonProp $sp 'packages')) {
                            $pkgId = [string](Get-JsonProp $p 'id')
                            if ($pkgId) { [void]$baselineIds.Add($pkgId) }
                        }
                    }
                    break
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
Write-Output ("缺失依赖项数: {0}；按最小闭包去重后需安装/新增的根组件数: {1}" -f $missingItems.Count, $selectedRootIds.Count)
foreach ($rid in $selectedRootIds) {
    $t = $rid
    if ($null -ne $catalogMap -and $catalogMap.Titles.ContainsKey($rid)) { $t = $catalogMap.Titles[$rid] }
    Write-Output ("  - {0}  ({1})" -f $t, $rid)
}
if ($plan.NewPackageCount -gt 0) {
    $mib = [math]::Round($plan.EstimatedDownloadBytes / 1MB, 2)
    Write-Output ("预估新增底层包下载（不含已安装部分）: 约 {0} 个包、{1} MiB（安装器实际计划以执行时为准）" -f $plan.NewPackageCount, $mib)
} else {
    Write-Output '预估新增底层包下载: 由安装器在线解析（本地无完整通道 catalog 缓存或差集为空）。'
}
if ($mode -eq 'buildtools') {
    Write-Output '安装路径：Build Tools 官方默认路径（不传 --installPath，由微软安装器决定）。'
}
Write-Output '安装方式：微软官方 Visual Studio Installer（或官方 vs_BuildTools.exe Bootstrapper）；不下载语言包、不改工作负荷已选项。'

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
        Write-Output ("[DryRun] 计划安装器参数: setup.exe " + (ConvertTo-NativeArgString -Arguments $plannedArgs))
    } else {
        Write-Output ("[DryRun] 计划先下载并执行官方 Bootstrapper: vs_BuildTools.exe " + (ConvertTo-NativeArgString -Arguments $plannedArgs))
    }
    Write-Output '[DryRun] 仅预览检测与最小安装计划：未询问、未下载、未安装任何内容。'
    exit 0
}

# Interactive confirmation unless -Yes bypasses it.
if (-not $Yes) {
    Write-Output ''
    $answer = ''
    try {
        $answer = Read-Host '是否现在安装以上缺失的构建依赖？[y/N]'
    } catch {
        Write-Output '当前环境无法读取交互输入（未传入 -Yes），已取消安装。'
        exit 2
    }
    $normalized = ''
    if ($null -ne $answer) { $normalized = $answer.Trim().ToLowerInvariant() }
    if ($normalized -ne 'y' -and $normalized -ne 'yes') {
        Write-Output '用户取消安装：未执行任何下载或安装操作。'
        exit 2
    }
} else {
    Write-Output ''
    Write-Output '已传入 -Yes（绕过询问）：开始通过微软官方安装器安装缺失依赖。'
}

# Refuse to run concurrently with another VS Installer session.
$runningSetup = @(Get-Process -Name setup, vs_installer -ErrorAction SilentlyContinue)
if ($runningSetup.Count -gt 0) {
    Write-Output '检测到 Visual Studio Installer（setup.exe）正在运行。请先关闭已打开的 VS Installer 窗口后重新运行本脚本。'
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
    Write-Output "缺少 VS Installer，正在下载微软官方 Build Tools Bootstrapper: $btUrl"
    try {
        Invoke-WebRequest -Uri $btUrl -OutFile $btExe -UseBasicParsing -TimeoutSec 300
    } catch {
        Write-Output ("下载 Build Tools Bootstrapper 失败: " + $_.Exception.Message)
        exit 1
    }
    $sig = Get-AuthenticodeSignature -FilePath $btExe -ErrorAction SilentlyContinue
    if ($null -eq $sig -or $sig.Status -ne 'Valid' -or $sig.SignerCertificate.Subject -notmatch 'Microsoft') {
        Write-Output 'Bootstrapper 文件微软数字签名验证未通过，已中止执行（未运行该文件）。'
        exit 1
    }
    Write-Output ("正在执行: vs_BuildTools.exe " + (ConvertTo-NativeArgString -Arguments $argsList))
    $exitCode = Invoke-SetupProcess -FilePath $btExe -Arguments $argsList
}

Write-Output ("安装器进程返回码: {0}（0=成功，3010=需重启但已安装）。开始校验构建依赖文件是否全部到位..." -f $exitCode)

# Post-install verification with polling (handles self-update respawn and background child setup processes).
$preferred = $targetInstPath
$timeoutSeconds = 1200
$deadline = (Get-Date).AddSeconds($timeoutSeconds)
$okPath = Find-SatisfyingInstancePath -Instances @($preferred) -PreferredPath $preferred -WindowsKitsRoot $resolvedWindowsKitsRoot -MicrosoftSdksRoot $resolvedMicrosoftSdksRoot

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
    $okPath = Find-SatisfyingInstancePath -Instances $currentInstances -PreferredPath $preferred -WindowsKitsRoot $resolvedWindowsKitsRoot -MicrosoftSdksRoot $resolvedMicrosoftSdksRoot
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
    Write-Output "构建依赖已全部安装并验证通过（位于 $okPath）！"
    Write-Output '现在可以运行 pwsh -File .\scripts\build.ps1 -Configuration Release 进行构建（或在 pwsh 会话中执行 & .\scripts\build.ps1 -Configuration Release）。'
    exit 0
}

Write-Output ''
Write-Output ("安装器返回码为 {0}，且依赖自检仍未全部通过。" -f $exitCode)
if ($mode -eq 'modify') {
    $afterDeps = Test-InstanceDependencies -InstPath $targetInstPath -WindowsKitsRoot $resolvedWindowsKitsRoot -MicrosoftSdksRoot $resolvedMicrosoftSdksRoot
    Write-Output '以下构建依赖仍缺失：'
    foreach ($d in $afterDeps) {
        if (-not $d.Satisfied) { Write-Output ("  - {0} ({1})" -f $d.Label, $d.MissingDetail) }
    }
}
$recentLogs = @(Get-ChildItem -Path (Join-Path $env:TEMP 'dd_*.log') -ErrorAction SilentlyContinue | Sort-Object LastWriteTime -Descending | Select-Object -First 5)
if ($recentLogs.Count -gt 0) {
    Write-Output '最近安装器日志文件（供排查）：'
    foreach ($lf in $recentLogs) { Write-Output ("  - " + $lf.FullName) }
}
Write-Output '若安装过程中被 UAC 拒绝、网络中断或实例适用性受限，可在管理员 pwsh（或 Windows PowerShell 5.1）中重新运行本脚本。'
exit 1
