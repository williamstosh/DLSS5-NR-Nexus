[CmdletBinding()]
param(
    [string]$OutputDirectory = (Join-Path $PSScriptRoot "../../tmp/cross-api/source-latency/$([guid]::NewGuid().ToString('N'))"),
    [string]$RenodxRoot = (Join-Path $PSScriptRoot '../../.local/renodx'),
    [switch]$DevControl
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '../test-support.ps1')
$sdk = (Resolve-Path -LiteralPath (Join-Path $RenodxRoot 'external/reshade/include')).Path
. (Join-Path $PSScriptRoot '../../tools/reshade-package/dx9-headers.ps1')
$dx9Headers = Resolve-BridgeD3D9Headers -Root (Join-Path $PSScriptRoot '../..')
$vulkan = & (Join-Path $PSScriptRoot '../../tools/setup-vulkan-headers.ps1')
$tests = Split-Path $PSScriptRoot -Parent
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (!$vs -or $LASTEXITCODE) { throw 'Missing x86/x64 C++ toolchain.' }
$saved = @{}
foreach ($name in 'PATH','INCLUDE','LIB','LIBPATH','WindowsSdkDir','WindowsSDKVersion','VCToolsInstallDir','TEMP','TMP','TMPDIR') {
    $saved[$name] = [Environment]::GetEnvironmentVariable($name)
}
$outcome = 'Failed'
$output = Initialize-TestOutput $OutputDirectory
try {
    foreach ($arch in 'x86','x64') {
        foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name,$saved[$name],'Process') }
        $env:TEMP = $env:TMP = $env:TMPDIR = $output
        $vcvars = if ($arch -eq 'x64') { 'vcvars64.bat' } else { 'vcvarsamd64_x86.bat' }
        Initialize-TestBuild (Join-Path $vs "VC/Auxiliary/Build/$vcvars")
        $exe = Join-Path $output "source-latency-$arch.exe"
        $obj = Join-Path $output "source-latency-$arch.obj"
        Register-TestCompilerOutput $output $obj $exe
        Register-TestDisposable $output $exe 'fixture'
        Register-TestFixtureExecutable $output $exe
        $flags = @('/nologo','/std:c++20','/EHsc','/permissive-','/W4','/WX','/utf-8','/O2','/MT','/DNDEBUG',
            '/Zc:__cplusplus','/DUNICODE','/D_UNICODE','/DNOMINMAX','/external:W0',"/external:I$sdk",
            "/external:I$vulkan","/external:I$tests","/external:I$dx9Headers",'/sourceDependencies',"$output/$arch-dependencies.json")
        $flags += if ($DevControl) { '/DNR_NEXUS_DEV_CONTROL' } else { '/UNR_NEXUS_DEV_CONTROL' }
        $libs = @('user32.lib','gdi32.lib','opengl32.lib','d3d11.lib','d3d12.lib','dxgi.lib','version.lib','delayimp.lib',
            '/DELAYLOAD:opengl32.dll','/DELAYLOAD:d3d11.dll','/DELAYLOAD:d3d12.dll','/DELAYLOAD:dxgi.dll')
        & cl.exe @flags (Join-Path $PSScriptRoot 'source_latency.cpp') "/Fo$obj" "/Fe$exe" /link /INCREMENTAL:NO @libs
        if ($LASTEXITCODE) { throw "Source latency compilation failed for $arch." }
        & $exe | Tee-Object -FilePath (Join-Path $output "$arch.log")
        if ($LASTEXITCODE) { throw "Source latency mock failed for $arch." }
    }
    $outcome = 'Passed'
} finally {
    foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name,$saved[$name],'Process') }
    Complete-TestOutput $output -Outcome $outcome
}
