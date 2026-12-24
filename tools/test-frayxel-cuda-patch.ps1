#Requires -Version 7.0
<#
.SYNOPSIS
Measures a CUDA SAD versus Tensor Core L2 patch-matching primitive.
.DESCRIPTION
The fixture deliberately assumes shared 16-by-16 candidate tiles to give WMMA
a favorable workload. It compares scoring and winner identity, not full optical
flow throughput or rendered output. No Frayxel or Nexus runtime is modified.
Requires the existing locked CUDA 13.2 toolchain.
#>
param([string]$OutputDirectory = "tmp/tests/frayxel-patch-$([guid]::NewGuid().ToString('N'))")
$ErrorActionPreference = 'Stop'
$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
. (Join-Path $root 'tests/test-support.ps1')
$out = [IO.Path]::GetFullPath($OutputDirectory, $root)
if (!$out.StartsWith((Join-Path $root 'tmp') + '\', [StringComparison]::OrdinalIgnoreCase)) {
    throw 'Frayxel patch test destination must be inside project tmp.'
}
Assert-TestArtifactPath $out
$nvcc = Join-Path $root '.local/xefg-tensor/13.2/bin/nvcc.exe'
if (!(Test-Path -LiteralPath $nvcc -PathType Leaf)) { throw 'Prepare the existing pinned CUDA compiler first.' }
$oldTemp = @($env:TEMP,$env:TMP,$env:TMPDIR)
$outcome = 'Failed'
Push-Location -LiteralPath $root
try {
    $env:TEMP = $env:TMP = $env:TMPDIR = $out
    $out = Initialize-TestOutput $out
    Push-Location -LiteralPath $out
    try {
        Initialize-TestBuild
        $source = Join-Path $root 'tests/frayxel_cuda_patch.cu'
        $exe = Join-Path $out 'frayxel_cuda_patch.exe'
        Register-TestDisposable $out $exe
        Register-TestFixtureExecutable $out $exe
        if ((Get-Location).Path -ne $out -or $env:TEMP -ne $out -or $env:TMP -ne $out -or $env:TMPDIR -ne $out) {
            throw 'CUDA test process paths do not match the owned output.'
        }
        & $nvcc -std=c++17 -O3 -arch=sm_75 -gencode 'arch=compute_75,code=sm_75' -gencode 'arch=compute_86,code=sm_86' -gencode 'arch=compute_89,code=sm_89' -gencode 'arch=compute_120,code=sm_120' '-Xcompiler=/utf-8,-MT' -o $exe $source
        if ($LASTEXITCODE) { throw "CUDA compile failed: $LASTEXITCODE" }
        Get-FileHash -LiteralPath $nvcc,$source,$exe |
            ConvertTo-Json | Set-Content -LiteralPath 'inputs.json' -Encoding utf8
        & $exe | Tee-Object -FilePath 'result.log'
        if ($LASTEXITCODE) { throw "CUDA fixture failed: $LASTEXITCODE" }
        $outcome = 'Passed'
    } finally { Pop-Location }
} finally {
    Complete-TestOutput $out -Outcome $outcome
    Pop-Location
    $env:TEMP,$env:TMP,$env:TMPDIR = $oldTemp
    Write-Host "Frayxel patch evidence: $out"
}
