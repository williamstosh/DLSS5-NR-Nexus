[CmdletBinding()]
param(
    [string]$SourceRoot = (Split-Path $PSScriptRoot -Parent),
    [string]$HostRoot = (Join-Path (Split-Path $PSScriptRoot -Parent) '.local/renodx'),
    [string]$OutputDirectory,
    [string]$VcVars64,
    [string]$PythonExecutable,
    [string]$CatalogPath,
    [switch]$DevControl
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot 'test-support.ps1')
. (Join-Path $SourceRoot 'tools/game-test/resolve-python.ps1')
$SourceRoot = [IO.Path]::GetFullPath($SourceRoot)
$HostRoot = [IO.Path]::GetFullPath($HostRoot)
if (-not $OutputDirectory) {
    $OutputDirectory = Join-Path $SourceRoot ('tmp/tests/scene-database-update-' + [guid]::NewGuid().ToString('N'))
}
$OutputDirectory = Initialize-TestOutput $OutputDirectory
$outcome = 'Failed'
try {
    Initialize-TestBuild $VcVars64
    $compiler = (Get-Command cl.exe -CommandType Application).Path
    $source = Join-Path $PSScriptRoot 'scene_database_update_tests.cpp'
    $loopback = Join-Path $PSScriptRoot 'scene_database_update_loopback.py'
    $validator = Join-Path $PSScriptRoot 'scene_database_validate.py'
    $object = Join-Path $OutputDirectory 'scene_database_update_tests.obj'
    $exe = Join-Path $OutputDirectory 'scene_database_update_tests.exe'
    Register-TestCompilerOutput $OutputDirectory -ObjectPath $object -ExecutablePath $exe
    $arguments = @('/nologo','/std:c++20','/EHsc','/W4','/WX','/MT','/O2','/utf-8','/DNOMINMAX',
        "/I$SourceRoot", "/I$HostRoot/external/json/include", $source, "/Fo$object", "/Fe$exe")
    if ($DevControl) { $arguments += '/DNR_NEXUS_DEV_CONTROL' } else { $arguments += '/UNR_NEXUS_DEV_CONTROL' }
    $arguments += @('/link','/INCREMENTAL:NO','/DELAYLOAD:winhttp.dll')
    & $compiler @arguments *> "$OutputDirectory/compile.log"
    if ($LASTEXITCODE -ne 0) {
        Get-Content "$OutputDirectory/compile.log" -Tail 40
        throw 'Scene database update test compilation failed.'
    }
    if (-not $PythonExecutable) {
        $PythonExecutable = Resolve-NrNexusPython -RepositoryRoot $SourceRoot -RequiredImports @()
    }
    Invoke-TestProcess $PythonExecutable $OutputDirectory 'loopback' @('-B', ('"{0}"' -f $loopback), ('"{0}"' -f $exe)) -TimeoutMilliseconds 60000 -DeferFailureCleanup
    $validation = @('-B', ('"{0}"' -f $validator), ('"{0}"' -f $exe))
    if ($CatalogPath) { $validation += ('"{0}"' -f (Get-Item -LiteralPath $CatalogPath).FullName) }
    Invoke-TestProcess $PythonExecutable $OutputDirectory 'validate' $validation -DeferFailureCleanup
    $outcome = 'Passed'
    Write-Host "Scene database update CPU/WinHTTP loopback passed. Evidence: $OutputDirectory"
} finally {
    Complete-TestOutput $OutputDirectory -Outcome $outcome
}
