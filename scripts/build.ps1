param(
    [ValidateSet('Debug', 'Release')]
    [string]$Configuration = 'Release',
    [switch]$SkipTests
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$vsRoots = @(
    "$env:ProgramFiles\Microsoft Visual Studio\18",
    "${env:ProgramFiles(x86)}\Microsoft Visual Studio\2022",
    "$env:ProgramFiles\Microsoft Visual Studio\2022"
)
$installation = @(
    foreach ($base in $vsRoots) {
        if (Test-Path $base) {
            Get-ChildItem $base -Directory -ErrorAction SilentlyContinue |
                Where-Object { Test-Path (Join-Path $_.FullName 'VC\Auxiliary\Build\vcvars64.bat') } |
                Sort-Object FullName -Descending |
                Select-Object -First 1
        }
    }
) | Select-Object -First 1

if (-not $installation) {
    throw 'A Visual Studio installation with the MSVC x64 tools is required.'
}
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
$cmake = $cmakeCandidates | Where-Object { $_ -and (Test-Path $_) } | Select-Object -First 1
if (-not $cmake) { throw 'CMake 3.24 or newer is required.' }
$ninja = Join-Path $installation.FullName 'Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe'
if (-not (Test-Path $ninja)) { $ninja = (Get-Command ninja -ErrorAction Stop).Source }
$ctest = Join-Path (Split-Path $cmake -Parent) 'ctest.exe'

$msbuild = Join-Path $installation.FullName 'MSBuild\Current\Bin\MSBuild.exe'
if (-not (Test-Path $msbuild)) { throw "MSBuild.exe not found at $msbuild" }
$vcRoot = Join-Path $installation.FullName 'MSBuild\Microsoft\VC'
$vcVersionDir = Get-ChildItem $vcRoot -Directory |
    Where-Object { $_.Name -match '^v\d+$' } | Sort-Object Name -Descending | Select-Object -First 1
$platformToolsetDir = Join-Path $vcVersionDir.FullName 'Platforms\x64\PlatformToolsets'
$platformToolset = (Get-ChildItem $platformToolsetDir -Directory | Select-Object -First 1).Name
if (-not $platformToolset) { throw 'Could not determine MSVC PlatformToolset directory.' }

$xamlPattern = Join-Path $installation.FullName 'MSBuild\Microsoft\WindowsXaml\v*\Microsoft.Windows.UI.Xaml.CPP.Targets'
$xamlTargets = @(Get-ChildItem -Path $xamlPattern -ErrorAction SilentlyContinue)
$storePropsPath = Join-Path $vcVersionDir.FullName 'Application Type\Windows Store\10.0\Default.props'
if (-not $xamlTargets -or -not (Test-Path $storePropsPath)) {
    $message = @"
缺少微软官方 MSBuild C++ XAML targets（Microsoft.Windows.UI.Xaml.CPP.Targets / Application Type Windows Store props）。
本项目仅使用微软官方 XAML 构建编排（已删除自写 NativeXaml.targets，不会回退），也不会自行修改你的 VS 安装。
推荐用微软官方安装器的最小闭包方式安装（先关闭已打开的 VS Installer 窗口，再在管理员 PowerShell 中执行）：
  & "C:\Program Files (x86)\Microsoft Visual Studio\Installer\setup.exe" modify --installPath "$($installation.FullName)" --add Microsoft.VisualStudio.ComponentGroup.MSIX.Packaging --passive
说明：该 ID 的 catalog 类型是 Component（不是 Workload），不会添加任何工作负荷勾选，也不会拉入 C# Roslyn / .NET Framework 4.8 SDK / ClickOnce 等组件；增量约 60 个底层包、下载约 347 MiB（含 MSIX 工具链依赖的一个 .NET Core SDK 5.0 MSI）。
如果只想用图形界面手动操作：在 VS Installer“单个组件”页搜索 WinUI 并勾选“.NET WinUI 应用开发工具”（Microsoft.VisualStudio.Component.WindowsAppSdkSupport.CSharp），但它会连带多个 C#/.NET 子组件（预览总空间可达约 8 GB）。
安装完成后重新运行本脚本即可。
"@
    throw $message
}

$build = Join-Path $root 'build\native'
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
