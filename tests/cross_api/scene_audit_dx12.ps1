[CmdletBinding()]
param(
    [string]$OutputDirectory = (Join-Path $PSScriptRoot "../../tmp/cross-api/scene-audit12/$([guid]::NewGuid().ToString('N'))"),
    [string]$RenodxRoot = (Join-Path $PSScriptRoot '../../.local/renodx'),
    [string]$ToolRoot = (Join-Path $PSScriptRoot '../../.local/shader-tools'),
    [string]$EmbedTool = (Join-Path $PSScriptRoot '../../build/Release/embed_file.exe'),
    [switch]$DebugLayer,
    [switch]$Hardware
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot '../test-support.ps1')
. (Join-Path $PSScriptRoot 'depth-shaders.ps1')
$root = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '../..')).Path
$hostSrc = (Resolve-Path -LiteralPath (Join-Path $RenodxRoot 'src')).Path
$saved = @{}
foreach ($name in 'PATH','INCLUDE','LIB','LIBPATH','WindowsSdkDir','WindowsSDKVersion','VCToolsInstallDir','TEMP','TMP','TMPDIR') {
    $saved[$name] = [Environment]::GetEnvironmentVariable($name)
}
$outcome = 'Failed'
$output = Initialize-TestOutput $OutputDirectory
try {
    $env:TEMP = $env:TMP = $env:TMPDIR = $output
    Initialize-TestBuild
    $evidence = if ($Hardware) { 'NATIVE_GPU' } else { 'WARP' }
    $inputs = [ordered]@{ mode=$evidence; debug=[bool]$DebugLayer }
    foreach ($file in 'bridge/scene_audit_dx12.hpp','tests/cross_api/scene_audit_dx12.cpp','shaders/scene_audit_phase.hlsli',
             'temporal/scene_motion_profile.hpp','temporal/scene_motion_encoding.hpp','shaders/scene_depth_camera.hlsli',
             'third_party/mfg-unlocker/source/native/scene_feed/live_policy.h',
             'third_party/mfg-unlocker/source/native/scene_feed/shaders/compose.hlsl',
             'third_party/mfg-unlocker/source/native/scene_feed/shaders/compose_layout.hlsli') {
        $inputs[$file] = (Get-FileHash -LiteralPath (Join-Path $root $file)).Hash
    }
    $buildMissingTool = !$PSBoundParameters.ContainsKey('EmbedTool')
    New-CrossApiDepthShaders $output $hostSrc $ToolRoot $EmbedTool $inputs -BuildMissingTool:$buildMissingTool -Scene
    $exe = Join-Path $output 'scene-audit12.exe'
    $obj = Join-Path $output 'scene-audit12.obj'
    Register-TestCompilerOutput $output $obj $exe
    Register-TestDisposable $output $exe 'fixture'
    $flags = @('/nologo','/std:c++20','/EHsc','/permissive-','/W4','/WX','/utf-8','/O2','/MT','/DNDEBUG',
        '/Zc:__cplusplus','/DUNICODE','/D_UNICODE','/DNOMINMAX',
        '/external:W0','/external:anglebrackets',"/I$output","/I$root","/external:I$hostSrc","/external:I$hostSrc/addons/dlss5")
    if (!$Hardware) { $flags += '/DNR_NEXUS_TEST_WARP_ONLY' }
    & cl.exe @flags (Join-Path $PSScriptRoot 'scene_audit_dx12.cpp') "/Fo$obj" "/Fe$exe" /link /INCREMENTAL:NO d3d12.lib dxgi.lib dxguid.lib
    if ($LASTEXITCODE) { throw 'Carrier motion audit compilation failed.' }
    $inputs.binary = (Get-FileHash -LiteralPath $exe).Hash
    $inputs | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $output 'inputs.json') -Encoding utf8NoBOM
    $arguments = @()
    if ($DebugLayer) { $arguments += '--debug' }
    if ($Hardware) { $arguments += '--hardware' }
    $lines = @(Invoke-TestProcess -Executable $exe -Directory $output -Name 'audit' -Arguments $arguments)
    foreach ($format in 'RG16F','RG32F','RGBA16_SNORM','RGBA16_SNORM_YZ') {
        if (!($lines -match "^$evidence BridgeMotion raw=$format ")) { throw "Missing $format readback." }
    }
    $lines | Write-Host
    $outcome = 'Passed'
} finally {
    foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name, $saved[$name], 'Process') }
    Complete-TestOutput $output -Outcome $outcome
    Write-Host "Carrier motion audit evidence: $output"
}
