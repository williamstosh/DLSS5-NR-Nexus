# SPDX-License-Identifier: MIT
[CmdletBinding()]
param(
    [string]$SourceRoot=(Split-Path $PSScriptRoot -Parent),
    [string]$OutputDirectory=(Join-Path (Split-Path $PSScriptRoot -Parent) ('tmp/nnm/pipeline-'+[guid]::NewGuid().ToString('N'))),
    [string]$VcVars64
)
$ErrorActionPreference='Stop'; Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot 'test-support.ps1')
$OutputDirectory=Initialize-TestOutput $OutputDirectory
$old=@($env:TEMP,$env:TMP,$env:TMPDIR);$env:TEMP=$env:TMP=$env:TMPDIR=$OutputDirectory
try {
    Initialize-TestBuild $VcVars64
    $source=Join-Path $SourceRoot 'tests/nnm_pipeline_request_tests.cpp'
    $exe=Join-Path $OutputDirectory 'test.exe'
    $obj=Join-Path $OutputDirectory 'test.obj'
    Register-TestCompilerOutput -Directory $OutputDirectory -ObjectPath $obj -ExecutablePath $exe
    & cl.exe /nologo /std:c++20 /EHsc /W4 /WX /O2 /MT /utf-8 "/I$SourceRoot" $source "/Fo$obj" "/Fe$exe" *> "$OutputDirectory/compile.log"
    if($LASTEXITCODE -ne 0){throw "NNM pipeline contract compile failed: $OutputDirectory/compile.log"}
    Invoke-TestProcess $exe $OutputDirectory 'test' @()
    Complete-TestOutput $OutputDirectory -Outcome Passed
    Write-Host "Evidence: $OutputDirectory"
}finally{$env:TEMP=$old[0];$env:TMP=$old[1];$env:TMPDIR=$old[2]}
