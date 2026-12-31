<#
.SYNOPSIS
Builds BNet-Patcher (Ninja + Microsoft official MSBuild C++ XAML targets) and runs CTest by default.

.DESCRIPTION
Checks build dependencies using the same logic as install-build-deps.ps1 (scripts/build-deps-common.ps1)
before importing vcvars or running CMake/MSBuild:
  1. MSVC x64 C++ toolchain (vcvars64.bat / cl.exe / link.exe)
  2. CMake and Ninja
  3. Complete Windows 10/11 SDK (headers, x64 libraries, UAP metadata, References)
  4. MSBuild.exe
  5. NuGet restore targets
  6. Microsoft official C++ XAML targets (WindowsXaml targets and UWP Windows Store x64 platform props)
Uses the first VS / Build Tools instance satisfying every dependency. If none qualifies, lists only the
missing items, points to scripts/install-build-deps.ps1 and fails via throw (never exit).
Never installs dependencies or modifies the user's Visual Studio installation.
Fixed output directories: build/ (Ninja build), build/app/ (clean portable staging), build/bin/ and build/lib/
(native tests and static libraries), build/test-output/ (isolated test output).
Default host is pwsh (PowerShell 7+); Windows PowerShell 5.1 is also supported.
All script output is English-only.

.PARAMETER Configuration
Build configuration: Release (default) or Debug.

.PARAMETER SkipTests
Skip running CTest after building.

.PARAMETER VsInstallationPath
Optional preferred VS / Build Tools instance directory.

.PARAMETER InstallerDirectory
Optional Visual Studio Installer directory (defaults to C:\Program Files (x86)\Microsoft Visual Studio\Installer).

.PARAMETER PackagesMetadataDirectory
Optional VS package metadata directory (defaults to %ProgramData%\Microsoft\VisualStudio\Packages).

.PARAMETER WindowsKitsRoot
Optional Windows Kits 10 root (defaults to %ProgramFiles(x86)%\Windows Kits\10).

.EXAMPLE
pwsh -File .\scripts\build.ps1 -Configuration Release
Checks dependencies and runs a Release build with tests in pwsh.

.EXAMPLE
powershell.exe -ExecutionPolicy Bypass -File .\scripts\build.ps1 -SkipTests
Checks dependencies and builds in Windows PowerShell 5.1 without tests.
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
    $lines.Add('Build dependency check failed.')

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

    if ($null -ne $reportDeps) {
        $lines.Add("Missing dependencies on instance ${reportInst}:")
        foreach ($d in $reportDeps) {
            if ($d.Satisfied) { continue }
            $lines.Add(("  - {0}: {1}" -f $d.Label, $d.MissingDetail))
        }
    } else {
        $lines.Add('No Visual Studio instances found.')
    }

    $lines.Add('')
    $lines.Add('Install missing dependencies (add -Yes to skip confirmation, or -DryRun to preview):')
    $lines.Add('  pwsh -ExecutionPolicy Bypass -File .\scripts\install-build-deps.ps1')
    $lines.Add('Or with Windows PowerShell 5.1:')
    $lines.Add('  powershell.exe -ExecutionPolicy Bypass -File .\scripts\install-build-deps.ps1')

    Write-Output ($lines.ToArray() -join [Environment]::NewLine)
    throw 'Missing build dependencies. Run scripts/install-build-deps.ps1 first.'
}

Write-Output "Build dependency check passed: $satisfyingPath"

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
        throw "CMake cache in $build uses generator '$foundGenerator' (expected Ninja). Clean the $build directory and retry."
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
