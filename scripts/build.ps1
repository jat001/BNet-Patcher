<#
.SYNOPSIS
构建 BNet-Patcher（Ninja + 微软官方 MSBuild C++ XAML targets），默认构建后运行 CTest。

.DESCRIPTION
构建前先执行与 install-build-deps.ps1 完全共享的编译依赖检查（来自 scripts/build-deps-common.ps1）：
  1. MSVC x64 C++ 编译工具（vcvars64.bat / cl.exe / link.exe）
  2. CMake 与 Ninja
  3. 完整 Windows 10/11 SDK（头文件、x64 库、UAP 元数据、References）
  4. MSBuild.exe
  5. NuGet restore targets
  6. 微软官方 C++ XAML targets（WindowsXaml targets 与 UWP Windows Store x64 平台 props）
只要有任一 VS / Build Tools 实例全部满足即选用该实例继续构建；若没有任何实例全部满足，则列出缺失明细，
提醒用户先运行 scripts/install-build-deps.ps1，并以非零状态终止（抛异常，不调用 exit 关闭交互会话）。
脚本不会自动安装依赖、不会修改用户的 VS 安装、不会下载语言包，也不会回退自写 XAML targets。
固定输出目录：CMake Ninja 主构建目录为 build/，干净便携可运行/发布目录为 build/app/（仅此一处），
原生测试程序在 build/bin/、静态库在 build/lib/、测试隔离输出在 build/test-output/；不再使用 build/native/ 或向构建根目录复制 EXE/DLL。
若 build/ 中已有非 Ninja 生成器的 CMakeCache.txt，脚本会在配置前报错提醒清理，不混用生成器缓存。
默认平台为 pwsh（PowerShell 7+），同时兼容 Windows PowerShell 5.1（powershell.exe）。

.PARAMETER Configuration
构建配置：Release（默认）或 Debug。

.PARAMETER SkipTests
跳过构建后的 CTest 测试。

.PARAMETER VsInstallationPath
可选：优先使用的 VS / Build Tools 实例目录（若该实例依赖不全，仍会尝试其它已安装实例；全部不满足则报错提醒安装缺失依赖）。

.PARAMETER InstallerDirectory
可选：指定 Visual Studio Installer 所在目录（默认自动使用 C:\Program Files (x86)\Microsoft Visual Studio\Installer）。

.PARAMETER PackagesMetadataDirectory
可选：指定 Visual Studio 实例元数据目录（默认 %ProgramData%\Microsoft\VisualStudio\Packages）。

.PARAMETER WindowsKitsRoot
可选：指定 Windows Kits 10 根目录（默认 %ProgramFiles(x86)%\Windows Kits\10）。

.EXAMPLE
pwsh -File .\scripts\build.ps1 -Configuration Release
在默认平台 pwsh 中先检查依赖，再执行 Release 构建与测试。

.EXAMPLE
powershell.exe -ExecutionPolicy Bypass -File .\scripts\build.ps1 -SkipTests
在 Windows PowerShell 5.1 中先检查依赖，再构建并跳过测试。
#>
param(
    [ValidateSet('Debug', 'Release')]
    [string]$Configuration = 'Release',
    [switch]$SkipTests,
    [string]$VsInstallationPath = '',
    [string]$InstallerDirectory = '',
    [string]$PackagesMetadataDirectory = '',
    [string]$WindowsKitsRoot = ''
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot

$commonDepsScript = Join-Path $PSScriptRoot 'build-deps-common.ps1'
if (-not (Test-Path -LiteralPath $commonDepsScript -PathType Leaf)) {
    throw "Shared build dependency helper not found: $commonDepsScript"
}
. $commonDepsScript

# ---------------- Pre-build dependency check (shared with install-build-deps.ps1) ----------------

$depDirs = Resolve-BuildDepsDirectories `
    -InstallerDirectory $InstallerDirectory `
    -PackagesMetadataDirectory $PackagesMetadataDirectory `
    -WindowsKitsRoot $WindowsKitsRoot

$instances = @(Get-InstalledVsInstances -InstallerDirectory $depDirs.InstallerDirectory -PackagesRoot $depDirs.PackagesRoot)
$preferredPath = ''
if (-not [string]::IsNullOrWhiteSpace($VsInstallationPath)) {
    $preferredPath = $VsInstallationPath
    if ($instances -notcontains $preferredPath) { $instances = @($preferredPath) + $instances }
}

$satisfyingPath = Find-SatisfyingInstancePath -Instances $instances -PreferredPath $preferredPath `
    -WindowsKitsRoot $depDirs.WindowsKitsRoot

if ([string]::IsNullOrWhiteSpace($satisfyingPath)) {
    $lines = New-Object 'System.Collections.Generic.List[string]'
    $lines.Add('=== BNet-Patcher 构建前编译依赖检查未通过 ===')
    $lines.Add('未找到满足全部构建依赖的 Visual Studio / Build Tools 实例，已在导入 vcvars 与运行 CMake/MSBuild 前终止。')
    $lines.Add("已发现的 VS 实例数: $($instances.Count)")
    foreach ($ip in $instances) { $lines.Add("  - $ip") }

    $reportInst = $preferredPath
    $reportDeps = $null
    if (-not [string]::IsNullOrWhiteSpace($preferredPath)) {
        $reportDeps = Test-InstanceDependencies -InstPath $preferredPath -WindowsKitsRoot $depDirs.WindowsKitsRoot
    } else {
        $best = Select-BestVsInstance -Instances $instances -WindowsKitsRoot $depDirs.WindowsKitsRoot
        if ($null -ne $best) {
            $reportInst = $best.Path
            $reportDeps = $best.Dependencies
        }
    }

    $lines.Add('')
    if ($null -ne $reportDeps) {
        $lines.Add("候选实例依赖明细（与 install-build-deps.ps1 同一检测逻辑）: $reportInst")
        foreach ($d in $reportDeps) {
            $tag = if ($d.Satisfied) { '[已具备]' } else { '[缺少]  ' }
            $lines.Add(("  {0} {1}" -f $tag, $d.Label))
            if (-not $d.Satisfied) {
                $lines.Add(("         原因: " + $d.MissingDetail))
            }
        }
    } else {
        $lines.Add('未发现可用的 Visual Studio 实例；install-build-deps.ps1 可按需安装官方 Visual Studio Build Tools（默认安装路径）。')
    }

    $lines.Add('')
    $lines.Add('请运行 scripts/install-build-deps.ps1 检测并安装缺失依赖（默认平台 pwsh）：')
    $lines.Add('  pwsh -ExecutionPolicy Bypass -File .\scripts\install-build-deps.ps1')
    $lines.Add('  # 先预览检测与最小安装计划（不下载不安装）：加 -DryRun；确认后免询问直接安装：加 -Yes（或 -Y）')
    $lines.Add('在 Windows PowerShell 5.1 中也可以运行：')
    $lines.Add('  powershell.exe -ExecutionPolicy Bypass -File .\scripts\install-build-deps.ps1')
    $lines.Add('安装完成并自检通过后，重新运行 scripts/build.ps1 即可。')
    $lines.Add('（本脚本不会自动运行安装器或修改你的 VS 安装；缺 XAML targets 时按最小闭包补 MSIX.Packaging，不会拉入 C# Roslyn/4.8 SDK/ClickOnce。）')

    Write-Output ($lines.ToArray() -join [Environment]::NewLine)
    throw '缺少构建依赖：请先运行 scripts/install-build-deps.ps1（推荐 pwsh -File .\scripts\install-build-deps.ps1）安装缺失依赖后重试。'
}

Write-Output "构建依赖检查通过（共享 install-build-deps 检测逻辑），使用 VS 实例: $satisfyingPath"

# ---------------- Build ----------------

$installation = Get-Item -LiteralPath $satisfyingPath
$vcvars = Join-Path $installation.FullName 'VC\Auxiliary\Build\vcvars64.bat'
cmd /s /c "`"$vcvars`" >nul && set" | ForEach-Object {
    if ($_ -match '^([^=]+)=(.*)$') {
        [Environment]::SetEnvironmentVariable($matches[1], $matches[2], 'Process')
    }
}

$cmakeCandidates = @(
    (Join-Path $installation.FullName 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'),
    (Get-Command cmake -ErrorAction SilentlyContinue).Source
)
$cmake = $cmakeCandidates | Where-Object { $_ -and (Test-Path -LiteralPath $_ -PathType Leaf) } | Select-Object -First 1
if (-not $cmake) { throw 'CMake 3.24 or newer is required.' }

$ninjaCandidates = @(
    (Join-Path $installation.FullName 'Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe'),
    (Get-Command ninja -ErrorAction SilentlyContinue).Source
)
$ninja = $ninjaCandidates | Where-Object { $_ -and (Test-Path -LiteralPath $_ -PathType Leaf) } | Select-Object -First 1
if (-not $ninja) { throw 'Ninja build tool is required.' }

$ctest = Join-Path (Split-Path $cmake -Parent) 'ctest.exe'
if (-not (Test-Path -LiteralPath $ctest -PathType Leaf)) {
    $ctestCmd = Get-Command ctest -ErrorAction SilentlyContinue
    if ($null -ne $ctestCmd) { $ctest = $ctestCmd.Source }
}
if (-not $SkipTests -and (-not $ctest -or -not (Test-Path -LiteralPath $ctest -PathType Leaf))) { throw 'ctest.exe is required to run tests (or pass -SkipTests).' }

$msbuild = Join-Path $installation.FullName 'MSBuild\Current\Bin\MSBuild.exe'
$vcRoot = Join-Path $installation.FullName 'MSBuild\Microsoft\VC'
$vcVersionDir = Get-ChildItem -LiteralPath $vcRoot -Directory |
    Where-Object { $_.Name -match '^v\d+$' } | Sort-Object { [int]($_.Name.Substring(1)) } -Descending | Select-Object -First 1
if (-not $vcVersionDir) { throw "Could not find MSVC VC targets version directory under $vcRoot" }
$platformToolsetDir = Join-Path $vcVersionDir.FullName 'Platforms\x64\PlatformToolsets'
$platformToolset = (Get-ChildItem -LiteralPath $platformToolsetDir -Directory -ErrorAction SilentlyContinue | Sort-Object Name -Descending | Select-Object -First 1).Name
if (-not $platformToolset) { throw 'Could not determine MSVC PlatformToolset directory.' }

$build = Join-Path $root 'build'
$cacheFile = Join-Path $build 'CMakeCache.txt'
if (Test-Path -LiteralPath $cacheFile -PathType Leaf) {
    $cacheContent = [System.IO.File]::ReadAllText($cacheFile)
    $generatorMatch = [regex]::Match($cacheContent, '(?m)^CMAKE_GENERATOR:INTERNAL=([^\r\n]+)')
    if ($generatorMatch.Success -and $generatorMatch.Groups[1].Value.Trim() -ne 'Ninja') {
        $foundGenerator = $generatorMatch.Groups[1].Value.Trim()
        $cmakeFilesDir = Join-Path $build 'CMakeFiles'
        throw "固定构建目录 $build 中存在非 Ninja 的 CMake 缓存（当前生成器: $foundGenerator）。请删除 $cacheFile 与 $cmakeFilesDir（或清空 build 目录）后重试；不要混用 Visual Studio 与 Ninja 生成器。"
    }
}
& $cmake -S $root -B $build -G Ninja `
    "-DCMAKE_MAKE_PROGRAM=$ninja" `
    "-DCMAKE_BUILD_TYPE=$Configuration" `
    "-DBNP_MSBUILD_EXE=$msbuild" `
    "-DBNP_PLATFORM_TOOLSET=$platformToolset" `
    '-DBUILD_TESTING=ON'
if ($LASTEXITCODE -ne 0) { throw "CMake configure failed: $LASTEXITCODE" }
& $cmake --build $build --config $Configuration
if ($LASTEXITCODE -ne 0) { throw "Build failed: $LASTEXITCODE" }
if (-not $SkipTests) {
    & $ctest --test-dir $build -C $Configuration --output-on-failure
    if ($LASTEXITCODE -ne 0) { throw "Tests failed: $LASTEXITCODE" }
}
