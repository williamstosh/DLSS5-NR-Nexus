[CmdletBinding()]
param(
    [ValidateSet('x86','x86-laa','x64')][string]$Architecture = 'x86',
    [ValidateSet('dx9','dx9ex','dx9on12','dx10','dx10.1','dx11','dx12','gl','vk')][string]$Api = 'dx11',
    [string]$OutputDirectory = (Join-Path $PSScriptRoot "../../tmp/cross-api/pipeline/$([guid]::NewGuid().ToString('N'))"),
    [string]$Fixture,
    [string]$ReShadeBridgeDirectory,
    [string]$OfficialCarrierDirectory,
    [switch]$NoVulkanWSI,
    [switch]$NoDx10Proxy,
    [switch]$NoWglProxy,
    [switch]$DevControl,
    [switch]$UpgradeD3D9,
    [ValidateRange(0,16)][int]$SourceMaxFrameLatency = 0,
    [switch]$SourceWindowed,
    [ValidateSet('Follow','Borderless')][string]$FullscreenMode,
    [switch]$Exclusive,
    [ValidateRange(1,16777215)][int]$ExclusiveAt,
    [ValidateRange(320,8192)][int]$ExclusiveWidth,
    [ValidateRange(128,8192)][int]$ExclusiveHeight,
    [ValidateRange(1,16777215)][int]$WindowedAt,
    [switch]$ModeProbe,
    [switch]$AutoResizeClient,
    [switch]$DpiUnaware,
    [switch]$PreserveSourceSize,
    [switch]$SourceBorderless,
    [switch]$UseStartupResizeStyle,
    [switch]$IdleProbe,
    [ValidateRange(1,16777215)][int]$RepositionAt,
    [ValidateSet('none','default','allowed','disallowed','application')][string]$VkFse,
    [ValidateRange(0,1)][int]$SourceSyncInterval = -1,
    [ValidateSet('10','10.0','10.1')][string]$Dx10FeatureLevel,
    [ValidateRange(1,2)][int]$SourceDepthDX9,
    [ValidateRange(1,2)][int]$SourceDepthGL,
    [ValidateRange(1,2)][int]$SourceDepthDX10,
    [ValidateRange(1,2)][int]$SourceDepthDX11,
    [switch]$DepthScene,
    [switch]$SceneFields,
    [ValidateRange(1,1000000)][int]$SceneCutAt,
    [switch]$EmbeddedFsr2,
    # -Api dx12 -EmbeddedFsr2 -SceneHud adds one offscreen status bar. Omit
    # -SceneHud on the same fixture for the original copy-only control.
    # Source pixels are in fsr2_hud_sample. For DEV -Reflex captures, inspect
    # capture/reflex.json scene_layers for actual handoffs and linked SDK use.
    [switch]$SceneHud,
    [ValidateSet('Unknown','Forward','Reversed')][string]$Fsr2DepthDirection,
    [ValidateSet('ReadOnly','Disjoint','Overlap')][string]$Fsr2ReceiptProbe,
    [switch]$SceneMotionSnorm,
    [switch]$DepthCamera,
    [switch]$MappedDepthCamera,
    [ValidateRange(0,1)][int]$CameraPhase = -1,
    [ValidateSet(1,2,4,8)][int]$DepthSamples,
    [switch]$DepthReversed,
    [switch]$DepthClearBeforePresent,
    [ValidateRange(0.0,1.0)][Nullable[double]]$DepthViewportMax,
    [switch]$DepthComplementary,
    [ValidateRange(1,1000000)][int]$DepthGapAt,
    [ValidateRange(1,1000000)][int]$DepthGapFrames,
    [ValidateSet('discard-view','discard-resource','swap-state','rewrite')][string]$DepthGapAction,
    [switch]$DevDepthDX10,
    [switch]$DevDepthDX11,
    [switch]$DevDepthDX11Gpu,
    [switch]$NoVulkanSemaphore,
    [ValidateSet('amd','nvidia')][string]$Vendor,
    [ValidateSet('on','off')][string]$VSync,
    [ValidateRange(0,16384)][int]$ClientWidth = 0,
    [ValidateRange(0,16384)][int]$ClientHeight = 0,
    [ValidateRange(0,1000000)][int]$ClientResizeAt = 0,
    [ValidateRange(0,1000000)][int]$ClientRestoreAt = 0,
    [ValidateRange(264,16384)][int]$ClientResizeWidth = 1600,
    [ValidateRange(64,16384)][int]$ClientResizeHeight = 900,
    [ValidateSet('sdr8','sdr10','scrgb','hdr10')][string]$Signal,
    [ValidateRange(0,1000000)][int]$MetadataChangeAt = 0,
    [ValidateRange(0,1000000)][int]$MetadataClearAt = 0,
    [switch]$NoMetadata,
    [string]$VisibleProbe,
    [ValidateRange(0,900)][int]$CaptureSeconds = 0,
    [string[]]$HotSettings = @(),
    [switch]$ObserveRebind,
    [ValidateRange(1,60000)][int]$WarmupFrames = 30,
    [switch]$Reflex,
    [ValidateRange(264,16384)][int]$Width = 1280,
    [ValidateRange(64,16384)][int]$Height = 720,
    [ValidateRange(0,1000)][int]$Fps = 60,
    [ValidateRange(2,3600)][int]$Seconds = 10,
    [ValidateRange(0,1000000)][int]$ResizeAt = 0,
    [ValidateRange(1,1000000)][int]$ResizeRestoreAt,
    [ValidateRange(0,1000000)][int]$SwitchAt = 0,
    [ValidateRange(0,1000000)][int]$AbruptAt = 0,
    [hashtable]$Settings = @{},
    [ValidatePattern('\A[\x20-\x7E]{1,95}\z')][string]$LearnedMotion,
    [ValidateSet('dx8','dx8.1','ddraw','dx7','glide2','glide3')][string]$LegacyApi,
    [ValidateSet('d3d8to9','dgVoodoo','DXVK')][string]$Adapter,
    [string]$AdapterDirectory,
    [string]$AdapterConfig,
    [ValidateSet('p8','rgb565','xrgb8888')][string]$Format,
    [ValidateSet('blt','flip')][string]$Present,
    [switch]$StageOnly,
    [ValidateSet('A','W')][string]$WglCdsProbe
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot '../test-support.ps1')
. (Join-Path $PSScriptRoot 'runtime.ps1')
$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../..'))
. (Join-Path $PSScriptRoot 'pipeline-display.ps1')
. (Join-Path $PSScriptRoot 'legacy-pipeline.ps1')

$Api = $Api.ToLowerInvariant()
$legacy = Get-LegacyPipelinePlan
$sourceApi = if ($legacy) { $legacy.receipt.source_api } else { $Api }
if ($IdleProbe -and ($sourceApi -ne 'dx11' -or !$ModeProbe -or !$DevControl -or $CaptureSeconds -or $VisibleProbe -or
        $Exclusive -or $ExclusiveAt -or $SwitchAt -or $ResizeAt -or $AbruptAt -or $RepositionAt -or $ClientResizeAt -or
        $legacy -or $MetadataChangeAt -or $MetadataClearAt -or $Seconds -lt 10 -or $Seconds -gt 120)) {
    throw 'IdleProbe requires a stable DX11 ModeProbe window with DEV diagnostics, 10-120 seconds and no other capture.'
}
$displayPlan = Get-PipelineDisplayPlan -BridgeSource -FixtureApi $sourceApi -ResetWidth $ExclusiveWidth -ResetHeight $ExclusiveHeight -Cds $WglCdsProbe -ReceiptProbe $Fsr2ReceiptProbe
if ($Seconds -gt 120 -and ($Exclusive -or $ExclusiveAt -or $WglCdsProbe -or $VkFse -eq 'application')) {
    throw 'Long memory trials cannot request exclusive mode or a desktop mode change.'
}
if ($legacy) {
    $displayPlan.foreground = $true
    $path = [IO.Path]::TrimEndingDirectorySeparator([IO.Path]::GetFullPath($OutputDirectory, $root))
    if ([IO.Path]::GetDirectoryName($path) -ine (Join-Path $root 'tmp/cross-api/pipeline')) {
        throw 'Use a new direct child of tmp/cross-api/pipeline for the foreground identity check.'
    }
}
if ($CameraPhase -ge 0 -and (!$DevControl -or !$Reflex -or !$DepthScene -or !$DepthCamera -or
        $sourceApi -ne 'dx11' -or $Architecture -ne 'x86' -or
        $Width -ne 960 -or $Height -ne 540 -or $Fps -ne 60 -or $CaptureSeconds -ne 12 -or
        $VisibleProbe -or $HotSettings.Count -or $DepthGapAt -or $ResizeAt -or $ClientResizeAt -or
        $StageOnly -or $ObserveRebind -or $legacy -or $SceneFields)) {
    throw 'CameraPhase requires a fixed 960x540 60 Hz x86 DX11 DEV depth camera and a 12 s Reflex capture.'
}
if ($StageOnly -and !$Fixture) { throw 'StageOnly requires an existing Fixture.' }
if (($VisibleProbe -or $CaptureSeconds) -and !$DevControl) { throw 'The observers require DEV frame diagnostics.' }
if ($Reflex -and !$CaptureSeconds) { throw 'Reflex requires a timed capture.' }
if ($HotSettings.Count -and (!$CaptureSeconds -or !$DevControl -or $StageOnly)) {
    throw 'HotSettings requires a timed DEV Carrier capture.'
}
if ($ObserveRebind -and (!$HotSettings.Count -or $Reflex)) {
    throw 'ObserveRebind requires HotSettings and a separate Reflex run.'
}
if ($SourceMaxFrameLatency -and $Api -notin 'dx10','dx10.1','dx11') { throw 'SourceMaxFrameLatency requires DX10 or DX11.' }
if (($SourceWindowed -or $SourceSyncInterval -ge 0) -and $Api -in 'gl','vk') { throw 'Direct3D source controls require a Direct3D API.' }
if ($SwitchAt -and ($SwitchAt -lt 2 -or $CaptureSeconds -or $VisibleProbe -or $AbruptAt)) {
    throw 'The double-window fixture needs five complete phases without a single-window observer.'
}
if ($CaptureSeconds -and $Seconds -lt ($CaptureSeconds + 6)) { throw 'Allow time for carrier startup and observer teardown.' }
if (!$StageOnly -and ($CaptureSeconds -or $VisibleProbe -or $displayPlan.foreground)) {
    . (Join-Path $root 'tools/game-test/resolve-python.ps1')
    $python = Resolve-NrNexusPython -RepositoryRoot $root
}
$hotArgs = @()
foreach ($change in $HotSettings) { $hotArgs += @('--hot-setting', $change) }
if ($hotArgs.Count) {
    & $python -B (Join-Path $root 'tools/game-test/carrier_capture.py') --validate-hot-settings --seconds $CaptureSeconds @hotArgs
    if ($LASTEXITCODE) { throw 'Invalid DEV hot setting schedule.' }
}
$arch32 = $Architecture -ne 'x64'
$bits = if ($arch32) { 32 } else { 64 }
$build = Join-Path $root $(if ($DevControl) { 'build/dev-control/Release' } else { 'build/Release' })
if (-not $Fixture) {
    $buildSource = @{
        Architecture = $(if ($arch32) {'x86'} else {'x64'})
        LargeAddressAware = $Architecture -eq 'x86-laa'
        VulkanSceneFields = $SceneFields -and $sourceApi -eq 'vk'
        VulkanDepthCamera = $DepthCamera -and $sourceApi -eq 'vk'
    }
    $Fixture = & (Join-Path $PSScriptRoot 'source_build.ps1') @buildSource
}
$fixturePath = (Resolve-Path -LiteralPath $Fixture).Path
$pe = [IO.File]::ReadAllBytes($fixturePath)
$header = [BitConverter]::ToInt32($pe, 60)
if ([BitConverter]::ToUInt16($pe, $header+4) -ne $(if ($arch32) {0x14c} else {0x8664}) -or
    (($pe[$header+22] -band 32) -ne 0) -ne ($Architecture -ne 'x86')) { throw 'Wrong source machine type or LAA bit.' }
$addon = if ($arch32) { 'renodx-dlss5-bridge.addon32' } else { 'renodx-dlss5-bridge.addon64' }
$reshade = Join-Path $root '.local/reshade-package/stage'
$hosts = [ordered]@{}
$official = $false
if ($ReShadeBridgeDirectory -or $OfficialCarrierDirectory) {
    . (Join-Path $root 'tools/reshade-package/official.ps1')
}
if ($ReShadeBridgeDirectory) {
    $basePath = (Resolve-Path -LiteralPath $ReShadeBridgeDirectory).Path
    $official = Test-OfficialReShadeLayout $basePath
    if ($official) {
        $images = Get-OfficialReShadeInput $basePath
        if ($arch32) { $hosts.x86 = $images.x86 }
        if (!$arch32 -or !$OfficialCarrierDirectory) { $hosts.x64 = $images.x64 }
    }
}
if ($ReShadeBridgeDirectory -and !$official) {
    . (Join-Path $root 'tools/reshade-package/bridge-rules.ps1')
    $reshade = Join-Path $basePath 'stage'
    foreach ($hostBits in $(if (!$arch32) {'x64'} elseif ($OfficialCarrierDirectory) {'x86'} else {'x86','x64'})) {
        $staged = if ($hostBits -eq 'x86') { $reshade + '32' } else { $reshade }
        $receipt = Get-Content -LiteralPath (Join-Path $staged 'SOURCE.json') -Raw | ConvertFrom-Json
        Assert-BridgeReShadeRules -Receipt $receipt -RequireBridge -RequireVulkanMetadata:($Api -eq 'vk' -and $Signal -eq 'hdr10' -and !$NoMetadata)
        if ($receipt.architecture -cne $hostBits -or
            $receipt.dllSha256 -cne (Get-FileHash -LiteralPath (Join-Path $staged 'dxgi.dll')).Hash -or
            $receipt.buildLockSha256 -cne (Get-FileHash -LiteralPath (Join-Path $root 'host/reshade-build.lock.json')).Hash) {
            throw "Invalid bridge ReShade input for $hostBits."
        }
        if ($receipt.bridgeHdr.rule -cin 'bridge-hdr-metadata/3','bridge-hdr-metadata/4','bridge-hdr-metadata/5','bridge-hdr-metadata/6') {
            Assert-BridgeReShadeFullscreenImage -Rule $receipt.bridgeHdr.rule -Bytes ([IO.File]::ReadAllBytes((Join-Path $staged 'dxgi.dll')))
        }
        $hosts[$hostBits] = [ordered]@{ rule=$receipt.bridgeHdr.rule; dllSha256=$receipt.dllSha256
            receiptSha256=(Get-FileHash -LiteralPath (Join-Path $staged 'SOURCE.json')).Hash }
    }
}
if ($official) {
    $sourceImage = Join-Path $basePath "ReShade$bits.dll"
    $carrierImage = Join-Path $basePath 'ReShade64.dll'
    $layerManifest = Join-Path $basePath "ReShade$bits.json"
} else {
    $sourceHost = if ($arch32) { $reshade + '32' } else { $reshade }
    $sourceImage = Join-Path $sourceHost 'dxgi.dll'
    $carrierImage = Join-Path $reshade 'dxgi.dll'
    $layerManifest = Join-Path $sourceHost "Vulkan/ReShade$bits.json"
}
$proxy = switch -Regex ($Api) {
    '^dx9' { 'd3d9.dll' }
    '^gl'  { 'opengl32.dll' }
    '^vk'  { "layer/ReShade$bits.dll" }
    default { 'dxgi.dll' }
}
$hostHashes = @{}
if ($ReShadeBridgeDirectory) {
    $sourceReceipt = if ($arch32) { $hosts.x86 } else { $hosts.x64 }
    $hostHashes[$proxy] = $sourceReceipt.dllSha256
    if ($official -and $Api -eq 'vk') { $hostHashes["layer/ReShade$bits.json"] = $sourceReceipt.manifestSha256 }
    if (!$OfficialCarrierDirectory) { $hostHashes['NR-Nexus-Carrier/dxgi.dll'] = $hosts.x64.dllSha256 }
}
if ($OfficialCarrierDirectory) {
    $baseCarrier = (Resolve-Path -LiteralPath $OfficialCarrierDirectory).Path
    $hosts.carrier = (Get-OfficialReShadeInput $baseCarrier).x64
    $carrierImage = Join-Path $baseCarrier $hosts.carrier.dll
    $hostHashes['NR-Nexus-Carrier/dxgi.dll'] = $hosts.carrier.dllSha256
}
$wsi = $null
$companion = $null
$dx10 = $Api -in 'dx10','dx10.1'
$earlyCds = $legacy -and $Adapter -eq 'DXVK' -and $FullscreenMode -eq 'Borderless'
if ($NoVulkanWSI -and (!$official -or $Api -ne 'vk')) { throw 'NoVulkanWSI requires an official Vulkan source host.' }
if ($NoDx10Proxy -and (!$official -or !$dx10)) { throw 'NoDx10Proxy requires an official DX10 source host.' }
if ($NoWglProxy -and (!$official -or ($Api -ne 'gl' -and !$earlyCds))) { throw 'NoWglProxy requires official GL or borderless DXVK.' }
if ($WglCdsProbe -and !$official) { throw 'WglCdsProbe requires the verified official ReShade source host.' }
if ($official) {
    . (Join-Path $PSScriptRoot 'bridge-components.ps1')
    if ($Api -eq 'vk' -and !$NoVulkanWSI) {
        $wsi = Get-TestBridgeSourceComponent $build $bits VulkanWSI -DevControl $DevControl.IsPresent -Offline:$StageOnly
    }
    if ($dx10 -and !$NoDx10Proxy) {
        $companion = Get-TestBridgeSourceComponent $build $bits DX10 -DevControl $DevControl.IsPresent
    } elseif (($Api -eq 'gl' -or $earlyCds) -and !$NoWglProxy) {
        $companion = Get-TestBridgeSourceComponent $build $bits WGL -DevControl $DevControl.IsPresent
    }
    if ($wsi -and $companion -and $wsi.receiptSha256 -cne $companion.receiptSha256) {
        throw 'Bridge build changed during source component selection.'
    }
}
$directory = Initialize-TestOutput $OutputDirectory
$outcome = 'Failed'
try {
    if ($CaptureSeconds) { $global:NexusTestOutputs[$directory].retainedPaths += 'capture/presentmon.npm1' }
    if ($CameraPhase -ge 0) {
        $raw = 'capture/carrier_phases/planes.raw'
        Register-TestDisposable -Directory $directory -Path (Join-Path $directory $raw) -Kind 'camera-phase-planes'
    }
    $carrier = Join-Path $directory 'NR-Nexus-Carrier'
    $executable = Join-Path $directory 'source_app.exe'
    $backend = Join-Path $carrier 'nexus-carrier.exe'
    $paths = [ordered]@{
        'source_app.exe' = $fixturePath
        $proxy = $sourceImage
        $addon = Join-Path $build "bridge/$addon"
        'NR-Nexus-Carrier/nexus-carrier.exe' = Join-Path $build 'bridge/nexus-carrier.exe'
        'NR-Nexus-Carrier/dxgi.dll' = $carrierImage
        'NR-Nexus-Carrier/renodx-dlss5.addon64' = Join-Path $build 'renodx-dlss5.addon64'
    }
    $environment = @{ TEMP=$directory; TMP=$directory; TMPDIR=$directory; NR_NEXUS_BRIDGE_STATS='1' }
    if ($companion) {
        $paths[$companion.dll] = Join-Path $build "bridge/$($companion.relative)"
        $hostHashes[$companion.dll] = $companion.files[$companion.relative]
        $hostHashes[$addon] = $companion.files[$addon]
        $hostHashes['NR-Nexus-Carrier/nexus-carrier.exe'] = $companion.files['nexus-carrier.exe']
    }
    if ($legacy) {
        foreach ($item in $legacy.inputs.GetEnumerator()) { $paths.Add($item.Key, $item.Value) }
        if ($Adapter -eq 'DXVK') {
            $environment.DXVK_CONFIG_FILE = Join-Path $directory 'dxvk.conf'
            $environment.DXVK_STATE_CACHE_PATH = $directory
            $environment.DXVK_LOG_PATH = $directory
        }
    }
    if ($Api -eq 'vk') {
        $environment.VK_ADD_IMPLICIT_LAYER_PATH = Join-Path $directory 'layer'
        $paths["layer/ReShade$bits.json"] = $layerManifest
        if ($wsi) {
            $environment.VK_ADD_LAYER_PATH = Join-Path $directory $wsi.directory
            $environment.VK_LOADER_LAYERS_ENABLE = $wsi.enable
            foreach ($name in $wsi.dll,$wsi.manifest) {
                $relative = "$($wsi.directory)/$name"
                $paths[$relative] = Join-Path $build "bridge/$relative"
                $hostHashes[$relative] = $wsi.files[$relative]
            }
            $hostHashes[$addon] = $wsi.files[$addon]
            $hostHashes['NR-Nexus-Carrier/nexus-carrier.exe'] = $wsi.files['nexus-carrier.exe']
        }
    }
    foreach ($item in Get-ChildItem -LiteralPath (Join-Path $build 'NR-Nexus') -File -Recurse) {
        if ($item.Extension -notin '.dll','.exe','.dxil','.fatbin','.onnx','.bin','.dat','.json') { continue }
        $relative = [IO.Path]::GetRelativePath($build, $item.FullName).Replace('\','/')
        $paths["NR-Nexus-Carrier/$relative"] = $item.FullName
    }
    Add-BridgeRuntimeInputs $paths
    $nr = 'NR-Nexus-Carrier/NR-Nexus/nvngx_dlssnr.dll'
    if (!$paths.Contains($nr) -and $env:NR_NEXUS_NGX_RUNTIME_DIR) {
        $paths[$nr] = Join-Path $env:NR_NEXUS_NGX_RUNTIME_DIR 'nvngx_dlssnr.dll'
    }
    if ($Settings['NeuralUplift'] -and !$paths.Contains($nr)) {
        throw 'NR requires the configured NR_NEXUS_NGX_RUNTIME_DIR test input.'
    }
    $files = foreach ($entry in $paths.GetEnumerator()) {
        Add-TestReadOnlyInputLink $directory $entry.Value (Join-Path $directory $entry.Key) -SharedFixtureRoot $env:NR_NEXUS_NGX_RUNTIME_DIR
        $digest = (Get-FileHash -LiteralPath (Join-Path $directory $entry.Key)).Hash
        if ($hostHashes.ContainsKey($entry.Key) -and $digest -cne $hostHashes[$entry.Key]) {
            throw "Changed Bridge or ReShade input while staging: $($entry.Key)"
        }
        [ordered]@{ path=$entry.Key; sha256=$digest }
    }
    Register-TestFixtureExecutable $directory $backend
    $files | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $directory 'inputs.json')
    $base = @('[GENERAL]', 'NoReloadOnInit=1', 'PerformanceMode=1', '[OVERLAY]', 'ShowFPS=0',
              'ShowClock=0', 'ShowFrameTime=0', 'ShowSplash=0', 'TutorialProgress=4')
    $front = $base + @('[NR-Nexus-Bridge]', 'Enabled=1', "UpgradeD3D9=$([int]$UpgradeD3D9.IsPresent)") + $displayPlan.source
    if ($companion -and !$earlyCds) {
        $front += @('[PROXY]','EnableProxyLibrary=1',"ProxyLibrary=$($companion.dll)")
    }
    if ($companion -and !$dx10 -and $FullscreenMode -eq 'Borderless') {
        $front += @('[ADDON]',"LoadFromDllMain=$($companion.dll)")
    }
    $front | Set-Content -LiteralPath (Join-Path $directory 'ReShade.ini') -Encoding ascii
    $config = [ordered]@{ NeuralUplift=0; NRHookPoint=2; NRPasses=1; EnableHooks=1 }
    foreach ($key in $Settings.Keys) {
        if ($key -notmatch '^[A-Za-z0-9_]+$' -or [string]$Settings[$key] -notmatch '^[-+.0-9]+$') { throw 'Expected a numeric Nexus setting.' }
        $config[$key] = $Settings[$key]
    }
    $base + @('[RenoDX.DLSS5.Update]','AutoCheck=0','[RenoDX.DLSS5]') +
        @($config.GetEnumerator() | ForEach-Object { "$($_.Key)=$($_.Value)" }) |
        Set-Content -LiteralPath (Join-Path $carrier 'ReShade.ini') -Encoding ascii
    if ($LearnedMotion) {
        @('[SceneFeed]', "LearnedMotion=$LearnedMotion") |
            Add-Content -LiteralPath (Join-Path $carrier 'ReShade.ini') -Encoding ascii
    }
    $arguments = @('--api',$sourceApi,'--width',$Width,'--height',$Height,'--seconds',$Seconds,'--fps',$Fps,'--csv','source.csv')
    if ($legacy) { $arguments += $legacy.arguments }
    $arguments += $displayPlan.arguments
    if ($EmbeddedFsr2) { $arguments += '--embedded-fsr2' }
    if ($CameraPhase -ge 0) { $arguments += @('--camera-phase',$CameraPhase) }
    if ($IdleProbe) { $arguments += '--idle-probe' }
    if ($NoVulkanSemaphore) { $arguments += '--no-vk-semaphore' }
    if ($Vendor) { $arguments += @('--vendor', $Vendor) }
    if ($VSync) { $arguments += @('--vsync', $VSync.ToLowerInvariant()) }
    if ($ClientWidth -or $ClientHeight) { $arguments += @('--client-width',$ClientWidth,'--client-height',$ClientHeight) }
    if ($ClientResizeAt) {
        $arguments += @('--client-resize-at',$ClientResizeAt,'--client-resize-width',$ClientResizeWidth,
            '--client-resize-height',$ClientResizeHeight)
    }
    if ($ClientRestoreAt) { $arguments += @('--client-restore-at',$ClientRestoreAt) }
    if ($Signal) { $arguments += @('--signal',$Signal) }
    if ($MetadataChangeAt) { $arguments += @('--metadata-change-at',$MetadataChangeAt) }
    if ($MetadataClearAt) { $arguments += @('--metadata-clear-at',$MetadataClearAt) }
    if ($NoMetadata) { $arguments += '--no-metadata' }
    if ($ResizeAt) { $arguments += @('--resize-at',$ResizeAt,'--resize-width',960,'--resize-height',540) }
    if ($SwitchAt) { $arguments += @('--switch-at',$SwitchAt) }
    if ($AbruptAt) { $arguments += @('--abrupt-at',$AbruptAt) }
    $request = [ordered]@{ architecture=$Architecture; arguments=$arguments; configuration=$config; dev=[bool]$DevControl;
        fullscreen_mode=$FullscreenMode; hosts=$hosts; warmup_frames=$WarmupFrames; capture_seconds=$CaptureSeconds;
        source_ini_sha256=(Get-FileHash -LiteralPath (Join-Path $directory 'ReShade.ini')).Hash;
        carrier_ini_sha256=(Get-FileHash -LiteralPath (Join-Path $carrier 'ReShade.ini')).Hash }
    if ($LearnedMotion) { $request.learned_motion = $LearnedMotion }
    if ($legacy) { $request.legacy = $legacy.receipt }
    if ($wsi) { $request.vulkan_wsi = $wsi }
    if ($NoVulkanWSI) { $request.no_vulkan_wsi = $true }
    if ($companion) { $request.source_component = $companion }
    if ($NoDx10Proxy) { $request.no_dx10_proxy = $true }
    if ($displayPlan.dx10_feature_level) { $request.dx10_feature_level = $displayPlan.dx10_feature_level }
    if ($AutoResizeClient) { $request.auto_resize_client = $true }
    if ($DpiUnaware) { $request.dpi_unaware = $true }
    if ($PreserveSourceSize) { $request.preserve_source_size = $true }
    if ($SourceBorderless) { $request.source_borderless = $true }
    if ($UseStartupResizeStyle) { $request.use_startup_resize_style = $true }
    if ($ResizeRestoreAt) { $request.resize_restore_at = $ResizeRestoreAt }
    if ($NoWglProxy) { $request.no_wgl_proxy = $true }
    if ($WglCdsProbe) { $request.wgl_cds_probe = $WglCdsProbe.ToUpperInvariant() }
    if ($SourceDepthDX9) { $request.source_depth_dx9 = $SourceDepthDX9 }
    if ($SourceDepthGL) { $request.source_depth_gl = $SourceDepthGL }
    if ($SourceDepthDX10) { $request.source_depth_dx10 = $SourceDepthDX10 }
    if ($DevDepthDX10) { $request.dev_depth_dx10 = 'cpu' }
    if ($SourceDepthDX11) { $request.source_depth_dx11 = $SourceDepthDX11 }
    if ($EmbeddedFsr2) { $request.embedded_fsr2 = $true }
    if ($SceneHud) { $request.scene_hud = $true }
    if ($Fsr2ReceiptProbe) { $request.fsr2_receipt_probe = $Fsr2ReceiptProbe.ToLowerInvariant() }
    if ($SceneFields) { $request.scene_fields = Get-PipelineSceneName $sourceApi }
    if ($SceneFields -and $sourceApi -in 'dx10','dx10.1') { $request.scene_motion_format = 'R32G32_FLOAT' }
    if ($SceneMotionSnorm) { $request.scene_motion_format = 'R16G16B16A16_SNORM' }
    if ($DevDepthDX11 -or $DevDepthDX11Gpu) { $request.dev_depth_dx11 = $(if ($DevDepthDX11Gpu) { 'gpu' } else { 'cpu' }) }
    if ($hotArgs.Count) { $request.hot_settings = $HotSettings }
    if ($ObserveRebind) { $request.observe_rebind = $true }
    if ($StageOnly) { $request.stage_only = $true }
    $request | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $directory 'request.json')
    if ($StageOnly) {
        Write-Host "STATIC: validated and staged $($files.Count) inputs for $sourceApi to $Api."
        $outcome = 'Passed'
        return
    }
    $observer = {
        param($sourceProcess)
        $created = $sourceProcess.StartTime.ToFileTimeUtc()
        # Exclusive fixtures wait for foreground before device creation can load a layer.
        if ($VisibleProbe -or $CaptureSeconds -or $displayPlan.foreground) {
            & $python -B (Join-Path $root 'tests/cross_api/foreground.py') $executable $sourceProcess.Id $created > (Join-Path $directory 'foreground.json')
            if ($LASTEXITCODE) { throw 'Could not verify the source foreground for this observation.' }
        }
        if ($wsi) {
            $relative = "$($wsi.directory)/$($wsi.dll)"
            Save-TestBridgeModule $sourceProcess (Join-Path $directory $relative) $wsi.files[$relative] (Join-Path $directory 'vulkan-wsi.json')
        }
        if ($companion) {
            Save-TestBridgeModule $sourceProcess (Join-Path $directory $companion.dll) $companion.files[$companion.relative] (Join-Path $directory 'source-component.json')
        }
        if ($VisibleProbe) {
            $sample = & (Join-Path $root 'tests/cross_api/visible_probe.ps1') -Probe $VisibleProbe -RunDirectory $directory -SourcePid $sourceProcess.Id -SourceCreated $created -ReadyMs 10000
            $sample | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $directory 'visible.json')
        }
        if ($CaptureSeconds) {
            $captureArgs = @('-B',(Join-Path $root 'tools/game-test/carrier_capture.py'),'--source-pid',$sourceProcess.Id,
                '--source-created',$created,'--carrier',$backend,'--output',(Join-Path $directory 'capture'),
                '--seconds',$CaptureSeconds,'--warmup-frames',$WarmupFrames,'--timeout',25,'--dev','required')
            if ($Reflex) { $captureArgs += '--reflex' }
            if ($CameraPhase -ge 0) { $captureArgs += '--phase-sample' }
            if ($hotArgs.Count) { $captureArgs += $hotArgs }
            if ($ObserveRebind) { $captureArgs += '--observe-rebind' }
            & $python @captureArgs *> (Join-Path $directory 'collector.log')
            if ($LASTEXITCODE) { throw "Collector failed. See $directory/collector.log" }
        }
    }
    $expectedExit = if ($AbruptAt) { 90 } else { 0 }
    Invoke-TestProcess $executable $directory 'source' $arguments -TimeoutMilliseconds (($Seconds+40)*1000) -Environment $environment -DeferFailureCleanup -WhileRunning $observer -ExpectedExitCode $expectedExit
    $events = @(Get-Content -LiteralPath (Join-Path $directory 'source.stdout.log') | ConvertFrom-Json)
    $started = $events[0]
    if ($displayPlan.direct -or $VkFse -or 'window_view' -in $events.event) { Save-PipelineDisplayEvidence $events $directory }
    if ($started.event -ne 'started' -or ($AbruptAt -and
        ($events[-1].event -ne 'abrupt' -or $events[-1].frames -ne $AbruptAt))) { throw 'Missing fixture event.' }
    if ($legacy) { Assert-LegacyFixture $events $directory $bits }
    if ($sourceApi -eq 'dx10.1') {
        Assert-PipelineDx10FeatureLevel $started $displayPlan.dx10_feature_level
    }
    if ($DpiUnaware -and (!$started.dpi_unaware -or $started.system_dpi -le 96 -or
            $started.drawable_width -ne $Width -or $started.drawable_height -ne $Height -or
            $started.logical_client_width -ne $Width -or $started.logical_client_height -ne $Height -or
            $started.physical_client_width -le $Width -or $started.physical_client_height -le $Height)) {
        throw 'Missing smaller WGL drawable and larger physical client evidence.'
    }
    if ($SourceBorderless -and !$started.borderless) { throw 'Source did not start as a popup window.' }
    if ($AutoResizeClient) {
        Assert-PipelineAutoResize $events ([IO.File]::ReadLines((Join-Path $directory 'source.csv'))) $AbruptAt `
            $ResizeAt $ResizeRestoreAt $UseStartupResizeStyle.IsPresent
    }
    if ($EmbeddedFsr2) {
        Assert-PipelineFsr2Probes $events $SceneCutAt $Fsr2DepthDirection $Fsr2ReceiptProbe -SceneHud:$SceneHud
        $last = $events[-1]
        if (!$started.embedded_fsr2 -or $last.event -ne 'finished' -or !$last.fsr2_frames -or
            $last.fsr2_frames -ne $last.frames -or $last.fsr2_original -ne $last.frames -or $last.fsr2_changed) {
            throw 'The passive Bridge did not preserve the source fixture complete FSR2 output.'
        }
    }
    if ($SceneFields) { Assert-PipelineSceneFields $events $sourceApi $SceneMotionSnorm.IsPresent $SceneCutAt }
    if ($DepthScene) {
        Assert-PipelineDepthScene $events $DepthGapAt $DepthGapFrames $ResizeAt $DepthGapAction `
            $DepthClearBeforePresent.IsPresent $DepthViewportMax $DepthComplementary.IsPresent `
            $sourceApi $DepthSamples $DepthReversed.IsPresent $ResizeRestoreAt $DepthCamera.IsPresent $MappedDepthCamera.IsPresent
    }
    $sourceLog = Get-Content -LiteralPath (Join-Path $directory 'ReShade.log') -Raw
    $apiName = switch ($Api) { 'dx9ex' {'dx9'} 'dx9on12' {'dx9'} 'dx10.1' {'dx10'} 'gl' {'opengl'} 'vk' {'vulkan'} default {$Api} }
    $windows = @($started.hwnd)
    if ($SwitchAt) {
        $phases = @($events | Where-Object event -EQ 'phase')
        if (($phases.index -join ',') -ne '0,1,2,3,4' -or $events[-1].event -ne 'finished' -or
            $events[-1].frames -ne 5*$SwitchAt) { throw 'Incomplete window change sequence.' }
        $windows += @($phases[2].secondary, $phases[3].secondary)
        if ($windows -contains 0 -or $windows[1] -eq $windows[0] -or $windows[2] -eq $windows[0]) {
            throw 'Invalid window identities.'
        }
    }
    $matchesFound = [regex]::Matches($sourceLog,"NR-BRIDGE source_pid=$($started.pid) source_hwnd=(\d+) api=$apiName carrier_pid=(\d+) generation=(\d+) route=(\w+)")
    $minimum = if ($ResizeAt -or ($Api -eq 'vk' -and $MetadataClearAt)) { 2 } else { 1 }
    if ($ResizeRestoreAt -and (!$AbruptAt -or $ResizeRestoreAt -lt $AbruptAt)) { ++$minimum }
    if ($matchesFound.Count -lt $minimum) { throw "Missing matching carrier generation in $directory." }
    foreach ($match in $matchesFound) {
        if ([uint64]$match.Groups[1].Value -notin $windows) { throw 'Unrelated source window.' }
        $child = Get-Process -Id ([int]$match.Groups[2].Value) -ErrorAction SilentlyContinue
        if ($child -and $child.Path -eq $backend -and -not $child.WaitForExit(8000)) { throw 'Carrier survived its source.' }
    }
    if ($SwitchAt -and (($matchesFound | ForEach-Object { $_.Groups[1].Value }) -join ',') -ne
        (@($windows[0],$windows[1],$windows[2],$windows[0]) -join ',')) { throw 'Incorrect swap-chain ownership sequence.' }
    $outputLog = Get-Content -LiteralPath (Join-Path $carrier 'ReShade.log') -Raw
    if ($outputLog -notmatch 'Registered add-on "NR Nexus"' -or $outputLog -notmatch 'D3D12') { throw 'Missing real x64 add-on on D3D12.' }
    if ($official) {
        Assert-OfficialReShadeLoad $sourceReceipt $sourceLog (Join-Path $directory $proxy) $executable
    }
    if ($official -or $OfficialCarrierDirectory) {
        $carrierReceipt = if ($OfficialCarrierDirectory) { $hosts.carrier } else { $hosts.x64 }
        Assert-OfficialReShadeLoad $carrierReceipt $outputLog (Join-Path $carrier 'dxgi.dll') $backend
    }
    if ($companion -and $Api -eq 'gl') {
        $covered = $false
        if ($CaptureSeconds -and $matchesFound.Count -eq 1 -and !$AbruptAt) {
            $observation = Get-Content -LiteralPath (Join-Path $directory 'capture/capture.json') -Raw | ConvertFrom-Json
            $covered = $observation.presentmon.PSObject.Properties['hardware'] -and $observation.presentmon.hardware -gt 0 -and
                $observation.session.generation -eq [uint64]$matchesFound[0].Groups[3].Value -and
                @($events | Where-Object { $_.event -eq 'window_view' -and $_.monitor_filled -and $_.foreground }).Count -gt 0
        }
        $result = Get-TestWglEvidence $sourceLog $matchesFound[0].Groups[3].Value ($FullscreenMode -eq 'Borderless') $covered
        if ($WglCdsProbe) {
            $target = Get-Content -LiteralPath (Join-Path $directory 'foreground.json') -Raw | ConvertFrom-Json
            $module = Get-Content -LiteralPath (Join-Path $directory 'source-component.json') -Raw | ConvertFrom-Json
            if (!$result.cds_installed -or $target.pid -ne $started.pid -or $target.hwnd -ne $started.hwnd -or
                $module.pid -ne $target.pid -or $module.created -ne $target.created) { throw 'WGL display probe identity mismatch.' }
            $result.cds = Get-PipelineWglCds $events $sourceLog $WglCdsProbe.ToUpperInvariant()
        }
        $result | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $directory 'wgl-proxy.json')
    }
    $records = $null
    if ($DevControl) {
        $records = Get-Content -LiteralPath (Join-Path $carrier 'NR-Nexus-Bridge.jsonl') | ConvertFrom-Json |
            Where-Object source_pid -EQ $started.pid
        $resizeFrames = @()
        $checkDxgiMetadata = $Api -ne 'vk' -and $Signal -eq 'hdr10' -and !$NoMetadata -and $ReShadeBridgeDirectory
        foreach ($match in $matchesFound) {
            $run = @($records | Where-Object { $_.generation -eq [int64]$match.Groups[3].Value -and $_.processor_pid -eq [int]$match.Groups[2].Value })
            $binding = @($run | Where-Object type -EQ 'session')
            if ($binding.Count -ne 1 -or $binding[0].source_window -ne [uint64]$match.Groups[1].Value) {
                throw 'Missing or ambiguous carrier window binding.'
            }
            if ($legacy -and $binding[0].api -ne @{dx9=0x9000;dx11=0xb000;dx12=0xc000;vk=0x20000}[$Api]) {
                throw 'Carrier did not receive the expected translated API.'
            }
            $batch = @($run | Where-Object { $_.type -eq 'frame' -and !$_.redraw -and $_.session_qpc -eq $binding[0].session_qpc })
            if ($batch.Count -lt 2) { throw "No carrier transfer recorded for generation $($match.Groups[3].Value)." }
            if ($DpiUnaware) {
                if ($binding[0].api -ne 0x10000 -or $binding[0].width -ne $started.drawable_width -or
                        $binding[0].height -ne $started.drawable_height) {
                    throw 'Carrier source does not match the actual smaller WGL drawable.'
                }
                $physical = @($batch | Where-Object { $_.visible -and $_.present_result -eq 0 -and
                    $_.client_width -eq $started.physical_client_width -and $_.client_height -eq $started.physical_client_height })
                if (!$physical.Count) { throw 'No verified frame matched the DPI-virtualized physical output target.' }
                [ordered]@{ hwnd=$started.hwnd; source_pid=$started.pid; generation=$binding[0].generation;
                    drawable=@($started.drawable_width,$started.drawable_height); physical=@($started.physical_client_width,$started.physical_client_height);
                    matched_frames=$physical.Count } | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $directory 'dpi-geometry.json')
            }
            # Several GPU slots may retire in one poll, in slot order. Rebuild
            # the single publisher's timeline within this session before
            # checking sequence numbers, including the final drain.
            $batch = @($batch | Sort-Object -Property acquired_qpc)
            $last = 0
            $previousPresent = 0
            foreach ($frame in $batch) {
                if ($frame.sequence -le $last -or $frame.acquired_qpc -lt $previousPresent -or
                    $frame.source_qpc -gt $frame.source_submitted_qpc -or
                    $frame.source_submitted_qpc -gt $frame.acquired_qpc -or $frame.acquired_qpc -gt $frame.submitted_qpc -or
                    $frame.submitted_qpc -gt $frame.presented_qpc) { throw 'Invalid frame ordering.' }
                $last = $frame.sequence
                $previousPresent = $frame.presented_qpc
            }
            if ($Signal) {
                Assert-PipelineSourceSignal $Signal $started.source $binding[0]
            }
            # A client-following source can replace its chain between any two
            # scheduled events. Join only the verified sessions for this HWND.
            if ($AutoResizeClient -and ($ClientResizeAt -or $checkDxgiMetadata)) {
                $resizeFrames += $batch
                if ($match -ne $matchesFound[-1]) { continue }
                $batch = $resizeFrames
            }
            if ($checkDxgiMetadata) {
                Assert-PipelineDxgiMetadata $events $batch $MetadataChangeAt $MetadataClearAt $AutoResizeClient.IsPresent
            }
            if ($ClientResizeAt -and (!$AutoResizeClient -or !$AbruptAt -or $ClientResizeAt -lt $AbruptAt)) {
                $sizes = @("$ClientWidth/$ClientHeight", "$ClientResizeWidth/$ClientResizeHeight")
                if ($AutoResizeClient) { $sizes[0] = "$($started.client_width)/$($started.client_height)" }
                if ($ClientRestoreAt -and (!$AutoResizeClient -or !$AbruptAt -or $ClientRestoreAt -lt $AbruptAt)) {
                    $sizes += $sizes[0]
                }
                $boundSizes = @($batch | Where-Object visible | ForEach-Object {
                    "$($_.client_width)/$($_.client_height)"
                } | Get-Unique)
                if ($AutoResizeClient -and $FullscreenMode -eq 'Borderless' -and $ModeProbe -and !$AbruptAt) {
                    # The guard may intentionally constrain a game-side move.
                    # Require restored monitor coverage on both HWND and Carrier.
                    $view = @($events | Where-Object { $_.event -eq 'display_mode' -and $_.stage -eq 'before_exit' })
                    if ($view.Count -ne 1 -or !$view[0].monitor_filled -or !$boundSizes.Count -or
                        $boundSizes[-1] -ne "$($view[0].client_width)/$($view[0].client_height)") {
                        throw 'Borderless client and Carrier disagree after the scheduled move.'
                    }
                } elseif (($boundSizes -join ',') -cne ($sizes -join ',')) { throw "Unconfirmed client resize: $boundSizes" }
            }
        }
        if ('window_view' -in $events.event) { Save-PipelineDisplayEvidence $events $directory $records }
        if ($Api -eq 'vk' -and $Signal -in 'hdr10','scrgb') {
            $signals = @($events | Where-Object event -EQ 'signal')
            if (!$signals.Count) { throw 'Missing Vulkan swapchain creation evidence.' }
            foreach ($event in $signals) {
                if ($event.vk_result -ne 0 -or $event.hwnd -ne $started.hwnd -or !$event.vk_ext_swapchain_colorspace -or
                    ($Signal -eq 'hdr10' -and ($event.vk_color_space -ne 1000104008 -or $event.vk_format -notin 58,64)) -or
                    ($Signal -eq 'scrgb' -and ($event.vk_color_space -ne 1000104002 -or $event.vk_format -ne 97))) {
                    throw 'Unexpected Vulkan WSI format, color space or window.'
                }
            }
            if ($Signal -eq 'hdr10' -and !$NoMetadata -and $ReShadeBridgeDirectory) {
                $stages = @($events | Where-Object event -In 'metadata','metadata_reset')
                $expected = @('initial')
                if ($MetadataChangeAt) { $expected += 'change' }
                if ($MetadataClearAt) { $expected += 'recreate_without_metadata' }
                if (!$stages.Count -or ($stages.stage -join ',') -cne ($expected -join ',')) { throw 'Missing Vulkan metadata stage.' }
                $images = @($records | Where-Object { $_.type -eq 'frame' -and !$_.redraw -and $_.present_result -eq 0 })
                for ($i = 0; $i -lt $stages.Count; ++$i) {
                    $stage = $stages[$i]
                    $limit = if ($i + 1 -lt $stages.Count) { $stages[$i + 1].qpc } else { [long]::MaxValue }
                    $bound = @($images | Where-Object { $_.source_qpc -ge $stage.return_qpc -and $_.source_qpc -lt $limit })
                    $ws = @($signals | Where-Object vk_swapchain_generation -EQ $stage.vk_swapchain_generation)
                    if (!$bound.Count -or $ws.Count -ne 1 -or $ws[0].return_qpc -gt $stage.return_qpc -or
                        $stage.hwnd -ne $started.hwnd -or !$ws[0].vk_ext_hdr_metadata) { throw 'Unbound Vulkan metadata stage.' }
                    if ($stage.event -eq 'metadata_reset') {
                        # Vulkan has no CLEAR setter. Unset metadata belongs to a *new* swapchain.
                        if ($stage.setter_called -ne $false -or $stage.vk_swapchain_generation -le $stages[$i - 1].vk_swapchain_generation -or
                            @($bound | Where-Object { $_.metadata_kind -ne 0 -or $_.metadata_result -eq 0 }).Count) {
                            throw 'Vulkan metadata survived swapchain recreation or was spuriously delivered.'
                        }
                    } elseif ($stage.api -ne 'vkSetHdrMetadataEXT' -or
                              $stage.proc -notin 'vkGetDeviceProcAddr','vkGetInstanceProcAddr' -or
                              @($bound | Where-Object { $_.metadata_kind -ne 2 -or $_.mastering_max_nits -ne $stage.mastering_max_nits }).Count -or
                              !@($bound | Where-Object metadata_result -EQ 0).Count) {
                        throw "Vulkan HDR10 metadata missing or misapplied at $($stage.stage)."
                    }
                }
            }
        }
        if ($displayPlan.dx10_feature_level -eq '10.0' -and $DepthSamples -gt 1 -and
            $SourceDepthDX10 -and $DevDepthDX10 -and [int]$Settings['NRUnifiedDLSSSR'] -gt 0) {
            Assert-PipelineDx10MsaaFallback $started $sourceLog $records
        }
        if ($VisibleProbe) {
            $sample = Get-Content -LiteralPath (Join-Path $directory 'visible.json') -Raw | ConvertFrom-Json
            $comparison = & (Join-Path $root 'tests/cross_api/visible_probe.ps1') -RunDirectory $directory -Analyze $sample
            $comparison | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $directory 'visible-match.json')
            if (!$comparison.count -or $comparison.matched -ne $comparison.count) { throw 'Unmatched desktop frame stamps.' }
        }
        if ($CaptureSeconds) {
            $receipt = Get-Content -LiteralPath (Join-Path $directory 'capture/capture.json') -Raw | ConvertFrom-Json
            $range = @('--source-pid',$receipt.session.source_pid,'--processor-pid',$receipt.session.processor_pid,
                '--generation',$receipt.session.generation,'--session-qpc',$receipt.session.session_qpc,
                '--start-qpc',$receipt.start_qpc,'--end-qpc',$receipt.end_qpc)
            if (!$ObserveRebind) { $range += @('--chain',$receipt.presentmon.chain) }
            $metricsFile = if ($hotArgs.Count) { 'metrics-hot-transitions.json' } else { 'metrics.json' }
            & $python -B (Join-Path $root 'tools/game-test/bridge_metrics.py') (Join-Path $carrier 'NR-Nexus-Bridge.jsonl') --wire (Join-Path $directory 'capture/presentmon.npm1') --output (Join-Path $directory $metricsFile) @range
            if ($LASTEXITCODE) { throw 'Failed to correlate the physical display trace.' }
        }
    }
    # Independent clients, exclusive transitions and adversarial repositions
    # have different geometry contracts. The regular probes still record them.
    if ($ModeProbe -and $PreserveSourceSize -and $AutoResizeClient -and $ResizeAt -and !$ClientWidth -and
        !$ClientHeight -and !$ClientResizeAt -and !$RepositionAt -and !$Exclusive -and !$ExclusiveAt -and !$AbruptAt) {
        Assert-PipelinePreservedResize $events $sourceLog $ResizeAt $ResizeRestoreAt $UseStartupResizeStyle.IsPresent $records
    }
    if ($CameraPhase -ge 0) {
        # Only successful samples await cross-run scoring. Failed captures
        # retain their diagnostics but release their own transient planes.
        $state = $global:NexusTestOutputs[$directory]
        $state.disposables = @($state.disposables | Where-Object { $_.kind -ne 'camera-phase-planes' })
        $state.retainedPaths += $raw
    }
    $outcome = 'Passed'
} finally {
    Complete-TestOutput $directory -Outcome $outcome
    if ($StageOnly -and $outcome -eq 'Passed') {
        $state = $global:NexusTestOutputs[$directory]
        if ($state.status -ne 'Passed' -or (!$state.keepRawArtifacts -and $state.disposables.Count)) {
            throw "Input staging completed but lifecycle cleanup is pending. See $directory/artifact-lifecycle.json"
        }
    }
    Write-Host "Pipeline $outcome at $directory"
}
