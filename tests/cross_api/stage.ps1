#Requires -Version 7.4
# Replay only the reviewed source changes. No download, DLL load, compiler or GPU is involved.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$ArchivePath,
    [string]$V2Directory,
    [string]$V3Directory,
    [string]$OutputDirectory = (Join-Path $PSScriptRoot "../../tmp/cross-api/stage/$([guid]::NewGuid().ToString('N'))"),
    [string]$V4Directory,
    [string]$V5Directory,
    [string]$V6Directory,
    [string]$UnmodifiedDirectory
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$repo = (Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
. (Join-Path $repo 'tests/test-support.ps1')
. (Join-Path $repo 'tools/bridge-package.ps1')
. (Join-Path $repo 'tools/reshade-package/bridge-rules.ps1')

function Assert-Rejected([scriptblock]$Operation, [string]$Pattern) {
    try { & $Operation | Out-Null }
    catch {
        if ($_.Exception.Message -notmatch $Pattern) { throw }
        return
    }
    throw "Expected rejection: $Pattern"
}

function Test-StageHosts([string]$Root, [int]$Version) {
    $package = @{}
    foreach ($folder in 'stage','stage32') {
        $stage = Join-Path $Root $folder
        $sourceBytes = [IO.File]::ReadAllBytes((Join-Path $stage 'SOURCE.json'))
        $receipt = [Text.Encoding]::UTF8.GetString($sourceBytes) | ConvertFrom-Json
        $dll = [IO.File]::ReadAllBytes((Join-Path $stage 'dxgi.dll'))
        Assert-BridgeImage $dll $folder ($folder -eq 'stage32') $true
        if ((Get-BridgeHash $dll) -cne $receipt.dllSha256) { throw "Wrong staged host: $stage" }
        if ($Version) {
            Assert-BridgeReShadeRules -Receipt $receipt -RequireVulkanMetadata
            if ($receipt.bridgeHdr.rule -cne "bridge-hdr-metadata/$Version") { throw "Expected a v$Version host: $stage" }
        }
        if ($Version -ge 3) {
            Assert-BridgeReShadeRules -Receipt $receipt -RequireBridgeV3:($Version -eq 3) -RequireBridgeV4:($Version -eq 4) `
                -RequireBridgeV5:($Version -eq 5) -RequireBridgeV6:($Version -eq 6)
            Assert-BridgeReShadeFullscreenImage -Bytes $dll -Rule $receipt.bridgeHdr.rule
            foreach ($other in 3,4,5,6) {
                if ($other -eq $Version) { continue }
                $errorPattern = if ($other -eq 6) { 'Missing ReShade bridge exports.*ReShadeNexusDelegateWglSwap' }
                    elseif ($Version -eq 6) { 'v6 export does not match' } else { 'implementation marker' }
                Assert-Rejected { Assert-BridgeReShadeFullscreenImage -Bytes $dll -Rule "bridge-hdr-metadata/$other" } $errorPattern
            }
        } elseif ($Version) {
            Assert-Rejected { Assert-BridgeReShadeRules -Receipt $receipt -RequireBridgeV3 } 'requires a ReShade bridge v3'
            Assert-Rejected { Assert-BridgeReShadeFullscreenImage -Bytes $dll -Rule 'bridge-hdr-metadata/6' } 'Missing ReShade bridge exports'
        }
        if ($Version -and $Version -lt 6) {
            Assert-Rejected { Assert-BridgeReShadeRules -Receipt $receipt -RequireBridgeV6 } 'requires a ReShade bridge v6'
        }
        if ($Version -and $Version -lt 5) {
            Assert-Rejected { Assert-BridgeReShadeRules -Receipt $receipt -RequireBridgeV5 } 'requires a ReShade bridge v5'
        } elseif ($Version) {
            # Mutate only in-memory test bytes. Each marker must independently survive the real Release build.
            $markers = @('NR-D3D9-EX/2','NR-WGL-FSE/2 policy=')
            if ($Version -eq 6) { $markers += 'NR-DXVK-FSE/1 policy=', 'NR-WGL-PFD/1' }
            foreach ($marker in $markers) {
                $changed = [Text.Encoding]::Latin1.GetString($dll).Replace($marker, ('_' * $marker.Length))
                Assert-Rejected { Assert-BridgeReShadeFullscreenImage -Bytes ([Text.Encoding]::Latin1.GetBytes($changed)) -Rule $receipt.bridgeHdr.rule } 'implementation marker'
            }
            if ($Version -eq 6) {
                foreach ($symbol in (Get-BridgeV6Exports)) {
                    $changed = [Text.Encoding]::Latin1.GetString($dll).Replace($symbol, ('_' * $symbol.Length))
                    Assert-Rejected { Assert-BridgeReShadeFullscreenImage -Bytes ([Text.Encoding]::Latin1.GetBytes($changed)) -Rule $receipt.bridgeHdr.rule } "Missing ReShade bridge exports.*$symbol"
                }
            }
        }
        if ($folder -eq 'stage') {
            $package['dxgi.dll'] = $dll
            $package['licenses/ReShade/SOURCE.json'] = $sourceBytes
            $package['Vulkan/ReShade64.json'] = [IO.File]::ReadAllBytes((Join-Path $stage 'Vulkan/ReShade64.json'))
            $noticeLock = Get-Content -LiteralPath (Join-Path $repo 'host/reshade-notices.lock.json') -Raw | ConvertFrom-Json
            foreach ($notice in $noticeLock.notices) {
                $path = "licenses/ReShade/Runtime/$($notice.name)"
                $package[$path] = [IO.File]::ReadAllBytes((Join-Path $stage $path))
            }
        } else {
            $package['Bridge/ReShade32.dll'] = $dll
            $package['Bridge/SOURCE32.json'] = $sourceBytes
            $package['Bridge/ReShade32.json'] = [IO.File]::ReadAllBytes((Join-Path $stage 'Vulkan/ReShade32.json'))
        }
    }
    # Exercise the production host gate without building or writing an archive.
    $package['licenses/LICENSE'] = [IO.File]::ReadAllBytes((Join-Path $repo 'LICENSE'))
    $package['licenses/THIRD_PARTY_NOTICES.md'] = [IO.File]::ReadAllBytes((Join-Path $repo 'THIRD_PARTY_NOTICES.md'))
    $package['licenses/ReShade/LICENSE.md'] = $package['licenses/ReShade/Runtime/ReShade-LICENSE.md']
    Assert-Rejected { Assert-BridgeImage $package['dxgi.dll'] 'ReShade32.dll' $true $true } 'architecture or image type'
    if ($Version) {
        Assert-Rejected { Assert-BridgeHosts $package } 'schema 2 requires unmodified'
    } else {
        Assert-BridgeHosts $package
        $package['Bridge/ReShade32.dll'] = $package['dxgi.dll']
        Assert-Rejected { Assert-BridgeHosts $package } 'architecture or image type'
    }
}

$directory = Initialize-TestOutput $OutputDirectory
$outcome = 'Failed'
try {
    $run = Join-Path $directory ('runs/' + [DateTime]::UtcNow.ToString('yyyyMMdd-HHmmss-fff'))
    $source = Join-Path $run 'source'
    $lock = Get-Content -LiteralPath (Join-Path $repo 'host/reshade-build.lock.json') -Raw | ConvertFrom-Json
    $arc = $lock.source.archive
    # Each file is mutated by the real patch scripts and must be an independent writable input.
    $files = @('source/hook_manager.cpp','source/addon.cpp','source/dll_main.cpp','source/opengl/opengl_hooks_wgl.cpp',
        'source/dxgi/dxgi.cpp','source/dxgi/dxgi_swapchain.cpp','source/dxgi/dxgi_swapchain.hpp',
        'source/d3d9/d3d9.cpp','source/d3d9/d3d9_device.cpp','source/d3d9/d3d9_swapchain.cpp','source/d3d9/d3d9_swapchain.hpp',
        'source/vulkan/vulkan.cpp','source/vulkan/vulkan_hooks_device.cpp','source/vulkan/vulkan_hooks_swapchain.cpp','deps/glad.vcxproj')
    $stream = [IO.File]::OpenRead((Resolve-Path -LiteralPath $ArchivePath).Path)
    try {
        if ((Get-FileHash -InputStream $stream).Hash -cne $arc.sha256) { throw 'Wrong ReShade source archive.' }
        $stream.Position = 0
        $gzip = [IO.Compression.GZipStream]::new($stream, [IO.Compression.CompressionMode]::Decompress)
        $reader = [System.Formats.Tar.TarReader]::new($gzip)
        try {
            $prefix = $arc.prefix + '/'
            while ($null -ne ($entry = $reader.GetNextEntry())) {
                if (!$entry.Name.StartsWith($prefix, [StringComparison]::Ordinal)) { continue }
                $name = $entry.Name.Substring($prefix.Length)
                if ($name -cnotin $files) { continue }
                $target = Join-Path $source $name
                [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($target))
                Register-TestDisposable $directory $target 'mutable-source'
                $file = [IO.File]::Open($target,'CreateNew','Write')
                try { $entry.DataStream.CopyTo($file) } finally { $file.Dispose() }
            }
        } finally { $reader.Dispose() }
    } finally { $stream.Dispose() }
    Register-TestDisposable $directory (Join-Path $source 'source/nexus_virtual_fullscreen.hpp') 'mutable-source'
    Register-TestDisposable $directory (Join-Path $source 'source/nexus_wgl_fullscreen.hpp') 'mutable-source'
    Register-TestDisposable $directory (Join-Path $source 'source/nexus_wgl_swap.hpp') 'mutable-source'

    # Invoke only the existing compiler compatibility edit, never the build launcher.
    $setup = [Management.Automation.Language.Parser]::ParseFile((Join-Path $repo 'tools/setup-bundled-reshade.ps1'),
        [ref]$null, [ref]$null)
    $compilerBlock = $setup.Find({param($node) $node -is [Management.Automation.Language.IfStatementAst] -and
        $node.Extent.Text.StartsWith('if ($D3D10Compatibility -or $BridgeSupport)')}, $false)
    $BridgeSupport = $true
    $D3D10Compatibility = $false
    . ([scriptblock]::Create($compilerBlock.Extent.Text))
    Assert-BridgeReShadeRules -Receipt ([pscustomobject]@{ compatibility=$null; bridgeHdr=$null })
    Assert-BridgeReShadeRules -Receipt ([pscustomobject]@{ compatibility=$compatibility }) -SourceDirectory $source
    $hdr = New-BridgeReShadeReceipt -RunDirectory $run -Revision $lock.source.revision -Compatibility $compatibility
    $json = [ordered]@{ compatibility=$compatibility; bridgeHdr=$hdr } | ConvertTo-Json -Depth 8
    $json | Set-Content -LiteralPath (Join-Path $directory 'rules.json') -Encoding utf8NoBOM
    $roundTrip = $json | ConvertFrom-Json
    Assert-BridgeReShadeRules -Receipt $roundTrip -RequireBridgeV6 -SourceDirectory $source
    $downgraded = $json | ConvertFrom-Json
    $downgraded.bridgeHdr.rule = 'bridge-hdr-metadata/5'
    Assert-Rejected { Assert-BridgeReShadeRules -Receipt $downgraded -RequireBridgeV5 } 'fullscreen rule'
    $downgraded.bridgeHdr.rule = 'bridge-hdr-metadata/4'
    Assert-Rejected { Assert-BridgeReShadeRules -Receipt $downgraded -RequireBridgeV4 } 'fullscreen rule'
    $downgraded.bridgeHdr.rule = 'bridge-hdr-metadata/3'
    Assert-Rejected { Assert-BridgeReShadeRules -Receipt $downgraded -RequireBridge } 'Archived ReShade metadata'
    $downgraded.bridgeHdr.PSObject.Properties.Remove('wglFullscreen')
    Assert-Rejected { Assert-BridgeReShadeRules -Receipt $downgraded -RequireBridgeV3 } 'fullscreen rule'
    $downgraded.bridgeHdr.rule = 'bridge-hdr-metadata/2'
    Assert-Rejected { Assert-BridgeReShadeRules -Receipt $downgraded -RequireBridge } 'Archived ReShade metadata'
    foreach ($change in @(
        { $bad.bridgeHdr.vulkanFullscreen.device.afterSha256 = '6773587A042057FF263780B382C3BBEC2E32DC19FE40AB656BC18846076064EB' },
        { $bad.bridgeHdr.afterSha256 = $bad.bridgeHdr.beforeSha256 },
        { $bad.bridgeHdr.vulkan.afterSha256 = $bad.bridgeHdr.vulkan.beforeSha256 },
        { $bad.bridgeHdr.glad.afterSha256 = $bad.bridgeHdr.glad.beforeSha256 },
        { $bad.bridgeHdr.fullscreen.rule = 'bridge-fullscreen/1' },
        { $bad.bridgeHdr.fullscreen.rule = 'bridge-fullscreen/2' },
        { $bad.bridgeHdr.fullscreen.files[1].beforeSha256 = $bad.bridgeHdr.beforeSha256 },
        { $bad.bridgeHdr.fullscreen.files[0] = $bad.bridgeHdr.fullscreen.files[1] },
        { $bad.bridgeHdr.fullscreen.files = @($bad.bridgeHdr.fullscreen.files | Select-Object -SkipLast 1) },
        { $bad.bridgeHdr.vulkanFullscreen.dispatch.beforeSha256 = $bad.bridgeHdr.vulkan.beforeSha256 },
        { $bad.bridgeHdr.vulkanFullscreen.glad.afterSha256 = $bad.bridgeHdr.glad.afterSha256 },
        { $bad.bridgeHdr.wglFullscreen.rule = 'bridge-wgl-fullscreen/1' },
        { $bad.bridgeHdr.wglFullscreen.rule = 'bridge-wgl-fullscreen/2' },
        { $bad.bridgeHdr.wglFullscreen.files[0].beforeSha256 = $bad.bridgeHdr.beforeSha256 },
        { $bad.bridgeHdr.wglFullscreen.files[0].afterSha256 = $bad.bridgeHdr.afterSha256 },
        { $bad.bridgeHdr.wglFullscreen.files[0] = $bad.bridgeHdr.wglFullscreen.files[1] },
        { $bad.bridgeHdr.wglFullscreen.files = @($bad.bridgeHdr.wglFullscreen.files | Select-Object -SkipLast 1) },
        { $bad.bridgeHdr.PSObject.Properties.Remove('wglFullscreen') }
    )) {
        $bad = $json | ConvertFrom-Json
        & $change
        Assert-Rejected { Assert-BridgeReShadeRules -Receipt $bad -RequireBridgeV6 } 'HDR|fullscreen'
    }
    foreach ($entry in $hdr.wglFullscreen.files) {
        $path = Join-Path $source $entry.file
        $bytes = [IO.File]::ReadAllBytes($path)
        [IO.File]::AppendAllText($path, 'changed')
        Assert-Rejected { Assert-BridgeReShadeRules -Receipt $roundTrip -SourceDirectory $source } 'fullscreen change'
        [IO.File]::WriteAllBytes($path, $bytes)
    }
    [IO.File]::AppendAllText((Join-Path $source $hdr.file), 'changed')
    Assert-Rejected { Assert-BridgeReShadeRules -Receipt $roundTrip -SourceDirectory $source } 'fullscreen change'
    if ($V2Directory) { Test-StageHosts (Resolve-Path -LiteralPath $V2Directory).Path 2 }
    if ($V3Directory) { Test-StageHosts (Resolve-Path -LiteralPath $V3Directory).Path 3 }
    if ($V4Directory) { Test-StageHosts (Resolve-Path -LiteralPath $V4Directory).Path 4 }
    if ($V5Directory) { Test-StageHosts (Resolve-Path -LiteralPath $V5Directory).Path 5 }
    if ($V6Directory) { Test-StageHosts (Resolve-Path -LiteralPath $V6Directory).Path 6 }
    if ($UnmodifiedDirectory) { Test-StageHosts (Resolve-Path -LiteralPath $UnmodifiedDirectory).Path 0 }
    Write-Host "STATIC: ReShade bridge v6 patch chain, round trip and negative checks passed. Evidence: $directory"
    $outcome = 'Passed'
} finally { Complete-TestOutput $directory $outcome }
