[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$GameDirectory,
    [Parameter(Mandatory)][ValidateSet('x86','x64')][string]$Architecture,
    [ValidateRange(320,16384)][int]$Width = 1280,
    [ValidateRange(200,16384)][int]$Height = 720,
    [ValidateSet('Windowed','DesktopFullscreen','Fullscreen')][string]$DisplayMode = 'Windowed',
    [ValidateSet('Follow','Borderless','Auto')][string]$FullscreenMode,
    [switch]$ProcessDpiAware,
    [ValidateRange(1,100)][int]$BenchmarkRuns = 3,
    [ValidateRange(0,1000000)][int]$BenchmarkPackets = 0,
    [ValidateSet('on','off')][string]$VSync = 'off',
    [switch]$Realtime,
    [ValidateRange(0,2147483647)][int]$SourceFps = 0,
    [ValidateRange(20,3600)][int]$TimeoutSeconds = 180,
    [switch]$Native,
    [string]$CandidateDirectory,
    [string]$CarrierReShadeIni,
    [switch]$BridgeSupport,
    [ValidateRange(0,2)][int]$SourceDepthGL = 0,
    [string]$ReShadeBridgeDirectory,
    [string]$OfficialCarrierDirectory,
    [switch]$NoWglProxy,
    [switch]$BridgeStats,
    [switch]$CaptureWindow,
    [string]$HdrRegionDll,
    [ValidateRange(0,900)][int]$CaptureSeconds = 0,
    [string[]]$HotSettings = @(),
    [switch]$ObserveRebind,
    [switch]$Reflex,
    [string]$OutputDirectory,
    [string]$Python,
    [switch]$Preflight,
    [ValidateSet('WGL','SDL')][string]$VideoBackend = 'WGL'
)
$ErrorActionPreference = 'Stop'
$root = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
. (Join-Path $PSScriptRoot 'resolve-python.ps1')
. (Join-Path $PSScriptRoot 'normal-context.ps1')
. (Join-Path $root 'tests/test-support.ps1')
. (Join-Path $root 'tools/project-paths.ps1')
. (Join-Path $root 'tools/reshade-package/bridge-rules.ps1')
. (Join-Path $root 'tools/reshade-package/official.ps1')
$previous = @($env:TEMP, $env:TMP, $env:TMPDIR)
try {
    $temp = Resolve-NrNexusLauncherTemp $root
    $env:TEMP = $env:TMP = $env:TMPDIR = $temp
    $Python = Resolve-NrNexusPython -RequestedPath $Python -RepositoryRoot $root
    $PSBoundParameters['Python'] = $Python
    if (!$Preflight) {
        $relayed = Invoke-NormalGameTestContext -EntryScript $PSCommandPath -Parameters $PSBoundParameters -Python $Python
        if ($null -ne $relayed) { exit $relayed }
    }

    if ($Realtime -and !$PSBoundParameters.ContainsKey('BenchmarkRuns')) { $BenchmarkRuns = 1 }
    if (!$OutputDirectory) {
        $name = (Get-Date -Format 'yyyyMMdd-HHmmss-fff') + '-' + [guid]::NewGuid().ToString('N').Substring(0,8)
        $OutputDirectory = "tmp/cross-api/xonotic/$name"
    }
    $OutputDirectory = Resolve-NexusProjectPath -Root $root -Path $OutputDirectory
    $tmpRoot = (Join-Path $root 'tmp') + [IO.Path]::DirectorySeparatorChar
    if (!$OutputDirectory.StartsWith($tmpRoot, [StringComparison]::OrdinalIgnoreCase) -or
        (Test-Path -LiteralPath $OutputDirectory)) {
        throw 'Choose a new Xonotic output directory below this project tmp/.'
    }
    $arguments = @('-B', (Join-Path $PSScriptRoot 'xonotic.py'), '--game', $GameDirectory,
                   '--video-backend', $VideoBackend.ToLowerInvariant(),
                   '--architecture', $Architecture.ToLowerInvariant(), '--width', "$Width", '--height', "$Height",
                   '--display-mode', $DisplayMode.ToLowerInvariant(),
                   '--output', $OutputDirectory, '--source-fps', "$SourceFps",
                   '--vsync', $VSync.ToLowerInvariant(), '--capture-seconds', "$CaptureSeconds",
                   '--runs', "$BenchmarkRuns", '--packets', "$BenchmarkPackets", '--timeout', "$TimeoutSeconds")
    if ($Realtime) { $arguments += '--realtime' }
    if ($FullscreenMode) { $arguments += @('--fullscreen-mode', $FullscreenMode.ToLowerInvariant()) }
    if ($ProcessDpiAware) {
        Write-Warning 'Experimental HIGHDPIAWARE on the game launch. Child processes, including Carrier, may inherit this compatibility mode.'
        $arguments += '--process-dpi-aware'
    }
    if ($HdrRegionDll) { $arguments += @('--hdr-region-dll', $HdrRegionDll) }
    if ($Reflex) { $arguments += '--reflex' }
    foreach ($change in $HotSettings) { $arguments += @('--hot-setting', $change) }
    if ($ObserveRebind) { $arguments += '--observe-rebind' }
    if ($DisplayMode -ieq 'DesktopFullscreen' -and
        ($PSBoundParameters.ContainsKey('Width') -or $PSBoundParameters.ContainsKey('Height'))) {
        Write-Warning 'DesktopFullscreen uses the initial desktop resolution. Use Fullscreen to request a specific video mode.'
    }
    if (!$Realtime -and $VSync -ieq 'on') {
        Write-Warning "Xonotic $VideoBackend requests VSync off during timedemo. Use -Realtime for the on/off comparison."
    }
    if ($Native) { $arguments += '--native' }
    if ($CandidateDirectory) { $arguments += @('--candidate', $CandidateDirectory) }
    if ($CarrierReShadeIni) { $arguments += @('--ini', $CarrierReShadeIni) }
    if ($ReShadeBridgeDirectory) {
        $BridgeSupport = $true
        $arguments += @('--reshade-bridge-directory', [IO.Path]::GetFullPath($ReShadeBridgeDirectory, $root))
    }
    if ($OfficialCarrierDirectory) {
        $arguments += @('--official-carrier-directory', [IO.Path]::GetFullPath($OfficialCarrierDirectory, $root))
    }
    $stockSource = !$Native -and $ReShadeBridgeDirectory -and
        (Test-OfficialReShadeLayout ([IO.Path]::GetFullPath($ReShadeBridgeDirectory,$root)))
    if ($NoWglProxy) {
        if (!$stockSource) { throw 'NoWglProxy requires an official OpenGL source host.' }
        $arguments += '--no-wgl-proxy'
    } elseif ($stockSource) {
        . (Join-Path $root 'tests/cross_api/bridge-components.ps1')
        $bits = if ($Architecture -eq 'x86') { 32 } else { 64 }
        $component = Get-TestBridgeSourceComponent $CandidateDirectory $bits WGL
        $arguments += @('--wgl-component', ($component | ConvertTo-Json -Depth 4 -Compress))
    }
    if ($BridgeSupport) { $arguments += '--bridge-support' }
    if ($SourceDepthGL) { $arguments += @('--source-depth-gl', "$SourceDepthGL") }
    if ($BridgeStats) { $arguments += '--stats' }
    if ($CaptureWindow) { $arguments += '--capture' }

    $json = & $Python @arguments --plan
    if ($LASTEXITCODE -ne 0) { throw 'Xonotic input verification failed.' }
    $plan = $json | ConvertFrom-Json
    if ($plan.output_directory -ine $OutputDirectory) { throw 'Xonotic output changed during preflight.' }
    if (!$Native) {
        foreach ($receipt in $plan.hosts) {
            Assert-TestReShadeHost -Receipt $receipt -RequireBridge:$BridgeSupport
        }
        $backend = Get-Item -LiteralPath (Join-Path $CandidateDirectory 'renodx-dlss5.addon64')
        if ($plan.bridge.version -cne $backend.VersionInfo.ProductVersion) {
            throw 'Bridge and backend versions do not match.'
        }
    }
    if ($Preflight) {
        $plan | ConvertTo-Json -Depth 8
        return
    }

    $directory = Initialize-TestOutput $OutputDirectory
    if ($CaptureSeconds) { $global:NexusTestOutputs[$directory].retainedPaths += 'carrier-capture/presentmon.npm1' }
    $outcome = 'Failed'
    try {
        Write-Host "Xonotic $Architecture $VideoBackend at $directory"
        [IO.File]::WriteAllText((Join-Path $directory 'inputs.json'), $json)
        foreach ($item in $plan.links) {
            Add-TestReadOnlyInputLink $directory $item.source (Join-Path $directory $item.relative) -SharedFixtureRoot $env:NR_NEXUS_NGX_RUNTIME_DIR
        }
        if (!$Native) {
            Register-TestFixtureExecutable $directory $plan.staging_executable
            Write-Host "Xonotic Carrier $($plan.staging_executable)"
        }
        & $Python @arguments
        if ($LASTEXITCODE -ne 0) { throw "Xonotic test failed. Evidence at $directory" }
        $outcome = 'Passed'
    } finally {
        # Never unlink live inputs after an interrupted launch or an unconfirmed exit.
        if ((Test-Path -LiteralPath (Join-Path $directory 'launch.json')) -and
            !(Test-Path -LiteralPath (Join-Path $directory 'exit.json'))) {
            throw "Xonotic shutdown unconfirmed. Keep protections and inputs at $directory for recovery."
        }
        $regionState = Join-Path $directory 'hdr-region/artifact-lifecycle.json'
        if ($HdrRegionDll -and (Test-Path -LiteralPath $regionState -PathType Leaf)) {
            $observation = Get-Content -LiteralPath $regionState -Raw | ConvertFrom-Json
            if ($observation.status -notin @('Passed','Failed')) {
                throw "Xonotic observation recovery unconfirmed. Keep protections and inputs at $directory."
            }
        }
        # The private profile was empty at launch. Never enumerate another run or the player's installation.
        foreach ($relative in @('user/key_0.d0si','user/key_0-public-fp.txt','user/lock','user/data/demos/nexus-keybench-short.dem',
                                'user/data/data/defaultMENUQC.cfg','user/data/data/defaultCSQC.cfg')) {
            $file = Join-Path $directory $relative
            if (Test-Path -LiteralPath $file -PathType Leaf) {
                Register-TestDisposable -Directory $directory -Path $file -Kind 'xonotic-profile'
            }
        }
        $cache = Join-Path $directory 'user/data/dlcache'
        if (Test-Path -LiteralPath $cache -PathType Container) {
            Assert-TestArtifactPath $cache
            foreach ($file in (Get-ChildItem -LiteralPath $cache -File -Filter 'csprogs.dat.*')) {
                if ($file.Name -cmatch '^csprogs\.dat\.[0-9]+\.[0-9]+$') {
                    Register-TestDisposable -Directory $directory -Path $file.FullName -Kind 'xonotic-cache'
                }
            }
        }
        Complete-TestOutput $directory -Outcome $outcome
        $state = Get-Content -LiteralPath (Join-Path $directory 'artifact-lifecycle.json') -Raw | ConvertFrom-Json
        if ($state.status -ne $outcome -or $state.cleanupErrors.Count) { throw "Input cleanup incomplete at $directory" }
    }
} finally {
    $env:TEMP, $env:TMP, $env:TMPDIR = $previous
}
