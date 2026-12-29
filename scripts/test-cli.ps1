param(
    [string]$AgentPath = '',
    [switch]$RequireLocalBaseline
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$build = Join-Path $root 'build'
$appSource = Join-Path $build 'app'
$appSourceExe = Join-Path $appSource 'BNet-Patcher.exe'
if (-not (Test-Path -LiteralPath $appSourceExe -PathType Leaf)) { throw "Build the Release application first (expected $appSourceExe)." }
$outputDirectory = Join-Path $build 'test-output\cli'
Remove-Item $outputDirectory -Recurse -Force -ErrorAction SilentlyContinue
New-Item $outputDirectory -ItemType Directory -Force | Out-Null
# --scan writes default settings.json beside the EXE; run an isolated copy so build/app stays a clean 7-file staging directory.
$isolatedApp = Join-Path $outputDirectory 'app'
New-Item $isolatedApp -ItemType Directory -Force | Out-Null
Copy-Item (Join-Path $appSource '*') $isolatedApp -Recurse -Force
$exe = Join-Path $isolatedApp 'BNet-Patcher.exe'

function Invoke-Bnp([string]$Name, [string[]]$Arguments) {
    $quoted = $Arguments | ForEach-Object {
        if ($_ -match '\s') { '"' + ($_ -replace '"', '\"') + '"' } else { $_ }
    }
    $stdout = Join-Path $outputDirectory "$Name.stdout.txt"
    $stderr = Join-Path $outputDirectory "$Name.stderr.txt"
    $process = Start-Process -FilePath $exe -ArgumentList $quoted -Wait -PassThru -NoNewWindow `
        -RedirectStandardOutput $stdout -RedirectStandardError $stderr
    return [PSCustomObject]@{ ExitCode = $process.ExitCode; Stdout = $stdout; Stderr = $stderr }
}

$scanFile = Join-Path $outputDirectory 'products.json'
$agentRoot = Join-Path $env:ProgramData 'Battle.net\Agent'
$scan = Invoke-Bnp 'scan' @(
    '--scan',
    '--product-db', (Join-Path $agentRoot 'product.db'),
    '--cache', (Join-Path $agentRoot 'data\cache'),
    '--output', $scanFile
)
if ($scan.ExitCode -ne 0) { throw "Read-only scan failed: $(Get-Content $scan.Stderr -Raw -Encoding UTF8)" }
$document = Get-Content $scanFile -Raw -Encoding UTF8 | ConvertFrom-Json
if (-not $document.read_only) { throw 'The scan did not identify itself as read-only.' }
if ($RequireLocalBaseline) {
    $expected = @{
        wow = @('CN', 'PATCH')
        wow_classic_titan = @('CN', 'PATCH')
        wow_classic = @('Global', 'SKIP_GLOBAL')
        wow_classic_era = @('Global', 'SKIP_GLOBAL')
        wow_classic_anniversary = @('Global', 'SKIP_GLOBAL')
        wowf = @('Global', 'SKIP_GLOBAL')
    }
    if ($document.products.Count -ne 6) { throw "Expected 6 local WoW installs, got $($document.products.Count)." }
    foreach ($product in $document.products) {
        $policy = $expected[$product.uid]
        if (-not $policy) { throw "Unexpected local product UID: $($product.uid)" }
        if ($product.region -ne $policy[0] -or $product.policy -ne $policy[1]) {
            throw "Unexpected classification for $($product.uid): $($product.region) / $($product.policy)"
        }
    }
    $retail = $document.products | Where-Object uid -eq 'wow'
    $titan = $document.products | Where-Object uid -eq 'wow_classic_titan'
    if ($retail.target_locales.Count -ne 11 -or 'itIT' -notin $retail.target_locales.locale) {
        throw 'Retail did not retain its own complete official locale set.'
    }
    $fixed = @('enUS', 'esMX', 'ptBR', 'deDE', 'esES', 'frFR', 'ruRU', 'koKR', 'zhTW', 'zhCN')
    if ((@($titan.target_locales.locale) -join ',') -ne ($fixed -join ',')) {
        throw 'Titan target differs from the fixed ten-locale policy.'
    }
    if (@($titan.target_locales | Where-Object mask -ne 3).Count -ne 0) {
        throw 'Titan target contains a non-general locale mask.'
    }
}

$invalid = Invoke-Bnp 'invalid' @('--scan', '--not-an-option')
if ($invalid.ExitCode -eq 0) { throw 'An invalid CLI option was accepted.' }
$missing = Invoke-Bnp 'missing-agent' @('--verify-agent')
if ($missing.ExitCode -eq 0) { throw 'Missing verify-agent input was accepted.' }

$verified = $false
if ($AgentPath) {
    $verify = Invoke-Bnp 'verify' @('--verify-agent', $AgentPath, (Join-Path $isolatedApp 'signatures'))
    if ($verify.ExitCode -ne 0) { throw "Agent verification failed: $(Get-Content $verify.Stderr -Raw -Encoding UTF8)" }
    $verified = $true
}
# Write UTF-8 without BOM via .NET so Windows PowerShell 5.1 and pwsh produce identical files.
$resultJson = [PSCustomObject]@{
    Products = $document.products.Count
    LocalBaselineChecked = [bool]$RequireLocalBaseline
    AgentVerified = $verified
    InvalidOptionsRejected = $true
} | ConvertTo-Json
[System.IO.File]::WriteAllText((Join-Path $outputDirectory 'result.json'), $resultJson, [System.Text.UTF8Encoding]::new($false))
Write-Output "CLI integration passed: $($document.products.Count) products; AgentVerified=$verified"
