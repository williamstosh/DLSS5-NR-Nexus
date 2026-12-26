[CmdletBinding()]
param(
    [ValidateSet('x86','x64')][string]$Architecture = 'x86',
    [string]$OutputDirectory = (Join-Path $PSScriptRoot "../../tmp/cross-api/legacy-ddraw/$([guid]::NewGuid().ToString('N'))"),
    [switch]$LargeAddressAware
)

# Build and verify the CPU path only. The caller stages the runtime and owns the visible run.
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '../test-support.ps1')
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs -or $LASTEXITCODE) { throw 'Missing x86/x64 C++ toolchain.' }
$vcvars = if ($Architecture -eq 'x64') { 'vcvars64.bat' } else { 'vcvarsamd64_x86.bat' }
$saved = @{}
foreach ($name in 'PATH','INCLUDE','LIB','LIBPATH','WindowsSdkDir','WindowsSDKVersion','VCToolsInstallDir','TEMP','TMP','TMPDIR') {
    $saved[$name] = [Environment]::GetEnvironmentVariable($name)
}
$outcome = 'Failed'
$output = Initialize-TestOutput $OutputDirectory
try {
    $env:TEMP = $env:TMP = $env:TMPDIR = $output
    Initialize-TestBuild (Join-Path $vs "VC/Auxiliary/Build/$vcvars")
    $exe = Join-Path $output 'legacy_ddraw.exe'
    $obj = Join-Path $output 'legacy_ddraw.obj'
    Register-TestCompilerOutput $output $obj $exe
    $large = $Architecture -eq 'x64' -or $LargeAddressAware.IsPresent
    $laa = if ($large) { '/LARGEADDRESSAWARE' } else { '/LARGEADDRESSAWARE:NO' }
    $flags = @('/nologo','/std:c++20','/EHsc','/permissive-','/W4','/WX','/utf-8','/O2','/MT',
        '/Zc:__cplusplus','/DUNICODE','/D_UNICODE','/external:W0')
    # No implicit ddraw import. CPU checks and the system baseline must not load a local proxy.
    & cl.exe @flags (Join-Path $PSScriptRoot 'legacy_ddraw.cpp') "/Fo$obj" "/Fe$exe" /link /INCREMENTAL:NO $laa user32.lib dxguid.lib | Out-Host
    if ($LASTEXITCODE) { throw "DirectDraw fixture compilation failed for $Architecture." }
    $check = Invoke-TestProcess $exe $output 'cpu-check' @('--cpu-check') -TimeoutMilliseconds 15000 -DeferFailureCleanup |
        ConvertFrom-Json
    $bits = if ($Architecture -eq 'x86') { 32 } else { 64 }
    if ($check.event -ne 'cpu_check' -or $check.bits -ne $bits -or $check.large_address_aware -ne [int]$large) {
        throw 'DirectDraw fixture image or CPU receipt mismatch.'
    }
    $inputs = [ordered]@{}
    foreach ($file in 'legacy_ddraw.cpp','legacy_ddraw.ps1','source_frame.hpp','source_display.hpp','legacy_runtime.hpp','legacy_source.hpp') {
        $inputs[$file] = (Get-FileHash -LiteralPath (Join-Path $PSScriptRoot $file)).Hash
    }
    [ordered]@{
        architecture = $Architecture
        sdk = $env:WindowsSDKVersion.TrimEnd('\')
        compiler = (Get-Item -LiteralPath (Get-Command cl.exe).Path).VersionInfo.FileVersion
        cpu = $check
        inputs = $inputs
        sha256 = (Get-FileHash -LiteralPath $exe).Hash
    } | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $output 'build.json') -Encoding utf8
    $outcome = 'Passed'
    $exe
} finally {
    foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name, $saved[$name], 'Process') }
    Complete-TestOutput $output -Outcome $outcome
}
