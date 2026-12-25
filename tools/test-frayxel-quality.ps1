#Requires -Version 7.0
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$InputPath,
    [Parameter(Mandatory)][string]$OutputDirectory,
    [Parameter(Mandatory)][int]$Width,
    [Parameter(Mandatory)][int]$Height,
    [ValidateSet('RGBA8','RGB10A2')][string]$Format='RGBA8',
    [ValidateRange(2,6)][int]$Multiplier=3,
    [ValidateSet('fx0','fx1','fx2','vfg')][string]$Algorithm='fx0'
)
$ErrorActionPreference='Stop'
$root=[IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
. (Join-Path $root 'tests/test-support.ps1')
$source=Join-Path $root 'tests/frayxel_quality_gpu.cpp'
$inputFile=(Resolve-Path -LiteralPath $InputPath).Path
$out=[IO.Path]::GetFullPath($OutputDirectory,$root)
$tmp=Join-Path $root 'tmp'
foreach($p in @($inputFile,$out)) {
    if(!$p.StartsWith($tmp+'\',[StringComparison]::OrdinalIgnoreCase)) { throw 'Use project tmp for dataset and predictions.' }
    Assert-TestArtifactPath $p
}
$oldTemp=@($env:TEMP,$env:TMP,$env:TMPDIR)
$outcome='Failed'
Push-Location -LiteralPath $root
try {
    $out=Initialize-TestOutput $out
    $env:TEMP=$env:TMP=$env:TMPDIR=$out
    $dll=(Resolve-Path build/Release/NR-Nexus/frayxel/frayxel_d3d12.dll).Path
    $vfg=(Resolve-Path build/Release/NR-Nexus/nvidia-vfg).Path
    $hostRoot=Join-Path $root '.local/renodx'
    Push-Location -LiteralPath $out
    try {
        Initialize-TestBuild
        $exe=Join-Path $out 'quality_gpu.exe'
        $obj=Join-Path $out 'quality_gpu.obj'
        Register-TestDisposable $out $obj
        Register-TestDisposable $out $exe
        Register-TestFixtureExecutable $out $exe
        $includes=@("$hostRoot/src/addons/dlss5","$hostRoot/src","$hostRoot/external/Detours/src","$hostRoot/external/reshade","$hostRoot/external/Streamline/include","$hostRoot/external/DLSS/include") | ForEach-Object { "/I$_" }
        & cl.exe /nologo /std:c++20 /EHsc /W4 /O2 /MT /utf-8 /DNOMINMAX /DWIN32_LEAN_AND_MEAN @includes "/Fo$obj" "/Fe$exe" $source /sourceDependencies (Join-Path $out 'dependencies.json') /link /INCREMENTAL:NO d3d12.lib dxgi.lib dxguid.lib d3dcompiler.lib uuid.lib advapi32.lib user32.lib version.lib
        if($LASTEXITCODE) { throw "quality fixture compile failed: $LASTEXITCODE" }
        $timestampInput = if (Test-Path -LiteralPath ($inputFile + '.timestamps-ns.txt')) { @($inputFile + '.timestamps-ns.txt') } else { @() }
        Get-FileHash -LiteralPath (@($source,$dll,$inputFile,$exe) + @($timestampInput) + @(Get-ChildItem -LiteralPath (Join-Path $vfg 'nvvfx/libs') -Filter '*.dll' | ForEach-Object FullName)) |
            ConvertTo-Json | Set-Content -LiteralPath 'inputs.json' -Encoding utf8
        & $exe $inputFile $out $Width $Height $Format $Multiplier $Algorithm $dll $vfg | Tee-Object -FilePath result.log
        if($LASTEXITCODE) { throw "quality fixture failed: $LASTEXITCODE" }
        $outcome='Passed'
    } finally { Pop-Location }
} finally {
    Complete-TestOutput $out -Outcome $outcome
    Pop-Location
    $env:TEMP,$env:TMP,$env:TMPDIR=$oldTemp
}
