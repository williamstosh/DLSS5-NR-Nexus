#Requires -Version 7.0
[CmdletBinding()]
param([string]$OutputDirectory = "tmp/tests/frayxel-bundle-receipts-$([guid]::NewGuid().ToString('N'))")
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$root = Split-Path -Parent $PSScriptRoot
. (Join-Path $root 'tools/project-paths.ps1')
. (Join-Path $root 'tools/frayxel-build-identity.ps1')
$out = Resolve-NexusProjectPath -Root $root -Path $OutputDirectory
if (!$out.StartsWith((Join-Path $root 'tmp') + [IO.Path]::DirectorySeparatorChar,[StringComparison]::OrdinalIgnoreCase) -or (Test-Path -LiteralPath $out)) {
    throw 'Use a new project tmp directory.'
}
[void][IO.Directory]::CreateDirectory($out)
$oldTemp = @($env:TEMP,$env:TMP,$env:TMPDIR)
Push-Location -LiteralPath $out
try {
    $env:TEMP=$env:TMP=$env:TMPDIR=$out
    $generated = Join-Path $out 'generated.h'
    $oldPath = Join-Path $out 'original.h'
    $newPath = Join-Path $out 'compat.h'
    [IO.File]::WriteAllBytes($generated,[byte[]](0,1,2,3))
    $first = Save-FrayxelShaderBundle $generated $oldPath
    [IO.File]::WriteAllBytes($generated,[byte[]](4,5,6,7))
    $second = Save-FrayxelShaderBundle $generated $newPath
    $manifest = [ordered]@{originalShaderBundle=$first;shaderBundle=$second}
    Assert-FrayxelShaderBundleReceipts $root $manifest
    if ($first.path -eq $second.path -or $first.sha256 -eq $second.sha256) {
        throw 'Two distinct compiles must retain distinct bundle paths and digests.'
    }
    $overwriteRejected = $false
    try { $null = Save-FrayxelShaderBundle $generated $oldPath } catch { $overwriteRejected = $true }
    if (!$overwriteRejected) { throw 'Existing original bundle was overwritten.' }
    Assert-FrayxelShaderBundleReceipts $root $manifest
    [IO.File]::WriteAllBytes($oldPath,[byte[]](7,6,5,4))
    $tamperRejected = $false
    try { Assert-FrayxelShaderBundleReceipts $root $manifest } catch { $tamperRejected = $true }
    if (!$tamperRejected) { throw 'Changed original bundle was accepted.' }
    $legacy = [ordered]@{shaderBundle=$second}
    Assert-FrayxelShaderBundleReceipts $root $legacy -LegacyVariantOnly
    $missingRejected = $false
    try { Assert-FrayxelShaderBundleReceipts $root $legacy } catch { $missingRejected = $true }
    if (!$missingRejected) { throw 'Active receipt accepted missing original bundle.' }
    [ordered]@{distinct=$true;overwriteRejected=$overwriteRejected;tamperRejected=$tamperRejected;legacyVariantVerified=$true;missingRejected=$missingRejected}|ConvertTo-Json|Set-Content -LiteralPath (Join-Path $out 'result.json') -Encoding utf8
    Write-Host 'PASS: original and compatibility snapshots survive recompilation; overwrite, changed or absent evidence rejected; legacy variant verified.'
} finally {
    $env:TEMP,$env:TMP,$env:TMPDIR=$oldTemp
    Pop-Location
}
