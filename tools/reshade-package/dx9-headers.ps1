# Only the Bridge front end needs the official 6.9.1 swap-chain type.
# Keep the pinned implementation headers out of the public SDK search path.
function Resolve-BridgeD3D9Headers {
    [CmdletBinding()]
    param([Parameter(Mandatory)][string]$Root)

    $ErrorActionPreference = 'Stop'
    $source = (Get-Content -LiteralPath (Join-Path $Root 'host/reshade-build.lock.json') -Raw | ConvertFrom-Json).source
    if ($source.revision -cne '564c6c1b0c5fe5861ce3adc3ce8573ef9ecd492a' -or
        $source.archive.prefix -cne "reshade-$($source.revision)" -or $source.archive.filename -cne 'reshade.tar.gz') {
        throw 'Revalidate the Bridge D3D9 proxy ABI before changing ReShade revisions.'
    }
    $files = [ordered]@{
        'com_ptr.hpp' = '170E6FD4912CB02D76EECF011876DB71CD85E85E0595BC94CBD569E608B688A6'
        'reshade_api_object_impl.hpp' = 'EC9077296667EE12AD15B12AF5DC982BCC432D50FA26671A93E7D839885B954C'
        'd3d9/d3d9_swapchain.hpp' = '0F4E8D9676B5C2FB940EA3CF816F3DA3E08CDA11F6727842ED7BC63B12BF99BE'
        'd3d9/d3d9_impl_swapchain.hpp' = '48CD22B9F44DFF10BC507F4C2FF06B98C4B9AA076FEA074A3D8DF55A1DDC9346'
    }
    $local = Join-Path (Resolve-Path -LiteralPath $Root).Path '.local'
    $cache = Join-Path $local 'reshade-dx9-headers'
    $include = Join-Path $cache $source.revision
    $headers = Join-Path $include 'nexus_reshade_691'
    foreach ($folder in $local, $cache, $include, $headers, (Join-Path $headers 'd3d9')) {
        if ((Test-Path -LiteralPath $folder) -and
            ((Get-Item -LiteralPath $folder -Force).Attributes -band [IO.FileAttributes]::ReparsePoint)) {
            throw "Unexpected reparse point in D3D9 header cache: $folder"
        }
    }
    [void][IO.Directory]::CreateDirectory($cache)
    $guard = [IO.File]::Open((Join-Path $cache '.setup.lock'), 'OpenOrCreate', 'ReadWrite', 'None')
    try {
        $fresh = !(Test-Path -LiteralPath $include)
        if ($fresh) {
            $archive = Join-Path $cache $source.archive.filename
            if (!(Test-Path -LiteralPath $archive)) {
                # Reuse the archive from an existing locked source build if available.
                foreach ($folder in Get-ChildItem -LiteralPath $local -Directory -Filter 'reshade*') {
                    $path = Join-Path $folder.FullName 'archives/reshade.tar.gz'
                    if ((Test-Path -LiteralPath $path -PathType Leaf) -and (Get-FileHash -LiteralPath $path).Hash -ceq $source.archive.sha256) {
                        $archive = $path
                        break
                    }
                }
            }
            if (!(Test-Path -LiteralPath $archive)) {
                Invoke-WebRequest -Uri $source.archive.url -OutFile $archive
            }
            $handle = [IO.File]::Open($archive, 'Open', 'Read', 'Read')
            try {
                if ((Get-FileHash -InputStream $handle).Hash -cne $source.archive.sha256) {
                    throw 'ReShade source archive hash mismatch.'
                }
                [void][IO.Directory]::CreateDirectory($headers)
                $members = @($files.Keys | ForEach-Object { "$($source.archive.prefix)/source/$_" })
                & tar.exe -xzf $archive -C $headers --strip-components 2 @members
                if ($LASTEXITCODE) { throw 'Could not extract the pinned ReShade D3D9 headers.' }
            } finally {
                $handle.Dispose()
            }
        }
        # In particular, an extra reshade_api_device.hpp could shadow the actual SDK.
        $items = @(Get-ChildItem -LiteralPath $include -Recurse -Force)
        if ($items.Count -ne ($files.Count + 2) -or ($items | Where-Object { $_.Attributes -band [IO.FileAttributes]::ReparsePoint })) {
            throw 'Unexpected content in the ReShade D3D9 header cache.'
        }
        foreach ($name in $files.Keys) {
            $file = Get-Item -LiteralPath (Join-Path $headers $name) -Force
            if ((Get-FileHash -LiteralPath $file.FullName).Hash -cne $files[$name]) {
                throw "Incorrect ReShade D3D9 header: $name"
            }
            if ($fresh) { $file.IsReadOnly = $true }
            elseif (!$file.IsReadOnly) { throw "Writable ReShade D3D9 header: $name" }
        }
        return $include
    } finally {
        $guard.Dispose()
    }
}
