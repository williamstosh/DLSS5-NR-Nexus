# Offline packaging tests. Optional existing RHI / bridge assets are only read.
[CmdletBinding()]
param(
    [string]$ManifestPath,
    [string]$ArchivePath,
    [string]$BridgeDirectory = (Join-Path $PSScriptRoot '../../build/Release/bridge'),
    [string]$ReShade32PackageDirectory = (Join-Path $PSScriptRoot '../../.local/reshade-package/stage32'),
    [string]$OutputDirectory = (Join-Path $PSScriptRoot "../../tmp/cross-api/package/$([guid]::NewGuid().ToString('N'))")
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot '../test-support.ps1')
. (Join-Path $PSScriptRoot '../../tools/bridge-package.ps1')
. (Join-Path $PSScriptRoot '../../tools/reshade-package/source-receipt.ps1')
if ($ArchivePath -and -not $ManifestPath) { throw 'Pass the matching -ManifestPath with -ArchivePath.' }

function Assert-Rejected([scriptblock]$Operation, [string]$Pattern) {
    try { & $Operation | Out-Null }
    catch {
        if ($_.Exception.Message -notmatch $Pattern) { throw }
        return
    }
    throw "Expected rejection: $Pattern"
}

$output = Initialize-TestOutput $OutputDirectory
$outcome = 'Failed'
try {
    # A clean cloud build calls the same serializer as stage.ps1. Null options
    # must not become patch markers, while actual adaptations remain visible.
    foreach ($case in @(
        @{ compatibility=$null; bridgeHdr=$null },
        @{ compatibility=@{rule='compiler'}; bridgeHdr=$null },
        @{ compatibility=$null; bridgeHdr=@{rule='hdr'} },
        @{ compatibility=@{rule='compiler'}; bridgeHdr=@{rule='hdr'} }
    )) {
        $json = ConvertTo-ReShadeSourceReceiptJson -Receipt ([ordered]@{sourceTag='v6.9.1'}) `
            -Compatibility $case.compatibility -BridgeHdr $case.bridgeHdr
        $record = ConvertFrom-Json -InputObject $json -AsHashtable
        foreach ($key in 'compatibility','bridgeHdr') {
            if ($record.Contains($key) -ne ($null -ne $case[$key]) -or
                ($record.Contains($key) -and $record[$key].rule -cne $case[$key].rule)) {
                throw "Incorrect staged adaptation marker: $key"
            }
        }
        if ($record.sourceTag -cne 'v6.9.1') { throw 'Staged source tag changed.' }
    }
    $synthetic = [byte[]]::new(90)
    $synthetic[0] = 0x4d
    $synthetic[1] = 0x5a
    $synthetic[60] = 64
    $synthetic[64] = 0x50
    $synthetic[65] = 0x45
    foreach ($win32 in @($true,$false)) {
        [BitConverter]::GetBytes([uint16]$(if ($win32) { 0x14c } else { 0x8664 })).CopyTo($synthetic, 68)
        [BitConverter]::GetBytes([uint16]$(if ($win32) { 0x10b } else { 0x20b })).CopyTo($synthetic, 88)
        foreach ($dll in @($true,$false)) {
            [BitConverter]::GetBytes([uint16]$(if ($dll) { 0x2002 } else { 2 })).CopyTo($synthetic, 86)
            Assert-BridgeImage $synthetic 'fixture' $win32 $dll
            Assert-Rejected { Assert-BridgeImage $synthetic 'fixture' (!$win32) $dll } 'architecture or image type'
            Assert-Rejected { Assert-BridgeImage $synthetic 'fixture' $win32 (!$dll) } 'architecture or image type'
        }
    }

    $names = @(Get-BridgeBuildNames)
    if ($names.Count -ne 11 -or @($names | Sort-Object -Unique).Count -ne 11) {
        throw 'Expected three Bridge binaries, four delegates and two Vulkan WSI pairs.'
    }
    foreach ($bits in 32,64) {
        $arch = if ($bits -eq 32) { 'x86' } else { 'x64' }
        foreach ($name in "nexus-wgl$bits.dll","DX10/$arch/nexus-dx10.dll",
                 "VulkanWSI/$arch/nexus-vulkan-wsi$bits.dll","VulkanWSI/$arch/nexus-vulkan-wsi$bits.json") {
            if ($name -cnotin $names -or (Get-BridgeComponentBits "Bridge/$name") -ne $bits) {
                throw "Missing or incorrect component architecture: $name"
            }
        }
    }
    $official = [IO.File]::ReadAllBytes((Join-Path $PSScriptRoot '../../host/reshade-official.lock.json'))
    $null = Read-BridgeOfficialLock $official
    $official[1] = 32
    Assert-Rejected { Read-BridgeOfficialLock $official } 'Unexpected official ReShade input lock'
    $child = [Diagnostics.ProcessStartInfo]::new()
    $child.Environment.Clear()
    $child.Environment['VK_ADD_IMPLICIT_LAYER_PATH'] = 'implicit-other'
    $child.Environment['VK_ADD_LAYER_PATH'] = 'explicit-other'
    $child.Environment['VK_LOADER_LAYERS_ENABLE'] = 'VK_LAYER_other'
    Set-BridgeLayerEnvironment $child 'implicit' 'explicit'
    if ($child.Environment['VK_ADD_IMPLICIT_LAYER_PATH'] -cne 'implicit;implicit-other' -or
        $child.Environment['VK_ADD_LAYER_PATH'] -cne 'explicit;explicit-other' -or
        $child.Environment['VK_LOADER_LAYERS_ENABLE'] -cne 'VK_LAYER_other,VK_LAYER_NR_Nexus_WSI') {
        throw 'Vulkan launch must preserve inherited layer settings.'
    }
    foreach ($key in 'VK_IMPLICIT_LAYER_PATH','VK_LAYER_PATH','RESHADE_BASE_PATH_OVERRIDE','RESHADE_DISABLE_GRAPHICS_HOOK','DISABLE_VK_LAYER_reshade_1') {
        $child.Environment[$key] = '1'
        Assert-Rejected { Set-BridgeLayerEnvironment $child 'implicit' 'explicit' } 'environment override'
        [void]$child.Environment.Remove($key)
    }
    foreach ($filter in '~implicit~','~explicit~','~all~','VK_LAYER_reshade','VK_LAYER_NR_*') {
        $child.Environment['VK_LOADER_LAYERS_DISABLE'] = $filter
        Assert-Rejected { Set-BridgeLayerEnvironment $child 'implicit' 'explicit' } 'layer filter'
    }

    $receiptPath = Join-Path $output 'bridge-build.json'
    Register-TestDisposable -Directory $output -Path $receiptPath
    $receipt = [ordered]@{
        schema='nr-nexus-bridge-build/1'; configuration='Release'; version='1.0.0'; commit=('a' * 40); devControl=$true
        files=$names |
            ForEach-Object { @{name=$_; sha256=('0' * 64)} }
    }
    $receipt | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath $receiptPath
    Assert-Rejected { Read-BridgeBuild $output '1.0.0' } 'ordinary Release'
    $receipt.devControl = $false
    $receipt | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath $receiptPath
    Assert-Rejected { Read-BridgeBuild $output '1.1.0' } 'ordinary Release'
    $receipt.files[1].name = $receipt.files[0].name
    $receipt | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath $receiptPath
    Assert-Rejected { Read-BridgeBuild $output '1.0.0' } 'ordinary Release'

    $inputs = [pscustomobject]@{
        Name='fixture.zip'; Manifest=@{version='1.0.0';tag='unpublished';source=('a' * 40)}
        Files=[ordered]@{ 'Bridge/first.txt'=[byte[]](1,2,3); 'Bridge/second.txt'=[byte[]](4,5,6) }
    }
    foreach ($name in @('fixture.zip','same.zip','existing.zip')) {
        foreach ($suffix in @('','.sha256')) {
            Register-TestDisposable -Directory $output -Path (Join-Path $output ($name + $suffix))
        }
    }
    $first = Write-BridgeArchive $output $inputs
    Assert-Rejected { Write-BridgeArchive $output $inputs } 'fixture\.zip'
    Assert-Rejected { Read-BridgeVulkanLicense $first.ArchivePath } 'Vulkan-Headers archive differs'
    $inputs.Name = 'same.zip'
    $second = Write-BridgeArchive $output $inputs
    if ($first.Sha256 -cne $second.Sha256) { throw 'Bridge ZIP content was not reproducible.' }
    $inputs.Files['Bridge/first.txt'][0] = 9
    Assert-Rejected { Assert-BridgeArchive $first.ArchivePath $inputs } 'Unexpected bridge ZIP content'
    $inputs.Name = 'existing.zip'
    $sidecar = Join-Path $output 'existing.zip.sha256'
    [IO.File]::WriteAllText($sidecar, 'preserve')
    Assert-Rejected { Write-BridgeArchive $output $inputs } 'existing\.zip\.sha256'
    if ([IO.File]::Exists((Join-Path $output $inputs.Name)) -or [IO.File]::ReadAllText($sidecar) -cne 'preserve') {
        throw 'An interrupted packaging attempt changed a previous output or left an incomplete archive.'
    }
    Write-Host 'STATIC: PE bitness / image kinds, DEV, version, file set, deterministic ZIP, hashes and rollback passed.'

    if ($ManifestPath) {
        $manifest = (Resolve-Path -LiteralPath $ManifestPath).Path
        if ($ArchivePath) {
            & (Join-Path $PSScriptRoot '../../tools/check-bridge-package.ps1') -ManifestPath $manifest -ArchivePath $ArchivePath `
                -BridgeDirectory $BridgeDirectory -ReShade32PackageDirectory $ReShade32PackageDirectory
        } else {
            $base = Read-BridgeDependencies $manifest $ReShade32PackageDirectory
            if (@($base.Files.Keys | Where-Object { $_ -clike 'NR-Nexus/*' }).Count) { throw 'Duplicated runtime in bridge.' }
            $license = $base.Files['licenses/Vulkan-Headers/Apache-2.0.txt']
            if ($license -isnot [byte[]] -or
                (Get-BridgeHash $license) -cne 'CFC7749B96F63BD31C3C42B5C471BF756814053E847C10F3EB003417BC523D30') {
                throw 'Bridge must include the original Khronos Vulkan-Headers Apache-2.0 license.'
            }
            foreach ($key in 'licenses/ReShade/SOURCE.json','Bridge/SOURCE32.json') {
                $original = $base.Files[$key]
                $record = [Text.Encoding]::UTF8.GetString($original) | ConvertFrom-Json -AsHashtable
                # Replay the serialized receipt for this real host without
                # replacing its DLL, locks, notices or Vulkan manifest.
                $base.Files[$key] = [Text.Encoding]::UTF8.GetBytes(
                    (ConvertTo-ReShadeSourceReceiptJson -Receipt $record -Compatibility $null -BridgeHdr $null))
                Assert-BridgeHosts $base.Files
                foreach ($marker in 'compatibility','bridgeHdr') {
                    $adapted = [Text.Encoding]::UTF8.GetString($original) | ConvertFrom-Json -AsHashtable
                    $adapted[$marker] = @{rule='modified'}
                    $base.Files[$key] = [Text.Encoding]::UTF8.GetBytes(($adapted | ConvertTo-Json -Depth 8))
                    Assert-Rejected { Assert-BridgeHosts $base.Files } 'schema 2 requires unmodified'
                }
                # Reproduce the old clean-run receipt emitted by stage.ps1.
                $old = [Text.Encoding]::UTF8.GetString($original) | ConvertFrom-Json -AsHashtable
                $old['compatibility'] = $null
                $old['bridgeHdr'] = $null
                $base.Files[$key] = [Text.Encoding]::UTF8.GetBytes(($old | ConvertTo-Json -Depth 8))
                Assert-Rejected { Assert-BridgeHosts $base.Files } 'schema 2 requires unmodified'
                $base.Files[$key] = $original
            }
            $base.Files['Bridge/ReShade32.dll'] = $base.Files['dxgi.dll']
            Assert-Rejected { Assert-BridgeHosts $base.Files } 'architecture or image type'
            Write-Host "STATIC: x64 Full/Core, x86 ReShade and Vulkan-Headers license matched. Swapped host rejected. Version $($base.Version)."
        }
    }
    $outcome = 'Passed'
} finally { Complete-TestOutput $output $outcome }
