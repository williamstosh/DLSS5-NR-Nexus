#Requires -Version 7.0
<#
.SYNOPSIS
Exercises real ReShade/native device faces using local source-built Frayxel variants.
.DESCRIPTION
Pass the source build manifest. The test starts separate processes for the
unmodified and patched SDK, with the same real ReShade full add-on host.
It proves the original mixed-face failure, actual GPU interpolation after
the patch, and rejection of foreign resources/list/fence on a distinct
device created by the official D3D12 factory on the same physical adapter.
No game or system graphics settings are modified.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Manifest,
    [string]$ReShadeHost = '.local/reshade-package/stage/dxgi.dll',
    [string]$OutputDirectory = "tmp/tests/frayxel-identity-$([guid]::NewGuid().ToString('N'))"
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
. (Join-Path $PSScriptRoot 'project-paths.ps1')
. (Join-Path $PSScriptRoot 'frayxel-build-identity.ps1')
. (Join-Path $root 'tests/test-support.ps1')
$manifestPath=Resolve-NexusProjectPath -Root $root -Path $Manifest
$manifestData=Get-Content -Raw -LiteralPath $manifestPath | ConvertFrom-Json
$lockPaths = @('host/frayxel-source-lock.json','host/frayxel-source-0.8.1-lock.json','host/frayxel-source-0.8.3-lock.json')
$matching = @($lockPaths | ForEach-Object {
    $p=Join-Path $root $_
    if ((Get-FileHash -LiteralPath $p).Hash -ieq $manifestData.sourceLock.sha256) {
        Get-Content -LiteralPath $p -Raw | ConvertFrom-Json
    }
})
if ($matching.Count -ne 1) { throw 'Unknown source-build lock receipt.' }
$sourceLock=$matching[0]
if ($manifestData.schema -cnotin @('nexus-frayxel-sdk081-source-variant/1','nexus-frayxel-source-variant/1') -or
    $manifestData.sdkVersion -cne $sourceLock.sdkVersion -or
    $manifestData.sourceCommit -cne $sourceLock.sourceCommit -or
    $manifestData.variant -cne $sourceLock.variant -or
    $manifestData.patch.sha256 -ine $sourceLock.patchSha256 -or
    $manifestData.sourceDll.sha256 -eq $manifestData.variantDll.sha256) {
    throw 'Unexpected source/compatibility build manifest.'
}
$hudEntries = @()
if ($sourceLock.hudPatchSha256) {
    if ($manifestData.hudPatch.sha256 -ine $sourceLock.hudPatchSha256) { throw 'Unexpected HUD patch receipt.' }
    $patchedHud = @($manifestData.patchedHud)
    if ($sourceLock.PSObject.Properties['hudPatchFiles']) {
        $expected = @($sourceLock.hudPatchFiles)
        $sourceRoot = Join-Path (Split-Path -Parent $manifestPath) 'source'
        if ($patchedHud.Count -ne $expected.Count) { throw 'Unexpected patched HUD source count.' }
        for ($i=0; $i -lt $expected.Count; $i++) {
            if ([IO.Path]::GetFullPath($patchedHud[$i].path) -ine [IO.Path]::GetFullPath((Join-Path $sourceRoot $expected[$i]))) {
                throw 'Unexpected patched HUD source receipt path.'
            }
        }
    }
    $hudEntries = @($manifestData.hudPatch) + $patchedHud
}
foreach ($entry in @($manifestData.sourceDll,$manifestData.variantDll,$manifestData.patch) + @($manifestData.buildEvidence) + $hudEntries) {
    $p=Resolve-NexusProjectPath -Root $root -Path $entry.path
    if ((Get-FileHash -LiteralPath $p).Hash -ine $entry.sha256) { throw "Manifest input changed: $p" }
}
# Pre-HUD historical receipts recorded a single unchanged bundle.
$legacyBundle = !$sourceLock.hudPatchSha256 -and !$manifestData.PSObject.Properties['originalShaderBundle']
Assert-FrayxelShaderBundleReceipts $root $manifestData -LegacyVariantOnly:$legacyBundle
$rsHost=Resolve-NexusProjectPath -Root $root -Path $ReShadeHost
$out=Resolve-NexusProjectPath -Root $root -Path $OutputDirectory
if (!$out.StartsWith((Join-Path $root 'tmp') + [IO.Path]::DirectorySeparatorChar,[StringComparison]::OrdinalIgnoreCase)) {
    throw 'Test output must be inside project tmp.'
}
Assert-TestArtifactPath $out
$oldTemp=@($env:TEMP,$env:TMP,$env:TMPDIR)
$outcome='Failed'
Push-Location -LiteralPath $root
try {
    $env:TEMP=$env:TMP=$env:TMPDIR=$out
    $out=Initialize-TestOutput $out
    $source=Join-Path $root 'tests/frayxel_device_identity.cpp'
    $hostRoot=Join-Path $root '.local/renodx'
    Push-Location -LiteralPath $out
    try {
        Initialize-TestBuild
        $exe=Join-Path $out 'identity.exe'
        $obj=Join-Path $out 'identity.obj'
        Register-TestDisposable $out $obj
        Register-TestDisposable $out $exe
        Register-TestFixtureExecutable $out $exe
        $includes=@("$hostRoot/src/addons/dlss5","$hostRoot/src","$hostRoot/external/Detours/src",
            "$hostRoot/external/reshade","$hostRoot/external/Streamline/include") | ForEach-Object { "/I$_" }
        if ((Get-Location).Path -ne $out -or $env:TEMP -ne $out -or $env:TMP -ne $out -or $env:TMPDIR -ne $out) {
            throw 'Unexpected fixture paths.'
        }
        & cl.exe /nologo /std:c++20 /EHsc /W4 /O2 /MT /utf-8 /DNOMINMAX /DWIN32_LEAN_AND_MEAN @includes "/Fo$obj" "/Fe$exe" $source /sourceDependencies (Join-Path $out 'dependencies.json') /link /INCREMENTAL:NO d3d12.lib dxgi.lib dxguid.lib d3dcompiler.lib uuid.lib advapi32.lib user32.lib
        if ($LASTEXITCODE) { throw "Device identity test compile failed: $LASTEXITCODE" }
        $deps=(Get-Content -Raw -LiteralPath (Join-Path $out 'dependencies.json')|ConvertFrom-Json).Data.Includes
        Get-FileHash -LiteralPath (@($source,$exe,$rsHost,$manifestPath,$PSCommandPath,
            $manifestData.sourceDll.path,$manifestData.variantDll.path)+@($deps|Where-Object {
                $_.StartsWith($root+'\',[StringComparison]::OrdinalIgnoreCase)
            })) | ConvertTo-Json | Set-Content -LiteralPath 'inputs.json' -Encoding UTF8
        & $exe $manifestData.sourceDll.path $rsHost original | Tee-Object -FilePath 'original.log'
        if ($LASTEXITCODE) { throw "Unmodified baseline did not reproduce the expected failure: $LASTEXITCODE" }
        & $exe $manifestData.variantDll.path $rsHost compat | Tee-Object -FilePath 'compat.log'
        if ($LASTEXITCODE) { throw "Compatibility device identity regression: $LASTEXITCODE" }
        $outcome='Passed'
    } finally { Pop-Location }
} finally {
    Complete-TestOutput $out -Outcome $outcome
    Pop-Location
    $env:TEMP,$env:TMP,$env:TMPDIR=$oldTemp
    Write-Host "Frayxel device identity evidence: $out"
}
