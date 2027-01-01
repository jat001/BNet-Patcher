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

function Get-PackageApplicabilityContext {
    param(
        [string]$StateDirectory = '',
        [string]$ProductArch = '',
        [string[]]$Languages = @()
    )

    $rawOsArch = [string]$env:PROCESSOR_ARCHITECTURE
    if ([string]::IsNullOrWhiteSpace($rawOsArch)) { $rawOsArch = 'AMD64' }
    if ($rawOsArch.ToUpperInvariant() -eq 'ARM64') { $hostArch = 'arm64' }
    elseif ($rawOsArch.ToUpperInvariant() -eq 'X86') { $hostArch = 'x86' }
    else { $hostArch = 'x64' }

    $compatMachine = New-OrdinalSet
    if ($hostArch -eq 'arm64') {
        [void]$compatMachine.Add('arm64')
        [void]$compatMachine.Add('x64')
        [void]$compatMachine.Add('x86')
    } elseif ($hostArch -eq 'x64') {
        [void]$compatMachine.Add('x64')
        [void]$compatMachine.Add('x86')
    } else {
        [void]$compatMachine.Add('x86')
    }

    $resolvedProductArch = $ProductArch
    $langSet = New-OrdinalSet
    foreach ($l in $Languages) {
        if (-not [string]::IsNullOrWhiteSpace($l) -and $l -ne 'neutral') { [void]$langSet.Add($l) }
    }

    if (-not [string]::IsNullOrWhiteSpace($StateDirectory)) {
        if ([string]::IsNullOrWhiteSpace($resolvedProductArch)) {
            $stateJsonPath = Join-Path $StateDirectory 'state.json'
            if (Test-Path -LiteralPath $stateJsonPath -PathType Leaf) {
                try {
                    $st = Read-JsonFast $stateJsonPath
                    $pa = [string](Get-JsonProp (Get-JsonProp $st 'product') 'productArch')
                    if (-not [string]::IsNullOrWhiteSpace($pa)) { $resolvedProductArch = $pa }
                } catch { }
            }
        }
        $spJsonPath = Join-Path $StateDirectory 'state.packages.json'
        if (Test-Path -LiteralPath $spJsonPath -PathType Leaf) {
            try {
                $sp = Read-JsonFast $spJsonPath
                foreach ($p in @(Get-JsonProp $sp 'packages')) {
                    $l = [string](Get-JsonProp $p 'language')
                    if (-not [string]::IsNullOrWhiteSpace($l) -and $l -ne 'neutral') { [void]$langSet.Add($l) }
                }
            } catch { }
        }
    }

    if ([string]::IsNullOrWhiteSpace($resolvedProductArch)) { $resolvedProductArch = $hostArch }
    if ($langSet.Count -eq 0) {
        [void]$langSet.Add('en-US')
        $uiCulture = [System.Globalization.CultureInfo]::CurrentUICulture.Name
        if (-not [string]::IsNullOrWhiteSpace($uiCulture) -and $uiCulture -ne 'neutral') { [void]$langSet.Add($uiCulture) }
    }

    return [pscustomobject]@{
        ProductArch = $resolvedProductArch
        CompatibleMachineArchs = $compatMachine
        Languages = $langSet
    }
}

function Initialize-CatalogMap {
    param($CatalogData, $Applicability = $null)
    $pkgMap = New-Object 'System.Collections.Generic.Dictionary[string,object]' ([System.StringComparer]::OrdinalIgnoreCase)
    $depsMap = New-Object 'System.Collections.Generic.Dictionary[string,string[]]' ([System.StringComparer]::OrdinalIgnoreCase)
    $titleMap = New-Object 'System.Collections.Generic.Dictionary[string,string]' ([System.StringComparer]::OrdinalIgnoreCase)
    $sizeMap = New-Object 'System.Collections.Generic.Dictionary[string,int64]' ([System.StringComparer]::OrdinalIgnoreCase)

    if ($null -eq $Applicability) { $Applicability = Get-PackageApplicabilityContext }

    $packages = Get-JsonProp $CatalogData 'packages'
    if ($null -eq $packages) {
        return @{ Pkgs = $pkgMap; Deps = $depsMap; Titles = $titleMap; Sizes = $sizeMap }
    }

    # In catalog.json, multiple entries can share one package ID (different productArch / machineArch / language
    # variants, e.g. MinShell.Targeted x86/x64/arm64, MinShell.Resources.x64 in 14 languages). VS Installer picks
    # only the variants applicable to the instance's productArch, host-compatible machineArch and installed
    # languages. Group by ID and select applicable entries before building dependency/size maps; IDs with no
    # applicable variant are omitted from DepsMap so Get-PackageClosure never traverses into them.
    $byId = New-Object 'System.Collections.Generic.Dictionary[string,object]' ([System.StringComparer]::OrdinalIgnoreCase)
    foreach ($pkg in $packages) {
        $id = [string](Get-JsonProp $pkg 'id')
        if ([string]::IsNullOrWhiteSpace($id)) { continue }
        if (-not $byId.ContainsKey($id)) {
            $byId[$id] = New-Object 'System.Collections.Generic.List[object]'
        }
        $byId[$id].Add($pkg)
    }

    foreach ($id in $byId.Keys) {
        $archOk = New-Object 'System.Collections.Generic.List[object]'
        foreach ($pkg in $byId[$id]) {
            $pa = [string](Get-JsonProp $pkg 'productArch')
            if (-not [string]::IsNullOrWhiteSpace($pa) -and $pa -ne 'neutral' -and $pa -ne $Applicability.ProductArch) { continue }
            $ma = [string](Get-JsonProp $pkg 'machineArch')
            if (-not [string]::IsNullOrWhiteSpace($ma) -and -not $Applicability.CompatibleMachineArchs.Contains($ma)) { continue }
            $archOk.Add($pkg)
        }
        if ($archOk.Count -eq 0) { continue }

        $lmatch = New-Object 'System.Collections.Generic.List[object]'
        $lneut = New-Object 'System.Collections.Generic.List[object]'
        foreach ($pkg in $archOk) {
            $lang = [string](Get-JsonProp $pkg 'language')
            if ([string]::IsNullOrWhiteSpace($lang) -or $lang -eq 'neutral') { $lneut.Add($pkg) }
            elseif ($Applicability.Languages.Contains($lang)) { $lmatch.Add($pkg) }
        }
        $candidates = $null
        if ($lmatch.Count -gt 0) { $candidates = $lmatch }
        elseif ($lneut.Count -gt 0) { $candidates = $lneut }
        else { continue }

        # Among applicable candidates keep the numerically newest version.
        $bestVerStr = ''
        foreach ($pkg in $candidates) {
            $versionStr = [string](Get-JsonProp $pkg 'version')
            if ([string]::IsNullOrWhiteSpace($bestVerStr)) { $bestVerStr = $versionStr; continue }
            try {
                $vNew = [System.Version]::Parse(($versionStr -replace '[^0-9.].*$', ''))
                $vOld = [System.Version]::Parse(($bestVerStr -replace '[^0-9.].*$', ''))
                if ($vNew -gt $vOld) { $bestVerStr = $versionStr }
            } catch {
                if ($versionStr -gt $bestVerStr) { $bestVerStr = $versionStr }
            }
        }
        $top = @($candidates | Where-Object { [string](Get-JsonProp $_ 'version') -eq $bestVerStr })

        # Union non-Optional / non-Recommended dependencies across the selected variants of this ID.
        $depSet = New-OrdinalSet
        foreach ($pkg in $top) {
            $deps = Get-JsonProp $pkg 'dependencies'
            if ($null -ne $deps -and $deps -is [System.Collections.IDictionary]) {
                foreach ($key in @($deps.Keys)) {
                    $val = $deps[$key]
                    $dtype = ''
                    # String values in catalog.json are version ranges (e.g. "[18.0,19.0)") or ""; type lives on objects.
                    if ($null -ne $val -and -not ($val -is [string])) { $dtype = [string](Get-JsonProp $val 'type') }
                    if ($dtype -eq 'Optional' -or $dtype -eq 'Recommended') { continue }
                    [void]$depSet.Add([string]$key)
                }
            }
        }
        $depList = New-Object 'System.Collections.Generic.List[string]'
        foreach ($d in $depSet) { $depList.Add($d) }
        $depsMap[$id] = $depList.ToArray()
        $pkgMap[$id] = $top[0]

        $title = ''
        $lrs = Get-JsonProp $top[0] 'localizedResources'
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
        foreach ($pkg in $top) {
            $payloads = Get-JsonProp $pkg 'payloads'
            if ($null -ne $payloads) {
                foreach ($pay in $payloads) {
                    $sz = Get-JsonProp $pay 'size'
                    if ($null -ne $sz) {
                        try { $totalSize += [int64]$sz } catch { }
                    }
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
            Key = 'msvc'; Label = 'MSVC x64 C++ toolchain'
            MissingDetail = 'vcvars64.bat, cl.exe or link.exe not found'
            CandidateIds = @('Microsoft.VisualStudio.Component.VC.Tools.x86.x64')
        },
        [pscustomobject]@{
            Key = 'cmake'; Label = 'CMake and Ninja'
            MissingDetail = 'CMake or Ninja not found'
            CandidateIds = @('Microsoft.VisualStudio.Component.VC.CMake.Project')
        },
        [pscustomobject]@{
            Key = 'winsdk'; Label = 'Windows SDK (with UAP metadata)'
            MissingDetail = 'SDK headers, x64 libraries or UAP metadata missing'
            CandidateIds = @('Microsoft.VisualStudio.Component.Windows11SDK.28000')
        },
        [pscustomobject]@{
            Key = 'msbuild'; Label = 'MSBuild'
            MissingDetail = 'MSBuild.exe not found'
            CandidateIds = @('Microsoft.Component.MSBuild')
        },
        [pscustomobject]@{
            Key = 'nuget'; Label = 'NuGet targets'
            MissingDetail = 'NuGet.targets not found'
            CandidateIds = @('Microsoft.VisualStudio.Component.NuGet.BuildTools')
        },
        [pscustomobject]@{
            Key = 'xaml'; Label = 'Microsoft C++ XAML targets'
            MissingDetail = 'WindowsXaml targets or UWP x64 props missing'
            CandidateIds = @('Microsoft.VisualStudio.ComponentGroup.MSIX.Packaging')
        }
    )
}

function Test-InstanceDependencies {
    param(
        [string]$InstPath,
        [string]$WindowsKitsRoot
    )

    if ([string]::IsNullOrWhiteSpace($InstPath)) { throw 'Test-InstanceDependencies requires a non-empty InstPath directory.' }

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

    # 6. Microsoft's official MSBuild C++ XAML targets + UWP application type props (x64).
    # This project uses AppContainer=false (WindowsAppContainer='false') and static CRT (/MT or /MTd), so
    # Microsoft.CppBuild.targets' ComputeCrtSDKReference never emits an SDKReference item (verified via MSBuild
    # evaluation: @(SDKReference) count is 0). Microsoft.VCLibs.Desktop Extension SDK is therefore NOT required.
    $xamlTargets = @(Get-ChildItem -Path (Join-Path $InstPath 'MSBuild\Microsoft\WindowsXaml\v*\Microsoft.Windows.UI.Xaml.CPP.Targets') -ErrorAction SilentlyContinue)
    $uwpDefaultProps = @(Get-ChildItem -Path (Join-Path $InstPath 'MSBuild\Microsoft\VC\v*\Application Type\Windows Store\10.0\Default.props') -ErrorAction SilentlyContinue)
    $uwpX64Props = @(Get-ChildItem -Path (Join-Path $InstPath 'MSBuild\Microsoft\VC\v*\Application Type\Windows Store\10.0\Platforms\x64\Platform.props') -ErrorAction SilentlyContinue)
    $xamlOk = ($xamlTargets.Count -gt 0) -and ($uwpDefaultProps.Count -gt 0) -and ($uwpX64Props.Count -gt 0)
    $xamlMissingDetail = ''
    if (-not $xamlOk) {
        $missingParts = New-Object 'System.Collections.Generic.List[string]'
        if ($xamlTargets.Count -eq 0) { $missingParts.Add('WindowsXaml targets') }
        if ($uwpDefaultProps.Count -eq 0) { $missingParts.Add('UWP Default.props') }
        if ($uwpX64Props.Count -eq 0) { $missingParts.Add('UWP x64 Platform.props') }
        $xamlMissingDetail = 'Missing: ' + ($missingParts -join ', ')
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

function Test-IsProcessElevated {
    $identity = [System.Security.Principal.WindowsIdentity]::GetCurrent()
    if ($null -eq $identity) { return $false }
    $principal = New-Object System.Security.Principal.WindowsPrincipal($identity)
    return [bool]$principal.IsInRole([System.Security.Principal.WindowsBuiltInRole]::Administrator)
}

function Invoke-SetupProcess {
    param(
        [string]$FilePath,
        [string[]]$Arguments,
        [switch]$Elevate
    )
    $argLine = ConvertTo-NativeArgString -Arguments $Arguments

    if ($Elevate -and -not (Test-IsProcessElevated)) {
        # Write straight to console stdout so status lines never mix into the returned exit code.
        [Console]::WriteLine('Requesting administrator privileges (UAC) to run the installer...')
        $psiElev = New-Object System.Diagnostics.ProcessStartInfo
        $psiElev.FileName = $FilePath
        $psiElev.Arguments = $argLine
        $psiElev.UseShellExecute = $true
        $psiElev.Verb = 'runas'
        $pe = New-Object System.Diagnostics.Process
        $pe.StartInfo = $psiElev
        try {
            [void]$pe.Start()
        } catch [System.ComponentModel.Win32Exception] {
            # ERROR_CANCELLED (1223): user cancelled/denied UAC, or elevation is otherwise unavailable.
            [Console]::WriteLine("Could not start installer with administrator privileges (UAC cancelled or denied): " + $_.Exception.Message)
            return 1223
        }
        $pe.WaitForExit()
        return [int]$pe.ExitCode
    }

    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $FilePath
    $psi.Arguments = $argLine
    $psi.UseShellExecute = $false
    try {
        $p = [System.Diagnostics.Process]::Start($psi)
        $p.WaitForExit()
        return [int]$p.ExitCode
    } catch [System.ComponentModel.Win32Exception] {
        # Fallback to ShellExecute so Windows Installer elevation (UAC) can proceed if required.
        $p2 = Start-Process -FilePath $FilePath -ArgumentList $argLine -PassThru -Wait
        return [int]$p2.ExitCode
    }
}

function Find-SatisfyingInstancePath {
    param($Instances, [string]$PreferredPath, [string]$WindowsKitsRoot)
    if (-not [string]::IsNullOrWhiteSpace($PreferredPath) -and (Test-Path -LiteralPath $PreferredPath -PathType Container)) {
        $deps = Test-InstanceDependencies -InstPath $PreferredPath -WindowsKitsRoot $WindowsKitsRoot
        if (@($deps | Where-Object { -not $_.Satisfied }).Count -eq 0) { return $PreferredPath }
    }
    foreach ($inst in $Instances) {
        if ([string]::IsNullOrWhiteSpace($inst)) { continue }
        if (-not (Test-Path -LiteralPath $inst -PathType Container)) { continue }
        $deps = Test-InstanceDependencies -InstPath $inst -WindowsKitsRoot $WindowsKitsRoot
        if (@($deps | Where-Object { -not $_.Satisfied }).Count -eq 0) { return $inst }
    }
    return ''
}

function Resolve-BuildDepsDirectories {
    param(
        [string]$InstallerDirectory = '',
        [string]$PackagesMetadataDirectory = '',
        [string]$WindowsKitsRoot = ''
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

    return [pscustomobject]@{
        DefaultInstallerDirectory = $defaultInstallerDir
        InstallerDirectory = $resolvedInstallerDir
        PackagesRoot = $packagesRoot
        WindowsKitsRoot = $resolvedWindowsKitsRoot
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
        [string]$WindowsKitsRoot
    )

    $bestInst = ''
    $bestDeps = $null
    $bestMissingCount = [int]::MaxValue
    $bestHasMsvc = $false
    foreach ($ip in $Instances) {
        if ([string]::IsNullOrWhiteSpace($ip) -or -not (Test-Path -LiteralPath $ip -PathType Container)) { continue }
        $deps = Test-InstanceDependencies -InstPath $ip -WindowsKitsRoot $WindowsKitsRoot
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
