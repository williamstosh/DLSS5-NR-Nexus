#requires -Version 7.0
<#
.SYNOPSIS
Compares the production XeFG Tensor path with the locked Intel SDK on an NVIDIA GPU.
.DESCRIPTION
The default receiver keeps real SDK output textures offscreen. -RealPresent submits them
to a hidden DXGI chain instead. No game is launched. Run setup-temporal.ps1 and
setup-xefg-tensor.ps1 first. -BaselineOnly skips the latter dependency.
-PackageTemporalDirectory uses the verified runtime files from an extracted
package instead of the local SDK and option directories.

Use -SourceFps 35 to simulate a game producing 35 sources/s; the default runs uncapped.

-ReplayDirectory selects a recorded sequence instead of the synthetic and timed cases.
Use -BaselineOnly -Multiplier 2 and the matching -Width and -Height. All arms use
the same PQ10 source and reverse device depth. -AnalyzeReplay receives the output
directory and the read-only input directory before packed predictions are retired.
With no analyzer, JSON receipts and hashes are retained without a quality score.

Each arm runs in its own process. The JSON frames array describes the seed base
and three output groups. Phase zero is the right base, other phases are k/N.
Tensor differences cover all pixels of each image in R10G10B10A2 code values.
Accepted counts individual Intel output pictures.
The timed sources follow capture and warmup. Present queue timestamps include
queue waits and host submission gaps. They do not isolate kernel execution.
Each A/B summary reports observed throughput and queue times. Any pixel mismatch,
missing phase, Tensor fallback, or mismatch in the pinned SDK's 21 kernel launches
per interpolated image fails the run. There is no timing threshold.
#>
[CmdletBinding()]
param(
    [ValidateNotNullOrEmpty()][ValidateSet(2, 3, 4, 5, 6)][int[]]$Multiplier = @(3, 4, 2),
    [ValidateRange(64, 3840)][int]$Width = 640,
    [ValidateRange(64, 2160)][int]$Height = 360,
    [ValidateRange(1, 100)][int]$Warmup = 12,
    [ValidateRange(2, 512)][int]$Samples = 64,
    [ValidateScript({ $_ -eq 0 -or ($_ -ge 10 -and $_ -le 240) })][int]$SourceFps = 0,
    [switch]$BaselineOnly,
    [switch]$RealPresent,
    [string]$PackageTemporalDirectory,
    [string]$OutputDirectory = "tmp/xefg-tensor-$([guid]::NewGuid().ToString('N'))",
    [switch]$DevControl,
    [string]$ReplayDirectory,
    [scriptblock]$AnalyzeReplay,
    [string]$ShaderIncludeDirectory
)

$ErrorActionPreference = 'Stop'

if ($ReplayDirectory) {
    if (-not $BaselineOnly -or $RealPresent -or $SourceFps -ne 0 -or $Multiplier.Count -ne 1 -or $Multiplier[0] -ne 2) {
        throw 'Recorded replay requires -BaselineOnly -Multiplier 2 with the offscreen receiver and no pacing.'
    }
    $ReplayDirectory = (Resolve-Path -LiteralPath $ReplayDirectory).ProviderPath
} elseif ($Width -lt 640 -or $Height -lt 360) {
    throw 'The synthetic fixture needs a canvas of at least 640x360.'
} elseif ($AnalyzeReplay) {
    throw '-AnalyzeReplay requires -ReplayDirectory.'
}

$root = Split-Path -Parent $PSScriptRoot
if (-not $ShaderIncludeDirectory) {
    $ShaderIncludeDirectory = Join-Path $root ($DevControl ? 'build/dev-control/dlss5.include' : 'build/dlss5.include')
}
$ShaderIncludeDirectory = (Resolve-Path -LiteralPath $ShaderIncludeDirectory).ProviderPath
. (Join-Path $root 'tests/test-support.ps1')
$hostRoot = Join-Path $root '.local/renodx'
$intel = (Get-Content -LiteralPath (Join-Path $root 'host/temporal-lock.json') -Raw | ConvertFrom-Json).intel_xess
$sdk = Join-Path $root ".local/temporal/$($intel.directory)"
$bin = Join-Path $sdk 'bin'
$packageInputs = @{}
if ($PackageTemporalDirectory) {
    . (Join-Path $PSScriptRoot 'project-paths.ps1')
    $bin = Resolve-NexusProjectPath -Root $root -Path $PackageTemporalDirectory
    $packageInputs.OutputDirectory = $bin
}
$source = Join-Path $root 'tests/xefg_tensor_native.cpp'
$hlsl = Join-Path $root 'shaders/standalone_xefg_sdk_depth.cs_6_2.hlsl'
$compiler = Join-Path $root '.local/shader-tools/dxc.exe'
$detours = Join-Path $hostRoot 'external/Detours/lib.X64/detours.lib'
$directory = Initialize-TestOutput -Path $OutputDirectory
$environment = @{}
$outcome = 'Failed'
try {
    foreach ($variable in 'TMP', 'TEMP', 'TMPDIR') {
        $environment[$variable] = [Environment]::GetEnvironmentVariable($variable, 'Process')
        [Environment]::SetEnvironmentVariable($variable, $directory, 'Process')
    }
    $runtime = foreach ($library in 'libxess_fg.dll', 'libxell.dll') {
        $path = Join-Path $bin $library
        $entry = $intel.files | Where-Object path -eq "bin/$library"
        $hash = (Get-FileHash -LiteralPath $path).Hash
        if ($hash -ne $entry.sha256) { throw "Unexpected XeSS runtime: $library" }
        [ordered]@{ name = $library; version = $entry.pe_version; sha256 = $hash }
    }
    $modes = @('baseline')
    $tensorPath = $null
    if (-not $BaselineOnly) {
        $tensorPath = & (Join-Path $PSScriptRoot 'setup-xefg-tensor.ps1') -VerifyOnly @packageInputs
        $modes += 'tensor'
    }
    Initialize-TestBuild
    $shader = Join-Path $directory 'depth.cso'
    $exe = Join-Path $directory 'xefg_tensor_native.exe'
    $obj = Join-Path $directory 'xefg_tensor_native.obj'
    $inputs = Join-Path $directory 'inputs.json'
    Register-TestCompilerOutput -Directory $directory -ObjectPath $obj -ExecutablePath $exe
    Register-TestDisposable -Directory $directory -Path $shader -Kind compiler-intermediate
    Register-TestDisposable -Directory $directory -Path $exe -Kind fixture-executable
    Register-TestDisposable -Directory $directory -Path $inputs -Kind compiler-intermediate
    & $compiler -T cs_6_2 -E main -Fo $shader $hlsl
    if ($LASTEXITCODE -ne 0) { throw 'Unable to compile the production XeFG depth shader.' }
    $options = @('/nologo', '/std:c++20', '/EHsc', '/utf-8', '/O2', '/W4', '/MT', '/bigobj', '/DNOMINMAX',
        '/DWIN32_LEAN_AND_MEAN', "/I$root", "/I$ShaderIncludeDirectory", "/I$sdk/inc", "/I$hostRoot/external/Detours/src",
        "/I$hostRoot/external/Streamline/include", "/I$hostRoot/external/DLSS/include", "/I$hostRoot/external/reshade",
        "/I$hostRoot/external/json/include", '/sourceDependencies', $inputs, "/Fe$exe", "/Fo$obj")
    if ($DevControl) { $options += '/DNR_NEXUS_DEV_CONTROL' }
    & cl.exe @options $source /link $detours d3d12.lib dxgi.lib dxguid.lib user32.lib advapi32.lib d3dcompiler.lib uuid.lib 2>&1 |
        Tee-Object -FilePath (Join-Path $directory 'build.log')
    if ($LASTEXITCODE -ne 0) { throw 'Native XeFG fixture build failed.' }
    $included = (Get-Content -LiteralPath $inputs -Raw | ConvertFrom-Json).Data.Includes |
        Where-Object { $_.StartsWith($root + '\', [StringComparison]::OrdinalIgnoreCase) }
    $files = @($PSCommandPath, $source, $hlsl, $compiler, $shader, $detours, $exe) + @($included)
    if ($tensorPath) { $files += $tensorPath }
    $identities = Get-FileHash -LiteralPath $files | Select-Object Path, Hash
    [ordered]@{ runtime = $runtime; inputs = $identities; dev = $DevControl.IsPresent; options = $options } |
        ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $directory 'build.json') -Encoding utf8
    if ($ReplayDirectory) {
        $variants = 'adjacent-ue4', 'adjacent-nvof', 'holdout-camera', 'holdout-nvof'
        $manifestPath = Join-Path $ReplayDirectory 'manifest.json'
        $manifestHash = (Get-FileHash -LiteralPath $manifestPath).Hash
        $manifest = Get-Content -LiteralPath $manifestPath -Raw | ConvertFrom-Json -AsHashtable
        $verify = {
            if ((Get-FileHash -LiteralPath $manifestPath).Hash -ne $manifestHash) { throw 'Replay manifest changed.' }
            foreach ($file in @('source.r10', 'depth.f32') + @($variants | ForEach-Object { "$_.rg16" })) {
                if ((Get-FileHash -LiteralPath (Join-Path $ReplayDirectory $file)).Hash -ne $manifest.sha256[$file]) {
                    throw "Replay input hash mismatch: $file"
                }
            }
        }
        & $verify
        $outputs = [ordered]@{}
        foreach ($variant in $variants) {
            $pixels = Join-Path $directory "$variant.r10"
            Register-TestDisposable -Directory $directory -Path $pixels -Kind gpu-readback
            $arguments = @(('"' + $bin + '"'), 2, $Width, $Height, $Warmup, $Samples, 'baseline', 'offscreen', 0,
                ('"' + $ReplayDirectory + '"'), $variant)
            Invoke-TestProcess -Executable $exe -Directory $directory -Name $variant -Arguments $arguments -TimeoutMilliseconds 90000 -DeferFailureCleanup
            $receipt = Get-Content -LiteralPath (Join-Path $directory "$variant.json") -Raw | ConvertFrom-Json
            if ($receipt.variant -ne $variant -or $receipt.generated.Count -ne $receipt.sources - 1 -or
                (Get-Item -LiteralPath $pixels).Length -ne 4L * $Width * $Height * ($receipt.sources - 1)) {
                throw "Incomplete replay: $variant"
            }
            if ($variant -eq $variants[0]) {
                $first = $receipt
            } else {
                foreach ($key in 'device', 'luid_high', 'luid_low', 'driver_umd', 'receiver', 'image', 'width', 'height') {
                    if ($receipt.$key -ne $first.$key) { throw "Replay device or receiver changed: $key" }
                }
            }
            $outputs[$variant] = (Get-FileHash -LiteralPath $pixels).Hash
        }
        & $verify
        [ordered]@{ manifest_sha256 = $manifestHash; input_sha256 = $manifest.sha256; prediction_sha256 = $outputs } |
            ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $directory 'replay.json') -Encoding utf8
        if ($AnalyzeReplay) { & $AnalyzeReplay $directory $ReplayDirectory }
        $outcome = 'Passed'
        return
    }
    foreach ($factor in ($Multiplier | Select-Object -Unique)) {
        Register-TestDisposable -Directory $directory -Path (Join-Path $directory "$($factor)x.r10") -Kind gpu-readback
        foreach ($mode in $modes) {
            $run = "$($factor)x-$mode"
            $model = if ($mode -eq 'baseline') { 'baseline' } else { $tensorPath }
            $receiver = if ($RealPresent) { 'dxgi' } else { 'offscreen' }
            $arguments = @(('"' + $bin + '"'), $factor, $Width, $Height, $Warmup, $Samples, ('"' + $model + '"'), $receiver, $SourceFps)
            Invoke-TestProcess -Executable $exe -Directory $directory -Name $run -Arguments $arguments -TimeoutMilliseconds 90000 -DeferFailureCleanup
        }
        if ($BaselineOnly) { continue }
        $baseline = Get-Content -LiteralPath (Join-Path $directory "$($factor)x-baseline.json") -Raw | ConvertFrom-Json
        $tensor = Get-Content -LiteralPath (Join-Path $directory "$($factor)x-tensor.json") -Raw | ConvertFrom-Json
        foreach ($field in 'device', 'luid_high', 'luid_low', 'driver_umd', 'receiver', 'input_api', 'source_fps', 'width', 'height', 'accepted', 'image') {
            if ($baseline.$field -ne $tensor.$field) { throw "XeFG A/B identity mismatch for $field." }
        }
        [ordered]@{
            multiplier = $factor
            receiver = $receiver
            input_api = $tensor.input_api
            source_fps = $SourceFps
            compared_images = $tensor.frames.Count
            different_pixels = $tensor.different_pixels
            timed_launches = $tensor.tensor.timed_launches
            baseline_sources_per_second = $baseline.sources_per_second
            tensor_sources_per_second = $tensor.sources_per_second
            throughput_gain_percent = 100 * ($tensor.sources_per_second / $baseline.sources_per_second - 1)
            present_queue_p50_reduction_percent = 100 * (1 - $tensor.present_queue_p50_ms / $baseline.present_queue_p50_ms)
            present_queue_p95_reduction_percent = 100 * (1 - $tensor.present_queue_p95_ms / $baseline.present_queue_p95_ms)
        } | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $directory "$($factor)x-comparison.json") -Encoding utf8
    }
    $outcome = 'Passed'
} finally {
    foreach ($variable in $environment.Keys) {
        [Environment]::SetEnvironmentVariable($variable, $environment[$variable], 'Process')
    }
    Complete-TestOutput -Directory $directory -Outcome $outcome
    Write-Host "Native XeFG evidence: $directory"
}
