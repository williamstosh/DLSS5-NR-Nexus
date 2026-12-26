[CmdletBinding()]
param(
    [string]$OutputDirectory = (Join-Path $PSScriptRoot "../../tmp/cross-api/monitor/$([guid]::NewGuid().ToString('N'))"),
    [switch]$XeFGWriterOnly,
    [string]$HostSource = (Join-Path $PSScriptRoot '../../.local/renodx')
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '../test-support.ps1')
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs -or $LASTEXITCODE) { throw 'Missing x86/x64 C++ toolchain.' }
$saved = @{}
foreach ($name in 'PATH','INCLUDE','LIB','LIBPATH','WindowsSdkDir','WindowsSDKVersion','VCToolsInstallDir','TEMP','TMP','TMPDIR') {
    $saved[$name] = [Environment]::GetEnvironmentVariable($name)
}
$outcome = 'Failed'
$output = Initialize-TestOutput $OutputDirectory
$peer = Join-Path $output 'NR-Nexus/monitor/nexus-presentmon.exe'
try {
    if ($XeFGWriterOnly) {
        $env:TEMP = $env:TMP = $env:TMPDIR = $output
        Initialize-TestBuild (Join-Path $vs 'VC/Auxiliary/Build/vcvars64.bat')
        $exe = Join-Path $output 'monitor-xefg.exe'
        $obj = Join-Path $output 'monitor-xefg.obj'
        Register-TestCompilerOutput $output $obj $exe
        Register-TestDisposable $output $exe 'fixture'
        & cl.exe /nologo /std:c++20 /EHsc /W3 /WX /utf-8 /O2 /MT "/I$(Join-Path $HostSource 'external/Detours/src')" (Join-Path $PSScriptRoot 'monitor-xefg.cpp') "/Fo$obj" "/Fe$exe" /link /INCREMENTAL:NO
        if ($LASTEXITCODE) { throw 'XeFG writer fixture compilation failed.' }
        & $exe
        if ($LASTEXITCODE) { throw "XeFG writer fixture failed, case $LASTEXITCODE." }
        $outcome = 'Passed'
        return
    }
    foreach ($arch in 'x86','x64') {
        foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name, $saved[$name], 'Process') }
        $env:TEMP = $env:TMP = $env:TMPDIR = $output
        $vcvars = if ($arch -eq 'x64') { 'vcvars64.bat' } else { 'vcvarsamd64_x86.bat' }
        Initialize-TestBuild (Join-Path $vs "VC/Auxiliary/Build/$vcvars")
        $exe = Join-Path $output "monitor-$arch.exe"
        $obj = Join-Path $output "monitor-$arch.obj"
        Register-TestCompilerOutput $output $obj $exe
        Register-TestDisposable $output $exe 'fixture'
        & cl.exe /nologo /std:c++20 /EHsc /W4 /WX /utf-8 /O2 /MT (Join-Path $PSScriptRoot 'monitor.cpp') "/Fo$obj" "/Fe$exe" /link /INCREMENTAL:NO user32.lib
        if ($LASTEXITCODE) { throw "Monitor fixture compilation failed for $arch." }
    }
    Register-TestFixtureExecutable $output $exe
    Add-TestReadOnlyInputLink -Directory $output -Source $exe -Destination $peer
    $start = [Diagnostics.ProcessStartInfo]::new((Join-Path $output 'monitor-x86.exe'))
    $start.WorkingDirectory = $output
    $start.UseShellExecute = $false
    $start.CreateNoWindow = $true
    $start.RedirectStandardInput = $start.RedirectStandardOutput = $true
    $source = [Diagnostics.Process]::Start($start)
    try {
        $window = $source.StandardOutput.ReadLineAsync().WaitAsync([TimeSpan]::FromSeconds(5)).GetAwaiter().GetResult()
        if ($window -notmatch '^[1-9][0-9]*$') { throw 'Missing x86 source window.' }
        & $exe $source.Id $window
        if ($LASTEXITCODE) { throw "Monitor fixture failed, case $LASTEXITCODE." }
    } finally {
        $source.StandardInput.Close()
        if (-not $source.WaitForExit(5000) -or $source.ExitCode) { throw 'x86 source did not exit cleanly.' }
        $source.Dispose()
    }
    $outcome = 'Passed'
} finally {
    foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name, $saved[$name], 'Process') }
    try {
        # The peer and parent share one fixture. Retire the link before its source.
        if (!$XeFGWriterOnly -and $env:NR_NEXUS_TEST_KEEP_RAW -ne '1') {
            Remove-TestReadOnlyInputLink -Directory $output -Path $peer
        }
    } finally {
        Complete-TestOutput $output -Outcome $outcome
    }
}
