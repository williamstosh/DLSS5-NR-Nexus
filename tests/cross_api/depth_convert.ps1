[CmdletBinding()]
param(
    [string]$OutputDirectory = (Join-Path $PSScriptRoot "../../tmp/cross-api/depth-convert/$([guid]::NewGuid().ToString('N'))"),
    [string]$RenodxRoot = (Join-Path $PSScriptRoot '../../.local/renodx'),
    [string]$ToolRoot = (Join-Path $PSScriptRoot '../../.local/shader-tools'),
    [string]$EmbedTool = (Join-Path $PSScriptRoot '../../build/Release/embed_file.exe'),
    [switch]$CpuOnly,
    [switch]$Warp,
    [switch]$Dx12Only,
    [switch]$DebugLayer,
    [ValidateRange(1,65535)][int]$VendorId = 0x10de
)

$ErrorActionPreference = 'Stop'
if ($Dx12Only -and (!$Warp -or $CpuOnly)) { throw 'Dx12Only requires WARP.' }
if ($CpuOnly -and ($Warp -or $DebugLayer)) { throw 'CPU tests do not create D3D devices.' }
$buildMissingTool = !$PSBoundParameters.ContainsKey('EmbedTool')
. (Join-Path $PSScriptRoot '../test-support.ps1')
. (Join-Path $PSScriptRoot 'depth-shaders.ps1')
$root = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '../..')).Path
$hostSrc = (Resolve-Path -LiteralPath (Join-Path $RenodxRoot 'src')).Path
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (!$vs -or $LASTEXITCODE) { throw 'Missing x86/x64 C++ toolchain.' }
$saved = @{}
foreach ($name in 'PATH','INCLUDE','LIB','LIBPATH','WindowsSdkDir','WindowsSDKVersion','VCToolsInstallDir','TEMP','TMP','TMPDIR') {
    $saved[$name] = [Environment]::GetEnvironmentVariable($name)
}
$mode = if ($CpuOnly) { 'CPU' } elseif ($Dx12Only) { 'WARP_DX12' } elseif ($Warp) { 'WARP' } else { 'NATIVE_GPU' }
$outcome = 'Failed'
$output = Initialize-TestOutput $OutputDirectory
try {
    $env:TEMP = $env:TMP = $env:TMPDIR = $output
    $inputs = [ordered]@{ mode=$mode; debug=[bool]$DebugLayer; converter=(Get-FileHash -LiteralPath (Join-Path $root 'bridge/depth_convert_dx11.hpp')).Hash }
    $inputs.sender11 = (Get-FileHash -LiteralPath (Join-Path $root 'bridge/depth_send_dx11.hpp')).Hash
    $inputs.sender12 = (Get-FileHash -LiteralPath (Join-Path $root 'bridge/depth_send_dx12.hpp')).Hash
    $inputs.planes = (Get-FileHash -LiteralPath (Join-Path $root 'bridge/depth_normalized_exports.hpp')).Hash
    New-CrossApiDepthShaders $output $hostSrc $ToolRoot $EmbedTool $inputs -BuildMissingTool:$buildMissingTool -Sm4 -Sm5
    $inputs | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $output 'inputs.json') -Encoding utf8
    foreach ($arch in 'x86','x64') {
        foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name,$saved[$name],'Process') }
        $env:TEMP = $env:TMP = $env:TMPDIR = $output
        $vcvars = if ($arch -eq 'x64') { 'vcvars64.bat' } else { 'vcvarsamd64_x86.bat' }
        Initialize-TestBuild (Join-Path $vs "VC/Auxiliary/Build/$vcvars")
        $exe = Join-Path $output "depth-convert-$arch.exe"
        $obj = Join-Path $output "depth-convert-$arch.obj"
        Register-TestCompilerOutput $output $obj $exe
        Register-TestDisposable $output $exe 'fixture'
        Register-TestFixtureExecutable $output $exe
        $flags = @('/nologo','/std:c++20','/EHsc','/permissive-','/W4','/WX','/utf-8','/O2','/MT','/DNDEBUG',
            '/Zc:__cplusplus','/DUNICODE','/D_UNICODE','/DNOMINMAX','/external:W0','/external:anglebrackets',"/I$output","/I$root",
            "/external:I$hostSrc","/external:I$hostSrc/addons/dlss5","/external:I$hostSrc/../external/reshade/include")
        & cl.exe @flags (Join-Path $PSScriptRoot 'depth_convert.cpp') "/Fo$obj" "/Fe$exe" /link /INCREMENTAL:NO d3d11.lib d3d12.lib dxgi.lib dxguid.lib
        if ($LASTEXITCODE) { throw "Depth conversion compilation failed for $arch." }
        & $exe $mode $VendorId ([int]$DebugLayer.IsPresent) | Tee-Object -FilePath (Join-Path $output "$arch.log")
        if ($LASTEXITCODE) { throw "Depth conversion $mode failed for $arch." }
    }
    $outcome = 'Passed'
} finally {
    foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name,$saved[$name],'Process') }
    Complete-TestOutput $output -Outcome $outcome
}
