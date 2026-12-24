[CmdletBinding()]
param(
    [string]$OutputDirectory = (Join-Path $PSScriptRoot ('../tmp/local-core-tests-' + [guid]::NewGuid().ToString('N'))),
    [string]$ManifestPath
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
. (Join-Path $root 'tools/local-core.ps1')
. (Join-Path $PSScriptRoot 'test-support.ps1')
$output = Initialize-TestOutput $OutputDirectory
$passed = 0
function Assert-Core([bool]$Condition, [string]$Message) {
    if (-not $Condition) { throw $Message }
    $script:passed++
}
function Assert-CoreRejected([string]$Manifest, [string]$Destination, [string]$Pattern) {
    try { Update-LocalCore $root $Manifest $Destination | Out-Null }
    catch {
        Assert-Core ($_.Exception.Message -match $Pattern) "Wrong rejection: $($_.Exception.Message)"
        return
    }
    throw 'Local Core unexpectedly refreshed.'
}

# Same gate called by the normal packager; no writes to its real destination.
$normal = Join-Path $root 'build/Release/renodx-dlss5.addon64'
$fixed = Join-Path $root 'dist/latest-core'
$ci, $github = $env:CI, $env:GITHUB_ACTIONS
try {
    $env:CI = $env:GITHUB_ACTIONS = $null
    Assert-Core ((Get-LocalCoreDirectory $root $normal (Join-Path $root 'dist/next')) -eq $fixed) 'Normal local dist candidate did not select fixed copy-out.'
    Assert-Core ((Get-LocalCoreDirectory $root $normal (Join-Path $root 'release')) -eq $fixed) 'Normal local release candidate did not select fixed copy-out.'
    Assert-Core (-not (Get-LocalCoreDirectory $root $normal $output)) 'Isolated package selected fixed copy-out.'
    Assert-Core (-not (Get-LocalCoreDirectory $root (Join-Path $output 'frozen/renodx-dlss5.addon64') (Join-Path $root 'dist/next'))) 'Frozen candidate selected fixed copy-out.'
    $env:CI = 'true'
    Assert-Core (-not (Get-LocalCoreDirectory $root $normal (Join-Path $root 'dist'))) 'CI selected fixed copy-out.'
} finally { $env:CI = $ci; $env:GITHUB_ACTIONS = $github }

function New-CoreFixture([string]$Name, [System.Collections.IDictionary]$Files) {
    $core = Join-Path $output "$Name.zip"
    $manifest = Join-Path $output "$Name.json"
    $rows = @()
    $zip = [IO.Compression.ZipFile]::Open($core, [IO.Compression.ZipArchiveMode]::Create)
    try {
        foreach ($path in $Files.Keys) {
            $data = [Text.Encoding]::UTF8.GetBytes($Files[$path])
            $writer = $zip.CreateEntry($path).Open()
            try { $writer.Write($data) } finally { $writer.Dispose() }
            $destination = if ($path -clike 'licenses/*') { 'NR-Nexus/' + $path } else { $path }
            $rows += [ordered]@{path=$path; destination=$destination; bytes=$data.Length; sha256=[Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($data))}
        }
    } finally { $zip.Dispose() }
    $rows += @{path='NR-Nexus/shared.dll';destination='NR-Nexus/shared.dll';source='vendor';entry='bin/shared.dll';bytes=1;sha256='unused'}
    [ordered]@{schema=1;version='2.0.0';core=@{name="$Name.zip";bytes=([IO.FileInfo]$core).Length;sha256=(Get-FileHash -LiteralPath $core).Hash};files=$rows} |
        ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $manifest -Encoding utf8
    return $manifest
}

$first = New-CoreFixture 'first' ([ordered]@{'renodx-dlss5.addon64'='old';'NR-Nexus/VERSION.txt'='Source: old';'licenses/old.txt'='retired'})
$second = New-CoreFixture 'second' ([ordered]@{'renodx-dlss5.addon64'='new';'NR-Nexus/VERSION.txt'='Source: new';'reshade-shaders/Shaders/NR Nexus.fx'='effect'})
$bad = Get-Content -LiteralPath $second -Raw | ConvertFrom-Json
$bad.core.sha256 = 'invalid'
$badManifest = Join-Path $output 'bad-hash.json'
$bad | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $badManifest -Encoding utf8
$dest = Join-Path $output 'copy-out'
$result = Update-LocalCore $root $first $dest
Assert-Core ($result.Files -eq 3 -and (Test-Path -LiteralPath (Join-Path $dest 'NR-Nexus/licenses/old.txt')) -and
    -not (Test-Path -LiteralPath (Join-Path $dest 'licenses')) -and -not (Test-Path -LiteralPath (Join-Path $dest 'NR-Nexus/shared.dll'))) 'Initial Core copy-out layout mismatch.'
$unknown = Join-Path $dest 'player.txt'
[IO.File]::WriteAllText($unknown, 'unmanaged')
$oldHash = (Get-FileHash -LiteralPath $result.ReceiptPath).Hash
Assert-CoreRejected $badManifest $dest 'does not match the manifest'
Assert-CoreRejected $second $dest 'unmanaged or modified'
Assert-Core (([IO.File]::ReadAllText($unknown) -eq 'unmanaged') -and (Get-FileHash -LiteralPath $result.ReceiptPath).Hash -eq $oldHash) 'Rejected refresh modified an unmanaged file or receipt.'
[IO.File]::Delete($unknown)
$addon = Join-Path $dest 'renodx-dlss5.addon64'
[IO.File]::WriteAllText($addon, 'custom')
Assert-CoreRejected $second $dest 'unmanaged or modified'
Assert-Core ([IO.File]::ReadAllText($addon) -eq 'custom') 'Rejected refresh modified a user edit.'
[IO.File]::WriteAllText($addon, 'old')
$result = Update-LocalCore $root $second $dest
Assert-Core (([IO.File]::ReadAllText($addon) -eq 'new') -and -not (Test-Path -LiteralPath (Join-Path $dest 'NR-Nexus/licenses/old.txt')) -and
    (Test-Path -LiteralPath (Join-Path $dest 'reshade-shaders/Shaders/NR Nexus.fx')) -and
    @(Get-ChildItem -LiteralPath $dest -Recurse -File).Count -eq 3) 'Refresh did not replace or retire owned files.'

if ($ManifestPath) {
    $manifest = Get-Content -LiteralPath $ManifestPath -Raw | ConvertFrom-Json
    $rows = @($manifest.files | Where-Object { -not $_.PSObject.Properties['source'] })
    $actual = Update-LocalCore $root $ManifestPath (Join-Path $output 'real-core')
    $files = @(Get-ChildItem -LiteralPath $actual.Directory -Recurse -File)
    Assert-Core ($files.Count -eq $rows.Count -and -not (Compare-Object @($rows.destination) @($files | ForEach-Object { [IO.Path]::GetRelativePath($actual.Directory, $_.FullName) -replace '\\','/' }) -CaseSensitive)) 'Real Core installed file set mismatch.'
    foreach ($row in $rows) {
        Assert-Core ((Get-FileHash -LiteralPath (Join-Path $actual.Directory $row.destination)).Hash -ieq $row.sha256) "Wrong real Core hash: $($row.destination)"
    }
}
Complete-TestOutput $output
Write-Host "Local Core copy-out: $passed checks passed."
