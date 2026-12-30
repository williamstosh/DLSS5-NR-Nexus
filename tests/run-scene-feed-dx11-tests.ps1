[CmdletBinding()]
param(
    [string]$HostRoot = (Join-Path $PSScriptRoot '../.local/renodx'),
    [string]$OutputDirectory = (Join-Path $PSScriptRoot ('../tmp/tests/scene-feed-dx11-' + [guid]::NewGuid().ToString('N'))),
    [string[]]$Suite = @(),
    [ValidateSet('Both', 'On', 'Off')][string]$DevControlMode = 'Both',
    [string]$VcVars64,
    [switch]$IncludeConsumers
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$root = Split-Path $PSScriptRoot -Parent
$OutputDirectory = [IO.Path]::GetFullPath($OutputDirectory)
. (Join-Path $root 'tools/check-release-experiment-parity.ps1') -SourceRoot $root
$manifest = Get-Content -LiteralPath (Join-Path $root 'tools/release-experiment-parity.json') -Raw | ConvertFrom-Json -AsHashtable
$suites = @(Get-SceneFeedParitySuites | Where-Object { $_ -clike 'scene-*-dx11' })
if ($Suite.Count) {
    foreach ($name in $Suite) {
        if ($name -cnotin $suites) { throw "Unknown DX11 scene suite: $name" }
    }
    $suites = @($Suite | Select-Object -Unique)
}
$consumerCases = @{}
if ($IncludeConsumers) {
    $suites += 'bridge-motion','fg-native'
    $consumerCases = @{ BridgeCase='ordinary-present-watchdog'; NativeCase='present-guide-models' }
}
$cases = foreach ($row in $manifest.rows) {
    foreach ($case in $row.cases) {
        if ($case.suite -cnotin $suites) { continue }
        if ($case.suite -cin 'bridge-motion','fg-native' -and
            ($row.id -cne 'scene-feed' -or $case.name -cnotin $consumerCases.Values)) { continue }
        @{ row=$row.id; test=$case }
    }
}
foreach ($name in $suites) {
    if ($name -cnotin @($cases | ForEach-Object { $_.test.suite })) { throw "Missing parity case for $name" }
}
$previousCl = $env:CL
try {
    if ($IncludeConsumers -and "$previousCl" -notmatch '(?i)(?:^|\s)[/-]D\s*NR_NEXUS_TEST_WARP_ONLY(?:\s|$)') {
        $env:CL = ($previousCl + ' /DNR_NEXUS_TEST_WARP_ONLY').Trim()
    }
    foreach ($mode in 'Off','On') {
        if ($DevControlMode -ne 'Both' -and $DevControlMode -ne $mode) { continue }
        & (Join-Path $root 'tools/run-tests.ps1') -Suite $suites -SoftwareOnly -DevControlMode $mode @consumerCases `
            -HostRoot $HostRoot -VcVars64 $VcVars64 -OutputDirectory (Join-Path $OutputDirectory $mode)
    }
} finally {
    $env:CL = $previousCl
}
if ($DevControlMode -eq 'Both') {
    $context = Get-ReleaseParityBuildContext -SourceRoot $root -HostRoot $HostRoot
    foreach ($name in $suites) {
        $null = Assert-ReleaseParityBuildPair $name (Join-Path $OutputDirectory "Off/$name") (Join-Path $OutputDirectory "On/$name") $context
    }
    foreach ($entry in $cases) {
        $log = "$($entry.test.suite)/$($entry.test.log).stdout.log"
        $null = Compare-ReleaseParityCase $entry.row $entry.test (Join-Path $OutputDirectory "Off/$log") (Join-Path $OutputDirectory "On/$log")
    }
    Write-Host "PASS DX11 scene ordinary/DEV builds and traces ($(@($cases).Count) cases)"
}
