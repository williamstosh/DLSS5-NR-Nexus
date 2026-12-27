# Read the selected tag's asset policy. Missing policy is legacy Full-only.
[CmdletBinding()]
param([string]$SourceRoot = (Split-Path $PSScriptRoot -Parent))
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$path = Join-Path $SourceRoot 'host/rhi-release-assets.json'
$minimum = $null
$bridge = $null
if (Test-Path -LiteralPath $path -PathType Leaf) {
    $policy = Get-Content -LiteralPath $path -Raw | ConvertFrom-Json -AsHashtable
    if (!$policy.Contains('minimumReleasedRhiVersion')) { throw 'Invalid RHI publication policy.' }
    $minimum = $policy.minimumReleasedRhiVersion
    if ($null -ne $minimum -and ($minimum -isnot [string] -or $minimum -cnotmatch '\A[0-9]+\.[0-9]+\.[0-9]+(?:\.[0-9]+)?\z')) {
        throw 'RHI publication policy requires a released stable version.'
    }
    if ($policy.Contains('bridgePayloadSchema')) {
        $bridge = $policy.bridgePayloadSchema
        if ($null -ne $bridge -and ($bridge -isnot [long] -or $bridge -ne 2 -or $null -eq $minimum)) {
            throw 'Bridge publication policy requires schema 2 and the verified Full/Core policy.'
        }
    }
}
$manager=$null
$managerPath=Join-Path $SourceRoot 'host/nnm-release-assets.json'
if(Test-Path -LiteralPath $managerPath -PathType Leaf){
    $managerPolicy=Get-Content -LiteralPath $managerPath -Raw|ConvertFrom-Json -AsHashtable
    if($managerPolicy.schema -ne 1){throw 'Unknown Manager release asset policy.'}
    $manager=1
}
[pscustomobject]@{MinimumReleasedRhiVersion=$minimum; BridgePayloadSchema=$bridge; ManagerAssetSchema=$manager}
