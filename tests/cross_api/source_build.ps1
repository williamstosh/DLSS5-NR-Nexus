[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidateSet('x86','x64')][string]$Architecture,
    [string]$OutputDirectory = (Join-Path $PSScriptRoot "../../tmp/cross-api/fixture/$([guid]::NewGuid().ToString('N'))"),
    [string]$VulkanIncludeDirectory,
    [switch]$LargeAddressAware
)

# Compile only. The caller chooses the ReShade host and owns the executable's lifetime.
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '../test-support.ps1')
$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../..'))
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs -or $LASTEXITCODE) { throw 'Missing x86/x64 C++ toolchain.' }
$vcvars = if ($Architecture -eq 'x64') { 'vcvars64.bat' } else { 'vcvarsamd64_x86.bat' }
if (-not $VulkanIncludeDirectory) { $VulkanIncludeDirectory = & (Join-Path $root 'tools/setup-vulkan-headers.ps1') }
$saved = @{}
foreach ($name in 'PATH','INCLUDE','LIB','LIBPATH','WindowsSdkDir','WindowsSDKVersion','VCToolsInstallDir','TEMP','TMP','TMPDIR') {
    $saved[$name] = [Environment]::GetEnvironmentVariable($name)
}
$outcome = 'Failed'
$output = Initialize-TestOutput $OutputDirectory
try {
    $env:TEMP = $env:TMP = $env:TMPDIR = $output
    Initialize-TestBuild (Join-Path $vs "VC/Auxiliary/Build/$vcvars")
    $exe = Join-Path $output 'source_app.exe'
    $obj = Join-Path $output 'source_app.obj'
    Register-TestCompilerOutput $output $obj $exe
    $laa = if ($Architecture -eq 'x86' -and -not $LargeAddressAware) { '/LARGEADDRESSAWARE:NO' } else { '/LARGEADDRESSAWARE' }
    # Load only the renderer under test. In particular, a GL or DX9 proxy must
    # not be loaded just because an unrelated backend is linked in this binary.
    $arguments = @(
        '/nologo','/std:c++20','/EHsc','/W3','/WX','/utf-8','/O2','/MT',
        "/I$VulkanIncludeDirectory", "/I$root/.local/renodx/external/reshade/include",
        (Join-Path $PSScriptRoot 'source_app.cpp'), "/Fo$obj", "/Fe$exe",
        '/link','/INCREMENTAL:NO',$laa,'user32.lib','gdi32.lib','delayimp.lib',
        'd3dcompiler.lib','/DELAYLOAD:d3dcompiler_47.dll'
    )
    foreach ($module in 'd3d9','d3d10','d3d10_1','d3d11','d3d12','dxgi','opengl32') {
        $arguments += @("$module.lib","/DELAYLOAD:$module.dll")
    }
    & cl.exe @arguments | Out-Host
    if ($LASTEXITCODE) { throw "Source fixture compilation failed for $Architecture." }
    $outcome = 'Passed'
    $exe
} finally {
    foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name, $saved[$name], 'Process') }
    Complete-TestOutput $output -Outcome $outcome
}
