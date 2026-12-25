# The release packager already verified every byte against the full ZIP.
# Partition those same files rather than extracting from mutable game installations.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][System.Collections.IDictionary]$Files,
    [Parameter(Mandatory)][string]$Version,
    [Parameter(Mandatory)][string]$FullPath,
    [Parameter(Mandatory)][string]$FullSha256,
    [Parameter(Mandatory)]$Temporal,
    [Parameter(Mandatory)]$Streamline,
    [Parameter(Mandatory)]$Nr,
    [Parameter(Mandatory)]$Vfg,
    [Parameter(Mandatory)][System.Collections.IDictionary]$VfgEntries
)
$ErrorActionPreference = 'Stop'
$prefix = "RHI-Nexus-v$Version"
$output = Split-Path -Parent $FullPath
$coreName = "$prefix-core.zip"
$corePath = Join-Path $output $coreName
$manifestPath = Join-Path $output "$prefix-manifest.json"

# Source descriptors are shared by files from the same vendor archive. The
# installer can always seed the exact file from the matching Nexus full ZIP.
$sources = [ordered]@{
    dlssnr = [ordered]@{ version=$Nr.version; variant='RTX-20-50'; url=$Nr.archive.url; archiveSha256=$Nr.archive.sha256 }
    dlss = [ordered]@{ version=$Temporal.dlss_sr.version; variant=$Temporal.dlss_sr.commit; url="$($Temporal.dlss_sr.raw_url)/$($Temporal.dlss_sr.commit)/" }
    streamline = [ordered]@{ version=$Streamline.sdkVersion; variant='private-sdk'; url=$Streamline.archive.url; archiveSha256=$Streamline.archive.sha256 }
    intel = [ordered]@{ version=$Temporal.intel_xess.version; variant=$Temporal.intel_xess.commit; url="$($Temporal.intel_xess.raw_url)/$($Temporal.intel_xess.commit)/" }
    maxine = [ordered]@{ version=$Vfg.wheel.version; variant=$Vfg.wheel.filename; url=$Vfg.wheel.url; archiveSha256=$Vfg.wheel.sha256 }
}
$runtime = @{}
$runtime['NR-Nexus/nvngx_dlssnr.dll'] = @('dlssnr', $Nr.dll.entry)
$srPath = ($Temporal.dlss_sr.files | Where-Object { $_.path -like '*/nvngx_dlss.dll' }).path
$runtime['NR-Nexus/nvngx_dlss.dll'] = @('dlss', $srPath)
foreach ($name in @('libxess_fg.dll','libxell.dll')) {
    $runtime["NR-Nexus/$name"] = @('intel', "bin/$name")
}
foreach ($entry in $Streamline.runtime) {
    $runtime["NR-Nexus/streamline/$([IO.Path]::GetFileName($entry.path))"] = @('streamline', $entry.path)
}
foreach ($path in $VfgEntries.Keys) {
    # A missing Maxine cache entry forces RHI to download the full ZIP. Ship the
    # small TrueHDR feature and all notices in Core so existing caches still work.
    if ($path -clike 'NR-Nexus/*.dll' -and $path -cne "NR-Nexus/$($Vfg.trueHdr.dll)") {
        $runtime[$path] = @('maxine', $VfgEntries[$path])
    }
}
foreach ($path in $runtime.Keys) {
    if (-not $Files.Contains($path) -or [string]::IsNullOrWhiteSpace($runtime[$path][1])) { throw "Missing RHI dependency: $path" }
}
$rows = [Collections.Generic.List[object]]::new()
$coreFiles = [Collections.Generic.List[string]]::new()
foreach ($path in $Files.Keys) {
    if ($path.StartsWith('licenses/', [StringComparison]::Ordinal)) {
        # Keep notices with the managed add-on, not at a shared game-root licenses/.
        $destination = 'NR-Nexus/' + $path
    } elseif ($path.StartsWith('NR-Nexus/', [StringComparison]::Ordinal) -or $path -cin @('renodx-dlss5.addon64', 'reshade-shaders/Shaders/NR Nexus.fx')) {
        $destination = $path
    } else { continue } # ReShade itself, the quick start and Vulkan scripts are not RHI payload.
    $bytes = $Files[$path]
    $row = [ordered]@{ path=$path; destination=$destination; bytes=$bytes.LongLength; sha256=[Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($bytes)) }
    if ($runtime.ContainsKey($path)) {
        $row.source, $row.entry = $runtime[$path]
    } else { $coreFiles.Add($path) }
    $rows.Add($row)
}
$created = [Collections.Generic.List[string]]::new()
try {
    $stream = [IO.File]::Open($corePath, [IO.FileMode]::CreateNew, [IO.FileAccess]::ReadWrite, [IO.FileShare]::None)
    $created.Add($corePath)
    try {
        $zip = [IO.Compression.ZipArchive]::new($stream, [IO.Compression.ZipArchiveMode]::Create, $true)
        try {
            foreach ($path in $coreFiles) {
                $entry = $zip.CreateEntry($path,[IO.Compression.CompressionLevel]::Optimal)
                $writer = $entry.Open()
                try { $writer.Write($Files[$path]) } finally { $writer.Dispose() }
            }
        } finally { $zip.Dispose() }
    } finally { $stream.Dispose() }
    $manifest = [ordered]@{
        schema=1; version=$Version
        full=[ordered]@{ name=[IO.Path]::GetFileName($FullPath); bytes=([IO.FileInfo]$FullPath).Length; sha256=$FullSha256 }
        core=[ordered]@{ name=$coreName; bytes=([IO.FileInfo]$corePath).Length; sha256=(Get-FileHash -LiteralPath $corePath).Hash }
        sources=$sources; files=$rows
    }
    $stream = [IO.File]::Open($manifestPath, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write, [IO.FileShare]::None)
    $created.Add($manifestPath)
    try { $stream.Write([Text.Encoding]::UTF8.GetBytes(($manifest | ConvertTo-Json -Depth 8) + "`n")) } finally { $stream.Dispose() }
} catch {
    foreach ($owned in $created) { [IO.File]::Delete($owned) }
    throw
}
[pscustomobject]@{ CorePath=$corePath; ManifestPath=$manifestPath }
