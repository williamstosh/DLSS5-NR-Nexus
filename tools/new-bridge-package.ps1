# Build a companion asset for an already verified Full/Core pair. No changes
# to the RHI manifest, release workflow or automatic local Core staging.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$ManifestPath,
    [string]$BridgeDirectory = (Join-Path $PSScriptRoot '../build/Release/bridge'),
    [string]$ReShade32PackageDirectory = (Join-Path $PSScriptRoot '../.local/reshade-package/stage32'),
    [string]$OutputDirectory
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot 'bridge-package.ps1')
$manifest = (Resolve-Path -LiteralPath $ManifestPath).Path
if (-not $OutputDirectory) { $OutputDirectory = Split-Path -Parent $manifest }
$directory = [IO.Path]::GetFullPath($OutputDirectory)
$core = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../dist/latest-core'))
if ($directory.TrimEnd('\','/').Equals($core, [StringComparison]::OrdinalIgnoreCase) -or
    $directory.StartsWith($core + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) {
    throw 'The local Core copy-out directory is not an archive output directory.'
}
$inputs = Get-BridgePackageInputs $manifest $BridgeDirectory $ReShade32PackageDirectory
Write-BridgeArchive $directory $inputs
