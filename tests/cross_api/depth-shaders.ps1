# Compile the production depth shaders into this test's private include tree.
function New-CrossApiDepthShaders {
    param(
        [string]$Output, [string]$HostSrc, [string]$ToolRoot, [string]$EmbedTool,
        [System.Collections.IDictionary]$Inputs,
        [switch]$BuildMissingTool, [switch]$Sm3, [switch]$Sm4, [switch]$Sm5, [switch]$Vulkan, [switch]$Scene
    )
    $fxc = (Resolve-Path -LiteralPath (Join-Path $ToolRoot 'fxc.exe')).Path
    if ($BuildMissingTool -and !(Test-Path -LiteralPath $EmbedTool -PathType Leaf)) {
        Initialize-TestBuild
        $source = Join-Path $HostSrc 'embed_file.cpp'
        $EmbedTool = Join-Path $Output 'embed_file.exe'
        $obj = Join-Path $Output 'embed_file.obj'
        Register-TestCompilerOutput $Output $obj $EmbedTool
        Register-TestDisposable $Output $EmbedTool 'fixture'
        Register-TestFixtureExecutable $Output $EmbedTool
        & cl.exe /nologo /std:c++20 /EHsc /MT /utf-8 /FIvector $source "/Fo$obj" "/Fe$EmbedTool" /link /INCREMENTAL:NO
        if ($LASTEXITCODE) { throw 'Could not compile the host embed_file tool.' }
        $Inputs.embed_source = (Get-FileHash -LiteralPath $source).Hash
    }
    $embed = (Resolve-Path -LiteralPath $EmbedTool).Path
    $Inputs.fxc = (Get-FileHash -LiteralPath $fxc).Hash
    $Inputs.embed = (Get-FileHash -LiteralPath $embed).Hash
    $headers = Join-Path $Output 'embed'
    [void][IO.Directory]::CreateDirectory($headers)
    $targets = [ordered]@{}
    if ($Sm5) {
        foreach ($name in 'bridge_depth','bridge_sr_depth','bridge_sr_range','bridge_depth_ms','bridge_scene_motion') { $targets[$name] = 'cs_5_0' }
    }
    if ($Scene) {
        foreach ($name in 'scene_audit_decode','scene_audit_luma','scene_audit_motion','scene_depth_ms') { $targets[$name] = 'cs_5_0' }
    }
    if ($Sm3) {
        $targets.bridge_depth_sm3_ps = 'ps_3_0'
    }
    if ($Sm4) {
        $targets.bridge_depth_sm4_vs = 'vs_4_0'
        $targets.bridge_motion_sm4_ps = 'ps_4_0'
        $targets.bridge_depth_sm4_ps = 'ps_4_0'
        $targets.bridge_depth_sm4_ms = 'ps_4_1'
    }
    if ($Vulkan) {
        $targets.vk_bridge_depth = 'comp'
        $slang = (Resolve-Path -LiteralPath (Join-Path $ToolRoot 'slangc.exe')).Path
        $Inputs.slangc = (Get-FileHash -LiteralPath $slang).Hash
        $Inputs.vk_binding = (Get-FileHash -LiteralPath (Join-Path $PSScriptRoot '../../shaders/vk_binding.hlsli')).Hash
    }
    foreach ($name in $targets.Keys) {
        $target = $targets[$name]
        $extension = if ($target -eq 'comp') { 'slang' } else { 'hlsl' }
        $kind = if ($target -eq 'comp') { 'spv' } else { 'cso' }
        $source = Join-Path $PSScriptRoot "../../shaders/$name.$target.$extension"
        $binary = Join-Path $headers "$name.$kind"
        $header = Join-Path $headers "$name.h"
        Register-TestDisposable $Output $binary
        Register-TestDisposable $Output $header
        if ($target -eq 'comp') {
            & $slang $source -stage compute -O3 -g0 -entry main -Wno-30056 -Wno-15205 -target spirv -o $binary
        } else {
            & $fxc $source -T $target /D "__SHADER_TARGET_MAJOR=$($target[3])" /D "__SHADER_TARGET_MINOR=$($target[5])" /Gec /nologo /O3 /Qstrip_reflect -E main -Fo $binary
        }
        if ($LASTEXITCODE) { throw "Shader compilation failed for $name." }
        & $embed $binary $header
        if ($LASTEXITCODE -or !(Test-Path -LiteralPath $header -PathType Leaf)) { throw "Shader embedding failed for $name." }
        $Inputs[$name] = @{
            source=(Get-FileHash -LiteralPath $source).Hash; $kind=(Get-FileHash -LiteralPath $binary).Hash
            header=(Get-FileHash -LiteralPath $header).Hash
        }
    }
}
