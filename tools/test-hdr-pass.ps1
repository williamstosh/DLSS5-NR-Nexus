[CmdletBinding()]
param(
    [ValidateSet('warp','nvidia','amd','intel')][string]$Adapter = 'warp',
    [switch]$Benchmark,
    [switch]$TrueHdr,
    [string]$SdrManifest,
    [string]$HostRoot = (Join-Path $PSScriptRoot '../.local/renodx'),
    [string]$BuildProject = (Join-Path $PSScriptRoot '../build/dlss5.vcxproj'),
    [string]$Fxc = (Join-Path $PSScriptRoot '../.local/shader-tools/fxc.exe'),
    [string]$EmbedFile = (Join-Path $PSScriptRoot '../build/Release/embed_file.exe'),
    [string]$OutputDirectory = (Join-Path $PSScriptRoot ('../tmp/tests/hdr-pass-' + [guid]::NewGuid().ToString('N'))),
    [string]$VcVars64,
    [ValidateSet('Standard','Full','Acceptance')][string]$RetentionMode = 'Standard'
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
if ($Benchmark -and $Adapter -ne 'nvidia') { throw 'GPU timing requires -Adapter nvidia.' }
if ($TrueHdr -and !$Benchmark) { throw 'Pass -Adapter nvidia -Benchmark to measure native NGX TrueHDR.' }
if ($SdrManifest -and !$Benchmark) { throw 'Pass -Adapter nvidia -Benchmark to replay a captured SDR sequence.' }
$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$HostRoot = [IO.Path]::GetFullPath($HostRoot)
. (Join-Path $root 'tests/test-support.ps1')
$directory = Initialize-TestOutput $OutputDirectory -RetentionMode $RetentionMode
Write-Host "HDR pass artifacts: $directory"
$outcome = 'Failed'
try {
    $hostLock = Get-Content -LiteralPath (Join-Path $root 'host/lock.json') -Raw | ConvertFrom-Json
    $hostCommit = & git --no-optional-locks -C $HostRoot rev-parse HEAD
    if ($LASTEXITCODE -ne 0 -or $hostCommit -cne $hostLock.host.commit) { throw 'Prepare the pinned host first.' }
    Initialize-TestBuild $VcVars64
    $source = Join-Path $root 'tests/hdr_pass_tests.cpp'
    $vertex = Join-Path $root 'shaders/temporal_native_dlaa_vertex.vs_5_0.hlsl'
    $shaders = @($vertex) + @(Get-ChildItem -LiteralPath (Join-Path $root 'shaders/hdr') -Filter '*.hlsl' -File |
        Select-Object -ExpandProperty FullName)
    $inputs = @($shaders) + @($source, $PSCommandPath, $Fxc, $EmbedFile, (Join-Path $root 'hdr/pass.hpp'), (Join-Path $root 'hdr/host_gui_domain.hpp'),
        (Join-Path $root 'temporal_fg_api.hpp'), (Join-Path $root 'tests/d3d12_test_gpu.hpp'),
        (Join-Path $root 'shaders/codec_math.hlsli'), (Join-Path $root 'shaders/v6_color.hlsli')) +
        @(Get-ChildItem -LiteralPath (Join-Path $root 'shaders/hdr') -Filter '*.hlsli' -File | Select-Object -ExpandProperty FullName)
    $hashes = [ordered]@{}
    if ($TrueHdr) {
        . (Join-Path $PSScriptRoot 'test-truehdr-input.ps1')
        $BuildProject = [IO.Path]::GetFullPath($BuildProject)
        $build = Get-TestProjectInputs $BuildProject $root $HostRoot (Join-Path (Split-Path $BuildProject -Parent) 'dlss5.include')
        $inputs += @($BuildProject, (Join-Path $PSScriptRoot 'test-truehdr-input.ps1'), (Join-Path $root 'host/nvidia-vfg-lock.json'),
            (Join-Path $root 'hdr/truehdr.hpp'), (Join-Path $root 'hdr/truehdr_settings.hpp'),
            (Join-Path $root 'sr/video_runtime.hpp'), (Join-Path $root 'sr/runtime_identity.hpp'),
            (Join-Path $root 'temporal/native_dlaa_session.hpp'), (Join-Path $root 'temporal/native_dlaa.hpp'))
    }
    foreach ($file in $inputs) { $hashes[$file] = (Get-FileHash -LiteralPath $file).Hash }
    $generated = Join-Path $directory 'embed'
    [void][IO.Directory]::CreateDirectory($generated)
    $bytecodeHashes = [ordered]@{}
    foreach ($shader in $shaders) {
        if ([IO.Path]::GetFileName($shader) -notmatch '^(.+)\.([vpc]s_5_([01]))\.hlsl$') { throw "Unknown shader target $shader" }
        $name = $Matches[1]
        $profile = $Matches[2]
        $minor = $Matches[3]
        $bytecode = Join-Path $generated "$name.cso"
        $header = Join-Path $generated "$name.h"
        Register-TestDisposable -Directory $directory -Path $bytecode -Kind 'generated-shader'
        Register-TestDisposable -Directory $directory -Path $header -Kind 'generated-shader'
        $shaderArguments = @($shader,'-T',$profile,'/D','__SHADER_TARGET_MAJOR=5','/D',"__SHADER_TARGET_MINOR=$minor",
            '/DNDEBUG','/nologo','/O3','/Qstrip_reflect','-E','main','-Fo',$bytecode)
        if ($minor -eq '0') { $shaderArguments += '/Gec' }
        & $Fxc @shaderArguments *>> (Join-Path $directory 'shaders.log')
        if ($LASTEXITCODE -ne 0) { throw "Shader compilation failed for $name. See shaders.log." }
        & $EmbedFile $bytecode $header *>> (Join-Path $directory 'shaders.log')
        if ($LASTEXITCODE -ne 0) { throw "Shader embedding failed for $name. See shaders.log." }
        $bytecodeHashes[$name] = (Get-FileHash -LiteralPath $bytecode).Hash
    }
    $obj = Join-Path $directory 'hdr_pass_tests.obj'
    $exe = Join-Path $directory 'hdr_pass_tests.exe'
    Register-TestCompilerOutput -Directory $directory -ObjectPath $obj -ExecutablePath $exe
    Register-TestDisposable -Directory $directory -Path $exe -Kind 'test-executable'
    $arguments = @('/nologo','/std:c++20','/EHsc','/W4','/O2','/MT','/utf-8','/DNOMINMAX','/DNDEBUG',"/I$directory")
    $libraries = @('d3d12.lib','dxgi.lib','dxguid.lib')
    if ($TrueHdr) {
        $arguments += @('/bigobj','/Gy','/Gw','/DWIN32_LEAN_AND_MEAN','/DWIN32=1','/DRESHADE_ADDON=1','/DNR_NEXUS_TEST_HDR_TRUEHDR')
        $arguments += @($build.Includes + "$HostRoot/external/reshade" + "$HostRoot/external/Detours/src") |
            ForEach-Object { "/I$_" }
        $libraries += @('d3d11.lib','psapi.lib') + $build.Libraries
    } else {
        $arguments += @("/I$root","/I$HostRoot/src/addons/dlss5")
    }
    $arguments += @($source,"/Fo$obj","/Fe$exe",'/link') + $libraries
    & cl.exe @arguments *> (Join-Path $directory 'compile.log')
    if ($LASTEXITCODE -ne 0) {
        Get-Content -LiteralPath (Join-Path $directory 'compile.log') -Tail 32
        throw 'HDR pass test compile/link failed.'
    }
    foreach ($file in $inputs) {
        if ((Get-FileHash -LiteralPath $file).Hash -cne $hashes[$file]) { throw "Input changed during compilation: $file" }
    }
    $options = @($Adapter)
    if ($Benchmark) { $options += 'benchmark' }
    if ($SdrManifest) {
        # Read the adjacent normalized input only, never a path supplied by a capture manifest.
        $manifest = (Get-Item -LiteralPath $SdrManifest).FullName
        $capture = Get-Content -LiteralPath $manifest -Raw | ConvertFrom-Json
        $raw = Get-Item -LiteralPath (Join-Path (Split-Path $manifest -Parent) 'frames.raw')
        if ($capture.format -cne 'RGBA8' -or $capture.encoding -cne 'srgb' -or
            $capture.width -isnot [long] -or $capture.height -isnot [long] -or $capture.frames -isnot [long] -or
            $capture.width -lt 1 -or $capture.width -gt 8192 -or $capture.height -lt 1 -or $capture.height -gt 8192 -or
            $capture.frames -lt 1 -or $raw.Length -ne 4L * $capture.width * $capture.height * $capture.frames -or
            (Get-FileHash -LiteralPath $raw.FullName).Hash -ine $capture.source_sha256) {
            throw 'Expected a verified sRGB RGBA8 sequence.'
        }
        $hashes[$manifest] = (Get-FileHash -LiteralPath $manifest).Hash
        $hashes[$raw.FullName] = $capture.source_sha256
        $options += @(('"' + $raw.FullName + '"'), [string]$capture.width, [string]$capture.height)
    }
    $runtime = if ($TrueHdr) { Add-TestTrueHdrInput -Root $root -Directory $directory }
    [ordered]@{ host=$hostCommit; adapter=$Adapter; benchmark=$Benchmark.IsPresent; runtime=$runtime; inputs=$hashes;
        shaders=$bytecodeHashes; executable=(Get-FileHash -LiteralPath $exe).Hash } |
        ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $directory 'inputs.json') -Encoding utf8
    Invoke-TestProcess -Executable $exe -Directory $directory -Name 'hdr-pass' -Arguments $options -TimeoutMilliseconds 120000
    if ($TrueHdr -and !(Select-String -LiteralPath (Join-Path $directory 'hdr-pass.stdout.log') -Pattern '^PASS NATIVE_GPU \+ NATIVE_NGX' -Quiet)) {
        throw 'Missing native TrueHDR completion evidence.'
    }
    if ($SdrManifest -and (Get-FileHash -LiteralPath $raw.FullName).Hash -ine $capture.source_sha256) {
        throw 'SDR replay input changed while the fixture was running.'
    }
    $outcome = 'Passed'
} finally {
    Complete-TestOutput -Directory $directory -Outcome $outcome
}
