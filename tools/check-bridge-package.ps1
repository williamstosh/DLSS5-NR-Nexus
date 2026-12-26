# Rebuild the expected file set from the original inputs and compare every
# archive member. The embedded manifest alone is not a trusted hash source.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$ManifestPath,
    [Parameter(Mandatory)][string]$ArchivePath,
    [string]$BridgeDirectory = (Join-Path $PSScriptRoot '../build/Release/bridge'),
    [string]$ReShade32PackageDirectory = (Join-Path $PSScriptRoot '../.local/reshade-package/stage32')
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot 'bridge-package.ps1')
$manifest = (Resolve-Path -LiteralPath $ManifestPath).Path
$archive = (Resolve-Path -LiteralPath $ArchivePath).Path
$inputs = Get-BridgePackageInputs $manifest $BridgeDirectory $ReShade32PackageDirectory
$hash = Assert-BridgeArchive $archive $inputs
if ([IO.Path]::GetFileName($archive) -cne $inputs.Name -or
    [IO.File]::ReadAllText("$archive.sha256") -cne "$hash  $($inputs.Name)`n") {
    throw 'The bridge archive name or SHA-256 sidecar does not match.'
}
Write-Host "Bridge: $($inputs.Files.Count) files, $(([IO.FileInfo]$archive).Length) bytes, SHA-256 $hash."
