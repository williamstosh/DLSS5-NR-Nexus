[CmdletBinding()]
param(
    [string]$OutputDirectory = (Join-Path $PSScriptRoot "../../tmp/scene-feed/motion/build-$([guid]::NewGuid().ToString('N'))"),
    [string]$HostRoot = (Join-Path $PSScriptRoot '../../.local/renodx')
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../..'))
. (Join-Path $root 'tests/test-support.ps1')
$directory = Initialize-TestOutput $OutputDirectory
$outcome = 'Failed'
try {
    Initialize-TestBuild
    $src = Join-Path $root 'tests/motion_ab_gpu.cpp'
    $exe = Join-Path $directory 'motion_ab_gpu.exe'
    $obj = Join-Path $directory 'motion_ab_gpu.obj'
    $hostDirectory = [IO.Path]::GetFullPath($HostRoot)
    $arguments = @('/nologo','/std:c++20','/EHsc','/W4','/O2','/MT','/utf-8',
        '/DNOMINMAX','/DWIN32_LEAN_AND_MEAN','/DNDEBUG',
        "/I$hostDirectory/src/addons/dlss5", "/I$hostDirectory/external/DLSS/include",
        $src, "/Fo$obj", "/Fe$exe", '/sourceDependencies', "$directory/dependencies.json",
        '/link', '/OPT:REF', '/OPT:ICF', 'd3d12.lib','dxgi.lib','dxguid.lib','version.lib')
    Register-TestCompilerOutput $directory -ObjectPath @($obj) -ExecutablePath $exe
    $arguments | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $directory 'arguments.json') -Encoding utf8
    & cl.exe @arguments *> (Join-Path $directory 'compile.log')
    if ($LASTEXITCODE -ne 0) { throw "Motion A/B build failed. See $directory/compile.log" }
    $outcome = 'Passed'
    Write-Output $exe
} finally {
    Complete-TestOutput $directory -Outcome $outcome
}
