[CmdletBinding()]
param([string]$VcVars64, [string]$OutputPath = '.local/game-test/read-vfg-etl.exe')

$ErrorActionPreference = 'Stop'
$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../..'))
if ([IO.Path]::GetPathRoot($root) -ine 'D:\') {
    throw 'Build the filtered ETL reader from a checkout on D:.'
}
. (Join-Path $root 'tools/project-paths.ps1')
. (Join-Path $root 'tests/test-support.ps1')

$target = Resolve-NexusProjectPath -Root $root -Path $OutputPath
if (!$target.StartsWith((Join-Path $root 'tmp') + '\', [StringComparison]::OrdinalIgnoreCase) -and !$target.StartsWith((Join-Path $root '.local/game-test') + '\', [StringComparison]::OrdinalIgnoreCase)) {
    throw 'Use project tmp or .local/game-test for the reader.'
}
$work = Initialize-TestOutput (Join-Path $root ('tmp/read-vfg-etl-build-' + [guid]::NewGuid().ToString('N')))
$environment = @{}
foreach ($name in @('TEMP', 'TMP', 'TMPDIR', 'PATH', 'INCLUDE', 'LIB', 'LIBPATH', 'WindowsSdkDir', 'WindowsSDKVersion', 'VCToolsInstallDir')) {
    $environment[$name] = [Environment]::GetEnvironmentVariable($name, 'Process')
}
$outcome = 'Failed'
Push-Location -LiteralPath $work
try {
    $env:TEMP = $env:TMP = $env:TMPDIR = $work
    Initialize-TestBuild -VcVars64 $VcVars64
    $source = Join-Path $PSScriptRoot 'read-vfg-etl.cpp'
    $object = Join-Path $work 'read-vfg-etl.obj'
    $executable = Join-Path $work 'read-vfg-etl.exe'
    Register-TestCompilerOutput -Directory $work -ObjectPath $object -ExecutablePath $executable
    Register-TestDisposable -Directory $work -Path $executable -Kind 'compiler-intermediate'
    $arguments = @('/nologo', '/std:c++20', '/EHsc', '/W4', '/O2', '/MT', '/utf-8', $source,
        "/Fo$object", "/Fe$executable", '/link', '/INCREMENTAL:NO')
    $log = Join-Path $work 'build.log'
    & cl.exe @arguments *> $log
    if ($LASTEXITCODE -ne 0) {
        Get-Content -LiteralPath $log
        throw "Filtered ETL reader build failed. See $log."
    }
    [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($target))
    [IO.File]::Move($executable, $target, $true)
    $outcome = 'Passed'
} finally {
    Pop-Location
    foreach ($name in $environment.Keys) {
        [Environment]::SetEnvironmentVariable($name, $environment[$name], 'Process')
    }
    Complete-TestOutput -Directory $work -Outcome $outcome
}
Get-FileHash -Algorithm SHA256 -LiteralPath $target
