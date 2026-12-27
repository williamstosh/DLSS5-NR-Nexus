[CmdletBinding()]
param(
    [string]$HostRoot = (Join-Path $PSScriptRoot '../.local/renodx'),
    [string]$OutputDirectory = (Join-Path $PSScriptRoot ('../tmp/tests/scene-feed-dx11-' + [guid]::NewGuid().ToString('N'))),
    [ValidateSet('Both', 'On', 'Off')][string]$DevControlMode = 'Both',
    [string]$VcVars64
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$root = Split-Path $PSScriptRoot -Parent
. (Join-Path $root 'tools/check-release-experiment-parity.ps1') -SourceRoot $root
$manifest = Get-Content -LiteralPath (Join-Path $root 'tools/release-experiment-parity.json') -Raw | ConvertFrom-Json -AsHashtable
$cases = foreach ($row in $manifest.rows) {
    foreach ($case in $row.cases) {
        if ($case.suite -clike 'scene-*-dx11') { @{ row=$row.id; test=$case } }
    }
}
$suites = @($cases | ForEach-Object { $_.test.suite } | Select-Object -Unique)
foreach ($mode in 'Off','On') {
    if ($DevControlMode -ne 'Both' -and $DevControlMode -ne $mode) { continue }
    & (Join-Path $root 'tools/run-tests.ps1') -Suite $suites -SoftwareOnly -DevControlMode $mode `
        -HostRoot $HostRoot -VcVars64 $VcVars64 -OutputDirectory (Join-Path $OutputDirectory $mode)
}
if ($DevControlMode -eq 'Both') {
    foreach ($entry in $cases) {
        $log = "$($entry.test.suite)/$($entry.test.log).stdout.log"
        $null = Compare-ReleaseParityCase $entry.row $entry.test (Join-Path $OutputDirectory "Off/$log") (Join-Path $OutputDirectory "On/$log")
    }
    Write-Host "PASS DX11 scene ordinary/DEV traces ($($cases.Count) cases)"
}
