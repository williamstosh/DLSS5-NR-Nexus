# Native D3D12, no game. Hidden runs check the no-focus path. Only the
# foreground run requires actual extra presents and all provider phases.
[CmdletBinding()]
param(
    [switch]$Foreground,
    [switch]$NativeBaseline,
    [switch]$NativeInference,
    [switch]$ColorOnly,
    [switch]$RateSweep,
    [switch]$Unlock,
    [switch]$ForceAdaUnlockTest,
    [switch]$ForceAmpereUnlockTest,
    [switch]$ForceTuringUnlockTest,
    [switch]$DebugLayer,
    [switch]$BuildOnly,
    [string]$HostRoot = (Join-Path $PSScriptRoot '../.local/renodx'),
    [string]$OutputDirectory = (Join-Path $PSScriptRoot ('../tmp/tests/xefg-streamline-' + [guid]::NewGuid().ToString('N'))),
    [string]$VcVars64,
    [switch]$NgxFirst,
    [switch]$DevControl
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
if ($RateSweep -and ($NativeBaseline -or !$Foreground)) {
    throw 'RateSweep requires -Foreground and provider observation.'
}
if ($ColorOnly -and ($NativeBaseline -or $NativeInference)) {
    throw 'ColorOnly requires the external frame provider and cannot run native DLSS-G inference.'
}
$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$HostRoot = [IO.Path]::GetFullPath($HostRoot)
. (Join-Path $PSScriptRoot 'test-support.ps1')
if ($NgxFirst) {
    if ($NativeInference -or $ColorOnly -or $RateSweep -or $Unlock -or $ForceAdaUnlockTest -or
        $ForceAmpereUnlockTest -or $ForceTuringUnlockTest) {
        throw 'NgxFirst uses native 2x without provider hooks, rate changes or unlock options.'
    }
    $NativeBaseline = $true
    . (Join-Path $root 'tools/project-paths.ps1')
    $OutputDirectory = Resolve-NexusProjectPath -Root $root -Path $OutputDirectory
    if (!$OutputDirectory.StartsWith((Join-Path $root 'tmp') + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) {
        throw 'NgxFirst output must be under the project tmp directory.'
    }
} elseif ($DevControl) {
    throw 'DevControl selects the packaged input for NgxFirst only.'
}
$output = Initialize-TestOutput $OutputDirectory
$priorTemp = @{ TEMP = $env:TEMP; TMP = $env:TMP }
$outcome = 'Failed'
try {
    $env:TEMP = $env:TMP = $output
    Initialize-TestBuild $VcVars64
    $sdk = Join-Path $root '.local/xefg-streamline'
    $lock = Get-Content -LiteralPath (Join-Path $root 'host/xefg-streamline-lock.json') -Raw | ConvertFrom-Json
    $temporal = Get-Content -LiteralPath (Join-Path $root 'host/temporal-lock.json') -Raw | ConvertFrom-Json
    $intel = $temporal.intel_xess.directory
    $hashes = [ordered]@{}
    if ($NgxFirst) {
        $release = if ($DevControl) { 'build/dev-control/Release' } else { 'build/Release' }
        $assets = Join-Path $root "$release/NR-Nexus"
        $sdk = Join-Path $assets 'streamline'
        $ngx = $temporal.nvidia_ngx
        $hostLock = Get-Content -LiteralPath (Join-Path $root 'host/lock.json') -Raw | ConvertFrom-Json
        $headers = $hostLock.dependencies | Where-Object path -CEQ 'external/DLSS'
        if ($headers.commit -cne $ngx.commit -or $headers.repository -cne $ngx.repository) {
            throw 'NGX SDK headers and static library locks do not match.'
        }
        $library = $ngx.files | Where-Object path -CLike '*/nvsdk_ngx_s.lib'
        $ngxLib = Join-Path $root ".local/temporal/$($ngx.directory)/$($library.path)"
        $sr = $temporal.dlss_sr.files | Where-Object path -CLike '*/nvngx_dlss.dll'
        $nr = (Get-Content -LiteralPath (Join-Path $root 'host/dlssnr-runtime-lock.json') -Raw | ConvertFrom-Json).dll
        $video = Get-Content -LiteralPath (Join-Path $root 'host/nvidia-vfg-lock.json') -Raw | ConvertFrom-Json
        $expected = @{}
        $expected[$ngxLib] = $library.sha256
        $expected[(Join-Path $assets 'nvngx_dlss.dll')] = $sr.sha256
        foreach ($item in @($video.videoSuperResolution, $video.trueHdr)) {
            $file = Join-Path $assets $item.dll
            if (Test-Path -LiteralPath $file -PathType Leaf) { $expected[$file] = $item.sha256 }
        }
        $nrFile = Join-Path $assets $nr.entry
        if (Test-Path -LiteralPath $nrFile -PathType Leaf) { $expected[$nrFile] = $nr.sha256 }
        foreach ($file in $expected.Keys) {
            $hashes[$file] = (Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash
            if ($hashes[$file] -ne $expected[$file]) { throw "NGX input identity mismatch at $file" }
        }
    }
    foreach ($image in $lock.runtime) {
        $path = Join-Path $sdk ([IO.Path]::GetFileName($image.path))
        $hashes[$path] = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash
        if ($hashes[$path] -ne $image.sha256) { throw "Streamline runtime identity mismatch at $path" }
    }
    $exe = Join-Path $output 'xefg_streamline_host_tests.exe'
    $obj = [IO.Path]::ChangeExtension($exe, '.obj')
    $source = Join-Path $PSScriptRoot 'xefg_streamline_host_tests.cpp'
    $deps = Join-Path $output 'dependencies.json'
    $arguments = @('/nologo','/std:c++20','/EHsc','/W4','/O2','/MT','/utf-8','/DNOMINMAX','/DWIN32_LEAN_AND_MEAN',
        "/I$root", "/I$HostRoot/external/Streamline/include", "/I$root/.local/temporal/$intel/inc",
        $source, "/Fo$obj", "/Fe$exe", '/sourceDependencies', $deps)
    if ($NgxFirst) {
        $arguments += @('/DNEXUS_STREAMLINE_TEST_NGX_FIRST=1', "/I$HostRoot/external/DLSS/include", $ngxLib,
            "/I$HostRoot/src", "/I$HostRoot/src/addons/dlss5", "/I$HostRoot/external/reshade",
            "/I$HostRoot/external/Detours/include", '/DRESHADE_ADDON=1', '/bigobj', '/Gy', '/Gw')
    }
    if ($ForceAdaUnlockTest) { $arguments += '/DXEFG_STREAMLINE_TEST_FORCE_ADA=1' }
    if ($NativeInference) {
        if ($NativeBaseline) { throw 'NativeBaseline runs without provider observation.' }
        $arguments += '/DNEXUS_STREAMLINE_TEST_NATIVE_INFERENCE=1'
    }
    if (-not $NativeBaseline) {
        $detours = Join-Path $HostRoot 'external/Detours/lib.X64/detours.lib'
        $arguments += @('/DXEFG_STREAMLINE_TEST_PROVIDER=1', "/I$HostRoot/external/DLSS/include",
            "/I$HostRoot/external/Detours/src", $detours)
        $hashes[$detours] = (Get-FileHash -LiteralPath $detours).Hash
    }
    $arguments += @('/link','d3d12.lib','dxgi.lib','dxguid.lib','uuid.lib','user32.lib','advapi32.lib')
    Register-TestCompilerOutput $output -ObjectPath $obj -ExecutablePath $exe
    if (-not $BuildOnly) { Register-TestDisposable $output $exe 'fixture-executable' }
    $arguments | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $output 'arguments.json') -Encoding utf8
    & cl.exe @arguments *> (Join-Path $output 'compile.log')
    if ($LASTEXITCODE -ne 0) { throw "Streamline fixture compilation failed. See $output/compile.log" }
    $includes = (Get-Content -LiteralPath $deps -Raw | ConvertFrom-Json).Data.Includes
    foreach ($path in @($source, $PSCommandPath, $exe) + $includes) {
        if ($path.StartsWith($root, [StringComparison]::OrdinalIgnoreCase)) {
            $hashes[$path] = (Get-FileHash -LiteralPath $path).Hash
        }
    }
    $hashes | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $output 'hashes.json') -Encoding utf8
    if (-not $BuildOnly) {
        $options = @('"' + $sdk + '"')
        if ($Foreground) { $options += '--foreground' }
        if ($DebugLayer) { $options += '--debug' }
        if ($ColorOnly) { $options += '--color-only' }
        if ($RateSweep) { $options += '--rate-sweep' }
        if ($Unlock) { $options += '--unlock' }
        if ($ForceAdaUnlockTest) { $options += '--unlock-force-ada-test' }
        if ($ForceAmpereUnlockTest) { $options += '--unlock-force-ampere-test' }
        if ($ForceTuringUnlockTest) { $options += '--unlock-force-turing-test' }
        $cases = @{ host = $options }
        if ($NgxFirst) { $cases['retire-ngx'] = $options + '--retire-ngx-first' }
        foreach ($case in $cases.Keys) {
            Invoke-TestProcess -Executable $exe -Directory $output -Name $case -Arguments $cases[$case] |
                Where-Object { $_ -match '^(host |unlock |adapter |ngx_loaded |ngx_first |mode=|D3D12 messages=)' }
        }
    }
    $outcome = 'Passed'
} finally {
    $env:TEMP = $priorTemp.TEMP
    $env:TMP = $priorTemp.TMP
    Complete-TestOutput $output -Outcome $outcome
    Write-Output "Streamline fixture $output"
}
