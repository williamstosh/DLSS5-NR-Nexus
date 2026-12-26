#Requires -Version 7.0
<#
.SYNOPSIS
Build the x64 region reader for the protected game runner. No desktop access.
.EXAMPLE
$dll = ./tests/cross_api/hdr_region.ps1
#>
[CmdletBinding()]
param([string]$Python)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../..'))
. (Join-Path $PSScriptRoot '../test-support.ps1')
. (Join-Path $root 'tools/game-test/resolve-python.ps1')
if ([IO.Path]::GetPathRoot($root) -ine 'D:\') { throw 'Expected the D: checkout.' }
$saved = @{}
foreach ($name in 'TEMP','TMP','TMPDIR','PATH','INCLUDE','LIB','LIBPATH','WindowsSdkDir','WindowsSDKVersion','VCToolsInstallDir') {
    $saved[$name] = [Environment]::GetEnvironmentVariable($name)
}
$outcome = 'Failed'
$work = Initialize-TestOutput (Join-Path $root "tmp/cross-api/hdr-region/$([guid]::NewGuid().ToString('N'))")
try {
    $env:TEMP = $env:TMP = $env:TMPDIR = $work
    $Python = Resolve-NrNexusPython -RequestedPath $Python -RepositoryRoot $root -RequiredImports 'PIL','numpy'
    $vswhere = Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio/Installer/vswhere.exe'
    $vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if (!$vs -or $LASTEXITCODE) { throw 'Missing x64 C++ toolchain.' }
    Initialize-TestBuild (Join-Path $vs 'VC/Auxiliary/Build/vcvars64.bat')
    $source = Join-Path $PSScriptRoot 'hdr_region.cpp'
    $obj = Join-Path $work 'hdr_region.obj'
    $dll = Join-Path $work 'hdr_region.dll'
    Register-TestCompilerOutput $work $obj $dll
    & cl.exe /nologo /std:c++20 /EHsc /W4 /WX /utf-8 /O2 /MT /LD $source "/Fo$obj" "/Fe$dll" /link /INCREMENTAL:NO user32.lib gdi32.lib dxgi.lib d3d11.lib dwmapi.lib delayimp.lib /DELAYLOAD:d3d11.dll /DELAYLOAD:dxgi.dll | Out-Host
    if ($LASTEXITCODE) { throw 'HDR region DLL compilation failed.' }
    $check = 'import ctypes, sys; sys.exit(ctypes.WinDLL(sys.argv[1], winmode=0x800).HdrRegionCpuCheck())'
    & $Python -B -c $check $dll
    if ($LASTEXITCODE) { throw 'HDR CPU rectangle and row-pitch tests failed.' }
    $inputs = [ordered]@{}
    foreach ($path in 'tests/cross_api/hdr_region.cpp','tests/cross_api/source_frame.hpp','hdr/display.hpp','hdr/config.hpp') {
        $inputs[$path] = (Get-FileHash -LiteralPath (Join-Path $root $path)).Hash
    }
    [ordered]@{ schema=1; dll=(Get-FileHash -LiteralPath $dll).Hash; files=$inputs; cpuCheck=$true } |
        ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $work 'region.json') -Encoding utf8
    $outcome = 'Passed'
    $dll
} finally {
    foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name, $saved[$name], 'Process') }
    Complete-TestOutput $work -Outcome $outcome
}
