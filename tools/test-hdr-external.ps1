#Requires -Version 7.0
[CmdletBinding()]
param(
    [string]$OutputDirectory = "tmp/tests/hdr-external-$([guid]::NewGuid().ToString('N'))",
    [string]$VcVars64,
    [ValidateSet('Standard','Full','Acceptance')][string]$RetentionMode = 'Standard'
)
$ErrorActionPreference = 'Stop'
$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
. (Join-Path $root 'tests/test-support.ps1')
$out = [IO.Path]::GetFullPath($OutputDirectory, $root)
if (!$out.StartsWith((Join-Path $root 'tmp') + [IO.Path]::DirectorySeparatorChar,[StringComparison]::OrdinalIgnoreCase)) {
    throw 'Test output must be inside project tmp.'
}
Assert-TestArtifactPath $out
$oldTemp = @($env:TEMP,$env:TMP,$env:TMPDIR)
$outcome = 'Failed'
$initialized = $false
Push-Location -LiteralPath $root
try {
    $env:TEMP = $env:TMP = $env:TMPDIR = $out
    $out = Initialize-TestOutput $out -RetentionMode $RetentionMode
    $initialized = $true
    Initialize-TestBuild $VcVars64
    $source = Join-Path $root 'tests/hdr_external_cases.cpp'
    $header = Join-Path $root 'hdr/external.hpp'
    $hostRoot = Join-Path $root '.local/renodx/external/reshade'
    $obj = Join-Path $out 'hdr-external.obj'
    $exe = Join-Path $out 'hdr-external.exe'
    Register-TestCompilerOutput -Directory $out -ObjectPath $obj -ExecutablePath $exe
    Register-TestDisposable -Directory $out -Path $exe -Kind 'test-executable'
    Push-Location -LiteralPath $out
    try {
        & cl.exe /nologo /std:c++20 /EHsc /W4 /MT /utf-8 "/I$root" "/I$hostRoot" $source "/Fo$obj" "/Fe$exe" *> (Join-Path $out 'compile.log')
        if ($LASTEXITCODE -ne 0) {
            Get-Content -LiteralPath (Join-Path $out 'compile.log') -Tail 32
            throw 'HDR external recognition test compile/link failed.'
        }
    } finally { Pop-Location }
    [ordered]@{ test = 'STATIC + MOCK receipt'; inputs = @(
        Get-FileHash -LiteralPath $source,$header | Select-Object Path,Hash
    ); executable=(Get-FileHash -LiteralPath $exe).Hash } |
        ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $out 'inputs.json') -Encoding utf8
    Invoke-TestProcess -Executable $exe -Directory $out -Name 'hdr-external' -TimeoutMilliseconds 30000
    $outcome = 'Passed'
    Write-Host "External HDR offline checks passed: $out"
} finally {
    if ($initialized) { Complete-TestOutput -Directory $out -Outcome $outcome }
    $env:TEMP,$env:TMP,$env:TMPDIR = $oldTemp
    Pop-Location
}
