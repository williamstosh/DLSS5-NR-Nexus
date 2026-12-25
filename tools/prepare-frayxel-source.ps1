#Requires -Version 7.0
[CmdletBinding()]
param(
    [string]$ToolRoot = '.local/shader-tools',
    [string]$OutputDirectory = '.local/frayxel-source-runtime',
    [switch]$VerifyOnly
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
. (Join-Path $PSScriptRoot 'project-paths.ps1')
. (Join-Path $PSScriptRoot 'frayxel-build-identity.ps1')
$inputs = Get-FrayxelBuildInputs $root
$cacheKey = $inputs.sourceLockSha256 + '-' + $inputs.buildRecipeSha256.Substring(0,16)
$cache = Resolve-NexusProjectPath -Root $root -Path (Join-Path $OutputDirectory $cacheKey)
$dll = Join-Path $cache 'frayxel_d3d12.dll'
$receipt = Join-Path $cache 'frayxel-build.json'
if (Test-Path -LiteralPath $cache -PathType Container) {
    $null = Read-FrayxelBuildIdentity $root $dll $receipt
    return $dll
}
if ($VerifyOnly) { throw 'Missing prepared Frayxel source runtime. Run setup-frayxel.ps1 first.' }

$work = Resolve-NexusProjectPath -Root $root -Path ('tmp/frayxel-source-' + [guid]::NewGuid().ToString('N'))
$manifestPath = & (Join-Path $PSScriptRoot 'build-frayxel-source.ps1') -ToolRoot $ToolRoot -OutputDirectory $work
$manifest = Get-Content -LiteralPath $manifestPath -Raw | ConvertFrom-Json
if ($manifest.schema -cne 'nexus-frayxel-source-variant/1' -or
    $manifest.sourceCommit -cne $inputs.revision -or
    $manifest.sdkVersion -cne $inputs.version -or $manifest.variant -cne $inputs.variant -or
    $manifest.sourceLock.sha256 -ine $inputs.sourceLockSha256 -or $manifest.patch.sha256 -ine $inputs.patchSha256 -or
    $manifest.hudPatch.sha256 -ine $inputs.hudPatchSha256 -or
    $manifest.variantDll.sha256 -ine (Get-FileHash -LiteralPath $manifest.variantDll.path).Hash) {
    throw 'Frayxel compatibility source build returned unexpected provenance.'
}
Assert-FrayxelShaderBundleReceipts $root $manifest
$inputs.sha256 = $manifest.variantDll.sha256.ToUpperInvariant()
$inputs.shaderBundleSha256 = $manifest.shaderBundle.sha256.ToUpperInvariant()
# Publish only the independently verified DLL and compact identity. Retain the
# full source/compile evidence in the isolated task directory.
$staging = Resolve-NexusProjectPath -Root $root -Path ($cache + '.partial-' + [guid]::NewGuid().ToString('N'))
[void][IO.Directory]::CreateDirectory($staging)
[IO.File]::Copy($manifest.variantDll.path,(Join-Path $staging 'frayxel_d3d12.dll'))
$inputs | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $staging 'frayxel-build.json') -Encoding UTF8
$null = Read-FrayxelBuildIdentity $root (Join-Path $staging 'frayxel_d3d12.dll') (Join-Path $staging 'frayxel-build.json')
[void][IO.Directory]::CreateDirectory((Split-Path -Parent $cache))
[IO.Directory]::Move($staging,$cache)
return $dll
