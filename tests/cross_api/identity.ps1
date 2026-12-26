[CmdletBinding()]
param([string]$OutputDirectory = (Join-Path $PSScriptRoot "../../tmp/cross-api/identity/$([guid]::NewGuid().ToString('N'))"),
      [switch]$QueueOnly)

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
try {
    foreach ($arch in 'x64','x86') {
        foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name, $saved[$name], 'Process') }
        $env:TEMP = $env:TMP = $env:TMPDIR = $output
        $vcvars = if ($arch -eq 'x64') { 'vcvars64.bat' } else { 'vcvarsamd64_x86.bat' }
        Initialize-TestBuild (Join-Path $vs "VC/Auxiliary/Build/$vcvars")
        $exe = Join-Path $output "identity-$arch.exe"
        $obj = Join-Path $output "identity-$arch.obj"
        Register-TestCompilerOutput $output $obj $exe
        Register-TestDisposable $output $exe 'fixture'
        $module = Join-Path $output "identity-$arch.dll"
        $moduleObj = Join-Path $output "module-$arch.obj"
        $moduleLib = Join-Path $output "module-$arch.lib"
        Register-TestCompilerOutput $output $moduleObj $moduleLib
        Register-TestDisposable $output $module 'fixture'
        $flags = @('/nologo','/std:c++20','/EHsc','/W4','/WX','/utf-8','/O2','/MT','/DNOMINMAX','/DWIN32_LEAN_AND_MEAN')
        & cl.exe @flags /LD (Join-Path $PSScriptRoot 'identity_module.cpp') "/Fo$moduleObj" "/Fe$module" /link /INCREMENTAL:NO "/IMPLIB:$moduleLib"
        if ($LASTEXITCODE) { throw "Hook lifetime test compilation failed for $arch." }
        & cl.exe @flags (Join-Path $PSScriptRoot 'identity.cpp') "/Fo$obj" "/Fe$exe" /link /INCREMENTAL:NO
        if ($LASTEXITCODE) { throw "Identity test compilation failed for $arch." }
    }
    foreach ($arch in 'x64','x86') {
        $exe = Join-Path $output "identity-$arch.exe"
        Register-TestFixtureExecutable $output $exe
        & $exe --queue-only | Tee-Object -FilePath (Join-Path $output "queue-$arch.log")
        if ($LASTEXITCODE) { throw "Thread-local hook test failed on $arch at case $LASTEXITCODE" }
    }
    if (!$QueueOnly) {
        & $exe (Join-Path $output 'identity-x64.exe') | Tee-Object -FilePath (Join-Path $output 'identity.log')
        if ($LASTEXITCODE) { throw "Identity test failed at case $LASTEXITCODE" }
    }
    $outcome = 'Passed'
} finally {
    foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name, $saved[$name], 'Process') }
    Complete-TestOutput $output -Outcome $outcome
}
