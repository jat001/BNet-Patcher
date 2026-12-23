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

function Get-JsonProp {
    param($Object, [string]$Name)
    if ($null -eq $Object) { return $null }
    if ($Object -is [System.Collections.IDictionary]) {
        foreach ($k in $Object.Keys) {
            if ([string]$k -eq $Name) { return $Object[$k] }
        }
        return $null
    }
    $prop = $Object.PSObject.Properties[$Name]
    if ($null -ne $prop) { return $prop.Value }
    return $null
}

function Read-JsonFast {
    param([string]$Path)
    $text = [System.IO.File]::ReadAllText($Path)
    if ($PSVersionTable.PSVersion.Major -lt 6) {
        Add-Type -AssemblyName System.Web.Extensions -ErrorAction Stop
        $serializer = New-Object System.Web.Script.Serialization.JavaScriptSerializer
        $serializer.MaxJsonLength = 268435456
        $serializer.RecursionLimit = 100
        return $serializer.DeserializeObject($text)
    }
    return ($text | ConvertFrom-Json -AsHashtable)
}

function New-OrdinalSet {
    return , (New-Object 'System.Collections.Generic.HashSet[string]' ([System.StringComparer]::OrdinalIgnoreCase))
}

function Initialize-CatalogMap {
    param($CatalogData)
    $pkgMap = New-Object 'System.Collections.Generic.Dictionary[string,object]' ([System.StringComparer]::OrdinalIgnoreCase)
    $depsMap = New-Object 'System.Collections.Generic.Dictionary[string,string[]]' ([System.StringComparer]::OrdinalIgnoreCase)
    $titleMap = New-Object 'System.Collections.Generic.Dictionary[string,string]' ([System.StringComparer]::OrdinalIgnoreCase)
    $sizeMap = New-Object 'System.Collections.Generic.Dictionary[string,int64]' ([System.StringComparer]::OrdinalIgnoreCase)

    $packages = Get-JsonProp $CatalogData 'packages'
    if ($null -eq $packages) {
        return @{ Pkgs = $pkgMap; Deps = $depsMap; Titles = $titleMap; Sizes = $sizeMap }
    }

    foreach ($pkg in $packages) {
        $id = [string](Get-JsonProp $pkg 'id')
        if ([string]::IsNullOrWhiteSpace($id)) { continue }

        # When multiple versions share an ID, keep the numerically newest entry.
        $versionStr = [string](Get-JsonProp $pkg 'version')
        $replace = $true
        if ($pkgMap.ContainsKey($id)) {
            $existingVer = [string](Get-JsonProp $pkgMap[$id] 'version')
            try {
                $vNew = [System.Version]::Parse(($versionStr -replace '[^0-9.].*$', ''))
                $vOld = [System.Version]::Parse(($existingVer -replace '[^0-9.].*$', ''))
                $replace = ($vNew -gt $vOld)
            } catch {
                $replace = ($versionStr -gt $existingVer)
            }
        }
        if (-not $replace) { continue }

        $pkgMap[$id] = $pkg

        $depList = New-Object 'System.Collections.Generic.List[string]'
        $deps = Get-JsonProp $pkg 'dependencies'
        if ($null -ne $deps) {
            if ($deps -is [System.Collections.IDictionary]) {
                foreach ($key in @($deps.Keys)) {
                    $val = $deps[$key]
                    $dtype = ''
                    if ($val -is [string]) {
                        $dtype = $val
                    } elseif ($null -ne $val) {
                        $dtype = [string](Get-JsonProp $val 'type')
                    }
                    if ($dtype -eq 'Optional' -or $dtype -eq 'Recommended') { continue }
                    $depList.Add([string]$key)
                }
            }
        }
        $depsMap[$id] = $depList.ToArray()

        $title = ''
        $lrs = Get-JsonProp $pkg 'localizedResources'
        if ($null -ne $lrs) {
            foreach ($lr in $lrs) {
                $lang = [string](Get-JsonProp $lr 'language')
                if ($lang -eq 'zh-cn') { $title = [string](Get-JsonProp $lr 'title'); break }
            }
            if ([string]::IsNullOrWhiteSpace($title)) {
                foreach ($lr in $lrs) {
                    $t = [string](Get-JsonProp $lr 'title')
                    if (-not [string]::IsNullOrWhiteSpace($t)) { $title = $t; break }
                }
            }
        }
        if ([string]::IsNullOrWhiteSpace($title)) { $title = $id }
        $titleMap[$id] = $title

        [int64]$totalSize = 0
        $payloads = Get-JsonProp $pkg 'payloads'
        if ($null -ne $payloads) {
            foreach ($pay in $payloads) {
                $sz = Get-JsonProp $pay 'size'
                if ($null -ne $sz) {
                    try { $totalSize += [int64]$sz } catch { }
                }
            }
        }
        $sizeMap[$id] = $totalSize
    }

    return @{ Pkgs = $pkgMap; Deps = $depsMap; Titles = $titleMap; Sizes = $sizeMap }
}

function Get-PackageClosure {
    param([string[]]$RootIds, $DepsMap)
    $result = New-OrdinalSet
    $queued = New-OrdinalSet
    $queue = New-Object 'System.Collections.Generic.Queue[string]'
    foreach ($id in $RootIds) {
        if (-not [string]::IsNullOrWhiteSpace($id) -and $queued.Add($id)) {
            $queue.Enqueue($id)
        }
    }
    while ($queue.Count -gt 0) {
        $cur = $queue.Dequeue()
        if (-not $DepsMap.ContainsKey($cur)) { continue }
        [void]$result.Add($cur)
        foreach ($dep in $DepsMap[$cur]) {
            if ($queued.Add($dep)) { $queue.Enqueue($dep) }
        }
    }
    return , $result
}

function Get-DependencyDefinitions {
    return , @(
        [pscustomobject]@{
            Key = 'msvc'; Label = 'MSVC x64 C++ 编译工具（cl.exe/link.exe/vcvars64.bat）'
            MissingDetail = '未找到完整 x64 MSVC 编译器（vcvars64.bat / cl.exe / link.exe）'
            CandidateIds = @('Microsoft.VisualStudio.Component.VC.Tools.x86.x64')
        },
        [pscustomobject]@{
            Key = 'cmake'; Label = 'CMake 与 Ninja 构建工具'
            MissingDetail = '未找到可用的 CMake 或 Ninja（实例 CMake/Ninja 目录及系统 PATH 均未齐备）'
            CandidateIds = @('Microsoft.VisualStudio.Component.VC.CMake.Project')
        },
        [pscustomobject]@{
            Key = 'winsdk'; Label = 'Windows 11 SDK（头文件、x64 库与 UAP 元数据）'
            MissingDetail = '未找到同时具备 Include/Lib(x64)/UnionMetadata/References 的完整 Windows SDK'
            CandidateIds = @('Microsoft.VisualStudio.Component.Windows11SDK.28000')
        },
        [pscustomobject]@{
            Key = 'msbuild'; Label = 'MSBuild.exe 构建引擎'
            MissingDetail = '实例目录下缺少 MSBuild\Current\Bin\MSBuild.exe'
            CandidateIds = @('Microsoft.Component.MSBuild')
        },
        [pscustomobject]@{
            Key = 'nuget'; Label = 'NuGet Restore targets（PackageReference 还原）'
            MissingDetail = '未找到 MSBuild 可用的 NuGet.targets（VS 或 Build Tools 布局位置均无）'
            CandidateIds = @('Microsoft.VisualStudio.Component.NuGet.BuildTools')
        },
        [pscustomobject]@{
            Key = 'xaml'; Label = '微软官方 C++ XAML targets 与最小运行依赖（WindowsXaml / UWP props / VCLibs.Desktop SDK）'
            MissingDetail = '缺少官方 WindowsXaml C++ targets、Application Type Windows Store props 或 VCLibs.Desktop Extension SDK'
            CandidateIds = @('Microsoft.VisualStudio.ComponentGroup.MSIX.Packaging')
        }
    )
}

function Test-InstanceDependencies {
    param(
        [string]$InstPath,
        [string]$WindowsKitsRoot,
        [string]$MicrosoftSdksRoot
    )

    if ([string]::IsNullOrWhiteSpace($InstPath)) { throw 'Test-InstanceDependencies 的 InstPath 必须是非空实例目录路径。' }

    # 1. MSVC x64 toolchain (vcvars64.bat, cl.exe, link.exe)
    $hasVcvars = Test-Path -LiteralPath (Join-Path $InstPath 'VC\Auxiliary\Build\vcvars64.bat') -PathType Leaf
    $clList = @(Get-ChildItem -Path (Join-Path $InstPath 'VC\Tools\MSVC\*\bin\Hostx64\x64\cl.exe') -ErrorAction SilentlyContinue)
    $linkList = @(Get-ChildItem -Path (Join-Path $InstPath 'VC\Tools\MSVC\*\bin\Hostx64\x64\link.exe') -ErrorAction SilentlyContinue)
    $msvcOk = $hasVcvars -and ($clList.Count -gt 0) -and ($linkList.Count -gt 0)

    # 2. CMake and Ninja (match scripts/build.ps1 resolution rules)
    $instCmake = Join-Path $InstPath 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
    $cmakeCmd = Get-Command cmake -ErrorAction SilentlyContinue
    $cmakeOk = (Test-Path -LiteralPath $instCmake -PathType Leaf) -or ($null -ne $cmakeCmd -and (Test-Path -LiteralPath $cmakeCmd.Source -PathType Leaf))
    $instNinja = Join-Path $InstPath 'Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe'
    $ninjaCmd = Get-Command ninja -ErrorAction SilentlyContinue
    $ninjaOk = (Test-Path -LiteralPath $instNinja -PathType Leaf) -or ($null -ne $ninjaCmd -and (Test-Path -LiteralPath $ninjaCmd.Source -PathType Leaf))
    $cmakeAllOk = $cmakeOk -and $ninjaOk

    # 3. Complete Windows 10/11 SDK (headers, x64 um libs, UAP facade metadata, References)
    $sdkOk = $false
    if (Test-Path -LiteralPath $WindowsKitsRoot -PathType Container) {
        $incRoot = Join-Path $WindowsKitsRoot 'Include'
        if (Test-Path -LiteralPath $incRoot -PathType Container) {
            $incDirs = @(Get-ChildItem -LiteralPath $incRoot -Directory -ErrorAction SilentlyContinue | Sort-Object Name -Descending)
            foreach ($dir in $incDirs) {
                $v = $dir.Name
                $hWin = Join-Path $WindowsKitsRoot "Include\$v\um\Windows.h"
                $libK = Join-Path $WindowsKitsRoot "Lib\$v\um\x64\kernel32.lib"
                $winmd = Join-Path $WindowsKitsRoot "UnionMetadata\$v\Facade\Windows.winmd"
                $refs = Join-Path $WindowsKitsRoot "References\$v"
                if ((Test-Path -LiteralPath $hWin -PathType Leaf) -and
                    (Test-Path -LiteralPath $libK -PathType Leaf) -and
                    (Test-Path -LiteralPath $winmd -PathType Leaf) -and
                    (Test-Path -LiteralPath $refs -PathType Container)) {
                    $sdkOk = $true
                    break
                }
            }
        }
    }

    # 4. MSBuild.exe
    $msbuildOk = Test-Path -LiteralPath (Join-Path $InstPath 'MSBuild\Current\Bin\MSBuild.exe') -PathType Leaf

    # 5. NuGet restore targets (VS layout and Build Tools layout locations)
    $nugetVsTargets = Join-Path $InstPath 'Common7\IDE\CommonExtensions\Microsoft\NuGet\NuGet.targets'
    $nugetBtTargets = Join-Path $InstPath 'MSBuild\Current\Bin\NuGet.targets'
    $nugetOk = (Test-Path -LiteralPath $nugetVsTargets -PathType Leaf) -or (Test-Path -LiteralPath $nugetBtTargets -PathType Leaf)

    # 6. Microsoft's official MSBuild C++ XAML targets + UWP application type + VCLibs.Desktop Extension SDK
    $xamlTargets = @(Get-ChildItem -Path (Join-Path $InstPath 'MSBuild\Microsoft\WindowsXaml\v*\Microsoft.Windows.UI.Xaml.CPP.Targets') -ErrorAction SilentlyContinue)
    $uwpDefaultProps = @(Get-ChildItem -Path (Join-Path $InstPath 'MSBuild\Microsoft\VC\v*\Application Type\Windows Store\10.0\Default.props') -ErrorAction SilentlyContinue)
    $uwpX64Props = @(Get-ChildItem -Path (Join-Path $InstPath 'MSBuild\Microsoft\VC\v*\Application Type\Windows Store\10.0\Platforms\x64\Platform.props') -ErrorAction SilentlyContinue)
    $vclibsSdk = Join-Path $MicrosoftSdksRoot 'Extension SDKs\Microsoft.VCLibs.Desktop\14.0\SDKManifest.xml'
    $vclibsSdkAlt = Join-Path $WindowsKitsRoot 'Extension SDKs\Microsoft.VCLibs.Desktop\14.0\SDKManifest.xml'
    $vclibsOk = (Test-Path -LiteralPath $vclibsSdk -PathType Leaf) -or (Test-Path -LiteralPath $vclibsSdkAlt -PathType Leaf)
    $xamlOk = ($xamlTargets.Count -gt 0) -and ($uwpDefaultProps.Count -gt 0) -and ($uwpX64Props.Count -gt 0) -and $vclibsOk

    $satMap = @{
        msvc = $msvcOk; cmake = $cmakeAllOk; winsdk = $sdkOk
        msbuild = $msbuildOk; nuget = $nugetOk; xaml = $xamlOk
    }
    $items = @()
    foreach ($def in (Get-DependencyDefinitions)) {
        $items += [pscustomobject]@{
            Key = $def.Key
            Label = $def.Label
            Satisfied = [bool]$satMap[$def.Key]
            MissingDetail = $def.MissingDetail
            CandidateIds = $def.CandidateIds
        }
    }
    return , $items
}

function Resolve-ComponentPlan {
    param(
        [string[]]$CandidateIds,
        $BaselineIds,
        $DepsMap,
        $SizesMap
    )

    $ordered = @($CandidateIds | Where-Object { -not [string]::IsNullOrWhiteSpace($_) } | Select-Object -Unique)
    $closures = @{}
    foreach ($id in $ordered) {
        $closures[$id] = Get-PackageClosure -RootIds @($id) -DepsMap $DepsMap
    }

    # Larger closures first; skip any root whose non-optional closure is already covered by baseline or earlier roots.
    $sorted = @($ordered | Sort-Object { $closures[$_].Count } -Descending)
    $covered = New-OrdinalSet
    foreach ($b in $BaselineIds) { [void]$covered.Add($b) }
    $selectedRoots = New-Object 'System.Collections.Generic.List[string]'

    foreach ($id in $sorted) {
        $cl = $closures[$id]
        $uncoveredCount = 0
        foreach ($p in $cl) { if (-not $covered.Contains($p)) { $uncoveredCount++ } }
        if ($uncoveredCount -eq 0) { continue }
        $selectedRoots.Add($id)
        foreach ($p in $cl) { [void]$covered.Add($p) }
    }

    # Estimate incremental download over the union of selected root closures that are not in baseline.
    $allSelectedClosure = New-OrdinalSet
    foreach ($id in $selectedRoots) {
        foreach ($p in $closures[$id]) { [void]$allSelectedClosure.Add($p) }
    }
    $newPackages = New-Object 'System.Collections.Generic.List[string]'
    [int64]$estBytes = 0
    foreach ($p in $allSelectedClosure) {
        if (-not $BaselineIds.Contains($p)) {
            $newPackages.Add($p)
            if ($SizesMap.ContainsKey($p)) { $estBytes += $SizesMap[$p] }
        }
    }

    return [pscustomobject]@{
        RootIds = $selectedRoots.ToArray()
        NewPackageIds = $newPackages.ToArray()
        NewPackageCount = $newPackages.Count
        EstimatedDownloadBytes = $estBytes
        BaselineClosureCount = $BaselineIds.Count
    }
}

function ConvertTo-NativeArgString {
    param([string[]]$Arguments)
    $parts = New-Object 'System.Collections.Generic.List[string]'
    foreach ($arg in $Arguments) {
        $s = [string]$arg
        if ($s -notmatch '[\s"]' -and $s.Length -gt 0) {
            $parts.Add($s)
            continue
        }
        $sb = New-Object System.Text.StringBuilder
        [void]$sb.Append('"')
        [int]$backslashes = 0
        foreach ($ch in $s.ToCharArray()) {
            if ($ch -eq '\') {
                $backslashes++
            } elseif ($ch -eq '"') {
                [void]$sb.Append(('\' * ($backslashes * 2 + 1)))
                [void]$sb.Append('"')
                $backslashes = 0
            } else {
                if ($backslashes -gt 0) { [void]$sb.Append(('\' * $backslashes)); $backslashes = 0 }
                [void]$sb.Append($ch)
            }
        }
        if ($backslashes -gt 0) { [void]$sb.Append(('\' * ($backslashes * 2))) }
        [void]$sb.Append('"')
        $parts.Add($sb.ToString())
    }
    return ($parts -join ' ')
}

function Invoke-SetupProcess {
    param([string]$FilePath, [string[]]$Arguments)
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $FilePath
    $psi.Arguments = ConvertTo-NativeArgString -Arguments $Arguments
    $psi.UseShellExecute = $false
    try {
        $p = [System.Diagnostics.Process]::Start($psi)
        $p.WaitForExit()
        return [int]$p.ExitCode
    } catch [System.ComponentModel.Win32Exception] {
        # Fallback to ShellExecute so Windows Installer elevation (UAC) can proceed if required.
        $p2 = Start-Process -FilePath $FilePath -ArgumentList $psi.Arguments -PassThru -Wait
        return [int]$p2.ExitCode
    }
}

function Find-SatisfyingInstancePath {
    param($Instances, [string]$PreferredPath, [string]$WindowsKitsRoot, [string]$MicrosoftSdksRoot)
    if (-not [string]::IsNullOrWhiteSpace($PreferredPath) -and (Test-Path -LiteralPath $PreferredPath -PathType Container)) {
        $deps = Test-InstanceDependencies -InstPath $PreferredPath -WindowsKitsRoot $WindowsKitsRoot -MicrosoftSdksRoot $MicrosoftSdksRoot
        if (@($deps | Where-Object { -not $_.Satisfied }).Count -eq 0) { return $PreferredPath }
    }
    foreach ($inst in $Instances) {
        if ([string]::IsNullOrWhiteSpace($inst)) { continue }
        if (-not (Test-Path -LiteralPath $inst -PathType Container)) { continue }
        $deps = Test-InstanceDependencies -InstPath $inst -WindowsKitsRoot $WindowsKitsRoot -MicrosoftSdksRoot $MicrosoftSdksRoot
        if (@($deps | Where-Object { -not $_.Satisfied }).Count -eq 0) { return $inst }
    }
    return ''
}

# ---------------- Main logic ----------------

$programFilesX86 = ${env:ProgramFiles(x86)}
if ([string]::IsNullOrWhiteSpace($programFilesX86)) { $programFilesX86 = 'C:\Program Files (x86)' }

$defaultInstallerDir = Join-Path $programFilesX86 'Microsoft Visual Studio\Installer'
if ([string]::IsNullOrWhiteSpace($InstallerDirectory)) { $InstallerDirectory = $defaultInstallerDir }

$packagesRoot = Join-Path $env:ProgramData 'Microsoft\VisualStudio\Packages'
if (-not [string]::IsNullOrWhiteSpace($PackagesMetadataDirectory)) { $packagesRoot = $PackagesMetadataDirectory }
$resolvedWindowsKitsRoot = Join-Path $programFilesX86 'Windows Kits\10'
if (-not [string]::IsNullOrWhiteSpace($WindowsKitsRoot)) { $resolvedWindowsKitsRoot = $WindowsKitsRoot }
$resolvedMicrosoftSdksRoot = Join-Path $programFilesX86 'Microsoft SDKs\Windows Kits\10'
if (-not [string]::IsNullOrWhiteSpace($MicrosoftSdksRoot)) { $resolvedMicrosoftSdksRoot = $MicrosoftSdksRoot }

$setupExe = Join-Path $InstallerDirectory 'setup.exe'
$vswhereExe = Join-Path $InstallerDirectory 'vswhere.exe'
$hasInstaller = Test-Path -LiteralPath $setupExe -PathType Leaf

# Discover installed VS instances (including BuildTools via -products *).
$instances = New-Object 'System.Collections.Generic.List[string]'
if (Test-Path -LiteralPath $vswhereExe -PathType Leaf) {
    try {
        $rawPaths = @(& $vswhereExe -products * -property installationPath 2>$null)
        foreach ($line in $rawPaths) {
            $p = ([string]$line).Trim()
            if ($p -and (Test-Path -LiteralPath $p -PathType Container)) {
                if (-not $instances.Contains($p)) { $instances.Add($p) }
            }
        }
    } catch { }
}
if ($instances.Count -eq 0 -and (Test-Path -LiteralPath (Join-Path $packagesRoot '_Instances') -PathType Container)) {
    $stateFiles = @(Get-ChildItem -Path (Join-Path $packagesRoot '_Instances\*\state.json') -ErrorAction SilentlyContinue)
    foreach ($sf in $stateFiles) {
        try {
            $st = Read-JsonFast $sf.FullName
            $ip = [string](Get-JsonProp $st 'installationPath')
            if ($ip -and (Test-Path -LiteralPath $ip -PathType Container) -and (-not $instances.Contains($ip))) {
                $instances.Add($ip)
            }
        } catch { }
    }
}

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
    $bestInst = $null
    $bestDeps = $null
    $bestMissingCount = [int]::MaxValue
    $bestHasMsvc = $false
    foreach ($ip in $instances) {
        $deps = Test-InstanceDependencies -InstPath $ip -WindowsKitsRoot $resolvedWindowsKitsRoot -MicrosoftSdksRoot $resolvedMicrosoftSdksRoot
        $missingCount = @($deps | Where-Object { -not $_.Satisfied }).Count
        $hasMsvc = [bool](@($deps | Where-Object { $_.Key -eq 'msvc' -and $_.Satisfied }).Count -gt 0)
        $isBetter = $false
        if ($bestInst -eq $null) {
            $isBetter = $true
        } elseif ($missingCount -lt $bestMissingCount) {
            $isBetter = $true
        } elseif ($missingCount -eq $bestMissingCount -and $hasMsvc -and -not $bestHasMsvc) {
            $isBetter = $true
        }
        if ($isBetter) {
            $bestInst = $ip
            $bestDeps = $deps
            $bestMissingCount = $missingCount
            $bestHasMsvc = $hasMsvc
        }
    }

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
