[CmdletBinding()]
param([string]$OutputDirectory = (Join-Path $PSScriptRoot "../../tmp/cross-api/display/$([guid]::NewGuid().ToString('N'))"),
      [switch]$WindowOnly)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '../test-support.ps1')
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs -or $LASTEXITCODE) { throw 'Missing x64 C++ toolchain.' }
$saved = @{}
foreach ($name in 'PATH','INCLUDE','LIB','LIBPATH','WindowsSdkDir','WindowsSDKVersion','VCToolsInstallDir','TEMP','TMP','TMPDIR') {
    $saved[$name] = [Environment]::GetEnvironmentVariable($name)
}
$outcome = 'Failed'
$output = Initialize-TestOutput $OutputDirectory
$exe = Join-Path $output 'display.exe'
try {
    $env:TEMP = $env:TMP = $env:TMPDIR = $output
    Initialize-TestBuild (Join-Path $vs 'VC/Auxiliary/Build/vcvars64.bat')
    $obj = Join-Path $output 'display.obj'
    Register-TestCompilerOutput $output $obj $exe
    Register-TestDisposable $output $exe 'fixture'
    & cl.exe /nologo /std:c++20 /EHsc /W4 /WX /utf-8 /O2 /MT (Join-Path $PSScriptRoot 'display.cpp') "/Fo$obj" "/Fe$exe" /link /INCREMENTAL:NO user32.lib dxgi.lib d3d12.lib
    if ($LASTEXITCODE) { throw 'Display fixture compilation failed.' }
    $arguments = if ($WindowOnly) { @('--window-only') } else { @() }
    Invoke-TestProcess -Executable $exe -Directory $output -Name 'display' -Arguments $arguments -DeferFailureCleanup -TimeoutMilliseconds 30000
    $outcome = 'Passed'
} finally {
    foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name, $saved[$name], 'Process') }
    if ($outcome -eq 'Failed') {
        # The private-desktop source exits independently after five seconds on an assertion failure.
        foreach ($child in Get-Process -Name 'display' -ErrorAction SilentlyContinue) {
            if ($child.Path -eq $exe) { $null = $child.WaitForExit(5500) }
        }
    }
    Complete-TestOutput $output -Outcome $outcome
}
