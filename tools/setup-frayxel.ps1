#Requires -Version 7.0
[CmdletBinding()]
param(
    [string]$Archive,
    [string]$OutputDirectory,
    [string]$ToolRoot = '.local/shader-tools',
    [switch]$VerifyOnly,
    [switch]$Official
)

# Product builds use the auditable compatibility source. The original release
# archive remains available explicitly for comparison and upstream diagnostics.
if (!$Official -and !$Archive) {
    if (!$OutputDirectory) { $OutputDirectory = '.local/frayxel-source-runtime' }
    return & (Join-Path $PSScriptRoot 'prepare-frayxel-source.ps1') -ToolRoot $ToolRoot -OutputDirectory $OutputDirectory -VerifyOnly:$VerifyOnly
}
if (!$OutputDirectory) { $OutputDirectory = '.local/frayxel' }

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
. (Join-Path $PSScriptRoot 'project-paths.ps1')
$lock = Get-Content -LiteralPath (Join-Path $root 'host/frayxel-lock.json') -Raw | ConvertFrom-Json
$target = Resolve-NexusProjectPath -Root $root -Path (Join-Path $OutputDirectory 'frayxel_d3d12.dll')
if (Test-Path -LiteralPath $target -PathType Leaf) {
    if ((Get-FileHash -LiteralPath $target).Hash -cne $lock.sha256) { throw "Frayxel runtime differs from the lock: $target" }
    return $target
}
if ($VerifyOnly) { throw "Missing pinned Frayxel D3D12 runtime: $target" }
$work = Resolve-NexusProjectPath -Root $root -Path ('tmp/frayxel-sdk-' + [guid]::NewGuid().ToString('N'))
[void][IO.Directory]::CreateDirectory($work)
$download = Join-Path $work 'sdk.zip'
$partial = Join-Path $work 'runtime.partial'
try {
    if ($Archive) { $Archive = (Resolve-Path -LiteralPath $Archive).Path }
    else { Invoke-WebRequest -Uri $lock.archive.url -OutFile $download; $Archive = $download }
    if ((Get-FileHash -LiteralPath $Archive).Hash -cne $lock.archive.sha256) { throw 'Frayxel SDK archive hash mismatch.' }
    $zip = [IO.Compression.ZipFile]::OpenRead($Archive)
    try {
        $entry = $zip.GetEntry($lock.entry)
        if (!$entry) { throw "Missing Frayxel SDK entry: $($lock.entry)" }
        [IO.Compression.ZipFileExtensions]::ExtractToFile($entry, $partial)
    } finally { $zip.Dispose() }
    if ((Get-FileHash -LiteralPath $partial).Hash -cne $lock.sha256) { throw 'Frayxel DLL hash mismatch.' }
    [void][IO.Directory]::CreateDirectory((Split-Path -Parent $target))
    [IO.File]::Move($partial, $target)
} finally {
    [IO.File]::Delete($partial)
    [IO.File]::Delete($download)
    [IO.Directory]::Delete($work)
}
return $target
