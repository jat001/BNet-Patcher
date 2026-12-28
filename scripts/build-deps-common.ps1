# Shared build-dependency detection and planning helpers for install-build-deps.ps1 and build.ps1.
# Dot-sourced only: this file defines functions and performs no installation, build, environment or exit side effects.
# Compatible with both pwsh (default platform) and Windows PowerShell 5.1.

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
            MissingDetail = '缺少官方 WindowsXaml C++ targets、Application Type Windows Store props 或 VCLibs.Desktop Extension SDK（位于 Microsoft SDKs\Windows Kits\10\ExtensionSDKs）'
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
    # Note: MSBuild resolves Extension SDKs under 'ExtensionSDKs' (no space) in Microsoft SDKs\Windows Kits\10,
    # and Windows Kits\10 may use either 'ExtensionSDKs' or 'Extension SDKs'. Check both spellings.
    $xamlTargets = @(Get-ChildItem -Path (Join-Path $InstPath 'MSBuild\Microsoft\WindowsXaml\v*\Microsoft.Windows.UI.Xaml.CPP.Targets') -ErrorAction SilentlyContinue)
    $uwpDefaultProps = @(Get-ChildItem -Path (Join-Path $InstPath 'MSBuild\Microsoft\VC\v*\Application Type\Windows Store\10.0\Default.props') -ErrorAction SilentlyContinue)
    $uwpX64Props = @(Get-ChildItem -Path (Join-Path $InstPath 'MSBuild\Microsoft\VC\v*\Application Type\Windows Store\10.0\Platforms\x64\Platform.props') -ErrorAction SilentlyContinue)
    $vclibsRelPaths = @(
        'ExtensionSDKs\Microsoft.VCLibs.Desktop\14.0\SDKManifest.xml',
        'Extension SDKs\Microsoft.VCLibs.Desktop\14.0\SDKManifest.xml'
    )
    $vclibsCandidates = @()
    foreach ($rootDir in @($MicrosoftSdksRoot, $WindowsKitsRoot)) {
        if ([string]::IsNullOrWhiteSpace($rootDir)) { continue }
        foreach ($rel in $vclibsRelPaths) {
            $candidate = Join-Path $rootDir $rel
            if (Test-Path -LiteralPath $candidate -PathType Leaf) { $vclibsCandidates += $candidate }
        }
    }
    $vclibsOk = ($vclibsCandidates.Count -gt 0)
    $xamlOk = ($xamlTargets.Count -gt 0) -and ($uwpDefaultProps.Count -gt 0) -and ($uwpX64Props.Count -gt 0) -and $vclibsOk
    $xamlMissingDetail = ''
    if (-not $xamlOk) {
        $missingParts = New-Object 'System.Collections.Generic.List[string]'
        if ($xamlTargets.Count -eq 0) { $missingParts.Add("WindowsXaml targets ($InstPath\MSBuild\Microsoft\WindowsXaml\v*\Microsoft.Windows.UI.Xaml.CPP.Targets)") }
        if ($uwpDefaultProps.Count -eq 0) { $missingParts.Add("UWP Default.props ($InstPath\MSBuild\Microsoft\VC\v*\Application Type\Windows Store\10.0\Default.props)") }
        if ($uwpX64Props.Count -eq 0) { $missingParts.Add("UWP x64 Platform.props ($InstPath\MSBuild\Microsoft\VC\v*\Application Type\Windows Store\10.0\Platforms\x64\Platform.props)") }
        if (-not $vclibsOk) { $missingParts.Add("VCLibs.Desktop SDKManifest.xml (在 $MicrosoftSdksRoot 与 $WindowsKitsRoot 下的 ExtensionSDKs / Extension SDKs\Microsoft.VCLibs.Desktop\14.0 均未找到)") }
        $xamlMissingDetail = '缺少: ' + ($missingParts -join '；')
    }

    $satMap = @{
        msvc = $msvcOk; cmake = $cmakeAllOk; winsdk = $sdkOk
        msbuild = $msbuildOk; nuget = $nugetOk; xaml = $xamlOk
    }
    $detailMap = @{ xaml = $xamlMissingDetail }
    $items = @()
    foreach ($def in (Get-DependencyDefinitions)) {
        $detail = $def.MissingDetail
        if (-not $satMap[$def.Key] -and $detailMap.ContainsKey($def.Key) -and $detailMap[$def.Key]) {
            $detail = $detailMap[$def.Key]
        }
        $items += [pscustomobject]@{
            Key = $def.Key
            Label = $def.Label
            Satisfied = [bool]$satMap[$def.Key]
            MissingDetail = $detail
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

function Resolve-BuildDepsDirectories {
    param(
        [string]$InstallerDirectory = '',
        [string]$PackagesMetadataDirectory = '',
        [string]$WindowsKitsRoot = '',
        [string]$MicrosoftSdksRoot = ''
    )

    $programFilesX86 = ${env:ProgramFiles(x86)}
    if ([string]::IsNullOrWhiteSpace($programFilesX86)) { $programFilesX86 = 'C:\Program Files (x86)' }

    $defaultInstallerDir = Join-Path $programFilesX86 'Microsoft Visual Studio\Installer'
    $resolvedInstallerDir = $defaultInstallerDir
    if (-not [string]::IsNullOrWhiteSpace($InstallerDirectory)) { $resolvedInstallerDir = $InstallerDirectory }

    $packagesRoot = Join-Path $env:ProgramData 'Microsoft\VisualStudio\Packages'
    if (-not [string]::IsNullOrWhiteSpace($PackagesMetadataDirectory)) { $packagesRoot = $PackagesMetadataDirectory }

    $resolvedWindowsKitsRoot = Join-Path $programFilesX86 'Windows Kits\10'
    if (-not [string]::IsNullOrWhiteSpace($WindowsKitsRoot)) { $resolvedWindowsKitsRoot = $WindowsKitsRoot }

    $resolvedMicrosoftSdksRoot = Join-Path $programFilesX86 'Microsoft SDKs\Windows Kits\10'
    if (-not [string]::IsNullOrWhiteSpace($MicrosoftSdksRoot)) { $resolvedMicrosoftSdksRoot = $MicrosoftSdksRoot }

    return [pscustomobject]@{
        DefaultInstallerDirectory = $defaultInstallerDir
        InstallerDirectory = $resolvedInstallerDir
        PackagesRoot = $packagesRoot
        WindowsKitsRoot = $resolvedWindowsKitsRoot
        MicrosoftSdksRoot = $resolvedMicrosoftSdksRoot
    }
}

function Get-InstalledVsInstances {
    param(
        [string]$InstallerDirectory,
        [string]$PackagesRoot
    )

    # Discover installed VS instances (including BuildTools via -products *).
    $instances = New-Object 'System.Collections.Generic.List[string]'
    $vswhereExe = Join-Path $InstallerDirectory 'vswhere.exe'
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
    if ($instances.Count -eq 0 -and (Test-Path -LiteralPath (Join-Path $PackagesRoot '_Instances') -PathType Container)) {
        $stateFiles = @(Get-ChildItem -Path (Join-Path $PackagesRoot '_Instances\*\state.json') -ErrorAction SilentlyContinue)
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
    return $instances.ToArray()
}

function Select-BestVsInstance {
    param(
        [string[]]$Instances,
        [string]$WindowsKitsRoot,
        [string]$MicrosoftSdksRoot
    )

    $bestInst = ''
    $bestDeps = $null
    $bestMissingCount = [int]::MaxValue
    $bestHasMsvc = $false
    foreach ($ip in $Instances) {
        if ([string]::IsNullOrWhiteSpace($ip) -or -not (Test-Path -LiteralPath $ip -PathType Container)) { continue }
        $deps = Test-InstanceDependencies -InstPath $ip -WindowsKitsRoot $WindowsKitsRoot -MicrosoftSdksRoot $MicrosoftSdksRoot
        $missingCount = @($deps | Where-Object { -not $_.Satisfied }).Count
        $hasMsvc = [bool](@($deps | Where-Object { $_.Key -eq 'msvc' -and $_.Satisfied }).Count -gt 0)
        $isBetter = $false
        if ([string]::IsNullOrEmpty($bestInst)) {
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

    if ([string]::IsNullOrEmpty($bestInst)) { return $null }
    return [pscustomobject]@{
        Path = $bestInst
        Dependencies = $bestDeps
        MissingCount = $bestMissingCount
    }
}
