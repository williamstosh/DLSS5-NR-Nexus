[CmdletBinding()]
param(
    [string]$OutputDirectory = (Join-Path $PSScriptRoot "../tmp/tests/scene-motion-rule-$([guid]::NewGuid().ToString('N'))"),
    [string]$HostRoot = (Join-Path $PSScriptRoot '../.local/renodx'),
    [switch]$MeasureCost,
    [switch]$Hardware
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
if ($Hardware -and !$MeasureCost) { throw '-Hardware is only used with -MeasureCost.' }
. (Join-Path $PSScriptRoot 'test-support.ps1')
. (Join-Path $PSScriptRoot 'cross_api/depth-shaders.ps1')
$root = Split-Path $PSScriptRoot -Parent
$saved = @{}
foreach ($name in 'PATH','INCLUDE','LIB','LIBPATH','WindowsSdkDir','WindowsSDKVersion','VCToolsInstallDir','TEMP','TMP','TMPDIR') {
    $saved[$name] = [Environment]::GetEnvironmentVariable($name)
}
$output = Initialize-TestOutput $OutputDirectory
$outcome = 'Failed'
try {
    $env:TEMP = $env:TMP = $env:TMPDIR = $output
    Initialize-TestBuild
    $inputs = [ordered]@{}
    $arguments = @()
    if ($MeasureCost) {
        $arguments += '--measure-cost'
        if ($Hardware) { $arguments += '--hardware' }
        $inputs.cost = @{ source='synthetic'; width=3840; height=2160; hardware=[bool]$Hardware }
    }
    foreach ($file in 'temporal/scene_motion_profile.hpp','temporal/scene_motion_reading.hpp','temporal/scene_rule.hpp',
                      'temporal/scene_motion_encoding.hpp','shaders/scene_audit_phase.hlsli',
                      'third_party/mfg-unlocker/source/native/scene_feed/shaders/compose.hlsl',
                      'temporal/scene_audit_dx11.hpp','temporal/scene_motion_evidence_dx11.hpp','bridge/scene_audit_dx12.hpp',
                      'tests/dx11_scene_test_gpu.hpp','tests/scene_motion_rule_cost.hpp','tests/scene_motion_rule_tests.cpp') {
        $inputs[$file] = (Get-FileHash -LiteralPath (Join-Path $root $file)).Hash
    }
    New-CrossApiDepthShaders $output "$HostRoot/src" "$root/.local/shader-tools" "$root/build/Release/embed_file.exe" $inputs -Scene -BuildMissingTool
    $flags = @('/nologo','/std:c++20','/EHsc','/permissive-','/W4','/WX','/utf-8','/O2','/MT','/DNDEBUG',
        '/Zc:__cplusplus','/DUNICODE','/D_UNICODE','/DNOMINMAX','/DWIN32_LEAN_AND_MEAN',
        "/I$output","/I$root",'/external:W0','/external:anglebrackets',"/external:I$HostRoot/src",
        "/external:I$HostRoot/external/reshade","/external:I$HostRoot/external/reshade/include",
        "/external:I$HostRoot/external/json/include")
    if (!$Hardware) { $flags += '/DNR_NEXUS_TEST_WARP_ONLY' }
    foreach ($mode in 'ordinary','dev') {
        $obj = Join-Path $output "$mode.obj"
        $exe = Join-Path $output "$mode.exe"
        Register-TestCompilerOutput $output $obj $exe
        Register-TestDisposable $output $exe 'fixture'
        $control = if ($mode -eq 'dev') { '/DNR_NEXUS_DEV_CONTROL' } else { '/UNR_NEXUS_DEV_CONTROL' }
        & cl.exe @flags $control (Join-Path $PSScriptRoot 'scene_motion_rule_tests.cpp') "/Fo$obj" "/Fe$exe" /link /INCREMENTAL:NO d3d12.lib d3d11.lib dxgi.lib dxguid.lib user32.lib
        if ($LASTEXITCODE) { throw "Compilation failed ($mode)." }
        $inputs[$mode] = (Get-FileHash -LiteralPath $exe).Hash
        $lines = @(Invoke-TestProcess -Executable $exe -Directory $output -Name $mode -Arguments $arguments)
        $lines | Write-Host
    }
    $inputs | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $output 'inputs.json') -Encoding utf8NoBOM
    $outcome = 'Passed'
} finally {
    foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name, $saved[$name], 'Process') }
    Complete-TestOutput $output -Outcome $outcome
    Write-Host "Motion rule evidence: $output"
}
