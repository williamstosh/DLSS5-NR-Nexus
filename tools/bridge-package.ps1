# The bridge is a separate, opt-in asset. Legacy RHI versions still select the
# original x64 archive and can never deploy an x86 host as a game-root file.
. (Join-Path $PSScriptRoot '../distribution/bridge/Inspect.ps1')

function Get-BridgeHash([byte[]]$Bytes) {
    [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($Bytes))
}

function Assert-BridgeImage([byte[]]$Bytes, [string]$Name, [bool]$Win32, [bool]$Dll) {
    $machine = if ($Win32) { 0x14c } else { 0x8664 }
    $magic = if ($Win32) { 0x10b } else { 0x20b }
    $flags = if ($Dll) { 0x2002 } else { 0x0002 }
    if ($Bytes.Length -lt 64 -or [BitConverter]::ToUInt16($Bytes, 0) -ne 0x5a4d) {
        throw "Invalid bridge PE header: $Name"
    }
    $offset = [BitConverter]::ToInt32($Bytes, 0x3c)
    if ($offset -lt 64 -or $offset -gt $Bytes.Length - 26 -or [BitConverter]::ToUInt32($Bytes, $offset) -ne 0x4550 -or
        [BitConverter]::ToUInt16($Bytes, $offset + 4) -ne $machine -or
        [BitConverter]::ToUInt16($Bytes, $offset + 24) -ne $magic -or
        ([BitConverter]::ToUInt16($Bytes, $offset + 22) -band 0x2002) -ne $flags) {
        throw "Unexpected bridge PE architecture or image type: $Name"
    }
}

function Read-BridgeBuild([string]$Directory, [string]$Version) {
    $Directory = (Resolve-Path -LiteralPath $Directory).Path
    $build = [IO.Path]::GetFullPath((Join-Path $Directory '../..'))
    if (Test-Path -LiteralPath (Join-Path $build '.nr-nexus-test-build')) {
        throw 'Test-only bridge builds cannot be distributed.'
    }
    $receipt = Get-Content -LiteralPath (Join-Path $Directory 'bridge-build.json') -Raw | ConvertFrom-Json
    $names = @(Get-BridgeBuildNames)
    if ($receipt.schema -cne 'nr-nexus-bridge-build/1' -or $receipt.version -cne $Version -or
        $receipt.configuration -cne 'Release' -or $receipt.devControl -isnot [bool] -or $receipt.devControl -or
        $receipt.commit -cnotmatch '^[0-9a-f]{40}$' -or $receipt.files.Count -ne $names.Count -or
        (Compare-Object $names @($receipt.files.name) -CaseSensitive)) {
        throw 'Expected an ordinary Release bridge build with the current version and exact file set.'
    }
    $files = [ordered]@{}
    foreach ($name in $names) {
        $path = Join-Path $Directory $name
        $inputFile = [IO.File]::OpenRead($path)
        try {
            $bytes = [IO.File]::ReadAllBytes($path)
            $bits = Get-BridgeComponentBits $name
            if ($name.EndsWith('.json')) {
                Assert-BridgeWsiManifest $bytes $bits
            } else {
                Assert-BridgeImage $bytes $name ($bits -eq 32) ($name -cne 'nexus-carrier.exe')
                Assert-BridgeComponentVersion $path $name $Version
            }
        } finally { $inputFile.Dispose() }
        $record = $receipt.files | Where-Object name -CEQ $name
        if ($record.sha256 -ine (Get-BridgeHash $bytes)) {
            throw "Bridge binary differs from its build receipt or version resources: $name"
        }
        $files["Bridge/$name"] = $bytes
    }
    [pscustomobject]@{ Commit=$receipt.commit; Files=$files }
}

function Read-BridgeEntry($Archive, [string]$Name) {
    $entry = $Archive.GetEntry($Name)
    if (-not $entry -or $entry.Length -le 0) { throw "Missing or empty bridge package input: $Name" }
    $stream = $entry.Open()
    try {
        $bytes = [byte[]]::new($entry.Length)
        $stream.ReadExactly($bytes, 0, $bytes.Length)
        return ,$bytes
    } finally { $stream.Dispose() }
}

function Read-BridgeVulkanLicense([string]$ArchivePath) {
    $headers = (Get-Content -LiteralPath (Join-Path $PSScriptRoot '../host/tools.lock.json') -Raw | ConvertFrom-Json).vulkan_headers
    if (-not $ArchivePath) {
        $ArchivePath = Join-Path $PSScriptRoot "../.local/vulkan-headers/$($headers.commit).zip"
    }
    # Read the unmodified license directly from the verified build input.
    $stream = [IO.File]::OpenRead($ArchivePath)
    try {
        if ((Get-FileHash -InputStream $stream -Algorithm SHA256).Hash -cne $headers.sha256) {
            throw 'Vulkan-Headers archive differs from its source lock.'
        }
        $stream.Position = 0
        $archive = [IO.Compression.ZipArchive]::new($stream, [IO.Compression.ZipArchiveMode]::Read, $true)
        try { Read-BridgeEntry $archive "Vulkan-Headers-$($headers.commit)/LICENSES/Apache-2.0.txt" }
        finally { $archive.Dispose() }
    } finally { $stream.Dispose() }
}

function Assert-BridgeHosts($Files) {
    $buildPath = Join-Path $PSScriptRoot '../host/reshade-build.lock.json'
    $noticePath = Join-Path $PSScriptRoot '../host/reshade-notices.lock.json'
    $lock = Get-Content -LiteralPath $buildPath -Raw | ConvertFrom-Json
    $notices = Get-Content -LiteralPath $noticePath -Raw | ConvertFrom-Json
    foreach ($path in @('licenses/LICENSE','licenses/THIRD_PARTY_NOTICES.md','licenses/ReShade/LICENSE.md')) {
        if (-not $Files.Contains($path)) { throw "Missing bridge license: $path" }
    }
    foreach ($notice in $notices.notices) {
        if ((Get-BridgeHash $Files["licenses/ReShade/Runtime/$($notice.name)"]) -cne $notice.sha256) {
            throw "ReShade notice differs from its source lock: $($notice.name)"
        }
    }
    foreach ($hostFiles in @(
        @{ arch='x64'; dll='dxgi.dll'; source='licenses/ReShade/SOURCE.json'; manifest='Vulkan/ReShade64.json' },
        @{ arch='x86'; dll='Bridge/ReShade32.dll'; source='Bridge/SOURCE32.json'; manifest='Bridge/ReShade32.json' }
    )) {
        $source = [Text.Encoding]::UTF8.GetString($Files[$hostFiles.source]) | ConvertFrom-Json
        if ($source.PSObject.Properties['bridgeHdr'] -or $source.PSObject.Properties['compatibility'] -or $source.sourceTag -cne 'v6.9.1') {
            throw 'Bridge schema 2 requires unmodified 6.9.1 full add-on hosts.'
        }
        $win32 = $hostFiles.arch -ceq 'x86'
        $manifest = $Files[$hostFiles.manifest]
        $manifestName = [IO.Path]::GetFileName($hostFiles.manifest)
        $dll = $Files[$hostFiles.dll]
        Assert-BridgeImage $dll $hostFiles.dll $win32 $true
        if ($source.schema -cne 'nr-nexus-reshade-source/1' -or $source.sourceTag -cne $lock.source.tag -or
            $source.sourceRevision -cne $lock.source.revision -or $source.sourceTree -cne $lock.source.tree -or
            $source.buildLockSha256 -cne (Get-FileHash -LiteralPath $buildPath).Hash -or
            $source.noticeLockSha256 -cne (Get-FileHash -LiteralPath $noticePath).Hash -or
            $source.architecture -cne $hostFiles.arch -or $source.configuration -cne 'Release' -or
            $source.fullAddonLevel -ne 2 -or $source.addonApi -ne $lock.addonApi -or $source.dll -cne 'dxgi.dll' -or
            $source.fileVersion -cne ($lock.source.tag.TrimStart('v') + '.1') -or
            $source.productVersion -cne ($lock.source.tag.TrimStart('v') + ' UNOFFICIAL') -or
            $source.dllBytes -ne $dll.LongLength -or $source.dllSha256 -cne (Get-BridgeHash $dll) -or
            $source.vulkanManifest.path -cne "Vulkan/$manifestName" -or $source.vulkanManifest.sourcePath -cne "setup/$manifestName" -or
            $source.vulkanManifest.sha256 -cne (Get-BridgeHash $manifest)) {
            throw "ReShade host differs from its pinned full add-on build: $($hostFiles.arch)"
        }
    }
    $manifest64 = $Files['Vulkan/ReShade64.json']
    $expected32 = [Text.Encoding]::UTF8.GetString($manifest64).Replace('ReShade64.dll','ReShade32.dll').Replace('64-bit','32-bit')
    if ((Get-BridgeHash $manifest64) -cne $notices.vulkanManifest.sha256 -or
        [Text.Encoding]::UTF8.GetString($Files['Bridge/ReShade32.json']) -cne $expected32) {
        throw 'Vulkan layer manifests must match the pinned ReShade pair.'
    }
}

function Read-BridgeDependencies([string]$ManifestPath, [string]$ReShade32PackageDirectory) {
    $files = [ordered]@{}
    $ReShade32PackageDirectory = (Resolve-Path -LiteralPath $ReShade32PackageDirectory).Path
    $files['Bridge/ReShade32.dll'] = [IO.File]::ReadAllBytes((Join-Path $ReShade32PackageDirectory 'dxgi.dll'))
    $files['Bridge/ReShade32.json'] = [IO.File]::ReadAllBytes((Join-Path $ReShade32PackageDirectory 'Vulkan/ReShade32.json'))
    $files['Bridge/SOURCE32.json'] = [IO.File]::ReadAllBytes((Join-Path $ReShade32PackageDirectory 'SOURCE.json'))

    # Keep the manifest and the Full ZIP read-locked between verification and
    # extraction. Core's shared files are never copied into this archive.
    $manifestFile = [IO.File]::OpenRead($ManifestPath)
    try {
        $rhi = Get-Content -LiteralPath $ManifestPath -Raw | ConvertFrom-Json
        if ($rhi.full.name -cne [IO.Path]::GetFileName($rhi.full.name)) { throw 'Invalid Full archive name.' }
        $full = [IO.Compression.ZipFile]::OpenRead((Join-Path (Split-Path -Parent $ManifestPath) $rhi.full.name))
        try {
            & (Join-Path $PSScriptRoot 'check-rhi-package.ps1') -ManifestPath $ManifestPath
            $record = [Text.Encoding]::UTF8.GetString((Read-BridgeEntry $full 'NR-Nexus/VERSION.txt'))
            if ($record -cnotmatch '\AVersion: ([^\r\n]+)\r?\nTag: ([^\r\n]+)\r?\nSource: ([0-9a-f]{40})\r?\n' -or
                $Matches[1] -cne $rhi.version -or $Matches[2] -cnotin @('unpublished',"v$($rhi.version)")) {
                throw 'Unexpected x64 package version record.'
            }
            $tag = $Matches[2]
            $source = $Matches[3]
            foreach ($path in @('dxgi.dll','Vulkan/PAYLOAD.json','Vulkan/ReShade64.json','Vulkan/GameFiles.ps1','Vulkan/Compatibility.ini')) {
                $files[$path] = Read-BridgeEntry $full $path
            }
            $base = [Collections.Generic.Dictionary[string,string]]::new([StringComparer]::Ordinal)
            foreach ($row in $rhi.files) {
                if ($row.path -clike 'licenses/*') {
                    if ($row.path -notmatch '^licenses/(?:[a-z0-9][a-z0-9_.-]*/)*(?:LICENSE|[a-z0-9][a-z0-9_.-]*\.(?:md|txt|mit|json))$') {
                        throw "Unexpected license path: $($row.path)"
                    }
                    $files[$row.path] = Read-BridgeEntry $full $row.path
                } else {
                    $base.Add($row.path, $row.sha256)
                }
            }
        } finally { $full.Dispose() }
    } finally { $manifestFile.Dispose() }
    # The installer consumes this exact list, whether the inputs came from
    # Full or from Core plus a verified runtime cache.
    $payload = [Text.Encoding]::UTF8.GetString($files['Vulkan/PAYLOAD.json']) | ConvertFrom-Json
    foreach ($row in $payload) {
        if (-not $base.ContainsKey($row.path) -or $base[$row.path] -ine $row.sha256) {
            throw "Unexpected x64 bridge payload: $($row.path)"
        }
        [void]$base.Remove($row.path)
    }
    if ($base.Count) { throw 'The x64 bridge payload is incomplete.' }
    Assert-BridgeHosts $files
    $files.Add('licenses/Vulkan-Headers/Apache-2.0.txt', (Read-BridgeVulkanLicense))
    [pscustomobject]@{ Files=$files; Version=$rhi.version; Tag=$tag; Source=$source; Full=$rhi.full; Core=$rhi.core }
}

function Get-BridgePackageInputs([string]$ManifestPath, [string]$BridgeDirectory, [string]$ReShade32PackageDirectory) {
    $version = (& (Join-Path $PSScriptRoot 'check-version.ps1')).Version
    $build = Read-BridgeBuild $BridgeDirectory $version
    $base = Read-BridgeDependencies $ManifestPath $ReShade32PackageDirectory
    if ($base.Version -cne $version -or $base.Source -cne $build.Commit) {
        throw 'The x64 package and bridge must come from the same version and source revision.'
    }
    $files = $base.Files
    $official = [IO.File]::ReadAllBytes((Join-Path $PSScriptRoot '../host/reshade-official.lock.json'))
    $null = Read-BridgeOfficialLock $official
    $files['Bridge/reshade-official.lock.json'] = $official
    foreach ($path in $build.Files.Keys) { $files[$path] = $build.Files[$path] }
    foreach ($script in @('Manage.ps1','Inspect.ps1')) {
        $files["Bridge/$script"] = [IO.File]::ReadAllBytes((Join-Path $PSScriptRoot "../distribution/bridge/$script"))
    }
    $rows = foreach ($path in $files.Keys) {
        [ordered]@{ path=$path; bytes=$files[$path].LongLength; sha256=(Get-BridgeHash $files[$path]) }
    }
    $manifest = [ordered]@{
        schema=2; version=$version; tag=$base.Tag; source=$build.Commit
        fullSha256=$base.Full.sha256; coreSha256=$base.Core.sha256; files=$rows
    }
    $files['Bridge/PAYLOAD.json'] = [Text.Encoding]::UTF8.GetBytes(($manifest | ConvertTo-Json -Depth 5) + "`n")
    $stem = "Bridge-Nexus-v$version-$($build.Commit.Substring(0,8))"
    if ($base.Tag -ceq 'unpublished') { $stem += '-local-dev' }
    [pscustomobject]@{ Name="$stem.zip"; Manifest=$manifest; Files=$files }
}

function Assert-BridgeArchive([string]$ArchivePath, $Inputs) {
    $zip = [IO.Compression.ZipFile]::OpenRead($ArchivePath)
    try {
        if ($zip.Entries.Count -ne $Inputs.Files.Count) { throw 'Bridge ZIP entry count mismatch.' }
        foreach ($path in $Inputs.Files.Keys) {
            $entry = $zip.GetEntry($path)
            if (-not $entry -or $entry.Length -ne $Inputs.Files[$path].LongLength -or
                (Get-BridgeHash (Read-BridgeEntry $zip $path)) -cne (Get-BridgeHash $Inputs.Files[$path])) {
                throw "Unexpected bridge ZIP content: $path"
            }
        }
        (Get-FileHash -LiteralPath $ArchivePath).Hash.ToLowerInvariant()
    } finally { $zip.Dispose() }
}

function Write-BridgeArchive([string]$Directory, $Inputs) {
    [void][IO.Directory]::CreateDirectory($directory)
    $archive = Join-Path $directory $inputs.Name
    $checksum = "$archive.sha256"
    $created = [Collections.Generic.List[string]]::new()
    try {
        $stream = [IO.File]::Open($archive, [IO.FileMode]::CreateNew, [IO.FileAccess]::ReadWrite, [IO.FileShare]::None)
        $created.Add($archive)
        try {
            $zip = [IO.Compression.ZipArchive]::new($stream, [IO.Compression.ZipArchiveMode]::Create, $true)
            try {
                foreach ($path in $inputs.Files.Keys) {
                    $entry = $zip.CreateEntry($path, [IO.Compression.CompressionLevel]::Optimal)
                    $entry.LastWriteTime = [DateTimeOffset]::new(1980, 1, 1, 0, 0, 0, [TimeSpan]::Zero)
                    $writer = $entry.Open()
                    try { $writer.Write($inputs.Files[$path]) } finally { $writer.Dispose() }
                }
            } finally { $zip.Dispose() }
        } finally { $stream.Dispose() }
        $hash = Assert-BridgeArchive $archive $inputs
        $stream = [IO.File]::Open($checksum, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write, [IO.FileShare]::None)
        $created.Add($checksum)
        try { $stream.Write([Text.Encoding]::UTF8.GetBytes("$hash  $($inputs.Name)`n")) } finally { $stream.Dispose() }
    } catch {
        foreach ($owned in $created) { [IO.File]::Delete($owned) }
        throw
    }
    [pscustomobject]@{
        Version=$inputs.Manifest.version; Tag=$inputs.Manifest.tag; Source=$inputs.Manifest.source
        ArchivePath=$archive; ChecksumPath=$checksum; Bytes=([IO.FileInfo]$archive).Length
        Sha256=$hash; Files=$inputs.Files.Count
    }
}
