# Compiles the production Feature 14 path against the configured Release SDK.
# The D3D11 case probes the native video API independently of Nexus's DX11 bridge.
[CmdletBinding()]
param(
    [ValidateSet('Warp','Dx12','Dx11','Dx12Vsr','Dx12Borrowed','All')][string]$Case = 'Warp',
    [switch]$UseSystemRuntime,
    [switch]$DevControl,
    [string]$OutputDirectory,
    [string]$BuildProject,
    [string]$HostRoot,
    [string]$VcVars64
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$root = Split-Path $PSScriptRoot -Parent
. (Join-Path $root 'tests/test-support.ps1')
. (Join-Path $PSScriptRoot 'test-truehdr-input.ps1')
if (!$OutputDirectory) { $OutputDirectory = Join-Path $root "tmp/truehdr-$([guid]::NewGuid().ToString('N'))" }
if (!$HostRoot) { $HostRoot = Join-Path $root '.local/renodx' }
if (!$BuildProject) { $BuildProject = Join-Path $root 'build/dlss5.vcxproj' }
if ($Case -eq 'Warp' -and $UseSystemRuntime) { throw 'Warp uses a mock SDK and never loads a model.' }
$HostRoot = [IO.Path]::GetFullPath($HostRoot)
$BuildProject = [IO.Path]::GetFullPath($BuildProject)
$shaderRoot = Join-Path (Split-Path $BuildProject -Parent) 'dlss5.include'
$inputs = Get-TestProjectInputs $BuildProject $root $HostRoot $shaderRoot
$cases = if ($Case -eq 'All') { 'Warp','Dx12','Dx11','Dx12Vsr','Dx12Borrowed' } else { $Case }
$output = Initialize-TestOutput $OutputDirectory
$outcome = 'Failed'
try {
    Initialize-TestBuild $VcVars64
    $exe = Join-Path $output 'truehdr_tests.exe'
    $object = Join-Path $output 'truehdr_tests.obj'
    Register-TestCompilerOutput $output $object $exe
    Register-TestDisposable $output $exe 'fixture-executable'
    $flags = @('/nologo','/std:c++20','/EHsc','/W4','/O2','/MT','/utf-8','/bigobj','/Gy','/Gw',
        '/DNOMINMAX','/DWIN32_LEAN_AND_MEAN','/DWIN32=1','/DRESHADE_ADDON=1','/DNDEBUG')
    if ($DevControl) { $flags += '/DNR_NEXUS_DEV_CONTROL' }
    $includes = @($inputs.Includes + "$HostRoot/external/reshade" + "$HostRoot/external/Detours/src") |
        ForEach-Object { "/I$_" }
    $libraries = $inputs.Libraries + @('d3d11.lib','dxguid.lib','psapi.lib')
    $source = Join-Path $root 'tests/truehdr_tests.cpp'
    & cl.exe @flags @includes $source "/Fo:$object" "/Fe:$exe" /link @libraries *>&1 |
        Set-Content -LiteralPath (Join-Path $output 'build.log') -Encoding utf8
    if ($LASTEXITCODE -ne 0) { throw "TrueHDR test compile failed. See $output/build.log" }
    $runtime = @()
    if (!$UseSystemRuntime -and $Case -ne 'Warp') {
        $runtime += Add-TestTrueHdrInput -Root $root -Directory $output
    }
    if ($cases -contains 'Dx12Vsr') {
        $runtime += Add-TestTrueHdrInput -Root $root -Directory $output -Feature videoSuperResolution
    }
    @{ dev=[bool]$DevControl; systemTrueHdr=[bool]$UseSystemRuntime; runtime=$runtime
       fixture=(Get-FileHash -LiteralPath $exe).Hash; cases=@($cases) } |
        ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $output 'inputs.json') -Encoding utf8
    foreach ($name in $cases) {
        $mode = $name.ToLowerInvariant()
        $parameters = @($mode)
        if ($UseSystemRuntime -and $mode -ne 'warp') { $parameters += '--system' }
        Invoke-TestProcess $exe $output $mode $parameters -TimeoutMilliseconds 90000 -DeferFailureCleanup
        $rows = Get-Content -LiteralPath (Join-Path $output "$mode.stdout.log")
        $expected = if ($mode -eq 'warp') { 'WARP+MOCK' } else { 'NATIVE_NGX+NATIVE_GPU' }
        if (@($rows -ceq "PASS TrueHDR $mode evidence=$expected").Count -ne 1) {
            throw "Missing or ambiguous TrueHDR receipt for $mode."
        }
    }
    $outcome = 'Passed'
} finally {
    Complete-TestOutput $output -Outcome $outcome
    Write-Host "TrueHDR test output $output"
}
