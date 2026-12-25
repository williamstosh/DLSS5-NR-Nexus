# The portable worker ships as a separate GPL executable and corresponding
# source archive. Only the source-built, pinned output set is deployable.
function Get-VfgPortableAssetPaths([string]$Root) {
    $lock = Get-Content -LiteralPath (Join-Path $Root 'tools/vfg-portable/source-lock.json') -Raw | ConvertFrom-Json
    @('nexus-vfg-worker.exe', 'LICENSE-GPL-3.0.txt', 'NOTICE.md', 'vfg-portable-source.zip', 'shaders/NexusVfgSwizzle.dxil') + @(
        $lock.files | Where-Object path -clike 'shaders/*.hlsl' | ForEach-Object { $_.path -creplace '\.hlsl$', '.dxil' }
    )
}

function Read-VfgPortableBuildIdentity([string]$Root, [string]$BinaryDirectory) {
    $lockPath = Join-Path $Root 'tools/vfg-portable/source-lock.json'
    $lock = Get-Content -LiteralPath $lockPath -Raw | ConvertFrom-Json
    $receiptPath = Join-Path $BinaryDirectory 'vfg-worker-build.json'
    if (-not (Test-Path -LiteralPath $receiptPath -PathType Leaf)) { throw 'Missing VFG worker source-build receipt.' }
    $receipt = Get-Content -LiteralPath $receiptPath -Raw | ConvertFrom-Json
    if ($receipt.revision -cne $lock.revision -or $receipt.sourceLockSha256 -ine (Get-FileHash -LiteralPath $lockPath).Hash -or
        $receipt.intelPatchSha256 -ine (Get-FileHash -LiteralPath (Join-Path $Root 'tools/vfg-portable/intel-admission.patch')).Hash -or
        $receipt.files.Count -ne @(Get-VfgPortableAssetPaths $Root).Count -or
        (Compare-Object @($receipt.files.path) @(Get-VfgPortableAssetPaths $Root) -CaseSensitive)) {
        throw 'VFG worker build receipt differs from the pinned source.'
    }
    $assetRoot = Join-Path $BinaryDirectory 'NR-Nexus/vfg-portable'
    foreach ($row in $receipt.files) {
        $path = Join-Path $assetRoot $row.path
        if (-not (Test-Path -LiteralPath $path -PathType Leaf) -or (Get-FileHash -LiteralPath $path).Hash -ine $row.sha256) {
            throw "VFG worker distribution input differs from its verified source build: $($row.path)"
        }
    }
    if ((Get-FileHash -LiteralPath (Join-Path $assetRoot 'LICENSE-GPL-3.0.txt')).Hash -ine ($lock.files | Where-Object path -CEQ 'LICENSE').sha256 -or
        (Get-FileHash -LiteralPath (Join-Path $assetRoot 'NOTICE.md')).Hash -ine (Get-FileHash -LiteralPath (Join-Path $Root 'tools/vfg-portable/NOTICE.md')).Hash) {
        throw 'VFG worker license or notice differs from its corresponding source.'
    }
    $exe = [IO.File]::ReadAllBytes((Join-Path $assetRoot 'nexus-vfg-worker.exe'))
    if ($exe.Length -lt 64 -or [BitConverter]::ToUInt16($exe, 0) -ne 0x5a4d) { throw 'VFG worker is not a PE executable.' }
    $offset = [BitConverter]::ToInt32($exe, 0x3c)
    if ($offset -lt 64 -or $offset -gt $exe.Length - 26 -or
        [BitConverter]::ToUInt32($exe, $offset) -ne 0x4550 -or
        [BitConverter]::ToUInt16($exe, $offset + 4) -ne 0x8664 -or
        [BitConverter]::ToUInt16($exe, $offset + 24) -ne 0x20b -or
        ([BitConverter]::ToUInt16($exe, $offset + 22) -band 0x2002) -ne 2) { throw 'VFG worker is not an AMD64 PE32+ executable.' }
    # The source archive must provide the pinned upstream source used to build
    # all executable and shader assets, plus the worker adapter/build scripts.
    $source = [IO.Compression.ZipFile]::OpenRead((Join-Path $assetRoot 'vfg-portable-source.zip'))
    try {
        foreach ($row in $lock.files) {
            $entry = $source.GetEntry("veyra/$($row.path)")
            if (-not $entry) { throw "VFG corresponding source is missing: $($row.path)" }
            $stream = $entry.Open()
            try { $hash = (Get-FileHash -InputStream $stream).Hash } finally { $stream.Dispose() }
            if ($hash -ine $row.sha256) { throw "VFG corresponding source differs from the pinned upstream: $($row.path)" }
        }
        $adapterPaths = @('worker.cpp','swizzle.hlsl','source-lock.json','CMakeLists.txt','build.ps1','NOTICE.md','intel-admission.patch') | ForEach-Object { "tools/vfg-portable/$_" }
        $adapterPaths += @('temporal/vfg_portable_protocol.hpp','tools/project-paths.ps1')
        $shimRoot = Join-Path $Root 'tools/vfg-portable/shim'
        $adapterPaths += @(Get-ChildItem -LiteralPath $shimRoot -Recurse -File | ForEach-Object { [IO.Path]::GetRelativePath($Root, $_.FullName).Replace('\','/') })
        foreach ($path in $adapterPaths) {
            $entry = $source.GetEntry($path)
            if (-not $entry) { throw "VFG corresponding source is missing: $path" }
            $stream = $entry.Open()
            try { $hash = (Get-FileHash -InputStream $stream).Hash } finally { $stream.Dispose() }
            if ($hash -ine (Get-FileHash -LiteralPath (Join-Path $Root $path)).Hash) { throw "VFG corresponding adapter source differs: $path" }
        }
    } finally { $source.Dispose() }
    return $receipt
}

function Install-VfgPortableBuild([string]$Root, [string]$ToolRoot, [string]$BinaryDirectory, [string]$WorkDirectory) {
    & (Join-Path $Root 'tools/vfg-portable/build.ps1') -ToolRoot $ToolRoot -OutputDirectory $WorkDirectory | Out-Host
    $payload = Join-Path $WorkDirectory 'payload'
    $assetRoot = Join-Path $BinaryDirectory 'NR-Nexus/vfg-portable'
    foreach ($path in Get-VfgPortableAssetPaths $Root) {
        $source = Join-Path $payload $path
        $target = Join-Path $assetRoot $path
        [void][IO.Directory]::CreateDirectory((Split-Path -Parent $target))
        Copy-Item -LiteralPath $source -Destination $target -Force
    }
    Copy-Item -LiteralPath (Join-Path $payload 'vfg-worker-build.json') -Destination (Join-Path $BinaryDirectory 'vfg-worker-build.json') -Force
    $null = Read-VfgPortableBuildIdentity $Root $BinaryDirectory
}
