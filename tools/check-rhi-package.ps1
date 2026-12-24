[CmdletBinding()]
param([Parameter(Mandatory)][string]$ManifestPath)
$ErrorActionPreference = 'Stop'
$folder = Split-Path -Parent (Resolve-Path -LiteralPath $ManifestPath).Path
$manifest = Get-Content -Raw -Encoding utf8 -LiteralPath $ManifestPath | ConvertFrom-Json
if ($manifest.schema -ne 1) { throw 'Unexpected RHI manifest schema.' }
function Open-VerifiedAsset($asset) {
    if ($asset.name -cne [IO.Path]::GetFileName($asset.name)) { throw 'Invalid asset name.' }
    $path = Join-Path $folder $asset.name
    if (([IO.FileInfo]$path).Length -ne $asset.bytes -or (Get-FileHash -LiteralPath $path).Hash -ine $asset.sha256) { throw "Bad release asset: $path" }
    return [IO.Compression.ZipFile]::OpenRead($path)
}
function Entry-Hash($entry) {
    $s = $entry.Open()
    try { return [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($s)) } finally { $s.Dispose() }
}
$full = Open-VerifiedAsset $manifest.full
$core = $null
try {
    $core = Open-VerifiedAsset $manifest.core
    $expected = @($full.Entries | Where-Object {
        $_.FullName -clike 'NR-Nexus/*' -or $_.FullName -clike 'licenses/*' -or
        $_.FullName -cin @('renodx-dlss5.addon64','reshade-shaders/Shaders/NR Nexus.fx')
    } | ForEach-Object FullName)
    if (($expected.Count -ne $manifest.files.Count) -or (Compare-Object $expected @($manifest.files.path) -CaseSensitive)) { throw 'RHI file list differs from the full deployable payload.' }
    $coreNames = @($manifest.files | Where-Object { -not $_.PSObject.Properties['source'] } | ForEach-Object path)
    if ($coreNames.Count -ne $core.Entries.Count -or (Compare-Object $coreNames @($core.Entries.FullName) -CaseSensitive)) { throw 'Core entry set mismatch.' }
    $destinations = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    foreach ($f in $manifest.files) {
        $dest = if ($f.path -clike 'licenses/*') { 'NR-Nexus/' + $f.path } else { $f.path }
        if ($f.destination -cne $dest -or -not $destinations.Add($dest)) { throw "RHI destination mismatch: $dest" }
        $entry = $full.GetEntry($f.path)
        if ($entry.Length -ne $f.bytes -or (Entry-Hash $entry) -ine $f.sha256) { throw "RHI dependency or full payload hash mismatch: $dest" }
        if ($f.PSObject.Properties['source']) {
            if (-not $f.entry -or -not $manifest.sources.($f.source).version) { throw "RHI source not described: $dest" }
        } elseif ((Entry-Hash $core.GetEntry($f.path)) -ine $f.sha256) { throw "RHI Core content differs from full package: $dest" }
    }
    Write-Host "RHI: $($expected.Count) full/reassembled files identical; $($coreNames.Count) in Core, $($expected.Count - $coreNames.Count) shared dependencies."
} finally { if ($core) { $core.Dispose() }; $full.Dispose() }
