[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Game,
    [string]$Scene = 'window',
    [string]$SaveName,
    [string]$CandidateDirectory,
    [switch]$Carrier,
    [string]$BridgeRoot,
    [switch]$RecoverBridge,
    [switch]$Windowed,
    [switch]$Fullscreen,
    [switch]$Borderless,
    [int]$Width = 0,
    [int]$Height = 0,
    [switch]$CompleteBenchmark,
    [switch]$CrysisFloatExceptionsOff,
    [switch]$CrysisWin8Compatibility,
    [ValidateSet('WIN8RTM','VISTASP2')][string]$CrysisCompatibility,
    [string]$ExternalAddonPath,
    [ValidateSet('amd-fsr','streamline')][string]$Bg3ExternalFgBackend,
    [string]$ReferenceDirectory,
    [switch]$BridgeCurseFsr2,
    [ValidateSet('auto','controller','keyboard')][string]$InputMode = 'auto',
    [string]$ControllerPath,
    [string[]]$LaunchArgument,
    [string]$CaptureScript,
    [string]$HdrRegionDll,
    [ValidateSet('srgb','pq')][string]$NativeCaptureEncoding,
    [switch]$NativeGameControl,
    [ValidateRange(0,360)][int]$CaptureSeconds = 0,
    [string]$OutputRoot,
    [string]$Python,
    [switch]$Preflight,
    [ValidatePattern('^(?:0[xX][0-9a-fA-F]{1,8}|[0-9]{1,10})$')][string]$TestAffinityMask,
    [ValidateSet('common','mixed')][string]$Jc2SizeSyntax,
    [switch]$PortalNoMSAA,
    [switch]$Jc2LongExit
)
$ErrorActionPreference = 'Stop'
if ($CrysisWin8Compatibility) {
    if ($CrysisCompatibility) { throw 'Choose only one Crysis compatibility setting.' }
    $CrysisCompatibility = 'WIN8RTM'
}
if ($CrysisCompatibility -and $env:__COMPAT_LAYER) { throw 'Cannot replace an existing __COMPAT_LAYER.' }
if (([int]$Windowed.IsPresent + [int]$Fullscreen.IsPresent + [int]$Borderless.IsPresent) -gt 1) {
    throw 'Choose only one of -Windowed, -Fullscreen, -Borderless.'
}
if ($Jc2SizeSyntax -and ($RecoverBridge -or $Game -ne 'just-cause-2' -or !$Width -or !$Height -or !($Windowed -or $Fullscreen -or $Borderless))) {
    throw 'Jc2SizeSyntax requires a new JC2 launch with a display mode, width and height.'
}
if (($Width -or $Height) -and ($Width -lt 320 -or $Width -gt 16384 -or $Height -lt 200 -or $Height -gt 16384)) {
    throw 'Specify both -Width (320..16384) and -Height (200..16384).'
}
$root = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
. (Join-Path $PSScriptRoot 'resolve-python.ps1')
. (Join-Path $PSScriptRoot 'normal-context.ps1')
$previous = @($env:TEMP, $env:TMP, $env:TMPDIR)
try {
    $temp = Resolve-NrNexusLauncherTemp $root
    $env:TEMP = $env:TMP = $env:TMPDIR = $temp
    $Python = Resolve-NrNexusPython -RequestedPath $Python -RepositoryRoot $root
    $PSBoundParameters['Python'] = $Python
    $relayed = Invoke-NormalGameTestContext -EntryScript $PSCommandPath -Parameters $PSBoundParameters -Python $Python
    if ($null -ne $relayed) { exit $relayed }

    $arguments = @('-B', (Join-Path $PSScriptRoot 'steam_game.py'), '--game', $Game, '--scene', $Scene)
    if ($SaveName) { $arguments += @('--save-name', $SaveName) }
    if ($OutputRoot) { $arguments += @('--output-root', $OutputRoot) }
    if ($CandidateDirectory) { $arguments += @('--candidate-dir', $CandidateDirectory) }
    if ($Carrier) { $arguments += '--carrier' }
    if ($BridgeRoot) { $arguments += @('--bridge-root', $BridgeRoot) }
    if ($RecoverBridge) { $arguments += '--recover-bridge' }
    if ($Windowed) { $arguments += '--windowed' }
    if ($Fullscreen) { $arguments += '--fullscreen' }
    if ($Borderless) { $arguments += '--borderless' }
    if ($Width) { $arguments += @('--width', "$Width", '--height', "$Height") }
    if ($CompleteBenchmark) { $arguments += '--complete-benchmark' }
    if ($CrysisFloatExceptionsOff) { $arguments += '--crysis-float-exceptions-off' }
    if ($CrysisCompatibility) { $arguments += @('--crysis-compatibility', $CrysisCompatibility.ToUpperInvariant()) }
    if ($PSBoundParameters.ContainsKey('TestAffinityMask')) { $arguments += @('--test-affinity-mask', $TestAffinityMask) }
    if ($PortalNoMSAA) { $arguments += '--portal-no-msaa' }
    if ($Jc2LongExit) { $arguments += '--jc2-long-exit' }
    if ($Jc2SizeSyntax) { $arguments += @('--jc2-size-syntax', $Jc2SizeSyntax.ToLowerInvariant()) }
    if ($ExternalAddonPath) { $arguments += @('--external-addon-path', $ExternalAddonPath) }
    if ($Bg3ExternalFgBackend) { $arguments += @('--bg3-external-fg-backend', $Bg3ExternalFgBackend) }
    if ($ReferenceDirectory) { $arguments += @('--reference-dir', $ReferenceDirectory) }
    if ($BridgeCurseFsr2) { $arguments += '--bridge-curse-fsr2' }
    $arguments += @('--input-mode', $InputMode)
    if ($ControllerPath) { $arguments += @('--controller-path', $ControllerPath) }
    foreach ($argument in $LaunchArgument) { $arguments += "--launch-arg=$argument" }
    if ($CaptureScript) { $arguments += @('--capture-script', $CaptureScript) }
    if ($HdrRegionDll) { $arguments += @('--hdr-region-dll', $HdrRegionDll) }
    if ($NativeCaptureEncoding) { $arguments += @('--native-capture-encoding', $NativeCaptureEncoding) }
    if ($NativeGameControl) { $arguments += '--native-game-control' }
    if ($CaptureSeconds) { $arguments += @('--capture-seconds', "$CaptureSeconds") }
    if ($Preflight) { $arguments += '--preflight' }
    & $Python @arguments
    exit $LASTEXITCODE
} finally {
    $env:TEMP, $env:TMP, $env:TMPDIR = $previous
}
