#Requires -Version 7.0
<#
.SYNOPSIS
Measures and compares application-owned XeFG CUDA layers without loading Intel XeSS or any game.
.DESCRIPTION
Run setup-xefg-tensor.ps1 first. The verified product fatbin is A; by default it is also B.
Pass -CandidateFatbin to compare a locally built candidate. If a candidate changes the dispatch
geometry, specify e.g. -CandidateGeometry 'dcd8becf=8,2' (tile height, grid z).
The compiler, assets and output directory are restricted to the checkout. Inputs are synthetic;
two consecutive modules run alternating AB/BA after warmup. Each row reports exact output and
footprint comparisons plus GPU event times measured around repeated kernel launches.
The timed cases are the fourteen workload sizes; the two additional cases per layer exercise
odd sizes, padding and restricted decoder/flow regions. There is no performance threshold.
#>
[CmdletBinding()]
param(
    [string]$CandidateFatbin,
    [string[]]$CandidateGeometry = @(),
    [ValidateRange(2,1000)][int]$Repeats = 32,
    [string]$OutputDirectory = "tmp/xefg-cuda-$([guid]::NewGuid().ToString('N'))"
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
. (Join-Path $PSScriptRoot 'project-paths.ps1')
. (Join-Path $root 'tests/test-support.ps1')
$lock = Get-Content -LiteralPath (Join-Path $root 'host/xefg-tensor-lock.json') -Raw | ConvertFrom-Json
$baseline = & (Join-Path $PSScriptRoot 'setup-xefg-tensor.ps1') -VerifyOnly
$candidate = if ($CandidateFatbin) {
    Resolve-NexusProjectPath -Root $root -Path $CandidateFatbin
} else { $baseline }
if (-not (Test-Path -LiteralPath $candidate -PathType Leaf)) { throw 'Candidate fatbin not found.' }
if ($CandidateGeometry.Count -and -not $CandidateFatbin) { throw 'A geometry override requires an explicit candidate.' }
foreach ($geometry in $CandidateGeometry) {
    if ($geometry -notmatch '^[a-z0-9_]+=[0-9]{1,2},[0-9]{1,2}$') { throw "Invalid tile specification: $geometry" }
}
$cuda = Resolve-NexusProjectPath -Root $root -Path '.local/xefg-tensor/13.2'
foreach ($asset in 'include/cuda.h','lib/x64/cuda.lib','lib/x64/cudart_static.lib') {
    if (-not (Test-Path -LiteralPath (Join-Path $cuda $asset) -PathType Leaf)) { throw "Set up the CUDA tools first: $asset" }
}
$directory = Initialize-TestOutput -Path $OutputDirectory
$environment = @{}
$outcome = 'Failed'
try {
    foreach ($variable in 'TMP','TEMP','TMPDIR','CUDA_CACHE_DISABLE') {
        $environment[$variable] = [Environment]::GetEnvironmentVariable($variable, 'Process')
    }
    $env:TEMP = $env:TMP = $env:TMPDIR = $directory
    $env:CUDA_CACHE_DISABLE = '1'
    Initialize-TestBuild
    $source = Join-Path $root 'tests/xefg_cuda_kernels.cpp'
    $binary = Join-Path $directory 'xefg_cuda_kernels.exe'
    $obj = Join-Path $directory 'xefg_cuda_kernels.obj'
    foreach ($path in $obj,(Join-Path $directory 'xefg_cuda_kernels.lib'),(Join-Path $directory 'xefg_cuda_kernels.exp')) {
        Register-TestDisposable -Directory $directory -Path $path -Kind compiler-intermediate
    }
    $options = @('/nologo','/std:c++20','/EHsc','/utf-8','/O2','/W4','/MT','/DNOMINMAX',
        "/I$cuda/include", "/Fe$binary", "/Fo$obj")
    Push-Location -LiteralPath $directory
    try {
        & cl.exe @options $source /link "/LIBPATH:$cuda/lib/x64" cudart_static.lib cuda.lib advapi32.lib 2>&1 |
            Tee-Object -FilePath (Join-Path $directory 'build.log')
        if ($LASTEXITCODE -ne 0) { throw "CUDA fixture build failed ($LASTEXITCODE)." }
    } finally {
        Pop-Location
    }
    $identities = Get-FileHash -LiteralPath @($PSCommandPath,$source,(Join-Path $root 'shaders/xefg_tensor/xefg_cuda_params.h'),$baseline,$candidate,$binary) |
        Select-Object Path,Hash
    [ordered]@{inputs=$identities; candidateGeometry=$CandidateGeometry; repeats=$Repeats; lock=$lock.nvcc; options=$options} |
        ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $directory 'inputs.json') -Encoding utf8
    $arguments = @(('"' + $baseline + '"'), ('"' + $candidate + '"'), "$Repeats") + $CandidateGeometry
    Invoke-TestProcess -Executable $binary -Directory $directory -Name 'layers' -Arguments $arguments -TimeoutMilliseconds 90000 -DeferFailureCleanup
    $result = @(Import-Csv -LiteralPath (Join-Path $directory 'layers.stdout.log'))
    if ($result.Count -ne 40 -or @($result | Where-Object case -eq '0').Count -ne 14 -or @($result | Where-Object {
        [long]$_.different_words -ne 0 -or [long]$_.bad_footprint_words -ne 0 -or [long]$_.written_words -eq 0 -or
        [long]$_.varied_words -eq 0 -or ($_.case -eq '0' -and
            ([double]$_.baseline_p50_us -le 0 -or [double]$_.candidate_p50_us -le 0)) }).Count) {
        throw 'Missing layer measurements or output mismatch.'
    }
    $result | ConvertTo-Json -Depth 3 | Set-Content -LiteralPath (Join-Path $directory 'results.json') -Encoding utf8
    $outcome = 'Passed'
} finally {
    foreach ($variable in $environment.Keys) {
        [Environment]::SetEnvironmentVariable($variable, $environment[$variable], 'Process')
    }
    Complete-TestOutput -Directory $directory -Outcome $outcome
}
