[CmdletBinding()]
param(
    [string]$OutputDirectory = (Join-Path $PSScriptRoot ('../tmp/tests/hdr-display-' + [guid]::NewGuid().ToString('N'))),
    [string]$VcVars64,
    [ValidateSet('Standard','Full','Acceptance')][string]$RetentionMode = 'Standard'
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
. (Join-Path $root 'tests/test-support.ps1')
$directory = Initialize-TestOutput $OutputDirectory -RetentionMode $RetentionMode
Initialize-TestBuild $VcVars64
$source = Join-Path $root 'tests/hdr_display_tests.cpp'
$exe = Join-Path $directory 'hdr-display-tests.exe'
$obj = Join-Path $directory 'hdr-display-tests.obj'
Register-TestCompilerOutput -Directory $directory -ObjectPath $obj -ExecutablePath $exe
& cl.exe /nologo /std:c++20 /EHsc /MT /W4 /utf-8 /DNOMINMAX $source "/Fo$obj" "/Fe$exe" /link dxgi.lib user32.lib *> (Join-Path $directory 'compile.log')
if ($LASTEXITCODE) { throw "HDR display test build failed: $directory/compile.log" }
Invoke-TestProcess $exe $directory 'hdr-display' -TimeoutMilliseconds 120000
Complete-TestOutput $directory
