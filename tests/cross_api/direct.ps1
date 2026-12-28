# Single-process x64 control for the same synthetic source used by pipeline.ps1.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Fixture,
    [ValidateSet('dx11','dx12','vk')][string]$Api = 'dx11',
    [string]$OutputDirectory = (Join-Path $PSScriptRoot "../../tmp/cross-api/pipeline/direct-$([guid]::NewGuid().ToString('N'))"),
    [string]$ReShadeBridgeDirectory = 'stock',
    [switch]$NoVulkanWSI,
    [switch]$ExplicitBufferSize,
    [switch]$SceneFields,
    [ValidateRange(1,1000000)][int]$SceneCutAt,
    [switch]$EmbeddedFsr2,
    [ValidateSet('Unknown','Forward','Reversed')][string]$Fsr2DepthDirection,
    [switch]$Fsr2Faults,
    # Timed thirds: FSR2, spatial-only with the same sharpening PSO and UAV,
    # then FSR2 with a fresh output allocation. See capture.json/fsr2_samples.
    [switch]$Fsr2SourceSwitch,
    [switch]$Fsr2Snorm,
    [switch]$Fsr2Typeless,
    [switch]$Fsr2Rgba,
    [switch]$ExpectFsr2Replacement,
    [switch]$DevControl,
    [switch]$StageOnly,
    [ValidateSet('Follow','Borderless')][string]$FullscreenMode = 'Follow',
    [switch]$Exclusive,
    [ValidateRange(1,16777215)][int]$ExclusiveAt,
    [ValidateRange(1,16777215)][int]$WindowedAt,
    [switch]$ModeProbe,
    [ValidateRange(1,16777215)][int]$RepositionAt,
    [ValidateSet('none','default','allowed','disallowed','application')][string]$VkFse,
    [ValidateSet('amd','nvidia')][string]$Vendor,
    [ValidateSet('on','off')][string]$VSync,
    [ValidateSet('sdr8','sdr10','scrgb','hdr10')][string]$Signal,
    [ValidateRange(0,1000000)][int]$MetadataChangeAt = 0,
    [ValidateRange(0,1000000)][int]$MetadataClearAt = 0,
    [switch]$NoMetadata,
    [ValidateRange(320,8192)][int]$Width = 1280,
    [ValidateRange(128,8192)][int]$Height = 720,
    [ValidateRange(0,1000)][int]$Fps = 60,
    [ValidateRange(2,120)][int]$Seconds = 10,
    [ValidateRange(0,1000000)][int]$ResizeAt = 0,
    [ValidateRange(0,90)][int]$CaptureSeconds = 0,
    [ValidateRange(1,60000)][int]$WarmupFrames = 30,
    [switch]$VfgTrace,
    [switch]$SourcePrimary,
    [string]$SourceMonitorPath,
    [string]$SourceMonitorSha256,
    [hashtable]$Settings = @{}
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot '../test-support.ps1')
. (Join-Path $PSScriptRoot 'runtime.ps1')
. (Join-Path $PSScriptRoot 'pipeline-display.ps1')
. (Join-Path $PSScriptRoot 'bridge-components.ps1')
$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../..'))
. (Join-Path $root 'tools/reshade-package/bridge-rules.ps1')
. (Join-Path $root 'tools/reshade-package/official.ps1')
. (Join-Path $root 'tools/game-test/resolve-python.ps1')

function Assert-DirectImage([string]$Path, [switch]$Library) {
    $pe = [Reflection.PortableExecutable.PEReader]::new([IO.File]::OpenRead($Path))
    try {
        if ($pe.PEHeaders.CoffHeader.Machine -ne 'Amd64' -or $pe.PEHeaders.IsDll -ne $Library.IsPresent) {
            throw "Expected a native x64 image of the right kind: $Path"
        }
    } finally { $pe.Dispose() }
}

$Api = $Api.ToLowerInvariant()
$out = [IO.Path]::TrimEndingDirectorySeparator([IO.Path]::GetFullPath($OutputDirectory, $root))
if ([IO.Path]::GetDirectoryName($out) -ine (Join-Path $root 'tmp/cross-api/pipeline')) {
    throw 'Use a new direct child of tmp/cross-api/pipeline for the foreground identity check.'
}
if ($CaptureSeconds -and $Seconds -lt $CaptureSeconds + 6) { throw 'Allow startup, warmup and collector shutdown time.' }
if (($SourceMonitorPath -or $SourceMonitorSha256) -and !$SourcePrimary) { throw 'A source monitor requires -SourcePrimary.' }
if ($SourcePrimary -and (!$DevControl -or !$CaptureSeconds)) { throw 'SourcePrimary requires a DEV capture.' }
if ($VfgTrace -and (!$DevControl -or !$CaptureSeconds -or $StageOnly)) { throw 'VfgTrace requires a running DEV capture.' }
if (($MetadataChangeAt -or $MetadataClearAt -or $NoMetadata) -and $Signal -ne 'hdr10') { throw 'Metadata options require -Signal hdr10.' }
if (($NoMetadata -and ($MetadataChangeAt -or $MetadataClearAt)) -or
    ($MetadataChangeAt -and $MetadataClearAt -and $MetadataChangeAt -ge $MetadataClearAt)) {
    throw 'Schedule a metadata change before clearing, or use -NoMetadata alone.'
}
if ($Settings.ContainsKey('NRFullscreenMode')) { throw 'Use -FullscreenMode for the source presentation preference.' }
$config = [ordered]@{ NeuralUplift=0; NRHookPoint=2; NRPasses=1; EnableHooks=1; NRFullscreenMode=[int]($FullscreenMode -eq 'Borderless') }
foreach ($key in $Settings.Keys) {
    if ($key -notmatch '\A[A-Za-z0-9_]+\z' -or [string]$Settings[$key] -notmatch '\A[-+]?(?:\d+(?:\.\d*)?|\.\d+)\z') {
        throw 'Expected a numeric Nexus setting.'
    }
    $config[$key] = $Settings[$key]
}
# The shared display planner also knows about bridge-only controls.
$SwitchAt = $AbruptAt = $ClientResizeAt = $ClientRestoreAt = $SourceMaxFrameLatency = 0
$SourceWindowed = $false
$SourceSyncInterval = -1
if ($FullscreenMode -eq 'Borderless' -and $Api -ne 'vk') { $ModeProbe = $true }
$displayPlan = Get-PipelineDisplayPlan
$arguments = @('--api',$Api,'--width',$Width,'--height',$Height,'--seconds',$Seconds,'--fps',$Fps,'--csv','source.csv')
$arguments += $displayPlan.arguments
if ($SceneFields) { $arguments += '--scene-fields' }
if ($ExplicitBufferSize) {
    if ($Api -ne 'dx12' -or $ResizeAt) { throw 'Explicit buffer size uses fixed DX12 dimensions.' }
    $arguments += @('--client-width', $Width, '--client-height', $Height)
}
if ($Vendor) { $arguments += @('--vendor',$Vendor.ToLowerInvariant()) }
if ($VSync) { $arguments += @('--vsync',$VSync.ToLowerInvariant()) }
if (($Fsr2Faults -or $Fsr2SourceSwitch -or $ExpectFsr2Replacement -or $Fsr2Snorm) -and !$EmbeddedFsr2) {
    throw 'Use -EmbeddedFsr2 for FSR2 checks.'
}
if (($Fsr2Typeless -or $Fsr2Rgba) -and !$Fsr2Snorm) { throw 'Use -Fsr2Snorm for signed vector layout variants.' }
if ($EmbeddedFsr2) {
    if (!$Signal) { $Signal = 'scrgb' }
    if ($Api -ne 'dx12' -or $Signal -notin 'scrgb','sdr8') { throw 'Embedded FSR2 uses DX12 scRGB or SDR8.' }
    $arguments += $(if ($Fsr2Faults) { '--fsr2-faults' } else { '--embedded-fsr2' })
    if ($Fsr2SourceSwitch) { $arguments += '--fsr2-source-switch' }
    if ($Fsr2Snorm) {
        $motionLayout = if ($Fsr2Rgba) { 'rgba' } else { 'rg' }
        if ($Fsr2Typeless) { $motionLayout += '-typeless' }
        $arguments += @('--fsr2-snorm',$motionLayout)
    }
}
if ($Signal) { $arguments += @('--signal',$Signal.ToLowerInvariant()) }
if ($MetadataChangeAt) { $arguments += @('--metadata-change-at',$MetadataChangeAt) }
if ($MetadataClearAt) { $arguments += @('--metadata-clear-at',$MetadataClearAt) }
if ($NoMetadata) { $arguments += '--no-metadata' }
if ($ResizeAt) { $arguments += @('--resize-at',$ResizeAt,'--resize-width',960,'--resize-height',540) }

$build = Join-Path $root $(if ($DevControl) { 'build/dev-control/Release' } else { 'build/Release' })
$fixturePath = (Resolve-Path -LiteralPath $Fixture).Path
$stock = $ReShadeBridgeDirectory -eq 'stock'
$package = if ($stock) { Join-Path $root '.local/reshade-package' } else { (Resolve-Path -LiteralPath $ReShadeBridgeDirectory).Path }
$official = !$stock -and (Test-OfficialReShadeLayout $package)
if ($NoVulkanWSI -and (!$official -or $Api -ne 'vk')) { throw 'NoVulkanWSI requires an official Vulkan source host.' }
$wsi = $null
if ($official) {
    $hostRecord = (Get-OfficialReShadeInput $package).x64
    $proxy = Join-Path $package $hostRecord.dll
    $description = "official $($hostRecord.fileVersion)"
    if ($Api -eq 'vk') {
        $manifest = Join-Path $package $hostRecord.manifest
        $manifestHash = $hostRecord.manifestSha256
        if (!$NoVulkanWSI) {
            $wsi = Get-TestBridgeSourceComponent $build 64 VulkanWSI -DevControl $DevControl.IsPresent -Offline:$StageOnly
        }
    }
} else {
    $stage = Join-Path $package 'stage'
    $receiptPath = Join-Path $stage 'SOURCE.json'
    $receipt = Get-Content -LiteralPath $receiptPath -Raw | ConvertFrom-Json
    Assert-BridgeReShadeRules -Receipt $receipt -RequireBridge:(!$stock)
    $rule = if ($receipt.PSObject.Properties['bridgeHdr']) { $receipt.bridgeHdr.rule } else { 'stock' }
    $proxy = Join-Path $stage 'dxgi.dll'
    if ($receipt.architecture -cne 'x64' -or $stock -ne ($rule -eq 'stock') -or
        $receipt.dllSha256 -cne (Get-FileHash -LiteralPath $proxy).Hash -or
        $receipt.buildLockSha256 -cne (Get-FileHash -LiteralPath (Join-Path $root 'host/reshade-build.lock.json')).Hash) {
        throw 'Invalid direct ReShade input.'
    }
    if ($rule -cin 'bridge-hdr-metadata/3','bridge-hdr-metadata/4','bridge-hdr-metadata/5','bridge-hdr-metadata/6') {
        Assert-BridgeReShadeFullscreenImage -Rule $rule -Bytes ([IO.File]::ReadAllBytes($proxy))
    }
    if ($Api -eq 'vk') {
        if ($receipt.vulkanManifest.path -cne 'Vulkan/ReShade64.json') { throw 'Unexpected Vulkan layer manifest.' }
        $manifest = Join-Path $stage $receipt.vulkanManifest.path
        $manifestHash = $receipt.vulkanManifest.sha256
    }
    $hostRecord = @{rule=$rule; dllSha256=$receipt.dllSha256; receiptSha256=(Get-FileHash -LiteralPath $receiptPath).Hash}
    $description = $rule
}
$addon = 'renodx-dlss5.addon64'
$hostName = if ($Api -eq 'vk') { 'layer/ReShade64.dll' } else { 'dxgi.dll' }
$paths = [ordered]@{ 'source_app.exe'=$fixturePath; $hostName=$proxy; $addon=(Join-Path $build $addon) }
$expectedHashes = @{$hostName=$hostRecord.dllSha256}
Assert-DirectImage $fixturePath
Assert-DirectImage $proxy -Library
Assert-DirectImage $paths[$addon] -Library
if ($Api -eq 'vk') {
    $paths['layer/ReShade64.json'] = $manifest
    $expectedHashes['layer/ReShade64.json'] = $manifestHash
    if ($wsi) {
        foreach ($name in $wsi.dll,$wsi.manifest) {
            $relative = "$($wsi.directory)/$name"
            $paths[$relative] = Join-Path $build "bridge/$relative"
            $expectedHashes[$relative] = $wsi.files[$relative]
        }
    }
}

# Use the same runtime inventory and pinned VFG inputs, rebased beside the
# source executable. No bridge add-on or Carrier is staged or launched.
$runtime = [ordered]@{}
$prefix = 'NR-Nexus-Carrier/'
foreach ($item in Get-ChildItem -LiteralPath (Join-Path $build 'NR-Nexus') -File -Recurse) {
    if ($item.Extension -notin '.dll','.exe','.dxil','.fatbin','.onnx','.bin','.dat','.json') { continue }
    $relative = [IO.Path]::GetRelativePath($build,$item.FullName).Replace('\','/')
    $runtime[$prefix + $relative] = $item.FullName
}
Add-BridgeRuntimeInputs $runtime
foreach ($entry in $runtime.GetEnumerator()) { $paths[$entry.Key.Substring($prefix.Length)] = $entry.Value }
$nr = 'NR-Nexus/nvngx_dlssnr.dll'
if (!$paths.Contains($nr) -and $env:NR_NEXUS_NGX_RUNTIME_DIR) {
    $paths[$nr] = Join-Path $env:NR_NEXUS_NGX_RUNTIME_DIR 'nvngx_dlssnr.dll'
}
if ([double]$config.NeuralUplift -and !$paths.Contains($nr)) { throw 'Missing the configured NR test runtime.' }
$monitor = 'NR-Nexus/monitor/nexus-presentmon.exe'
if ($CaptureSeconds) { Assert-DirectImage $paths[$monitor] }
if ($SourcePrimary) {
    if (!$SourceMonitorPath -and !$SourceMonitorSha256) {
        $SourceMonitorPath = $env:NR_NEXUS_DUAL_PRESENTMON
        $SourceMonitorSha256 = $env:NR_NEXUS_DUAL_PRESENTMON_SHA256
    }
    $inputMonitor = Resolve-NexusProjectPath $root $SourceMonitorPath
    if ([IO.Path]::GetRelativePath($root,$inputMonitor) -notmatch '^tmp[\\/]' -or
        [IO.Path]::GetFileName($inputMonitor) -ine 'nexus-presentmon.exe' -or
        $SourceMonitorSha256 -notmatch '^[0-9a-f]{64}$' -or (Get-FileHash -LiteralPath $inputMonitor).Hash -ine $SourceMonitorSha256) {
        throw 'Supply the DEV source monitor under tmp/ with its exact SHA256.'
    }
    Assert-DirectImage $inputMonitor
    $testMonitor = 'observer/nexus-presentmon.exe'
    $paths[$testMonitor] = $inputMonitor
    $expectedHashes[$testMonitor] = $SourceMonitorSha256.ToUpperInvariant()
}

$directory = Initialize-TestOutput $out
$outcome = 'Failed'
try {
    $files = foreach ($entry in $paths.GetEnumerator()) {
        $link = Join-Path $directory $entry.Key
        Add-TestReadOnlyInputLink $directory $entry.Value $link -SharedFixtureRoot $env:NR_NEXUS_NGX_RUNTIME_DIR
        $hash = (Get-FileHash -LiteralPath $link).Hash
        if ($expectedHashes.ContainsKey($entry.Key) -and $hash -cne $expectedHashes[$entry.Key]) {
            throw "Changed direct host input: $($entry.Key)"
        }
        [ordered]@{ path=$entry.Key; sha256=$hash }
    }
    $files | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $directory 'inputs.json')
    $addonHash = ($files | Where-Object path -CEQ $addon).sha256
    $ini = Join-Path $directory 'ReShade.ini'
    @('[GENERAL]','NoReloadOnInit=1','PerformanceMode=1','[OVERLAY]','ShowFPS=0','ShowClock=0',
      'ShowFrameTime=0','ShowSplash=0','TutorialProgress=4','[RenoDX.DLSS5.Update]','AutoCheck=0','[RenoDX.DLSS5]') +
        @($config.GetEnumerator() | ForEach-Object { "$($_.Key)=$($_.Value)" }) | Set-Content -LiteralPath $ini -Encoding ascii
    $request = [ordered]@{ architecture='x64'; route='direct'; arguments=$arguments; configuration=$config; dev=[bool]$DevControl;
        fullscreen_mode=$FullscreenMode; stage_only=[bool]$StageOnly; warmup_frames=$WarmupFrames; capture_seconds=$CaptureSeconds;
        hosts=@{x64=$hostRecord}; source_ini_sha256=(Get-FileHash -LiteralPath $ini).Hash }
    if ($SceneFields) { $request.scene_fields = Get-PipelineSceneName $Api }
    if ($EmbeddedFsr2) { $request.expect_fsr2_replacement = [bool]$ExpectFsr2Replacement }
    if ($wsi) { $request.vulkan_wsi = $wsi }
    if ($NoVulkanWSI) { $request.no_vulkan_wsi = $true }
    if ($VfgTrace) { $request.vfg_trace = $true }
    if ($SourcePrimary) { $request.source_primary = @{monitor=$testMonitor; sha256=$expectedHashes[$testMonitor]} }
    $request | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $directory 'request.json')
    if ($StageOnly) {
        Write-Host "STATIC: validated and staged $($files.Count) direct inputs for $Api ($description)."
        $outcome = 'Passed'
        return
    }
    $executable = Join-Path $directory 'source_app.exe'
    $environment = @{ TEMP=$directory; TMP=$directory; TMPDIR=$directory }
    if ($Api -eq 'vk') { $environment.VK_ADD_IMPLICIT_LAYER_PATH = Join-Path $directory 'layer' }
    if ($wsi) {
        $environment.VK_ADD_LAYER_PATH = Join-Path $directory $wsi.directory
        $environment.VK_LOADER_LAYERS_ENABLE = $wsi.enable
    }
    if ($CaptureSeconds) { $global:NexusTestOutputs[$directory].retainedPaths += 'capture/presentmon.npm1' }
    $python = Resolve-NrNexusPython -RepositoryRoot $root
    $observer = {
        param($sourceProcess)
        $created = $sourceProcess.StartTime.ToFileTimeUtc()
        & $python -B (Join-Path $root 'tests/cross_api/foreground.py') $executable $sourceProcess.Id $created > (Join-Path $directory 'foreground.json')
        if ($LASTEXITCODE) { throw 'Could not verify direct source foreground.' }
        Save-TestBridgeModule $sourceProcess (Join-Path $directory $addon) $addonHash (Join-Path $directory 'direct-addon.json')
        if ($wsi) {
            $relative = "$($wsi.directory)/$($wsi.dll)"
            Save-TestBridgeModule $sourceProcess (Join-Path $directory $relative) $wsi.files[$relative] (Join-Path $directory 'vulkan-wsi.json')
        }
        if ($CaptureSeconds) {
            if ($SourcePrimary) {
                $global:NexusTestOutputs[$directory].retainedPaths += "capture/work/source-$($sourceProcess.Id).npm1"
            }
            $capture = @('-B',(Join-Path $root 'tests/cross_api/direct_capture.py'),$directory,$sourceProcess.Id,$created)
            & $python @capture *> (Join-Path $directory 'collector.log')
            if ($LASTEXITCODE) {
                if ($VfgTrace -and (Test-Path -LiteralPath (Join-Path $directory 'capture/vfg/artifact-lifecycle.json'))) {
                    & $python -B (Join-Path $PSScriptRoot 'direct_capture.py') --recover-vfg $directory $sourceProcess.Id $created *>> (Join-Path $directory 'collector.log')
                    if ($LASTEXITCODE) { throw "Direct VFG trace cleanup unconfirmed. See $directory/collector.log" }
                }
                throw "Direct capture failed. See $directory/collector.log"
            }
        }
    }
    $failure = $null
    try {
        Invoke-TestProcess $executable $directory 'source' $arguments -TimeoutMilliseconds (($Seconds+40)*1000) -Environment $environment -DeferFailureCleanup -WhileRunning $observer
    } catch { $failure = $_ }
    try {
        $eventJson = & $python -B (Join-Path $PSScriptRoot 'direct_capture.py') --events $directory
        if ($LASTEXITCODE) { throw 'Malformed or incomplete direct source events. See source.stdout.log.' }
        $events = @($eventJson | ConvertFrom-Json)
    } catch {
        if ($failure) { throw $failure }
        throw
    }
    if ($events.Count -and ($displayPlan.direct -or $VkFse -or 'window_view' -in $events.event)) {
        try { Save-PipelineDisplayEvidence $events $directory } catch { if (!$failure) { throw } }
    } elseif ($events.Count) {
        [ordered]@{ started=$events[0]; observations=@(); ended=$events[-1]; fullscreen_mode=$FullscreenMode } |
            ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $directory 'display-mode.json')
    }
    # An ETW attribution failure does not invalidate an independently
    # completed fixture. Keep its API observations and the original error.
    $analysis = Join-Path $directory 'direct-output.json'
    if (!$failure -or ($events.Count -and $events[-1].event -eq 'finished' -and
            (Test-Path -LiteralPath (Join-Path $directory 'foreground.json')) -and
            (Test-Path -LiteralPath (Join-Path $directory 'ReShade.log')))) {
        & $python -B (Join-Path $PSScriptRoot 'direct_capture.py') --analyze $directory > $analysis
        if ($LASTEXITCODE -and !$failure) { throw 'Direct source display or HDR readback failed.' }
    }
    if ($failure) { throw $failure }
    $first = $events[0]
    $last = $events[-1]
    $foreground = Get-Content -LiteralPath (Join-Path $directory 'foreground.json') -Raw | ConvertFrom-Json
    if ($first.event -cne 'started' -or $first.pid -ne $foreground.pid -or $first.hwnd -ne $foreground.hwnd -or
        $first.bits -ne 64 -or $first.api -cne $Api -or $first.hidden -or $last.event -cne 'finished' -or
        $last.api -cne $Api -or $last.quit -or $last.frames -lt 2) { throw 'Inconsistent direct fixture identity or lifetime.' }
    if ($SceneFields) { Assert-PipelineSceneFields $events $Api -CutAt $SceneCutAt }
    if ($EmbeddedFsr2) {
        Assert-PipelineFsr2Probes $events $SceneCutAt $Fsr2DepthDirection
        $outputDxgi = if ($Signal -eq 'sdr8') { 28 } else { 10 } # RGBA8_UNORM or RGBA16_FLOAT
        if (!$first.embedded_fsr2 -or $first.fsr2_output_dxgi -ne $outputDxgi -or
            [bool]$first.fsr2_faults -ne $Fsr2Faults.IsPresent -or
            $last.fsr2_frames -ne $last.frames -or ($last.fsr2_original + $last.fsr2_changed) -ne $last.frames) {
            throw 'Missing embedded FSR2 output or binding samples.'
        }
        if ($Fsr2Snorm -and ($first.fsr2_snorm -cne $motionLayout -or $last.fsr2_snorm_frames -ne $last.frames)) {
            throw 'Missing the selected FSR2 signed motion layout or per-frame foreground probe.'
        }
        if ($Fsr2Faults -and (!$last.fsr2_wrong_groups -or !$last.fsr2_wrong_constants -or !$last.fsr2_resumed)) {
            throw 'Missing FSR2 fault or resumption frames. Allow at least 48 frames.'
        }
        if ($Fsr2SourceSwitch) {
            $segments = @($events | Where-Object event -CEQ 'fsr2_segment')
            if (!$first.fsr2_source_switch -or $segments.Count -ne 3 -or
                ($segments.source -join ',') -cne 'fsr2,spatial,fsr2_restored' -or
                ($segments.output_allocation -join ',') -ne '1,1,2' -or
                ($segments | Measure-Object frames -Sum).Sum -ne $last.frames -or
                ($segments | Measure-Object changed -Sum).Sum -ne $last.fsr2_changed -or
                $segments[1].changed -or
                ($ExpectFsr2Replacement -and (!$segments[0].changed -or !$segments[2].changed))) {
                throw 'Unexpected FSR2 sources, output allocation, spatial overwrite or missing replacement.'
            }
            foreach ($segment in $segments) {
                if (!$segment.frames -or $segment.original + $segment.changed -ne $segment.frames -or
                    !$segment.begin_qpc -or $segment.end_qpc -le $segment.begin_qpc) {
                    throw 'Missing a completed FSR2 source segment.'
                }
            }
        }
        if ($ExpectFsr2Replacement) {
            if (!$last.fsr2_changed -or ($Fsr2Faults -and !$last.fsr2_resumed_changed)) {
                throw 'The expected FSR2 replacement or its recovery did not reach the back buffer.'
            }
        } elseif ($last.fsr2_changed) { throw 'The original FSR2 output was unexpectedly replaced.' }
    }
    $display = (Get-Content -LiteralPath $analysis -Raw | ConvertFrom-Json).display
    if ($official -and $FullscreenMode -eq 'Borderless' -and !$NoVulkanWSI) {
        if (!$display.covered -or !$display.focused -or !$display.coordinates) {
            throw 'Unconfirmed direct borderless coverage, focus or client coordinates.'
        }
        if ($Api -ne 'vk' -and (!$display.calls_succeeded -or !$display.desktop_unchanged -or !$display.windowed_observed)) {
            throw 'Direct DXGI mode change failed, changed the desktop or lacks matching windowed readback.'
        }
        if ($wsi -and $VkFse -eq 'application' -and !$display.application_fallback_verified) {
            throw 'Missing Vulkan capability-denied fallback or bound WSI Acquire rejection.'
        }
        if ($wsi -and $VkFse -in 'allowed','default' -and !$display.wsi_override_observed) {
            throw 'Missing effective direct Vulkan FSE override.'
        }
    }
    if ($CaptureSeconds) {
        $captured = Get-Content -LiteralPath (Join-Path $directory 'capture/capture.json') -Raw | ConvertFrom-Json
        if (!$captured.verified -or $captured.pid -ne $first.pid -or $captured.created -ne $foreground.created -or
            $captured.hwnd -ne $first.hwnd -or $captured.frequency -ne $first.qpc_frequency -or
            !$captured.presentmon.chain -or !$captured.presentmon.displayed -or
            ($captured.end_qpc - $captured.start_qpc) -ne ($first.qpc_frequency * $CaptureSeconds)) {
            throw 'Missing verified physical chain for the direct fixture.'
        }
        if ($Fsr2SourceSwitch -and $DevControl) {
            foreach ($segment in $segments) {
                $samples = @($captured.fsr2_samples | Where-Object source -CEQ $segment.source)
                if ($samples.Count -ne 2 -or $samples[0].begin_qpc -lt $segment.begin_qpc -or
                    $samples[1].end_qpc -gt $segment.end_qpc -or $samples[0].end_qpc -ge $samples[1].begin_qpc) {
                    throw "Missing in-segment DEV evidence for $($segment.source). Check warmup and -Seconds."
                }
            }
        }
        if ($VfgTrace -and (!$captured.vfg_trace.verified -or
            $captured.vfg_trace.chain -ne $captured.presentmon.chain -or
            !(Test-Path -LiteralPath (Join-Path $directory 'capture/vfg-timeline.json') -PathType Leaf))) {
            throw 'Missing VFG timeline for the direct physical chain.'
        }
    }
    $sourceLog = Get-Content -LiteralPath (Join-Path $directory 'ReShade.log') -Raw
    if ($official) { Assert-OfficialReShadeLoad $hostRecord $sourceLog (Join-Path $directory $hostName) $executable }
    $entryPoint = switch ($Api) { 'dx11' { 'D3D11CreateDeviceAndSwapChain' } 'dx12' { 'D3D12CreateDevice' } 'vk' { 'vkCreateSwapchainKHR' } }
    if (!$sourceLog.Contains("loaded from '$(Join-Path $directory $hostName)' into '$executable'",[StringComparison]::OrdinalIgnoreCase) -or
        !$sourceLog.Contains("Loading add-on from '$(Join-Path $directory $addon)'",[StringComparison]::OrdinalIgnoreCase) -or
        !$sourceLog.Contains('Registered add-on "NR Nexus"') -or !$sourceLog.Contains("Redirecting $entryPoint(") -or
        $sourceLog -match 'Registered add-on "NR Nexus Bridge"|renodx-dlss5-bridge\.addon|nexus-carrier\.exe') {
        throw 'Missing or conflicting ReShade host, full x64 add-on or API evidence.'
    }
    $outcome = 'Passed'
} finally {
    Complete-TestOutput $directory -Outcome $outcome
    if ($outcome -eq 'Passed') {
        $state = Get-Content -LiteralPath (Join-Path $directory 'artifact-lifecycle.json') -Raw | ConvertFrom-Json
        if ($state.status -ne 'Passed' -or $state.cleanupErrors.Count -or (!$state.keepRawArtifacts -and $state.disposables.Count)) {
            throw "Direct test cleanup incomplete: $directory"
        }
    }
    Write-Host "Direct $outcome at $directory"
}
