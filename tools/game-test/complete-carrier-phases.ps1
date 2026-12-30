# Releases just this fixture's raw planes after reviewing the three- or four-arm score.
[CmdletBinding(SupportsShouldProcess)]
param(
    [Parameter(Mandatory)][string]$RunDirectory,
    [Parameter(Mandatory)][string]$ScoreFile
)
$ErrorActionPreference = 'Stop'
$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../..'))
. (Join-Path $root 'tests/test-support.ps1')
$directory = [IO.Path]::TrimEndingDirectorySeparator([IO.Path]::GetFullPath($RunDirectory))
if ([IO.Path]::GetDirectoryName($directory) -ine (Join-Path $root 'tmp/cross-api/pipeline')) {
    throw 'Expected one explicit direct pipeline run.'
}
$raw = 'capture/carrier_phases/planes.raw'
$target = Join-Path $directory $raw
$marker = Join-Path $directory 'artifact-lifecycle.json'
$proof = Join-Path $directory 'capture/carrier_phases.json'
$score = [IO.Path]::GetFullPath($ScoreFile)
foreach ($file in @($marker,$proof,$score,$target)) { Assert-TestArtifactPath $file }
$state = Get-Content -LiteralPath $marker -Raw | ConvertFrom-Json -AsHashtable -DateKind String
if ($state.schema -ne 'nr-nexus-test-output/1' -or $state.entry -ine (Join-Path $root 'tests/cross_api/pipeline.ps1') -or
    $state.status -ne 'Passed' -or $state.keepRawArtifacts -or $env:NR_NEXUS_TEST_KEEP_RAW -eq '1' -or
    @($state.disposables).Count -or @($state.cleanupErrors).Count -or $raw -notin $state.retainedPaths) {
    throw 'Expected a completed, unprotected CameraPhase run with no other pending cleanup.'
}
$owner = if ($PID -eq $state.ownerPid) { 0 } else { $state.ownerPid }
if (Test-TestOutputOwnerActive $owner $state $directory) { throw 'Fixture still active.' }
$meta = Get-Content -LiteralPath $proof -Raw | ConvertFrom-Json -AsHashtable
$receipt = Get-Content -LiteralPath $score -Raw | ConvertFrom-Json -AsHashtable
$id = [IO.Path]::GetFileName($directory)
$arm = @($receipt.arm | Where-Object { $_.run -eq $id })
if ($arm.Count -ne 1 -or $receipt.arm.Count -notin 3,4 -or !$meta.complete -or
    $meta.raw_sha256 -ine $arm[0].sha256['planes.raw'] -or
    $arm[0].sha256['carrier_phases.json'] -ine (Get-FileHash -LiteralPath $proof).Hash -or
    $meta.raw_sha256 -ine (Get-FileHash -LiteralPath $target).Hash -or
    (Get-Item -LiteralPath $target).LinkType) { throw 'Phase receipt or raw identity mismatch.' }
if ($PSCmdlet.ShouldProcess($target,'Release scored phase planes only')) {
    $state.retainedPaths = @($state.retainedPaths | Where-Object { $_ -ne $raw })
    $state.disposables = @(@{path=$raw; kind='scored-phase-planes'})
    Remove-TestRegisteredDisposables $directory $state
    $state.retained = Get-TestOutputSize $directory
    $state.phaseScoreSha256 = (Get-FileHash -LiteralPath $score).Hash
    $state | ConvertTo-Json -Depth 12 | Set-Content -LiteralPath $marker -Encoding utf8
    if (@($state.cleanupErrors).Count -or (Test-Path -LiteralPath $target)) { throw 'Plane release incomplete.' }
}
