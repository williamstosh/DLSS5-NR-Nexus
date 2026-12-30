[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidateSet('x86','x64')][string]$Architecture,
    [string]$OutputDirectory = (Join-Path $PSScriptRoot "../../tmp/cross-api/fixture/$([guid]::NewGuid().ToString('N'))"),
    [string]$VulkanIncludeDirectory,
    [switch]$LargeAddressAware,
    [switch]$VulkanSceneFields,
    [switch]$VulkanDepthCamera,
    [string]$ToolRoot = (Join-Path $PSScriptRoot '../../.local/shader-tools')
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
    # The DX12 fixture compiles the same pixel program via D3DCompile. Embed
    # its text here so that a staged x86 source needs no loose shader files.
    $source = Join-Path $PSScriptRoot 'source_scene_fields.frag.slang'
    $textHeader = Join-Path $output 'scene_fields_hlsl.inc'
    Register-TestDisposable $output $textHeader
    [IO.File]::WriteAllText($textHeader, 'R"SCENE(' + [IO.File]::ReadAllText($source) + ')SCENE"', [Text.Encoding]::UTF8)
    $shaderArgs = @("/I$output")
    # Keep the regular source fixture independent of a shader toolchain.
    $shaders = @()
    if ($VulkanSceneFields) {
        $shaders += @{ name = 'scene_fields'; source = $source; stage = 'fragment' }
    }
    if ($VulkanDepthCamera) {
        $shaders += @{ name = 'depth_camera'; source = Join-Path $PSScriptRoot 'source_depth_camera.vert.slang'; stage = 'vertex' }
    }
    foreach ($shader in $shaders) {
        $slang = (Resolve-Path -LiteralPath (Join-Path $ToolRoot 'slangc.exe')).Path
        $binary = Join-Path $output ($shader.name + '.spv')
        $header = Join-Path $output ($shader.name + '_spv.inc')
        Register-TestDisposable $output $binary
        Register-TestDisposable $output $header
        & $slang $shader.source -stage $shader.stage -O3 -g0 -entry main -Wno-30056 -Wno-15205 -target spirv -o $binary | Out-Host
        if ($LASTEXITCODE) { throw "Vulkan $($shader.name) shader compilation failed." }
        $bytes = [IO.File]::ReadAllBytes($binary)
        if ($bytes.Length -lt 20 -or $bytes.Length % 4 -or [BitConverter]::ToUInt32($bytes, 0) -ne 0x07230203) {
            throw 'Invalid SPIR-V for the Vulkan source.'
        }
        $words = [uint32[]]::new($bytes.Length / 4)
        [Buffer]::BlockCopy($bytes, 0, $words, 0, $bytes.Length)
        [IO.File]::WriteAllText($header, ($words -join "u,`n") + 'u', [Text.Encoding]::ASCII)
        $shaderArgs += '/DNR_TEST_VULKAN_' + $shader.name.ToUpperInvariant()
    }
    $arguments = $shaderArgs + @(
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
