# Only for reviewed, disposable x86 builds extracted under tmp/cross-api/legacy/games.
# Process-local profile paths cannot contain registry writes or Windows Known Folder APIs.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$GameExe,
    [string]$GameRoot,
    [string[]]$GameArguments = @(),
    [string[]]$MutableFile = @(),
    [Parameter(Mandatory)][ValidateSet('ddraw','dx2','dx6','dx7','dx8','dx8.1','glide2')][string]$LegacyApi,
    [Parameter(Mandatory)][ValidateSet('dx9','dx11','dx12','vk')][string]$Api,
    [Parameter(Mandatory)][ValidateSet('dgVoodoo','d3d8to9','DXVK')][string]$Adapter,
    [Parameter(Mandatory)][string]$AdapterDirectory,
    [string]$AdapterConfig,
    [string[]]$RequireModule = @(),
    [switch]$AdapterOnly,
    [string]$CandidateDirectory,
    [string]$ReShadeBridgeDirectory,
    [string]$OfficialCarrierDirectory,
    [switch]$NoVulkanWSI,
    [switch]$NoWglProxy,
    [string]$CarrierReShadeIni,
    [ValidateSet('Follow','Borderless')][string]$FullscreenMode = 'Follow',
    [switch]$ProcessDpiAware,
    [switch]$UpgradeD3D9,
    [ValidateRange(0,2)][int]$SourceDepthDX9 = 0,
    [string]$DxvkCacheFrom,
    [ValidateRange(0,300)][int]$WarmupSeconds = 3,
    [ValidateRange(0,900)][int]$CaptureSeconds = 0,
    [ValidateRange(10,1800)][int]$TimeoutSeconds = 45,
    [string]$HdrRegionDll,
    [switch]$CaptureWindow,
    [string]$OutputDirectory,
    [string]$Python,
    [switch]$PortableVerified,
    [switch]$Preflight,
    [switch]$StageOnly,
    [switch]$UnrealTournamentDemo,
    [ValidateRange(0,2147483647)][int]$ExpectedCloseStatus = 0
)
$ErrorActionPreference = 'Stop'
$root = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
. (Join-Path $PSScriptRoot 'resolve-python.ps1')
. (Join-Path $PSScriptRoot 'normal-context.ps1')
. (Join-Path $root 'tests/test-support.ps1')
. (Join-Path $root 'tools/project-paths.ps1')
. (Join-Path $root 'tools/reshade-package/bridge-rules.ps1')
. (Join-Path $root 'tools/reshade-package/official.ps1')
. (Join-Path $root 'tests/cross_api/legacy-pipeline.ps1')
$previous = @($env:TEMP, $env:TMP, $env:TMPDIR)
try {
    if ($Preflight -and $StageOnly) { throw 'Select Preflight or StageOnly.' }
    if (!$Preflight -and !$StageOnly -and !$PortableVerified) {
        throw 'Review this game build for registry and user-folder writes before using -PortableVerified.'
    }
    if ($AdapterOnly -and ($CandidateDirectory -or $ReShadeBridgeDirectory -or $OfficialCarrierDirectory -or $CarrierReShadeIni -or
                          $CaptureSeconds -or $PSBoundParameters.ContainsKey('FullscreenMode'))) {
        throw 'AdapterOnly does not use Bridge, ReShade or Carrier inputs.'
    }
    if (!$AdapterOnly -and !$CandidateDirectory) { throw 'Supply CandidateDirectory or use AdapterOnly.' }
    if ($SourceDepthDX9 -and ($AdapterOnly -or $Api -ne 'dx9')) {
        throw 'SourceDepthDX9 requires a DX9 Bridge host.'
    }
    if ($UpgradeD3D9 -and ($AdapterOnly -or $Api -ne 'dx9' -or $Adapter -ne 'd3d8to9')) {
        throw 'UpgradeD3D9 requires the d3d8to9 route and a DX9 Bridge host.'
    }
    $temp = Resolve-NrNexusLauncherTemp $root
    $env:TEMP = $env:TMP = $env:TMPDIR = $temp
    $Python = Resolve-NrNexusPython -RequestedPath $Python -RepositoryRoot $root
    $PSBoundParameters['Python'] = $Python
    if (!$Preflight -and !$StageOnly) {
        $relayed = Invoke-NormalGameTestContext -EntryScript $PSCommandPath -Parameters $PSBoundParameters -Python $Python
        if ($null -ne $relayed) { exit $relayed }
    }
    if (!$OutputDirectory) { $OutputDirectory = "tmp/cross-api/legacy/runs/$([guid]::NewGuid().ToString('N'))" }
    $OutputDirectory = Resolve-NexusProjectPath -Root $root -Path $OutputDirectory
    $files = Get-LegacyAdapterInputs -Architecture x86 -LegacyApi $LegacyApi -Api $Api -Adapter $Adapter -AdapterDirectory $AdapterDirectory -AdapterConfig $AdapterConfig
    $request = [ordered]@{
        exe=$GameExe; root=$GameRoot; arguments=$GameArguments; mutable=$MutableFile; legacy=$LegacyApi.ToLowerInvariant()
        api=$Api.ToLowerInvariant(); adapter=$Adapter; adapter_files=$files; require=$RequireModule; only=[bool]$AdapterOnly
        candidate=$CandidateDirectory; stage=$ReShadeBridgeDirectory; ini=$CarrierReShadeIni; mode=$FullscreenMode.ToLowerInvariant()
        process_dpi_aware=[bool]$ProcessDpiAware; upgrade_d3d9=[bool]$UpgradeD3D9
        warmup=$WarmupSeconds; seconds=$CaptureSeconds; timeout=$TimeoutSeconds; region=$HdrRegionDll; output=$OutputDirectory
        stage_only=[bool]$StageOnly; verified=[bool]$PortableVerified; capture_window=[bool]$CaptureWindow
    }
    if ($SourceDepthDX9) { $request.source_depth_dx9 = $SourceDepthDX9 }
    if ($PSBoundParameters.ContainsKey('ExpectedCloseStatus')) { $request.expected_close_status = $ExpectedCloseStatus }
    if ($OfficialCarrierDirectory) { $request.official_carrier = $OfficialCarrierDirectory }
    $officialVk = !$AdapterOnly -and $Api -eq 'vk' -and $ReShadeBridgeDirectory -and
        (Test-OfficialReShadeLayout ([IO.Path]::GetFullPath($ReShadeBridgeDirectory,$root)))
    if ($NoVulkanWSI) {
        if (!$officialVk) { throw 'NoVulkanWSI requires an official Vulkan source host.' }
        $request.no_vulkan_wsi = $true
    } elseif ($officialVk) {
        . (Join-Path $root 'tests/cross_api/bridge-components.ps1')
        $request.vulkan_wsi = Get-TestBridgeSourceComponent $CandidateDirectory 32 VulkanWSI -Offline:($Preflight -or $StageOnly)
    }
    $earlyCds = $officialVk -and $Adapter -eq 'DXVK' -and $FullscreenMode -eq 'Borderless'
    if ($NoWglProxy) {
        if (!$earlyCds) { throw 'NoWglProxy requires an official borderless DXVK test.' }
        $request.no_wgl_proxy = $true
    } elseif ($earlyCds) {
        . (Join-Path $root 'tests/cross_api/bridge-components.ps1')
        $request.wgl_component = Get-TestBridgeSourceComponent $CandidateDirectory 32 WGL
    }
    if ($DxvkCacheFrom) { $request.dxvk_cache_from = Resolve-NexusProjectPath -Root $root -Path $DxvkCacheFrom }
    if ($UnrealTournamentDemo) { $request.unreal_tournament_demo = $true }
    $arguments = @('-B',(Join-Path $PSScriptRoot 'legacy_portable.py'),'--request',($request | ConvertTo-Json -Depth 6 -Compress))
    $json = & $Python @arguments --plan
    if ($LASTEXITCODE -ne 0) { throw 'Portable game input verification failed.' }
    $plan = $json | ConvertFrom-Json -DateKind String
    if ($plan.request.output -ine $OutputDirectory) { throw 'Output identity mismatch.' }
    if (!$AdapterOnly) {
        foreach ($receipt in $plan.hosts) { Assert-TestReShadeHost -Receipt $receipt -RequireBridge }
        $backend = Get-Item -LiteralPath (Join-Path ([IO.Path]::GetFullPath($CandidateDirectory,$root)) 'renodx-dlss5.addon64')
        if ($plan.bridge.version -cne $backend.VersionInfo.ProductVersion) { throw 'Bridge and backend versions differ.' }
    }
    if ($Preflight) { $json; return }
    $directory = Initialize-TestOutput $OutputDirectory
    $outcome = 'Failed'
    try {
        Write-Host "Portable legacy $LegacyApi / $Adapter / $Api at $directory"
        [IO.File]::WriteAllText((Join-Path $directory 'inputs.json'), $json)
        foreach ($item in $plan.links) {
            $target = Join-Path $directory $item.relative
            if ($item.role -in 'config','dxvk-cache','exclusive-read-asset') {
                Register-TestDisposable $directory $target "portable-game-$($item.role)"
                [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($target))
                # Create private configuration/cache or a reviewed exclusive-read
                # game asset without changing the original or copying its attributes.
                $reader = [IO.File]::OpenRead($item.source)
                try {
                    $writer = [IO.File]::Open($target, 'CreateNew', 'Write', 'None')
                    try { $reader.CopyTo($writer) } finally { $writer.Dispose() }
                } finally { $reader.Dispose() }
            } else {
                Add-TestReadOnlyInputLink $directory $item.source $target -SharedFixtureRoot $env:NR_NEXUS_NGX_RUNTIME_DIR
            }
        }
        if (!$CaptureWindow -and !$HdrRegionDll) {
            foreach ($index in 0..2) { Register-TestDisposable $directory (Join-Path $directory "frame-$index.png") 'portable-frame' }
        }
        if ($CaptureSeconds) { $global:NexusTestOutputs[$directory].retainedPaths += 'carrier-capture/presentmon.npm1' }
        $fixture = if ($AdapterOnly) { [IO.Path]::GetFileName($GameExe) } else { 'NR-Nexus-Carrier/nexus-carrier.exe' }
        Register-TestFixtureExecutable $directory (Join-Path $plan.cwd $fixture)
        & $Python @arguments
        if ($LASTEXITCODE -ne 0) { throw "Portable game test failed. Evidence at $directory" }
        $outcome = 'Passed'
    } finally {
        foreach ($pair in @(@('launch.json','exit.json'), @('collecting.json','collectors-stopped.json'))) {
            if ((Test-Path -LiteralPath (Join-Path $directory $pair[0])) -and
                !(Test-Path -LiteralPath (Join-Path $directory $pair[1]))) {
                throw "Unconfirmed shutdown, retaining inputs for recovery at $directory"
            }
        }
        $region = Join-Path $directory 'hdr-region/artifact-lifecycle.json'
        if ($HdrRegionDll -and (Test-Path -LiteralPath $region -PathType Leaf) -and
            (Get-Content -LiteralPath $region -Raw | ConvertFrom-Json).status -notin @('Passed','Failed')) {
            throw "Region capture recovery incomplete at $directory"
        }
        Complete-TestOutput $directory -Outcome $outcome
        $state = Get-Content -LiteralPath (Join-Path $directory 'artifact-lifecycle.json') -Raw | ConvertFrom-Json
        if ($state.status -ne $outcome -or $state.cleanupErrors.Count) { throw "Input cleanup incomplete at $directory" }
    }
} finally {
    $env:TEMP, $env:TMP, $env:TMPDIR = $previous
}
