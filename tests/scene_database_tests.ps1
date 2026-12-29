[CmdletBinding()]
param(
    [string]$SourceRoot = (Split-Path $PSScriptRoot -Parent),
    [string]$HostRoot = (Join-Path (Split-Path $PSScriptRoot -Parent) '.local/renodx'),
    [string]$OutputDirectory,
    [string]$VcVars64,
    [string]$Catalog,
    [switch]$DevControl
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot 'test-support.ps1')
$SourceRoot = [IO.Path]::GetFullPath($SourceRoot)
$HostRoot = [IO.Path]::GetFullPath($HostRoot)
if (!$OutputDirectory) { $OutputDirectory = Join-Path $SourceRoot ('tmp/tests/scene-database-' + [guid]::NewGuid().ToString('N')) }
$OutputDirectory = Initialize-TestOutput $OutputDirectory
$outcome = 'Failed'
try {
    Initialize-TestBuild $VcVars64
    $compiler = (Get-Command cl.exe -CommandType Application).Path
    $source = Join-Path $PSScriptRoot 'scene_database_tests.cpp'
    if (!$Catalog) { $Catalog = Join-Path $SourceRoot 'database/scene-feed.json' }
    $Catalog = (Resolve-Path -LiteralPath $Catalog).Path
    $object = Join-Path $OutputDirectory 'scene_database_tests.obj'
    $exe = Join-Path $OutputDirectory 'scene_database_tests.exe'
    Register-TestCompilerOutput $OutputDirectory -ObjectPath $object -ExecutablePath $exe
    $arguments = @('/nologo','/std:c++20','/EHsc','/W4','/WX','/MT','/O2','/utf-8','/DNOMINMAX',
        "/I$SourceRoot", "/I$HostRoot/external/json/include", "/I$HostRoot/src",
        "/I$HostRoot/external/reshade", $source, "/Fo$object", "/Fe$exe")
    if ($DevControl) { $arguments += '/DNR_NEXUS_DEV_CONTROL' } else { $arguments += '/UNR_NEXUS_DEV_CONTROL' }
    $arguments += @('/link','/INCREMENTAL:NO','/DELAYLOAD:winhttp.dll')
    & $compiler @arguments *> "$OutputDirectory/compile.log"
    if ($LASTEXITCODE) {
        Get-Content "$OutputDirectory/compile.log" -Tail 36
        throw 'Scene database test compilation failed.'
    }
    # Independent process starts share only the isolated learned records.
    foreach ($stage in 1..3) {
        $name = @('cold','warm','catalog')[$stage-1]
        Invoke-TestProcess $exe $OutputDirectory $name @(('"{0}"' -f $catalog), "$stage") -DeferFailureCleanup
    }
    $outcome = 'Passed'
} finally {
    Complete-TestOutput $OutputDirectory -Outcome $outcome
}
