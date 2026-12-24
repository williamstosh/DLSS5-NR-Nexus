# The local copy-out mirrors RHI's installed destinations, not the ZIP layout.
function Get-LocalCoreDirectory([string]$Root, [string]$Binary, [string]$PackageDirectory) {
    $comparison = [StringComparison]::OrdinalIgnoreCase
    if ($env:CI -in 'true','1' -or $env:GITHUB_ACTIONS -in 'true','1') { return }
    $normalBinary = [IO.Path]::GetFullPath((Join-Path $Root 'build/Release/renodx-dlss5.addon64'))
    if (-not [IO.Path]::GetFullPath($Binary).Equals($normalBinary, $comparison)) { return }
    $output = [IO.Path]::GetFullPath($PackageDirectory).TrimEnd([char[]]'\/')
    foreach ($folder in @('dist','release')) {
        $base = [IO.Path]::GetFullPath((Join-Path $Root $folder))
        if ($output.Equals($base, $comparison) -or $output.StartsWith($base + [IO.Path]::DirectorySeparatorChar, $comparison)) {
            return [IO.Path]::GetFullPath((Join-Path $Root 'dist/latest-core'))
        }
    }
}

function Update-LocalCore([string]$Root, [string]$ManifestPath, [string]$Directory) {
    $ErrorActionPreference = 'Stop'
    $rootPath = [IO.Path]::GetFullPath($Root).TrimEnd([char[]]'\/')
    $directory = [IO.Path]::GetFullPath($Directory).TrimEnd([char[]]'\/')
    $comparison = [StringComparison]::OrdinalIgnoreCase
    if (-not $directory.StartsWith($rootPath + [IO.Path]::DirectorySeparatorChar, $comparison)) {
        throw 'Local Core directory must be inside the project.'
    }
    $receiptPath = "$directory.receipt.json"
    $manifest = Get-Content -LiteralPath $ManifestPath -Raw -Encoding utf8 | ConvertFrom-Json
    if ($manifest.schema -ne 1 -or $manifest.core.name -cne [IO.Path]::GetFileName($manifest.core.name)) {
        throw 'Unexpected RHI Core manifest.'
    }
    $corePath = Join-Path (Split-Path -Parent (Resolve-Path -LiteralPath $ManifestPath).Path) $manifest.core.name
    if (([IO.FileInfo]$corePath).Length -ne $manifest.core.bytes -or
        (Get-FileHash -LiteralPath $corePath).Hash -ine $manifest.core.sha256) {
        throw 'Local Core archive does not match the manifest.'
    }
    $rows = @($manifest.files | Where-Object { -not $_.PSObject.Properties['source'] })
    $shared = @($manifest.files | Where-Object { $_.PSObject.Properties['source'] } | Select-Object destination, bytes, sha256)
    $destinations = @{}
    foreach ($row in $rows) {
        $destination = if ($row.path -clike 'licenses/*') { 'NR-Nexus/' + $row.path } else { $row.path }
        if ($row.destination -cne $destination -or $destination -cnotmatch '^(?:NR-Nexus/.+|reshade-shaders/Shaders/NR Nexus\.fx|renodx-dlss5\.addon64)$' -or
            $destination -match '(?:^|/)\.{1,2}(?:/|$)|[\\:]|//' -or $destinations.ContainsKey($destination)) {
            throw "Invalid Core destination: $destination"
        }
        $destinations[$destination] = $row
    }

    # Refresh only the previous copy-out's files. An unknown item or changed
    # file stays untouched; the operator can move it out before retrying.
    $oldFiles = @{}
    $oldDirectories = @{}
    $sharedChanged = $false
    if (Test-Path -LiteralPath $receiptPath) {
        $old = Get-Content -LiteralPath $receiptPath -Raw -Encoding utf8 | ConvertFrom-Json
        if ($old.schema -ne 'nr-nexus-local-core/1') { throw "Unrecognized local Core receipt: $receiptPath" }
        if ($old.PSObject.Properties['sharedDependencies']) {
            $sharedChanged = [bool](Compare-Object @($old.sharedDependencies) $shared -Property destination, bytes, sha256 -CaseSensitive)
        }
        foreach ($row in $old.files) {
            $oldFiles[$row.destination] = $row
            $parent = Split-Path -Parent $row.destination
            while ($parent) {
                $oldDirectories[$parent -replace '\\','/'] = $true
                $parent = Split-Path -Parent $parent
            }
        }
    }
    if (Test-Path -LiteralPath $directory) {
        $target = Get-Item -LiteralPath $directory -Force
        if (-not $target.PSIsContainer -or ($target.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
            throw "Unexpected local Core directory: $directory"
        }
        foreach ($item in Get-ChildItem -LiteralPath $directory -Recurse -Force) {
            $relative = [IO.Path]::GetRelativePath($directory, $item.FullName) -replace '\\','/'
            if (($item.Attributes -band [IO.FileAttributes]::ReparsePoint) -or
                ($item.PSIsContainer -and -not $oldDirectories.ContainsKey($relative)) -or
                (-not $item.PSIsContainer -and (-not $oldFiles.ContainsKey($relative) -or
                    $item.Length -ne $oldFiles[$relative].bytes -or
                    (Get-FileHash -LiteralPath $item.FullName).Hash -ine $oldFiles[$relative].sha256))) {
                throw "Local Core directory contains an unmanaged or modified item: $($item.FullName)"
            }
        }
    }

    $tempRoot = [IO.Path]::GetFullPath((Join-Path $rootPath 'tmp'))
    $stage = Join-Path $tempRoot ('latest-core-' + [guid]::NewGuid().ToString('N'))
    $payload = Join-Path $stage 'payload'
    $backup = Join-Path $stage 'previous'
    $nextReceipt = Join-Path $stage 'receipt.json'
    [IO.Directory]::CreateDirectory($payload) | Out-Null
    $completed = $false
    try {
        $zip = [IO.Compression.ZipFile]::OpenRead($corePath)
        try {
            if ($rows.Count -ne $zip.Entries.Count -or
                (Compare-Object @($rows.path) @($zip.Entries.FullName) -CaseSensitive)) {
                throw 'Local Core ZIP entry set differs from the manifest.'
            }
            foreach ($row in $rows) {
                $file = [IO.Path]::GetFullPath((Join-Path $payload $row.destination))
                if (-not $file.StartsWith($payload + [IO.Path]::DirectorySeparatorChar, $comparison)) {
                    throw "Core destination outside staging: $($row.destination)"
                }
                [IO.Directory]::CreateDirectory((Split-Path -Parent $file)) | Out-Null
                $entry = $zip.GetEntry($row.path)
                [IO.Compression.ZipFileExtensions]::ExtractToFile($entry, $file)
                if (([IO.FileInfo]$file).Length -ne $row.bytes -or (Get-FileHash -LiteralPath $file).Hash -ine $row.sha256) {
                    throw "Local Core file differs from the manifest: $($row.destination)"
                }
            }
        } finally { $zip.Dispose() }

        $receipt = [ordered]@{
            schema = 'nr-nexus-local-core/1'
            version = $manifest.version
            package = [IO.Path]::GetFullPath($corePath)
            packageSha256 = $manifest.core.sha256
            versionRecord = [IO.File]::ReadAllText((Join-Path $payload 'NR-Nexus/VERSION.txt')).Trim()
            files = @($rows | Select-Object destination, bytes, sha256)
            sharedDependencies = $shared
        }
        [IO.File]::WriteAllText($nextReceipt, ($receipt | ConvertTo-Json -Depth 5) + "`n")
        [IO.Directory]::CreateDirectory((Split-Path -Parent $directory)) | Out-Null
        if (Test-Path -LiteralPath $directory) { [IO.Directory]::Move($directory, $backup) }
        try {
            [IO.Directory]::Move($payload, $directory)
            try { [IO.File]::Move($nextReceipt, $receiptPath, $true) }
            catch { [IO.Directory]::Move($directory, $payload); throw }
        } catch {
            if (Test-Path -LiteralPath $backup) { [IO.Directory]::Move($backup, $directory) }
            throw
        }
        $completed = $true
        Write-Host "Local Core: $($rows.Count) verified files ready to copy from $directory"
        if ($sharedChanged) { Write-Warning 'Shared Runtime files have changed since the previous local Core. Update from the full package or RHI before copying Core.' }
        [pscustomobject]@{ Directory = $directory; ReceiptPath = $receiptPath; Files = $rows.Count; SharedRuntimeChanged = $sharedChanged }
    } finally {
        # Only this invocation's verified staging tree is eligible for cleanup.
        # If restoring the previous folder failed, preserve it for recovery.
        if ((Test-Path -LiteralPath $backup) -and -not $completed) {
            Write-Warning "Previous local Core preserved at $backup"
        } else {
            $resolvedStage = (Resolve-Path -LiteralPath $stage).Path
            if ($resolvedStage.StartsWith($tempRoot + [IO.Path]::DirectorySeparatorChar, $comparison)) {
                try { Remove-Item -LiteralPath $resolvedStage -Recurse -Force }
                catch { Write-Warning "Local Core staging cleanup could not finish: $resolvedStage" }
            }
        }
    }
}
