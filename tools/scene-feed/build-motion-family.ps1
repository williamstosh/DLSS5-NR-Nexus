[CmdletBinding()]
param(
    [string]$HostRoot = (Join-Path $PSScriptRoot '../../.local/renodx')
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../..'))
. (Join-Path $root 'tests/test-support.ps1')
$directory = Initialize-TestOutput (Join-Path $root "tmp/scene-feed/family/$([guid]::NewGuid().ToString('N'))")
$outcome = 'Failed'
$oldTemp = $env:TEMP
$oldTmp = $env:TMP
try {
    $env:TEMP = $env:TMP = $directory
    Initialize-TestBuild
    $source = Join-Path $root 'tests/scene_motion_family_replay.cpp'
    $exe = Join-Path $directory 'scene_motion_family_replay.exe'
    $obj = Join-Path $directory 'scene_motion_family_replay.obj'
    $hostDirectory = [IO.Path]::GetFullPath($HostRoot)
    $arguments = @('/nologo','/std:c++20','/EHsc','/W4','/O1','/MT','/utf-8',
        '/DNOMINMAX','/DWIN32_LEAN_AND_MEAN',"/I$root","/I$hostDirectory/src",
        "/I$hostDirectory/external/json/include","/I$hostDirectory/external/reshade",
        $source, "/Fo$obj", "/Fe$exe", '/sourceDependencies', "$directory/dependencies.json",
        '/link', '/OPT:REF', '/OPT:ICF')
    Register-TestCompilerOutput $directory -ObjectPath @($obj) -ExecutablePath $exe
    & cl.exe @arguments *> (Join-Path $directory 'compile.log')
    if ($LASTEXITCODE -ne 0) { throw "CPU replay build failed. See $directory/compile.log" }
    $outcome = 'Passed'
    Write-Output $exe
} finally {
    $env:TEMP = $oldTemp
    $env:TMP = $oldTmp
    Complete-TestOutput $directory -Outcome $outcome
}
