#Requires -Version 7.0
<#
.SYNOPSIS
Exercises the pinned production Frayxel D3D12 SDK on a physical NVIDIA adapter.
.DESCRIPTION
The fixture uses explicit real-frame IDs and submits/waits/retires each slot on
one DIRECT queue. It checks masks, history identity, variable counts, explicit
phases, reset, SDR/PQ/scRGB and deterministic synthetic motion. -Performance
measures 20 steady 6x SDR groups at 1920x1080; -UHD selects 3840x2160.
-Production also exercises the actual Nexus Frayxel producer (including its BGRA
packing and 1x history-only path). The fixture does not use Streamline or claim display pacing. -CrossQueue isolates
real direct-copy retirement on failed 1x compute SDK history updates and recovery.
-ExplicitPhaseStudy compares uniform vs 0.15/0.60/0.86 using the same real GPU input
pair and analytical motion positions; no display timings are inferred. -PhaseSchedule
replays an externally validated actual target and separate causal forecast from a project tmp file
against the same analytic content endpoints. GPU batch times include SDK work including history copy,
not upload, readback, CPU submission or synchronization waits.
-TypedViews verifies the v0.8.3 typed input views against identical typed and
SRGB-copy inputs; -LegacyViews checks the same production input copy path with
an older SDK. -SdkPath selects an explicit project-local comparison DLL.
-HudProtection compares live toggling to the locked unmodified stock SDK,
checks submitted layouts and separated composition, and benchmarks 4K 3x/6x.
#>
[CmdletBinding()]
param([switch]$Performance, [switch]$UHD, [switch]$Production, [switch]$CrossQueue, [switch]$ExplicitPhaseStudy, [switch]$TypedViews, [switch]$LegacyViews, [switch]$HudProtection, [string]$StockSdkPath, [string]$SdkPath, [string]$PhaseSchedule, [string]$OutputDirectory = "tmp/tests/frayxel-$([guid]::NewGuid().ToString('N'))")
$ErrorActionPreference = 'Stop'
$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
. (Join-Path $root 'tests/test-support.ps1')
$out = [IO.Path]::GetFullPath($OutputDirectory, $root)
$tmp = Join-Path $root 'tmp'
if (!$out.StartsWith($tmp + '\', [StringComparison]::OrdinalIgnoreCase)) {
    throw 'Frayxel fixture output must be inside project tmp.'
}
Assert-TestArtifactPath $out
$oldTemp = @($env:TEMP, $env:TMP, $env:TMPDIR)
$outcome = 'Failed'
Push-Location -LiteralPath $root
try {
    $env:TEMP = $env:TMP = $env:TMPDIR = $out
    $out = Initialize-TestOutput $out
    if ($SdkPath) {
        $dll = [IO.Path]::GetFullPath($SdkPath, $root)
        if (!$dll.StartsWith($root + '\', [StringComparison]::OrdinalIgnoreCase) -or !(Test-Path -LiteralPath $dll -PathType Leaf)) {
            throw 'Comparison SDK DLL must be a file inside the D-drive project.'
        }
    } else {
        $dll = & (Join-Path $PSScriptRoot 'setup-frayxel.ps1') -VerifyOnly
    }
    $shaderIncludes = Join-Path $root "build/dlss5.include"
    if (!(Test-Path -LiteralPath (Join-Path $shaderIncludes "embed/frayxel_gui_compose.h"))) { throw "Build the ordinary product shader embeds before running this fixture." }
    $source = Join-Path $root 'tests/frayxel_gpu.cpp'
    $hostRoot = Join-Path $root '.local/renodx'
    Push-Location -LiteralPath $out
    try {
        Initialize-TestBuild
        $exe = Join-Path $out 'frayxel_gpu.exe'
        $obj = Join-Path $out 'frayxel_gpu.obj'
        Register-TestDisposable $out $obj
        Register-TestDisposable $out $exe
        Register-TestFixtureExecutable $out $exe
        $includes = @("$shaderIncludes","$hostRoot/src/addons/dlss5", "$hostRoot/src", "$hostRoot/external/Detours/src",
            "$hostRoot/external/reshade", "$hostRoot/external/Streamline/include", "$hostRoot/external/DLSS/include") | ForEach-Object { "/I$_" }
        if ((Get-Location).Path -ne $out -or $env:TEMP -ne $out -or $env:TMP -ne $out -or $env:TMPDIR -ne $out) {
            throw 'GPU test process paths do not match the owned output.'
        }
        & cl.exe /nologo /std:c++20 /EHsc /W4 /O2 /MT /utf-8 /DNOMINMAX /DWIN32_LEAN_AND_MEAN @includes "/Fo$obj" "/Fe$exe" $source /sourceDependencies (Join-Path $out 'dependencies.json') /link /INCREMENTAL:NO d3d12.lib dxgi.lib dxguid.lib d3dcompiler.lib uuid.lib advapi32.lib user32.lib
        if ($LASTEXITCODE) { throw "Compile failed: $LASTEXITCODE" }
        $includesUsed = (Get-Content -LiteralPath (Join-Path $out 'dependencies.json') -Raw | ConvertFrom-Json).Data.Includes
        Get-FileHash -LiteralPath (@($dll,$source,$exe,$PSCommandPath) + @($includesUsed | Where-Object { $_.StartsWith($root + '\', [StringComparison]::OrdinalIgnoreCase) })) |
            ConvertTo-Json | Set-Content -LiteralPath 'inputs.json' -Encoding utf8
        $perf = if ($HudProtection) { '9' } elseif ($TypedViews) { '7' } elseif ($LegacyViews) { '8' } elseif ($PhaseSchedule) { '6' } elseif ($ExplicitPhaseStudy) { '5' } elseif ($CrossQueue) { '4' } elseif ($Production) { '3' } elseif ($UHD) { '2' } elseif ($Performance) { '1' } else { '0' }
        $arguments = @($dll,$perf)
        if ($HudProtection) {
            if (!$StockSdkPath) { throw 'HUD protection requires the locked original SDK comparison DLL.' }
            $stock = [IO.Path]::GetFullPath($StockSdkPath, $root)
            if (!$stock.StartsWith($root + '\', [StringComparison]::OrdinalIgnoreCase) -or !(Test-Path -LiteralPath $stock -PathType Leaf)) { throw 'Stock SDK must be an existing project-local DLL.' }
            $arguments += $stock
            Get-FileHash -LiteralPath $stock | ConvertTo-Json | Set-Content -LiteralPath 'stock-sdk-input.json' -Encoding utf8
        }
        if ($PhaseSchedule) {
            $schedule = [IO.Path]::GetFullPath($PhaseSchedule, $root)
            Assert-TestArtifactPath $schedule
            if (!(Test-Path -LiteralPath $schedule -PathType Leaf)) { throw 'Physical phase schedule missing' }
            $arguments += $schedule
            Get-FileHash -LiteralPath $schedule | ConvertTo-Json | Set-Content -LiteralPath 'phase-schedule-input.json' -Encoding utf8
        }
        & $exe @arguments | Tee-Object -FilePath 'result.log'
        if ($LASTEXITCODE) { throw "GPU fixture failed: $LASTEXITCODE" }
        $outcome = 'Passed'
    } finally {
        Pop-Location
    }
} finally {
    Complete-TestOutput $out -Outcome $outcome
    Pop-Location
    $env:TEMP,$env:TMP,$env:TMPDIR = $oldTemp
    Write-Host "Frayxel evidence: $out"
}
