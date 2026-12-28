# Prepare an isolated candidate and preflight. Only -Launch starts the protected runner.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$ReShadeDirectory,
    [switch]$DevControl,
    [string]$Scene = 'window',
    [string]$ReferenceDirectory,
    [ValidateRange(0,4)][int]$Fsr2,
    [ValidateRange(0,2)][int]$WindowMode,
    [System.Collections.IDictionary]$Settings = @{},
    [ValidateRange(1,90)][int]$Samples = 25,
    [string]$CapturePlan,
    [string]$CaptureScript,
    [ValidateRange(10,360)][int]$CaptureSeconds = 50,
    [string]$Python,
    [switch]$Launch
)

$ErrorActionPreference = 'Stop'
$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../..'))
. (Join-Path $root 'tests/test-support.ps1')
. (Join-Path $root 'tests/cross_api/runtime.ps1')
. (Join-Path $root 'tools/reshade-package/official.ps1')
. (Join-Path $PSScriptRoot 'resolve-python.ps1')
if (($CapturePlan -and ($CaptureScript -or !$DevControl)) -or
    ($PSBoundParameters.ContainsKey('Samples') -and (!$DevControl -or $CapturePlan -or $CaptureScript))) {
    throw 'Use -DevControl with either -Samples or -CapturePlan, or specify a separate -CaptureScript.'
}
if (!$DevControl -and !$CaptureScript -and $PSBoundParameters.ContainsKey('CaptureSeconds')) {
    throw 'A timed Release capture requires a capture script.'
}
$official = Resolve-NexusProjectPath -Root $root -Path $ReShadeDirectory
$images = Get-OfficialReShadeInput $official
$Python = Resolve-NrNexusPython -RequestedPath $Python -RepositoryRoot $root
$build = Join-Path $root $(if ($DevControl) { 'build/dev-control/Release' } else { 'build/Release' })
$out = Join-Path $root ('tmp/game-test/re4-' + [guid]::NewGuid().ToString('N'))
Assert-TestArtifactPath $out
[void](New-Item -ItemType Directory -Path $out)
Write-Host "RE4 output: $out"
$previous = @($env:TEMP, $env:TMP, $env:TMPDIR)
$stage = Initialize-TestOutput (Join-Path $out 'fixture')
$outcome = 'Failed'
Push-Location -LiteralPath $root
try {
    $env:TEMP = $env:TMP = $env:TMPDIR = $out
    # Use the same inventory as the native DX12 fixture, without installing
    # an add-on, runtime or hard link in the game.
    $prefix = 'NR-Nexus-Carrier/'
    $addon = 'renodx-dlss5.addon64'
    $paths = [ordered]@{ ($prefix + $addon) = Join-Path $build $addon }
    foreach ($item in Get-ChildItem -LiteralPath (Join-Path $build 'NR-Nexus') -File -Recurse) {
        if ($item.Extension -notin '.dll','.exe','.dxil','.fatbin','.onnx','.bin','.dat','.json') { continue }
        $relative = [IO.Path]::GetRelativePath($build, $item.FullName).Replace('\','/')
        $paths[$prefix + $relative] = $item.FullName
    }
    Add-BridgeRuntimeInputs $paths
    $nr = $prefix + 'NR-Nexus/nvngx_dlssnr.dll'
    $depot = $null
    if (!$paths.Contains($nr)) {
        $depot = Get-TestSharedNgxDepot
        if (!$depot -or $depot -match '[\\/]steamapps[\\/]common([\\/]|$)') {
            throw 'Missing the shared read-only NGX test depot.'
        }
        $paths[$nr] = Join-Path $depot 'nvngx_dlssnr.dll'
    }
    $hashes = [ordered]@{}
    foreach ($entry in $paths.GetEnumerator()) {
        $name = $entry.Key.Substring($prefix.Length)
        $link = Join-Path $stage $name
        Add-TestReadOnlyInputLink $stage $entry.Value $link -SharedFixtureRoot $depot
        $hashes[$name] = (Get-FileHash -LiteralPath $link).Hash
    }
    $inputs = [ordered]@{
        candidate = [IO.Path]::GetRelativePath($root, $build); devControl = $DevControl.IsPresent
        version = (Get-Item -LiteralPath (Join-Path $stage $addon)).VersionInfo.ProductVersion
        sha256 = $hashes; officialDirectory = $official; hosts = $images; settings = $Settings
    }
    $inputs | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $out 'inputs.json') -Encoding utf8
    $relay = Join-Path $PSScriptRoot 'normal_process.py'
    $entryPoint = Join-Path $PSScriptRoot 're4_deploy.py'
    $argv = @('-B','-E','-s',$relay,'--run',$Python,'-B','-E','-s',$entryPoint,$out,'--scene',$Scene)
    if ($ReferenceDirectory) { $argv += @('--reference-dir', $ReferenceDirectory) }
    if ($PSBoundParameters.ContainsKey('Fsr2')) { $argv += @('--fsr2', $Fsr2) }
    if ($PSBoundParameters.ContainsKey('WindowMode')) { $argv += @('--window-mode', $WindowMode) }
    if ($CaptureScript) { $argv += @('--capture-script', $CaptureScript) }
    elseif ($CapturePlan) { $argv += @('--capture-plan', $CapturePlan) }
    elseif ($DevControl) { $argv += @('--samples', $Samples) }
    if ($CaptureScript -or $DevControl) { $argv += @('--seconds', $CaptureSeconds) }

    & $Python @argv
    if ($LASTEXITCODE -ne 0) { throw "RE4 preflight failed in $out" }
    $record = Get-Content -LiteralPath (Join-Path $out 'preflight.json') -Raw | ConvertFrom-Json -Depth 90
    if ($record.game.app_id -cne '2050650' -or $record.game.game -cne 're4-dx12' -or
        $record.seal -cnotmatch '^[a-f0-9]{64}$') { throw 'Wrong RE4 preflight identity.' }
    # Recognize only the loader families used by this test. Their complete
    # digests are rechecked by the protected worker before any change.
    $binary = Split-Path -Parent $record.game.executable
    foreach ($pair in @{ 'dxgi.dll' = 'ReShade'; 'd3d12.dll' = 'SCSKiller'; 'XAPOFX1_5.dll' = 'DLSSTweaks' }.GetEnumerator()) {
        $file = Join-Path $binary $pair.Key
        if ((Test-Path -LiteralPath $file) -and (Get-Item -LiteralPath $file).VersionInfo.ProductName -ine $pair.Value) {
            throw "Unknown game-local proxy: $file"
        }
    }
    if ((Test-Path -LiteralPath (Join-Path $binary 'dinput8.dll')) -and
        !(Test-Path -LiteralPath (Join-Path $binary 'reframework') -PathType Container)) {
        throw 'Unknown dinput8.dll without an REFramework installation.'
    }
    if ($Launch) {
        & $Python @argv --seal $record.seal
        if ($LASTEXITCODE -ne 0) { throw "RE4 validation failed in $out" }
    }
    $outcome = 'Passed'
} finally {
    Pop-Location
    $env:TEMP, $env:TMP, $env:TMPDIR = $previous
    $restored = Join-Path $out 'verified.json'
    if (!(Test-Path -LiteralPath (Join-Path $out 'started.json')) -or
        ((Test-Path -LiteralPath $restored) -and (Get-Content -LiteralPath $restored -Raw | ConvertFrom-Json -Depth 90).restored)) {
        Complete-TestOutput $stage -Outcome $outcome
    } else {
        Write-Warning "Retaining this fixture and recovery evidence until exit and restoration are verified: $out"
    }
}
