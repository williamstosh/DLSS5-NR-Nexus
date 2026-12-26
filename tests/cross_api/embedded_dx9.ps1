[CmdletBinding()]
param(
    [string]$OutputDirectory = (Join-Path $PSScriptRoot "../../tmp/cross-api/embedded-dx9/$([guid]::NewGuid().ToString('N'))"),
    [switch]$DevControl
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '../test-support.ps1')
$vswhere = Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio/Installer/vswhere.exe'
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (!$vs -or $LASTEXITCODE) { throw 'Missing x86/x64 C++ toolchain.' }
$saved = @{}
foreach ($name in 'PATH','INCLUDE','LIB','LIBPATH','WindowsSdkDir','WindowsSDKVersion','VCToolsInstallDir','TEMP','TMP','TMPDIR') {
    $saved[$name] = [Environment]::GetEnvironmentVariable($name)
}
$output = Initialize-TestOutput $OutputDirectory
$outcome = 'Failed'
try {
    foreach ($arch in 'x86','x64') {
        foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name, $saved[$name], 'Process') }
        $env:TEMP = $env:TMP = $env:TMPDIR = $output
        $vcvars = if ($arch -eq 'x64') { 'vcvars64.bat' } else { 'vcvarsamd64_x86.bat' }
        Initialize-TestBuild (Join-Path $vs "VC/Auxiliary/Build/$vcvars")
        $folder = [IO.Directory]::CreateDirectory((Join-Path $output $arch)).FullName
        $flags = @('/nologo','/std:c++20','/EHsc','/permissive-','/W4','/WX','/utf-8','/O2','/MT','/DNDEBUG',
            '/Zc:__cplusplus','/DUNICODE','/D_UNICODE','/DNOMINMAX','/DWIN32_LEAN_AND_MEAN')
        if ($DevControl) { $flags += '/DNR_NEXUS_DEV_CONTROL' }
        $source = Join-Path $PSScriptRoot 'embedded_dx9.cpp'
        $module = Join-Path $folder 'dxvk_d3d9.dll'
        $stub = Join-Path $folder 'renderer.obj'
        Register-TestCompilerOutput $output $stub $module
        Register-TestDisposable $output $module 'fixture'
        & cl.exe @flags /DNR_TEST_EMBEDDED_RENDERER $source "/Fo$stub" "/Fe$module" /link /DLL /INCREMENTAL:NO
        if ($LASTEXITCODE) { throw "Renderer fixture compilation failed for $arch." }
        $exe = Join-Path $folder 'embedded-dx9.exe'
        $obj = Join-Path $folder 'embedded-dx9.obj'
        Register-TestCompilerOutput $output $obj $exe
        Register-TestDisposable $output $exe 'fixture'
        Register-TestFixtureExecutable $output $exe
        & cl.exe @flags /sourceDependencies "$output/$arch-dependencies.json" $source "/Fo$obj" "/Fe$exe" /link /INCREMENTAL:NO
        if ($LASTEXITCODE) { throw "Embedded D3D9 compilation failed for $arch." }
        Invoke-TestProcess $exe $output $arch -TimeoutMilliseconds 5000 -DeferFailureCleanup -Environment @{
            DXVK_FORCE_WINDOWED='0'; DXVK_FORCE_WINDOWED_OTHER='1'; NR_EMBEDDED_FIXTURE_ABSENT=$null
        }
    }
    $outcome = 'Passed'
} finally {
    foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name, $saved[$name], 'Process') }
    Complete-TestOutput $output -Outcome $outcome
}
