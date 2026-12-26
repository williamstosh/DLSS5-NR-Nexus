# Portable check at the release boundary, using the exact Full/Core pair,
# companion ZIP and sidecars already verified against build inputs on Windows.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$ManifestPath,
    [Parameter(Mandatory)][string]$ArchivePath,
    [Parameter(Mandatory)][string]$Version,
    [Parameter(Mandatory)][string]$Tag,
    [Parameter(Mandatory)][string]$Source,
    [string]$SourceRoot = (Split-Path $PSScriptRoot -Parent)
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. (Join-Path $SourceRoot 'tools/bridge-package.ps1')
if ($Source -cnotmatch '^[0-9a-f]{40}$' -or $Tag -cnotin 'unpublished', "v$Version") {
    throw 'Invalid bridge release identity.'
}
$directory = Split-Path -Parent (Resolve-Path -LiteralPath $ManifestPath).Path
$archive = (Resolve-Path -LiteralPath $ArchivePath).Path
$revision = $Source.Substring(0,8)
$local = if ($Tag -ceq 'unpublished') { '-local-dev' } else { '' }
$bridgeName = "Bridge-Nexus-v$Version-$revision$local.zip"
$fullName = "NR-Nexus-v$Version-$revision$local-windows-x64.zip"
$coreName = "RHI-Nexus-v$Version-core.zip"
if ((Split-Path -Parent $archive) -ine $directory -or (Split-Path -Leaf $archive) -cne $bridgeName -or
    (Split-Path -Leaf $ManifestPath) -cne "RHI-Nexus-v$Version-manifest.json") {
    throw 'Bridge release archive name or directory mismatch.'
}
$rhi = Get-Content -LiteralPath $ManifestPath -Raw | ConvertFrom-Json
if ($rhi.version -cne $Version -or $rhi.full.name -cne $fullName -or $rhi.core.name -cne $coreName) {
    throw 'Bridge release requires matching Full/Core asset names and version.'
}
$fullPath = Join-Path $directory $fullName
$full = [IO.Compression.ZipFile]::OpenRead($fullPath)
$bridge = $null
try {
    # The existing split-package verifier still checks the complete Full/Core
    # asset hashes and every staged file. The companion cannot replace them.
    & (Join-Path $PSScriptRoot 'check-rhi-package.ps1') -ManifestPath $ManifestPath
    if ([IO.File]::ReadAllText("$fullPath.sha256").Trim() -cne "$($rhi.full.sha256.ToLowerInvariant())  $fullName") {
        throw 'Full archive SHA-256 sidecar mismatch.'
    }
    $lf = [string][char]10
    $fullVersion = [Text.Encoding]::UTF8.GetString((Read-BridgeEntry $full 'NR-Nexus/VERSION.txt'))
    $versionLines = @("Version: $Version", "Tag: $Tag", "Source: $Source")
    if ($Tag -ceq 'unpublished') { $versionLines += 'Build: local development (unpublished)', "PackagingSource: $Source" }
    if (($fullVersion -replace '\r\n', $lf) -cne (($versionLines + '') -join $lf)) {
        throw 'Full archive version/source record differs from the release.'
    }
    $bridge = [IO.Compression.ZipFile]::OpenRead($archive)
    $hash = (Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash.ToLowerInvariant()
    if ([IO.File]::ReadAllText("$archive.sha256").Trim() -cne "$hash  $bridgeName") {
        throw 'Bridge archive SHA-256 sidecar mismatch.'
    }
    $manifest = [Text.Encoding]::UTF8.GetString((Read-BridgeEntry $bridge 'Bridge/PAYLOAD.json')) | ConvertFrom-Json
    if ($manifest.schema -isnot [long] -or $manifest.schema -ne 2 -or $manifest.version -cne $Version -or $manifest.tag -cne $Tag -or
        $manifest.source -cne $Source -or $manifest.fullSha256 -ine $rhi.full.sha256 -or
        $manifest.coreSha256 -ine $rhi.core.sha256) {
        throw 'Bridge manifest identity or Full/Core SHA-256 mismatch.'
    }
    $shared = @('dxgi.dll','Vulkan/PAYLOAD.json','Vulkan/ReShade64.json','Vulkan/GameFiles.ps1','Vulkan/Compatibility.ini') +
        @($rhi.files | Where-Object path -CLike 'licenses/*' | ForEach-Object path)
    $components = @(Get-BridgeBuildNames | ForEach-Object { "Bridge/$_" })
    $expected = $shared + $components + @('Bridge/ReShade32.dll','Bridge/ReShade32.json','Bridge/SOURCE32.json',
        'Bridge/reshade-official.lock.json','Bridge/Manage.ps1','Bridge/Inspect.ps1','licenses/Vulkan-Headers/Apache-2.0.txt')
    $names = @($manifest.files.path)
    $entries = @($bridge.Entries.FullName)
    $zipNames = $expected + 'Bridge/PAYLOAD.json'
    if ($names.Count -ne $expected.Count -or (Compare-Object $expected $names -CaseSensitive) -or
        $entries.Count -ne $zipNames.Count -or (Compare-Object $zipNames $entries -CaseSensitive)) {
        throw 'Bridge release archive contains missing, duplicate or unexpected payload.'
    }
    $seen = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    foreach ($row in $manifest.files) {
        $name = [string]$row.path
        Assert-BridgeRelativePath $name
        if (!$seen.Add($name) -or $row.sha256 -notmatch '^[0-9a-f]{64}$' -or $row.bytes -isnot [long] -or $row.bytes -le 0) {
            throw "Invalid Bridge payload record: $name"
        }
        $bytes = Read-BridgeEntry $bridge $name
        if ($bytes.LongLength -ne $row.bytes -or (Get-BridgeHash $bytes) -ine $row.sha256) {
            throw "Bridge payload SHA-256 mismatch: $name"
        }
        if ($name -cin $shared) {
            if ((Get-BridgeHash (Read-BridgeEntry $full $name)) -ine $row.sha256) {
                throw "Bridge payload differs from Full: $name"
            }
        }
        if ($name -cmatch '\.(dll|exe|addon32|addon64)$') {
            Assert-BridgeImage $bytes $name ((Get-BridgeComponentBits $name) -eq 32) ($name -cnotlike '*.exe')
        } elseif ($name -clike 'Bridge/VulkanWSI/*.json') {
            Assert-BridgeWsiManifest $bytes (Get-BridgeComponentBits $name)
        }
    }
    # Windows and Linux Git checkouts may differ in line endings. Compare
    # source text to the tag while checking the precise archive bytes above.
    foreach ($file in 'Manage.ps1','Inspect.ps1','reshade-official.lock.json') {
        $sourcePath = if ($file -ceq 'reshade-official.lock.json') { "host/$file" } else { "distribution/bridge/$file" }
        $text = [Text.UTF8Encoding]::new($false,$true).GetString((Read-BridgeEntry $bridge "Bridge/$file")) -replace '\r\n', $lf
        $original = [IO.File]::ReadAllText((Join-Path $SourceRoot $sourcePath)) -replace '\r\n', $lf
        if ($text -cne $original) { throw "Bridge packaged file differs from tag source: $file" }
        if ($file -ceq 'reshade-official.lock.json') {
            $null = Read-BridgeOfficialLock ([Text.Encoding]::UTF8.GetBytes($text))
        }
    }
    [pscustomobject]@{ArchivePath=$archive; Sha256=$hash; Version=$Version; Tag=$Tag; Source=$Source; Files=$names.Count}
} finally {
    if ($bridge) { $bridge.Dispose() }
    $full.Dispose()
}
