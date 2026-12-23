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
