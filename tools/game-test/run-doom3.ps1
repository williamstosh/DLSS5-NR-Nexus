[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$ContentDirectory,
    [ValidateRange(320,8192)][int]$Width,
    [ValidateRange(200,8192)][int]$Height,
    [switch]$SetWindowArgs,
    [string]$HdrRegionDll,
    [switch]$Native,
    [switch]$ReShadeOnly,
    [string]$CandidateDirectory,
    [string]$ReShadeBridgeDirectory,
    [string]$CarrierReShadeIni,
    [ValidateSet('Follow','Borderless')][string]$FullscreenMode,
    [switch]$Reflex,
    [ValidateRange(0,120)][int]$PreRollSeconds = 0,
    [ValidateRange(3,30)][int]$CaptureSeconds = 8,
    [string]$Python,
    [switch]$Preflight
)
$ErrorActionPreference = 'Stop'
$root = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
. (Join-Path $PSScriptRoot 'resolve-python.ps1')
. (Join-Path $PSScriptRoot 'normal-context.ps1')
. (Join-Path $root 'tests/test-support.ps1')
. (Join-Path $root 'tools/project-paths.ps1')
. (Join-Path $root 'tools/reshade-package/official.ps1')
. (Join-Path $root 'tests/cross_api/bridge-components.ps1')
if ([bool]$Width -ne [bool]$Height) { throw 'Supply both Width and Height.' }
if ($SetWindowArgs -and !$Width) { throw 'SetWindowArgs requires a selected Width and Height.' }
if (($Native -and ($CandidateDirectory -or $ReShadeOnly)) -or ($CandidateDirectory -and $ReShadeOnly) -or
    (($ReShadeOnly -or [bool]$CandidateDirectory) -ne [bool]$ReShadeBridgeDirectory) -or
    (!$CandidateDirectory -and ($CarrierReShadeIni -or $FullscreenMode -or $Reflex))) {
    throw 'Choose native, ReShadeOnly with an official host, or CandidateDirectory with an official host.'
}
$previous = @($env:TEMP, $env:TMP, $env:TMPDIR)
try {
    $env:TEMP = $env:TMP = $env:TMPDIR = Resolve-NrNexusLauncherTemp $root
    $Python = Resolve-NrNexusPython -RequestedPath $Python -RepositoryRoot $root
    $PSBoundParameters['Python'] = $Python
    if (!$Preflight) {
        $relayed = Invoke-NormalGameTestContext -EntryScript $PSCommandPath -Parameters $PSBoundParameters -Python $Python
        if ($null -ne $relayed) { exit $relayed }
    }
    $arguments = @('-B', (Join-Path $PSScriptRoot 'doom3.py'), '--content', $ContentDirectory, '--seconds', "$CaptureSeconds")
    if ($Width) { $arguments += @('--width', "$Width", '--height', "$Height") }
    if ($SetWindowArgs) { $arguments += '--set-window-args' }
    if ($PreRollSeconds) { $arguments += @('--pre-roll', "$PreRollSeconds") }
    if ($HdrRegionDll) { $arguments += @('--hdr-region-dll', (Resolve-NexusProjectPath $root $HdrRegionDll)) }
    if ($ReShadeBridgeDirectory) {
        $official = Resolve-NexusProjectPath $root $ReShadeBridgeDirectory
        $arguments += @('--official', $official)
    }
    if ($ReShadeOnly) { $arguments += '--reshade-only' }
    if ($CandidateDirectory) {
        $candidate = Resolve-NexusProjectPath $root $CandidateDirectory
        $component = Get-TestBridgeSourceComponent $candidate 64 WGL -DevControl $true
        $arguments += @('--candidate', $candidate, '--wgl', ($component | ConvertTo-Json -Depth 4 -Compress))
        if ($CarrierReShadeIni) { $arguments += @('--ini', (Resolve-NexusProjectPath $root $CarrierReShadeIni)) }
        if ($FullscreenMode) { $arguments += @('--fullscreen-mode', $FullscreenMode.ToLowerInvariant()) }
        if ($Reflex) { $arguments += '--reflex' }
    }
    $json = & $Python @arguments --plan
    if ($LASTEXITCODE -ne 0) { throw 'DOOM 3 package, user data or target verification failed.' }
    $plan = $json | ConvertFrom-Json
    if ($ReShadeOnly) { Assert-TestReShadeHost -Receipt $plan.reshade_only.host }
    if ($CandidateDirectory) {
        Assert-TestReShadeHost -Receipt $plan.bridge.host
        $backend = Get-Item -LiteralPath (Join-Path $candidate 'renodx-dlss5.addon64')
        if ($plan.bridge.bridge.version -cne $backend.VersionInfo.ProductVersion) {
            throw 'Bridge and backend versions do not match.'
        }
    }
    if ($Preflight) {
        $plan | ConvertTo-Json -Depth 8
        return
    }
    $directory = Initialize-TestOutput (Join-Path $root ('tmp/cross-api/doom3/' + [guid]::NewGuid().ToString('N')))
    $outcome = 'Failed'
    try {
        Write-Host "RUN_DIRECTORY=$directory"
        [IO.File]::WriteAllText((Join-Path $directory 'inputs.json'), $json)
        if ($CandidateDirectory) {
            foreach ($item in $plan.bridge.links) {
                Add-TestReadOnlyInputLink $directory $item.source (Join-Path $directory $item.relative) -SharedFixtureRoot $env:NR_NEXUS_NGX_RUNTIME_DIR
            }
            Register-TestFixtureExecutable $directory (Join-Path $directory 'NR-Nexus-Carrier/nexus-carrier.exe')
            $global:NexusTestOutputs[$directory].retainedPaths += 'carrier-capture/presentmon.npm1'
        } else {
            if ($ReShadeOnly) {
                Add-TestReadOnlyInputLink $directory $plan.reshade_only.host.path (Join-Path $directory 'opengl32.dll')
            }
            Register-TestDisposable $directory (Join-Path $directory 'presentmon.npm1') 'presentmon-wire'
        }
        & $Python @arguments --output $directory
        if ($LASTEXITCODE -ne 0) { throw "DOOM 3 observation failed. Inspect $directory" }
        $outcome = 'Passed'
    } finally {
        if ((Test-Path -LiteralPath (Join-Path $directory 'activation-pending.json')) -and
            !(Test-Path -LiteralPath (Join-Path $directory 'exit.json'))) {
            throw "DOOM 3 activation or shutdown unconfirmed. Keep recovery evidence in $directory."
        }
        $deployment = Join-Path $directory 'deployment.json'
        if ((Test-Path -LiteralPath $deployment) -and
            (Get-Content -LiteralPath $deployment -Raw | ConvertFrom-Json).phase -ne 'restored') {
            throw "DOOM 3 deployment recovery unconfirmed. Keep recovery evidence in $directory."
        }
        $backup = Join-Path $directory 'profile/before.json'
        $receipt = Join-Path $directory 'profile/after.json'
        if ((Test-Path -LiteralPath $backup) -and
            (!(Test-Path -LiteralPath $receipt) -or !((Get-Content -LiteralPath $receipt -Raw | ConvertFrom-Json).restored))) {
            throw "DOOM 3 profile recovery unconfirmed. Keep both versions in $directory."
        }
        $review = Join-Path $directory 'hdr-region/artifact-lifecycle.json'
        if ((Test-Path -LiteralPath $review) -and
            (Get-Content -LiteralPath $review -Raw | ConvertFrom-Json).status -notin @('Passed','Failed')) {
            throw "DOOM 3 protected DDA review awaits recovery at $directory."
        }
        Complete-TestOutput $directory -Outcome $outcome
        $state = Get-Content -LiteralPath (Join-Path $directory 'artifact-lifecycle.json') -Raw | ConvertFrom-Json
        if ($state.status -ne $outcome -or $state.cleanupErrors.Count) { throw "Cleanup incomplete at $directory" }
    }
} finally {
    $env:TEMP, $env:TMP, $env:TMPDIR = $previous
}
