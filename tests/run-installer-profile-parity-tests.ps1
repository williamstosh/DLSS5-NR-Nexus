# SPDX-License-Identifier: MIT
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Profile,
    [string]$SourceRoot=(Split-Path $PSScriptRoot -Parent),
    [string]$HostRoot=(Join-Path (Split-Path $PSScriptRoot -Parent) '.local/renodx'),
    [string]$OutputDirectory=(Join-Path (Split-Path $PSScriptRoot -Parent) ('tmp/nnm/profile-parity-'+[guid]::NewGuid().ToString('N'))),
    [string]$VcVars64
)
$ErrorActionPreference='Stop';Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot 'test-support.ps1')
$OutputDirectory=Initialize-TestOutput $OutputDirectory
$old=@($env:TEMP,$env:TMP,$env:TMPDIR);$env:TEMP=$env:TMP=$env:TMPDIR=$OutputDirectory
try {
    $Profile=(Resolve-Path -LiteralPath $Profile).Path
    if(!$Profile.StartsWith((Join-Path $SourceRoot 'tmp')+[IO.Path]::DirectorySeparatorChar,[StringComparison]::OrdinalIgnoreCase)){throw 'Use a protected Manager test profile.'}
    Initialize-TestBuild $VcVars64
    $src=Join-Path $SourceRoot 'tests/installer-config-profile-parity.cpp'
    $exe=Join-Path $OutputDirectory 'test.exe';$obj=Join-Path $OutputDirectory 'test.obj'
    Register-TestCompilerOutput -Directory $OutputDirectory -ObjectPath $obj -ExecutablePath $exe
    & cl.exe /nologo /std:c++20 /EHsc /W4 /WX /O2 /MT /utf-8 /DNOMINMAX /DWIN32_LEAN_AND_MEAN "/I$SourceRoot" "/I$HostRoot/external/json/include" $src "/Fo$obj" "/Fe$exe" *> "$OutputDirectory/compile.log"
    if($LASTEXITCODE -ne 0){throw "Production profile reader compile failed: $OutputDirectory/compile.log"}
    Invoke-TestProcess $exe $OutputDirectory 'test' @(('"' + $Profile + '"'))
    Complete-TestOutput $OutputDirectory -Outcome Passed
    Write-Host "Evidence: $OutputDirectory"
}finally{$env:TEMP=$old[0];$env:TMP=$old[1];$env:TMPDIR=$old[2]}

