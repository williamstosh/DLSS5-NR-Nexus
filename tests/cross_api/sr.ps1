[CmdletBinding()]
param(
    [string]$OutputDirectory = (Join-Path $PSScriptRoot "../../tmp/cross-api/sr/$([guid]::NewGuid().ToString('N'))"),
    [string]$HostRoot = (Join-Path $PSScriptRoot '../../.local/renodx')
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '../test-support.ps1')
$saved = @{}
foreach ($name in 'PATH','INCLUDE','LIB','LIBPATH','WindowsSdkDir','WindowsSDKVersion','VCToolsInstallDir','TEMP','TMP','TMPDIR') {
    $saved[$name] = [Environment]::GetEnvironmentVariable($name)
}
$outcome = 'Failed'
$output = Initialize-TestOutput $OutputDirectory
try {
    $env:TEMP = $env:TMP = $env:TMPDIR = $output
    Initialize-TestBuild
    $include = Join-Path $HostRoot 'external/DLSS/include'
    $exe = Join-Path $output 'sr.exe'
    $obj = Join-Path $output 'sr.obj'
    Register-TestCompilerOutput $output $obj $exe
    Register-TestDisposable $output $exe 'fixture'
    Register-TestFixtureExecutable $output $exe
    & cl.exe /nologo /std:c++20 /EHsc /W3 /WX /utf-8 /O2 /MT /DNOMINMAX /DWIN32_LEAN_AND_MEAN "/I$include" (Join-Path $PSScriptRoot 'sr.cpp') "/Fo$obj" "/Fe$exe" /link /INCREMENTAL:NO
    if ($LASTEXITCODE) { throw 'Present SR mock compilation failed.' }
    & $exe | Tee-Object -FilePath (Join-Path $output 'sr.log')
    if ($LASTEXITCODE) { throw "Present SR mock failed at case $LASTEXITCODE." }
    $outcome = 'Passed'
} finally {
    foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name, $saved[$name], 'Process') }
    Complete-TestOutput $output -Outcome $outcome
}
