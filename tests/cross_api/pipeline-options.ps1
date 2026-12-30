# STATIC: exercise only parameter translation and synthetic receipts, never the GPU launcher.
[CmdletBinding()]
param([string]$OutputDirectory = (Join-Path $PSScriptRoot "../../tmp/cross-api/pipeline-options/$([guid]::NewGuid().ToString('N'))"))

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot '../test-support.ps1')
. (Join-Path $PSScriptRoot 'pipeline-display.ps1')
. (Join-Path $PSScriptRoot 'legacy-pipeline.ps1')

$errors = $null
$ast = [Management.Automation.Language.Parser]::ParseFile((Join-Path $PSScriptRoot 'pipeline.ps1'), [ref]$null, [ref]$errors)
if ($errors.Count) { throw $errors[0] }
$body = @($ast.ParamBlock.Extent.Text) + @(
    '$legacy = Get-LegacyPipelinePlan'
    '$sourceApi = if ($legacy) { $LegacyApi } else { $Api }'
    '$plan = Get-PipelineDisplayPlan -BridgeSource -FixtureApi $sourceApi -ResetWidth $ExclusiveWidth -ResetHeight $ExclusiveHeight -Cds $WglCdsProbe -ReceiptProbe $Fsr2ReceiptProbe'
    'if ($observations) { Save-PipelineDisplayEvidence $observations $OutputDirectory }'
    '$plan')
$inspect = [scriptblock]::Create(($body -join [Environment]::NewLine))
$directory = Initialize-TestOutput $OutputDirectory
$outcome = 'Failed'
try {
    $observations = $null
    foreach ($bad in @(@{ Exclusive=$true; AbruptAt=10 }, @{ ModeProbe=$true; Api='gl' }, @{ WindowedAt=10 },
                       @{ Exclusive=$true; ExclusiveAt=5 }, @{ ExclusiveAt=20; WindowedAt=10 },
                       @{ ExclusiveAt=20; RepositionAt=20 }, @{ ExclusiveAt=10; ResizeAt=15 },
                       @{ VkFse='none' }, @{ Api='vk'; VkFse='default'; ModeProbe=$true },
                       @{ Api='vk'; VkFse='application'; ResizeAt=50 },
                       @{ Api='gl'; WglCdsProbe='A' }, @{ Api='gl'; WglCdsProbe='W'; FullscreenMode='Follow' },
                       @{ Api='dx9'; WglCdsProbe='A'; FullscreenMode='Borderless' },
                       @{ Api='gl'; WglCdsProbe='A'; FullscreenMode='Borderless'; NoWglProxy=$true },
                       @{ Api='gl'; WglCdsProbe='W'; FullscreenMode='Borderless'; SwitchAt=10 },
                       @{ Api='gl'; WglCdsProbe='W'; FullscreenMode='Borderless'; AbruptAt=10 },
                       @{ Api='dx12'; SourceDepthDX11=1 }, @{ Api='dx12'; DepthScene=$true; DepthSamples=4 },
                       @{ Api='dx10'; SceneFields=$true; DepthScene=$true; DepthSamples=2 },
                       @{ Api='dx10.1'; SceneFields=$true; DepthCamera=$true },
                       @{ SceneFields=$true; DepthScene=$true },
                       @{ Api='dx12'; SceneFields=$true; DepthScene=$true; DepthCamera=$true },
                       @{ Api='dx12'; SceneMotionSnorm=$true },
                       @{ Api='vk'; SceneFields=$true; SceneMotionSnorm=$true },
                       @{ Signal='hdr10'; SceneFields=$true }, @{ SceneFields=$true; SwitchAt=10 },
                       @{ DepthCamera=$true }, @{ Api='gl'; DepthScene=$true; DepthCamera=$true },
                       @{ DepthScene=$true; MappedDepthCamera=$true },
                       @{ Api='dx10'; DepthScene=$true; DepthCamera=$true; MappedDepthCamera=$true },
                       @{ Signal='hdr10'; DepthScene=$true; DepthCamera=$true },
                       @{ Api='dx12'; AutoResizeClient=$true }, @{ Api='dx9'; AutoResizeClient=$true },
                       @{ AutoResizeClient=$true; SwitchAt=10 }, @{ IdleProbe=$true; AutoResizeClient=$true },
                       @{ Api='vk'; SourceBorderless=$true }, @{ Api='dx9'; SourceBorderless=$true },
                       @{ ResizeRestoreAt=5 }, @{ ResizeAt=3; ResizeRestoreAt=5 },
                       @{ AutoResizeClient=$true; ResizeAt=3; ResizeRestoreAt=3 },
                       @{ AutoResizeClient=$true; ResizeAt=3; ResizeRestoreAt=6; ExclusiveAt=5 },
                       @{ AutoResizeClient=$true; ResizeAt=3; ResizeRestoreAt=6; RepositionAt=6 },
                       @{ AutoResizeClient=$true; ResizeAt=3; ResizeRestoreAt=6; ClientResizeAt=6 },
                       @{ UseStartupResizeStyle=$true; FullscreenMode='Borderless'; ResizeAt=4 },
                       @{ UseStartupResizeStyle=$true; AutoResizeClient=$true; ResizeAt=4 },
                       @{ UseStartupResizeStyle=$true; AutoResizeClient=$true; ResizeAt=4; FullscreenMode='Borderless'; SourceBorderless=$true },
                       @{ UseStartupResizeStyle=$true; AutoResizeClient=$true; ResizeAt=4; FullscreenMode='Borderless'; ClientWidth=640 },
                       @{ PreserveSourceSize=$true }, @{ PreserveSourceSize=$true; FullscreenMode='Follow' },
                       @{ Api='vk'; FullscreenMode='Borderless'; PreserveSourceSize=$true },
                       @{ Api='gl'; FullscreenMode='Borderless'; PreserveSourceSize=$true },
                       @{ Api='dx9'; FullscreenMode='Borderless'; PreserveSourceSize=$true },
                       @{ Api='dx10'; Dx10FeatureLevel='10.0' }, @{ Api='dx10.1'; Dx10FeatureLevel='11.0' },
                       @{ Api='vk'; Dx10FeatureLevel='10.1' }, @{ Dx10FeatureLevel='10.0' },
                       @{ Api='dx10'; SourceDepthDX11=1 }, @{ Api='dx10.1'; DevControl=$true; DevDepthDX11Gpu=$true },
                       @{ Api='dx10'; SourceDepthDX10=3 }, @{ Api='dx10'; DevDepthDX10=$true },
                       @{ Api='dx10'; DepthSamples=4 }, @{ Api='dx10.1'; DepthReversed=$true },
                       @{ Api='dx10'; DepthScene=$true; DepthSamples=3 },
                       @{ Api='dx10'; DepthScene=$true; DepthClearBeforePresent=$true },
                       @{ Api='dx10.1'; DepthScene=$true; DepthViewportMax=0.98 },
                       @{ Api='dx10.1'; DepthScene=$true; DepthGapAt=3; DepthGapFrames=2; DepthGapAction='swap-state' },
                       @{ Api='dx9ex'; DepthScene=$true; DepthCamera=$true }, @{ Api='gl'; SourceDepthDX10=1 },
                       @{ SourceDepthDX10=1 }, @{ DevControl=$true; DevDepthDX10=$true },
                       @{ DepthScene=$true; DepthReversed=$true }, @{ DepthScene=$true; DepthSamples=1 },
                       @{ SourceDepthDX11=3 }, @{ DevDepthDX11=$true }, @{ DevDepthDX11Gpu=$true },
                       @{ DepthGapAt=3; DepthGapFrames=1 }, @{ DepthScene=$true; DepthGapAt=5 },
                       @{ DepthScene=$true; DepthGapFrames=1 }, @{ DepthScene=$true; SwitchAt=10 },
                       @{ DepthScene=$true; DepthGapAction='discard-view' },
                       @{ DepthClearBeforePresent=$true }, @{ DepthViewportMax=0.0 },
                       @{ DepthScene=$true; DepthViewportMax=-0.01 }, @{ DepthScene=$true; DepthViewportMax=1.01 },
                       @{ DepthScene=$true; DepthViewportMax=[double]::NaN },
                       @{ DepthComplementary=$true },
                       @{ DepthScene=$true; DepthComplementary=$true; DepthViewportMax=0.98 },
                       @{ DepthScene=$true; DepthComplementary=$true; DepthClearBeforePresent=$true },
                       @{ DepthScene=$true; DepthComplementary=$true; DepthClearBeforePresent=$true; DepthViewportMax=0 },
                       @{ DepthScene=$true; DepthComplementary=$true; DepthClearBeforePresent=$true; DepthViewportMax=1 },
                       @{ DepthScene=$true; DepthComplementary=$true; DepthClearBeforePresent=$true; DepthViewportMax=0.999999999 },
                       @{ DepthScene=$true; DepthGapAt=4; DepthGapFrames=2; DepthGapAction='rewrite' },
                       @{ DepthScene=$true; DepthGapAt=4; DepthGapFrames=2; DepthGapAction='discard-other' },
                       @{ DepthScene=$true; AbruptAt=3 },
                       @{ DpiUnaware=$true }, @{ Api='gl'; DpiUnaware=$true },
                       @{ Api='gl'; DpiUnaware=$true; FullscreenMode='Borderless' },
                       @{ Api='gl'; DpiUnaware=$true; FullscreenMode='Follow'; ResizeAt=20 },
                       @{ Api='gl'; DpiUnaware=$true; FullscreenMode='Follow'; ClientWidth=960 },
                       @{ Api='gl'; SourceDepthDX9=1 }, @{ Api='dx10'; SourceDepthGL=1 },
                       @{ FullscreenMode='Follow'; SourceWindowed=$true })) {
        try { $null = & $inspect -OutputDirectory $directory @bad }
        catch { continue }
        throw 'Unexpected acceptance of an invalid display request.'
    }
    $plain = & $inspect -OutputDirectory $directory -SourceWindowed -SourceSyncInterval 0
    if ($plain.arguments.Count -or ($plain.source -join ',') -cne 'SourceMaxFrameLatency=0,SourceWindowed=1,SourceSyncInterval=0') {
        throw 'Unspecified fullscreen mode changed the legacy fixture.'
    }
    $without = & $inspect -OutputDirectory $directory -SourceDepthDX11 1
    if ($without.arguments.Count -or ($without.source -join ',') -cne 'SourceMaxFrameLatency=0,SourceWindowed=0,SourceDepthDX11=1') {
        throw 'Requesting source depth must not inject drawings or DEV sampling.'
    }
    foreach ($api10 in 'dx10','dx10.1') {
        $raw = & $inspect -OutputDirectory $directory -Api $api10 -Architecture x86 -SceneFields
        if (($raw.arguments -join ' ') -cne '--scene-fields' -or $raw.source -match 'Depth|Scene') {
            throw 'DX10 motion must not require a depth or SDK setting.'
        }
        $camera = & $inspect -OutputDirectory $directory -Api $api10 -SceneFields -DepthScene -DepthCamera -DepthGapAt 3 -DepthGapFrames 2
        if (($camera.arguments -join ' ') -cne '--scene-fields --depth-scene --depth-camera --depth-gap-at 3 --depth-gap-frames 2') {
            throw 'DX10 motion and scheduled camera/depth arguments diverged.'
        }
        $views = @(@{event='started';api=$api10;scene_fields='dx10-mrt';scene_motion_dxgi=16},
                   @{event='finished';api=$api10;frames=9;scene_fields_frames=9;scene_fields_resets=1})
        Assert-PipelineSceneFields $views $api10
        $views[0].scene_motion_dxgi = 34
        $rejected = $false
        try { Assert-PipelineSceneFields $views $api10 } catch { $rejected = $true }
        if (!$rejected) { throw 'DX10 RG16F was reported as RG32F.' }
    }
    $mrt = & $inspect -OutputDirectory $directory -Api dx12 -Architecture x86 -SceneFields
    if (($mrt.arguments -join ' ') -cne '--scene-fields' -or $mrt.source -match 'Depth|Scene') {
        throw 'DX12 motion fixture must run without a depth observer setting.'
    }
    $mrtDepth = & $inspect -OutputDirectory $directory -Api dx12 -SceneFields -DepthScene -DepthGapAt 3 -DepthGapFrames 2
    if (($mrtDepth.arguments -join ' ') -cne '--scene-fields --depth-scene --depth-gap-at 3 --depth-gap-frames 2') {
        throw 'DX12 depth gap must retain the motion scene.'
    }
    Assert-PipelineSceneFields @(@{event='started';api='dx12';scene_fields='dx12-mrt'},
        @{event='finished';api='dx12';frames=42;scene_fields_frames=42;scene_fields_resets=2}) dx12
    $snorm = & $inspect -OutputDirectory $directory -Api dx12 -Architecture x86 -SceneFields `
        -SceneMotionSnorm -DepthScene
    if (($snorm.arguments -join ' ') -cne '--scene-fields --scene-motion-snorm --depth-scene') {
        throw 'DX12 SNORM should change only the fixture motion target.'
    }
    $snormEvents = @(@{event='started';api='dx12';scene_fields='dx12-mrt';scene_motion_dxgi=13},
                     @{event='finished';api='dx12';frames=42;scene_fields_frames=42;scene_fields_resets=2})
    Assert-PipelineSceneFields $snormEvents dx12 $true
    # DX10 and the FSR2 source use RGBA8; the ordinary SDR8 fixture uses BGRA8.
    Assert-PipelineSourceSignal sdr8 'sRGB BT.709 D65 RGBA8' @{color=0;format=28}
    Assert-PipelineSourceSignal sdr8 'sRGB BT.709 D65 BGRA8' @{color=0;format=87}
    foreach ($wrong in @(@{color=0;format=87},@{color=12;format=28})) {
        $rejected = $false
        try { Assert-PipelineSourceSignal sdr8 'sRGB BT.709 D65 RGBA8' $wrong } catch { $rejected = $true }
        if (!$rejected) { throw 'Accepted changed source channels or color space.' }
    }
    $snormEvents[0].scene_motion_dxgi = 34
    $rejected = $false
    try { Assert-PipelineSceneFields $snormEvents dx12 $true } catch { $rejected = $true }
    if (!$rejected) { throw 'DX12 RG16F cannot establish an SNORM source.' }
    $vkFields = & $inspect -OutputDirectory $directory -Api vk -Architecture x86 -SceneFields
    if (($vkFields.arguments -join ' ') -cne '--scene-fields' -or $vkFields.source -match 'Depth|Scene') {
        throw 'Vulkan MRT scene must only change the source application.'
    }
    $vkEvents = @(@{event='started';api='vk';scene_fields='vk-mrt'},
                  @{event='finished';api='vk';frames=60;scene_fields_frames=60;scene_fields_resets=1})
    Assert-PipelineSceneFields $vkEvents vk
    $vkEvents[0].scene_fields = 'ue4-taa'
    $rejected = $false
    try { Assert-PipelineSceneFields $vkEvents vk } catch { $rejected = $true }
    if (!$rejected) { throw 'Accepted a mismatched scene field pass.' }
    $taa = & $inspect -OutputDirectory $directory -Api dx11 -Architecture x86 -SceneFields
    if (($taa.arguments -join ' ') -cne '--scene-fields' -or $taa.source -match 'Depth|Scene') {
        throw 'Temporal fixture must only change the source scene.'
    }
    $events = @(@{event='started';api='dx11';scene_fields='ue4-taa'},
                @{event='finished';api='dx11';frames=8;scene_fields_frames=8;scene_fields_resets=2})
    Assert-PipelineSceneFields $events
    $cut = & $inspect -OutputDirectory $directory -Api dx11 -SceneFields -SceneCutAt 5
    if (($cut.arguments -join ' ') -cne '--scene-fields --scene-cut-at 5') { throw 'Missing deterministic camera cut.' }
    Assert-PipelineSceneFields @($events[0],@{event='scene_cut';frame=5;present_qpc=11;return_qpc=12},$events[-1]) dx11 -CutAt 5
    # FSR2 cut and depth direction are independent source fixture options.
    $cutFsr2 = & $inspect -OutputDirectory $directory -Api dx12 -EmbeddedFsr2 -SceneCutAt 5
    if (($cutFsr2.arguments -join ' ') -cne '--scene-cut-at 5') { throw 'Missing embedded FSR2 reset argument.' }
    $hud = & $inspect -OutputDirectory $directory -Api dx12 -Architecture x86 -EmbeddedFsr2 -SceneHud
    if (($hud.arguments -join ' ') -cne '--scene-hud') { throw 'Missing opt-in DX12 HUD argument.' }
    $hudEvents = @(@{event='started';scene_hud=$true},
                   @{event='fsr2_hud_sample';frame=0;rgba=@(255,191,0,255)},
                   @{event='finished';frames=8;fsr2_hud_frames=8})
    Assert-PipelineFsr2Probes $hudEvents -SceneHud
    $rejected = $false
    try { Assert-PipelineFsr2Probes @($hudEvents[0],$hudEvents[-1]) -SceneHud } catch { $rejected = $true }
    if (!$rejected) { throw 'Accepted DX12 HUD without a swap-chain pixel.' }
    foreach ($direction in 'Forward','Reversed') {
        $plan = & $inspect -OutputDirectory $directory -Api dx12 -EmbeddedFsr2 -Fsr2DepthDirection $direction
        if (($plan.arguments -join ' ') -cne "--fsr2-depth-direction $($direction.ToLowerInvariant())") {
            throw 'Missing independent FSR2 depth direction argument.'
        }
        $far = if ($direction -eq 'Forward') {1} else {0}
        $near = if ($direction -eq 'Forward') {.25} else {.75}
        $source = @(@{event='started';fsr2_depth_direction=$direction.ToLowerInvariant()},
                    @{event='fsr2_depth_sample';frame=0;distant=$far;near=$near},
                    @{event='finished';frames=8;fsr2_depth_frames=8})
        Assert-PipelineFsr2Probes $source 0 $direction
        $source[1].near = 1 - $near
        $rejected = $false
        try { Assert-PipelineFsr2Probes $source 0 $direction } catch { $rejected = $true }
        if (!$rejected) { throw 'Accepted incorrect FSR2 depth pixel.' }
    }
    foreach ($receipt in 'ReadOnly','Disjoint','Overlap') {
        $plan = & $inspect -OutputDirectory $directory -Api dx12 -EmbeddedFsr2 -Fsr2DepthDirection Forward -Fsr2ReceiptProbe $receipt
        if (($plan.arguments -join ' ') -cne " --fsr2-depth-direction forward --fsr2-receipt-probe $($receipt.ToLowerInvariant())".Trim()) {
            throw 'Missing FSR2 receipt fixture option.'
        }
        $readOnly = $receipt -eq 'ReadOnly'
        $offset = if ($receipt -eq 'Disjoint') {65536} else {0}
        $probe = @{event='fsr2_receipt_sample';frame=1;read_only=[int]$readOnly;alias=[int](!$readOnly);allocation_bytes=65536;after_offset=$offset;motion_x=0;motion_y=0}
        $source = @(@{event='started';fsr2_receipt_probe=$receipt.ToLowerInvariant();fsr2_depth_direction='forward'},
                    $probe, @{event='fsr2_depth_sample';frame=0;distant=1;near=.25},
                    @{event='finished';frames=8;fsr2_depth_frames=8;fsr2_receipt_frames=8;fsr2_read_only_frames=$(if ($readOnly) {7} else {0});fsr2_alias_frames=$(if ($readOnly) {0} else {8})})
        Assert-PipelineFsr2Probes $source 0 Forward $receipt
    }
    $reset = @(@{event='started';fsr2_cut_at=5},
               @{event='scene_cut';frame=5;present_qpc=11;return_qpc=12},
               @{event='fsr2_reset_probe';frame=5;frame_index=0;prior_read=0},
               @{event='fsr2_reset_probe';frame=6;frame_index=1;prior_read=1},
               @{event='finished';frames=8;fsr2_cut_probe_frames=2})
    Assert-PipelineFsr2Probes $reset 5
    $reset[2].prior_read = 1
    $rejected = $false
    try { Assert-PipelineFsr2Probes $reset 5 } catch { $rejected = $true }
    if (!$rejected) { throw 'Accepted FSR2 history read on camera cut.' }
    foreach ($bad in @(@{Api='dx12';SceneCutAt=5}, @{Api='dx12';Fsr2DepthDirection='Forward'},
                       @{Api='dx12';SceneHud=$true}, @{Api='dx11';EmbeddedFsr2=$true;SceneHud=$true})) {
        $rejected = $false
        try { & $inspect -OutputDirectory $directory @bad | Out-Null } catch { $rejected = $true }
        if (!$rejected) { throw 'Accepted FSR2 option outside applicable fixture.' }
    }
    foreach ($key in 'scene_fields_frames','scene_fields_resets') {
        $events[-1][$key] = if ($key -eq 'scene_fields_frames') { 7 } else { 8 }
        $rejected = $false
        try { Assert-PipelineSceneFields $events } catch { $rejected = $true }
        if (!$rejected) { throw "Accepted invalid scene field count $key" }
        $events[-1].scene_fields_frames = 8
    }
    $scene = & $inspect -OutputDirectory $directory -DepthScene
    if (($scene.arguments -join ' ') -cne '--depth-scene' -or $scene.source -match 'Depth') {
        throw 'Depth geometry without source depth must remain a control.'
    }
    foreach ($apiName in 'dx10','dx10.1','dx11','dx12','vk') {
        $camera = & $inspect -OutputDirectory $directory -Api $apiName -DepthScene -DepthCamera -DepthGapAt 3 -DepthGapFrames 2
        if (($camera.arguments -join ' ') -cne '--depth-scene --depth-camera --depth-gap-at 3 --depth-gap-frames 2' -or
                $camera.source -match 'Depth|Camera') { throw 'Camera motion must only change the source scene.' }
    }
    $mapped = & $inspect -OutputDirectory $directory -Api dx11 -DepthScene -DepthCamera -MappedDepthCamera -DepthGapAt 3 -DepthGapFrames 2
    if (($mapped.arguments -join ' ') -cne '--depth-scene --depth-camera --mapped-depth-camera --depth-gap-at 3 --depth-gap-frames 2' -or
            $mapped.source -match 'Depth|Camera') { throw 'Mapped camera uploads must only change the DX11 fixture.' }
    foreach ($apiName in 'dx12','vk') {
        $plan = & $inspect -OutputDirectory $directory -Api $apiName -DepthScene -DepthSamples 1 -DepthReversed -DepthGapAt 3 -DepthGapFrames 2
        if (($plan.arguments -join ' ') -cne '--depth-scene --depth-samples 1 --depth-reversed --depth-gap-at 3 --depth-gap-frames 2') {
            throw "Incorrect $apiName depth scene parameters."
        }
    }
    $depth = & $inspect -OutputDirectory $directory -SourceDepthDX11 2 -DevControl -DevDepthDX11Gpu -FullscreenMode Follow -DepthScene -DepthGapAt 3 -DepthGapFrames 2
    if (($depth.arguments -join ' ') -cne '--depth-scene --depth-gap-at 3 --depth-gap-frames 2' -or
        ($depth.source -join ',') -cne 'SourceMaxFrameLatency=0,SourceDepthDX11=2,DevDepthDX11=1,DevDepthDX11Gpu=1,[RenoDX.DLSS5],NRFullscreenMode=0') {
        throw 'Unexpected DX11 depth controls or INI section.'
    }
    $glDepth = & $inspect -OutputDirectory $directory -Api gl -SourceDepthGL 1 -DepthScene -DepthGapAt 3 -DepthGapFrames 2 -DpiUnaware -FullscreenMode Follow
    if (($glDepth.arguments -join ' ') -cne '--depth-scene --depth-gap-at 3 --depth-gap-frames 2 --dpi-unaware' -or
        ($glDepth.source -join ',') -cne 'SourceMaxFrameLatency=0,SourceDepthGL=1,[RenoDX.DLSS5],NRFullscreenMode=0') {
        throw 'DPI-unaware OpenGL fixture must preserve the geometry controls and source-only depth option.'
    }
    $glControl = & $inspect -OutputDirectory $directory -Api gl -SourceDepthGL 2
    if ($glControl.arguments.Count -or ($glControl.source -join ',') -cne 'SourceMaxFrameLatency=0,SourceWindowed=0,SourceDepthGL=2') {
        throw 'OpenGL FP32 request must not inject synthetic scenes or DPI overrides.'
    }
    $depthRows = @(
        @{event='started'; api='dx11'; depth_scene='D24S8'; depth_compare='LESS'; depth_clear=1
            depth_gap_at=3; depth_gap_frames=2; hwnd=55; width=1280; height=720}
        foreach ($f in 0,3,4,5) {
            $resized = $f -ge 4
            @{event='depth_scene'; frame=$f; hwnd=55; bound=[int]($f -lt 3 -or $f -ge 5)
                generation=1 + [int]$resized; width=1280 - 320 * [int]$resized; height=720 - 180 * [int]$resized
                hr=0; present_qpc=10 + $f; return_qpc=11 + $f}
        }
        @{event='finished'; quit=0; depth_draw_frames=5; depth_generations=2; frames=7}
    ) | ForEach-Object { [pscustomobject]$_ }
    Assert-PipelineDepthScene $depthRows 3 2 4
    $cameraRows = @($depthRows | ForEach-Object { $_.PSObject.Copy() })
    $cameraRows[0] | Add-Member -NotePropertyName depth_camera -NotePropertyValue $true
    $cameraRows[-1] | Add-Member -NotePropertyName depth_camera_frames -NotePropertyValue 5
    Assert-PipelineDepthScene $cameraRows 3 2 4 -Camera $true
    $cameraRows[0] | Add-Member -NotePropertyName mapped_depth_camera -NotePropertyValue $false
    $rejected = $false
    try { Assert-PipelineDepthScene $cameraRows 3 2 4 -Camera $true -MappedCamera $true } catch { $rejected = $true }
    if (!$rejected) { throw 'Accepted an unmapped camera as a WRITE_DISCARD upload.' }
    $cameraRows[0].mapped_depth_camera = $true
    Assert-PipelineDepthScene $cameraRows 3 2 4 -Camera $true -MappedCamera $true
    $cameraRows[-1].depth_camera_frames = 4
    $rejected = $false
    try { Assert-PipelineDepthScene $cameraRows 3 2 4 -Camera $true } catch { $rejected = $true }
    if (!$rejected) { throw 'Accepted a missing camera binding.' }
    foreach ($backend in 'dx10','dx10.1','dx11','dx12') {
        $follow = $backend -ne 'dx12'
        $resize = & $inspect -OutputDirectory $directory -Api $backend -AutoResizeClient:$follow -PreserveSourceSize -FullscreenMode Borderless
        if (($resize.source -join ',') -cne 'SourceMaxFrameLatency=0,SourcePreserveSize=1,[RenoDX.DLSS5],NRFullscreenMode=1' -or
            ($resize.arguments -join ' ') -cne $(if ($follow) { '--auto-resize-client' } else { '' })) {
            throw 'Client resize controls must remain in their respective fixture and bridge sections.'
        }
    }
    $followOnly = & $inspect -OutputDirectory $directory -AutoResizeClient -ResizeAt 4 -DepthScene
    if (($followOnly.arguments -join ' ') -cne '--auto-resize-client --depth-scene' -or $followOnly.source -match 'Preserve') {
        throw 'Client resizing must not depend on the borderless bridge option.'
    }
    foreach ($backend in 'dx10','dx10.1','dx11') {
        $pair = @{Api=$backend; AutoResizeClient=$true; ResizeAt=3; ResizeRestoreAt=6; ModeProbe=$true
                  PreserveSourceSize=$true; FullscreenMode='Borderless'; OutputDirectory=$directory}
        $plan = & $inspect @pair
        $popup = & $inspect @pair -SourceBorderless
        $old = & $inspect @pair -UseStartupResizeStyle
        if (($plan.arguments -join ' ') -cne '--auto-resize-client --resize-restore-at 6 --mode-probe' -or
            ($popup.arguments -join ' ') -cne "--borderless $($plan.arguments -join ' ')" -or
            ($old.arguments -join ' ') -cne '--auto-resize-client --use-startup-resize-style --resize-restore-at 6 --mode-probe') {
            throw 'Wrong source window style or second resize arguments.'
        }
    }
    $csv = @('frame,width,height,begin_qpc,present_qpc,return_qpc,status','0,1920,1080,6,10,11,0','1,1920,1080,12,13,14,0')
    $auto = @(
        [pscustomobject]@{event='started';api='dx11';hwnd=55;auto_resize_client=$true;wm_size_count=1}
        [pscustomobject]@{event='auto_resize_client';frame=0;hwnd=55;wm_size_count=1;wm_size_qpc=4;qpc=7;return_qpc=8
                          hr=0;previous_width=1280;previous_height=720;width=1920;height=1080}
        [pscustomobject]@{event='finished';quit=0;frames=2;auto_resize_count=1;wm_size_count=1;pending_wm_size=0;width=1920;height=1080}
    )
    Assert-PipelineAutoResize $auto $csv
    $early = [pscustomobject]@{event='abrupt';frames=1;auto_resize_count=1;wm_size_count=2;pending_wm_size=2}
    Assert-PipelineAutoResize @($auto[0],$auto[1],$early) $csv[0..1] 1
    $stable = $auto[2].PSObject.Copy()
    $stable.auto_resize_count = 0
    Assert-PipelineAutoResize @($auto[0],$stable) $csv
    foreach ($bad in @{hwnd=56}, @{frame=2}, @{return_qpc=12}, @{width=1280}, @{wm_size_count=0}, @{hr=-1}) {
        $copy = $auto[1].PSObject.Copy()
        foreach ($key in $bad.Keys) { $copy.$key = $bad[$key] }
        try { Assert-PipelineAutoResize @($auto[0],$copy,$auto[2]) $csv }
        catch { continue }
        throw 'Accepted an invalid automatic client resize.'
    }
    $initialDepth = $depthRows[1].PSObject.Copy()
    $initialDepth.width = 1920
    $initialDepth.height = 1080
    $initialDepth.generation = 2
    $finishedDepth = $depthRows[-1].PSObject.Copy()
    $finishedDepth.frames = $finishedDepth.depth_draw_frames = 2
    $initialStart = $depthRows[0].PSObject.Copy()
    $initialStart.depth_gap_at = $initialStart.depth_gap_frames = 0
    Assert-PipelineDepthScene @($initialStart,$auto[1],$initialDepth,$finishedDepth) 0 0 0
    $restored = $depthRows[1].PSObject.Copy()
    $restored.generation = 3
    $restored.frame = 6
    $restored.present_qpc = 16
    $restored.return_qpc = 17
    $restoredEnd = $depthRows[-1].PSObject.Copy()
    $restoredEnd.depth_generations = 3
    $twice = $depthRows[0..4] + @($restored,$restoredEnd)
    Assert-PipelineDepthScene $twice 3 2 4 -RestoreAt 6
    $rejected = $false
    try { Assert-PipelineDepthScene $depthRows 3 2 4 -RestoreAt 6 } catch { $rejected = $true }
    if (!$rejected) { throw 'Accepted a missing second depth generation.' }
    $pairStart = $auto[0].PSObject.Copy()
    $pairStart | Add-Member -NotePropertyMembers @{width=1280;height=720;resize_restore_at=2;resize_window_style='current'}
    $pairEnd = $stable.PSObject.Copy()
    $pairEnd.frames = 3
    $pairEnd.width = 1280
    $pairEnd.height = 720
    $twoMoves = @($csv[0],'0,1280,720,6,10,11,0','1,960,540,12,13,14,0','2,1280,720,15,16,17,0')
    Assert-PipelineAutoResize @($pairStart,$pairEnd) $twoMoves 0 1 2
    $twoMoves[2] = '1,996,643,12,13,14,0'
    $rejected = $false
    try { Assert-PipelineAutoResize @($pairStart,$pairEnd) $twoMoves 0 1 2 } catch { $rejected = $true }
    if (!$rejected) { throw 'Accepted an outer window size as the application buffer size.' }
    $geometry = @{event='display_mode';hwnd=55;dpi=288;desktop_matches_initial=1;monitor_rect=@(0,0,3840,2160)}
    $before = [pscustomobject]($geometry + @{stage='before_create';style=348782592;ex_style=256})
    $moving = [pscustomobject]($geometry + @{stage='resize';frame=1;desc_hr=0;last_resize_hr=0;desc_hwnd=55
        width=960;height=540;desc_width=960;desc_height=540;client_width=960;client_height=540
        client_rect=@(0,0,960,540);wm_size_count=1;pending_wm_size=1})
    $active = [pscustomobject]($geometry + @{stage='before_exit';width=960;height=540;monitor_filled=1
        client_width=3840;client_height=2160})
    $released = [pscustomobject]($geometry + @{stage='released';style=348782592;ex_style=256;client_width=960;client_height=540})
    $probe = @($pairStart,$before,$moving,$active,$released,$stable)
    $receipt = 'NR-BRIDGE source_hwnd=55 SourceBorderless=1 original=0,0,960,540 hr=00000000 action=reset size_filtered=1'
    Assert-PipelinePreservedResize $probe $receipt 1 0 $false
    foreach ($field in 'dpi','client_width','style') {
        $released.$field--
        $rejected = $false
        try { Assert-PipelinePreservedResize $probe $receipt 1 0 $false } catch { $rejected = $true }
        $released.$field++
        if (!$rejected) { throw "Accepted an incorrect restored $field." }
    }
    # The stale frame adds the caption to a popup. Its real client no longer
    # matches ResizeBuffers, so the monitor-sized WM_SIZE must reach the game.
    $pairStart.resize_window_style = 'startup'
    $moving.client_width = 996
    $moving.client_height = 643
    $moving.client_rect = @(0,0,996,643)
    $control = $receipt.Replace('960,540','996,643').Replace('size_filtered=1','size_filtered=0')
    $callback = [pscustomobject]@{event='auto_resize_client';frame=2;wm_size_count=2;width=3840;height=2160}
    $controlEnd = [pscustomobject]@{event='finished';wm_size_count=2;auto_resize_count=1}
    $controlRows = @($pairStart,$before,$moving,$callback,$active,$released,$controlEnd)
    Assert-PipelinePreservedResize $controlRows $control 1 0 $true
    $rejected = $false
    try { Assert-PipelinePreservedResize $controlRows ($control.Replace('filtered=0','filtered=1')) 1 0 $true }
    catch { $rejected = $true }
    if (!$rejected) { throw 'Accepted a suppressed WM_SIZE for a mismatched client.' }
    $tags = @(
        @{event='metadata';stage='initial';frame=0;hr=0;qpc=1;return_qpc=2;mastering_max_nits=1000}
        @{event='auto_resize_client';frame=1}
        @{event='signal';frame=1}
        @{event='metadata';stage='initial';frame=1;hr=0;qpc=4;return_qpc=5;mastering_max_nits=1000}
        @{event='metadata';stage='change';frame=3;hr=0;qpc=8;return_qpc=9;mastering_max_nits=4000}
        @{event='metadata';stage='clear';frame=4;hr=0;qpc=12;return_qpc=13}
    ) | ForEach-Object { [pscustomobject]$_ }
    $ack = @(
        @{source_qpc=6;metadata_kind=2;metadata_result=0;mastering_max_nits=1000}
        @{source_qpc=10;metadata_kind=2;metadata_result=0;mastering_max_nits=4000}
        @{source_qpc=14;metadata_kind=1;metadata_result=0}
    )
    Assert-PipelineDxgiMetadata $tags $ack 3 4 $true
    Assert-PipelineDxgiMetadata $tags[0,4,5] $ack 3 4 $false
    Assert-PipelineDxgiMetadata ($tags[0..3] + [pscustomobject]@{event='abrupt';frames=2}) $ack[0..0] 3 4 $true
    foreach ($bad in @($tags[0,1,2,4,5],$tags[0,1,2,3,5])) {
        try { Assert-PipelineDxgiMetadata $bad $ack 3 4 $true }
        catch { continue }
        throw 'Accepted missing HDR10 metadata after automatic resize.'
    }
    $rejected = $false
    try { Assert-PipelineDxgiMetadata $tags $ack[1,2] 3 4 $true }
    catch { $rejected = $true }
    if (!$rejected) { throw 'Accepted missing Carrier acknowledgement of the replayed HDR10 tag.' }
    # Same DXGI contract for DX10(.1) and DX11: keep the 4000-nit change over
    # both manual rebuilds and clear it only after the third session starts.
    # Each acknowledgement must be inside its own source-QPC interval.
    $stages = @($tags[0],$tags[4])
    $receipts = @($ack[0],$ack[1])
    foreach ($i in 1,2) {
        $stages += [pscustomobject]@{event='signal';frame=3 + $i}
        $stages += [pscustomobject]@{event='metadata';stage='change';frame=3 + $i;hr=0;qpc=8 + 4*$i
            return_qpc=9 + 4*$i;mastering_max_nits=4000}
        $receipts += @{source_qpc=10 + 4*$i;metadata_kind=2;metadata_result=0;mastering_max_nits=4000}
    }
    $stages += [pscustomobject]@{event='metadata';stage='clear';frame=6;hr=0;qpc=20;return_qpc=21}
    $receipts += @{source_qpc=22;metadata_kind=1;metadata_result=0}
    Assert-PipelineDxgiMetadata $stages $receipts 3 6 $true
    foreach ($bad in @{mastering_max_nits=1000}, @{metadata_result=1}, @{metadata_kind=1}, @{source_qpc=16}, @{source_qpc=20}) {
        $copy = $receipts.Clone()
        $copy[3] = $copy[3].Clone()
        foreach ($key in $bad.Keys) { $copy[3][$key] = $bad[$key] }
        try { Assert-PipelineDxgiMetadata $stages $copy 3 6 $true }
        catch { continue }
        throw 'Accepted a stale, late or unacknowledged HDR10 replay in the final DXGI session.'
    }
    Write-Host 'STATIC: repeated DX10/11 client rebuilds, startup-style mismatch, restore and HDR10 acknowledgement boundaries passed.'
    Write-Host 'STATIC: DXGI source preservation, client resize, normal/abrupt exits, depth and HDR10 replay passed.'
    $default10 = & $inspect -OutputDirectory $directory -Api dx10.1
    if ($default10.arguments.Count -or $default10.dx10_feature_level) { throw 'DX10.1 default arguments changed.' }
    $level10 = [pscustomobject]@{api='dx10.1'; dx10_feature_level_requested=0xa100; dx10_feature_level=0xa100}
    Assert-PipelineDx10FeatureLevel $level10 ''
    foreach ($level in '10.1','10.0',10.0) {
        $plan10 = & $inspect -OutputDirectory $directory -Api dx10.1 -Dx10FeatureLevel $level -DepthScene -DepthSamples 4
        $name = if ($level -eq '10.1') { '10.1' } else { '10.0' }
        if ($plan10.dx10_feature_level -cne $name -or
            ($plan10.arguments -join ' ') -cne "--dx10-feature-level $name --depth-scene --depth-samples 4") {
            throw 'Unexpected DX10.1 feature level arguments.'
        }
        $level10.dx10_feature_level = $level10.dx10_feature_level_requested = if ($name -eq '10.1') { 0xa100 } else { 0xa000 }
        Assert-PipelineDx10FeatureLevel $level10 $name
    }
    foreach ($bad in @{api='dx10'}, @{dx10_feature_level=0xa100}, @{dx10_feature_level_requested=0xa100}) {
        $copy = $level10.PSObject.Copy()
        foreach ($key in $bad.Keys) { $copy.$key = $bad[$key] }
        try { Assert-PipelineDx10FeatureLevel $copy '10.0' }
        catch { continue }
        throw 'Accepted a mismatched DX10.1 feature level.'
    }
    $level10 | Add-Member -NotePropertyMembers @{pid=77; hwnd=55; depth_samples=4}
    $line10 = 'NR-BRIDGE depth10 evidence=cpu_events source_hwnd=55 generation=2 fl=a000 posted_live=7 posted_sequence=42 samples=4 borrowed=5'
    $session10 = @{type='session'; source_pid=77; source_window=55; generation=2; api=0xa000; processor_pid=9; session_qpc=3}
    $present10 = @{type='frame'; source_pid=77; generation=2; processor_pid=9; session_qpc=3; sequence=42
        redraw=$false; visible=$true; present_result=0}
    Assert-PipelineDx10MsaaFallback $level10 $line10 @($session10,$present10)
    foreach ($bad in $line10.Replace('borrowed=5','borrowed=0'), $line10.Replace('samples=4','samples=1'),
                     $line10.Replace('a000','a100'), $line10.Replace('sequence=42','sequence=43'),
                     "$line10`nNR-BRIDGE SourceDepthDX10=2 generation=2 slot=0 format=41 record_hr=00000000") {
        try { Assert-PipelineDx10MsaaFallback $level10 $bad @($session10,$present10) }
        catch { continue }
        throw 'Accepted unproven FL10_0 MSAA fallback or an unexpected depth export.'
    }
    foreach ($bad in @{visible=$false}, @{redraw=$true}, @{session_qpc=5}, @{generation=4}, @{present_result=-1}) {
        $copy = $present10.Clone()
        foreach ($key in $bad.Keys) { $copy[$key] = $bad[$key] }
        try { Assert-PipelineDx10MsaaFallback $level10 $line10 @($session10,$copy) }
        catch { continue }
        throw 'Accepted a mismatched FL10_0 color Present.'
    }
    Write-Host 'STATIC: DX10.1 requested and observed feature level, FL10_0 MSAA depth rejection and color receipts passed.'
    $control10 = & $inspect -OutputDirectory $directory -Api dx10 -DepthScene
    $noScene10 = & $inspect -OutputDirectory $directory -Api dx10 -SourceDepthDX10 1
    if (($control10.arguments -join ' ') -cne '--depth-scene' -or $control10.source -match 'Depth' -or
        $noScene10.arguments.Count -or ($noScene10.source -join ',') -cne 'SourceMaxFrameLatency=0,SourceWindowed=0,SourceDepthDX10=1') {
        throw 'DX10 geometry, transport and diagnostics must remain independent.'
    }
    $depth10 = & $inspect -OutputDirectory $directory -Api dx10.1 -SourceDepthDX10 2 -DevControl -DevDepthDX10 `
        -DepthScene -DepthSamples 4 -DepthReversed -DepthGapAt 3 -DepthGapFrames 2 -FullscreenMode Follow
    if (($depth10.arguments -join ' ') -cne '--depth-scene --depth-samples 4 --depth-reversed --depth-gap-at 3 --depth-gap-frames 2' -or
        ($depth10.source -join ',') -cne 'SourceMaxFrameLatency=0,SourceDepthDX10=2,DevDepthDX10=1,[RenoDX.DLSS5],NRFullscreenMode=0') {
        throw 'Unexpected DX10.1 depth controls or INI section.'
    }
    foreach ($reversed in $false,$true) {
        $sourceApi = if ($reversed) { 'dx10.1' } else { 'dx10' }
        $sampleCount = if ($reversed) { 4 } else { 1 }
        $rows10 = @($depthRows | ForEach-Object { $_.PSObject.Copy() })
        $rows10[0].api = $sourceApi
        $rows10[0].depth_compare = if ($reversed) { 'GREATER' } else { 'LESS' }
        $rows10[0].depth_clear = [int](!$reversed)
        $rows10[0] | Add-Member -NotePropertyMembers @{
            depth_near=if ($reversed) { 0.8 } else { 0.2 }
            depth_far=if ($reversed) { 0.2 } else { 0.8 }
        }
        foreach ($row in $rows10[0..4]) { $row | Add-Member -NotePropertyName depth_samples -NotePropertyValue $sampleCount }
        $expect = @{ FixtureApi=$sourceApi; DepthSamples=if ($reversed) { 4 } else { 0 }; Reversed=$reversed }
        Assert-PipelineDepthScene $rows10 3 2 4 @expect
        foreach ($bad in @{depth_clear=[int]$reversed}, @{depth_compare='ALWAYS'}, @{depth_near=1}, @{depth_far=0},
                          @{depth_samples=2}, @{api='dx11'}, @{bound=1}, @{generation=1}) {
            $copy = @($rows10 | ForEach-Object { $_.PSObject.Copy() })
            foreach ($key in $bad.Keys) {
                $index = if ($key -in 'bound','generation','depth_samples') { 3 } else { 0 }
                $copy[$index].$key = $bad[$key]
            }
            try { Assert-PipelineDepthScene $copy 3 2 4 @expect }
            catch { continue }
            throw "Accepted mismatched $sourceApi depth receipt."
        }
    }
    Write-Host 'STATIC: DX10 and DX10.1 depth controls, sample count, reversed Z, gap and rebuild receipts passed.'
    foreach ($bad in @{bound=1}, @{frame=3}, @{generation=1}, @{width=1280}, @{hwnd=100}, @{hr=-1}) {
        $copy = $depthRows.Clone()
        $copy[3] = $depthRows[3].PSObject.Copy()
        foreach ($key in $bad.Keys) { $copy[3].$key = $bad[$key] }
        try { Assert-PipelineDepthScene $copy 3 2 4 }
        catch { continue }
        throw 'Accepted stale or mismatched DX11 depth binding.'
    }
    foreach ($maximum in 0,1) {
        $range = & $inspect -OutputDirectory $directory -DepthScene -DepthViewportMax $maximum
        if (($range.arguments -join ' ') -cne "--depth-scene --depth-viewport-max $maximum") {
            throw 'Lost explicit viewport boundary.'
        }
    }
    $split = & $inspect -OutputDirectory $directory -DepthScene -DepthClearBeforePresent -DepthViewportMax 0.98 -DepthComplementary
    if (($split.arguments -join ' ') -cne '--depth-scene --depth-clear-before-present --depth-viewport-max 0.98 --depth-complementary' -or
        $split.source -match 'Depth') { throw 'Unexpected complementary depth arguments or source policy.' }
    $parts = @($depthRows | ForEach-Object { $_.PSObject.Copy() })
    $parts[0] | Add-Member -NotePropertyMembers @{
        depth_clear_before_present=1; depth_viewport_max=0.980000019; depth_near=0.196; depth_far=0.996
        depth_complementary=$true
    }
    $parts[-1] | Add-Member -NotePropertyMembers @{depth_closing_clears=5; depth_complementary_frames=5}
    foreach ($row in $parts[1..4]) {
        $row | Add-Member -NotePropertyMembers @{
            viewport_max=if ($row.bound) {0.980000019}
            complement_min=if ($row.bound) {0.980000019}
            complement_max=if ($row.bound) {1}
            split_x=if ($row.bound) {$row.width / 2}
            clear_qpc=if ($row.bound) {$row.present_qpc - 2} else {0}
            clear_return_qpc=if ($row.bound) {$row.present_qpc - 1} else {0}
        }
    }
    Assert-PipelineDepthScene $parts 3 2 4 '' $true 0.98 $true
    foreach ($bad in @(0,'depth_far',0.784), @(0,'depth_complementary',$false), @(1,'complement_min',0),
                     @(1,'complement_max',0.98), @(2,'complement_min',0.98), @(4,'split_x',640),
                     @(-1,'depth_complementary_frames',4)) {
        $index, $property, $value = $bad
        $copy = $parts.Clone()
        $copy[$index] = $parts[$index].PSObject.Copy()
        $copy[$index].$property = $value
        try { Assert-PipelineDepthScene $copy 3 2 4 '' $true 0.98 $true }
        catch { continue }
        throw "Accepted incorrect DX11 complementary receipt field $property."
    }
    foreach ($action in 'discard-view','discard-resource','swap-state','rewrite') {
        $rewrite = $action -eq 'rewrite'
        $extra = if ($rewrite) { @{DepthClearBeforePresent=$true; DepthViewportMax=0.98} } else { @{} }
        $gap = & $inspect -OutputDirectory $directory -DepthScene -DepthGapAt 3 -DepthGapFrames 2 -DepthGapAction $action @extra
        $range = if ($rewrite) { ' --depth-clear-before-present --depth-viewport-max 0.98' } else { '' }
        if (($gap.arguments -join ' ') -cne "--depth-scene$range --depth-gap-at 3 --depth-gap-frames 2 --depth-gap-action $action") {
            throw 'Missing DX11 depth action argument.'
        }
        $rows = @($depthRows | ForEach-Object { $_.PSObject.Copy() })
        $rows[0] | Add-Member -NotePropertyName depth_gap_action -NotePropertyValue $action
        $rows[-1] | Add-Member -NotePropertyName depth_action_frames -NotePropertyValue 2
        $rows[-1].depth_draw_frames = 7
        foreach ($item in $rows[1..4]) {
            $item.bound = 1
            $calls = $item.frame -in 3,4
            $item | Add-Member -NotePropertyMembers @{
                action = if ($calls) { $action } else { 'none' }
                action_qpc = if ($calls) { $item.present_qpc - 2 } else { 0 }
                action_return_qpc = if ($calls) { $item.present_qpc - 1 } else { 0 }
            }
        }
        if ($rewrite) {
            $rows[0] | Add-Member -NotePropertyMembers @{
                depth_clear_before_present=1; depth_viewport_max=0.980000019; depth_near=0.196; depth_far=0.784
            }
            $rows[-1] | Add-Member -NotePropertyName depth_closing_clears -NotePropertyValue 7
            foreach ($item in $rows[1..4]) {
                $item | Add-Member -NotePropertyMembers @{
                    viewport_max=0.980000019; clear_qpc=$item.present_qpc - 4; clear_return_qpc=$item.present_qpc - 3
                }
            }
            foreach ($bad in @{viewport_max=1.0}, @{clear_qpc=0}, @{clear_return_qpc=12}) {
                $copy = $rows.Clone()
                $copy[2] = $rows[2].PSObject.Copy()
                foreach ($key in $bad.Keys) { $copy[2].$key = $bad[$key] }
                try { Assert-PipelineDepthScene $copy 3 2 4 $action $true 0.98 }
                catch { continue }
                throw 'Accepted an unrelated viewport or a rewrite before the closing clear.'
            }
        }
        Assert-PipelineDepthScene $rows 3 2 4 $action $rewrite $extra['DepthViewportMax']
        foreach ($bad in @{bound=0}, @{action='none'}, @{action_qpc=0}, @{action_return_qpc=16}) {
            $copy = $rows.Clone()
            $copy[2] = $rows[2].PSObject.Copy()
            foreach ($key in $bad.Keys) { $copy[2].$key = $bad[$key] }
            try { Assert-PipelineDepthScene $copy 3 2 4 $action $rewrite $extra['DepthViewportMax'] }
            catch { continue }
            throw 'Accepted missing or late DX11 depth intervention.'
        }
    }
    Write-Host 'STATIC: DX11 viewport ranges, complementary draws, closing clear, gap actions, rebuild and resumption passed.'
    $plainGl = & $inspect -Api gl -FullscreenMode Borderless -OutputDirectory $directory
    if ($plainGl.arguments.Count) { throw 'WGL display checks must require explicit opt-in.' }
    foreach ($abi in 'A','W') {
        $gl = & $inspect -Api gl -FullscreenMode Borderless -WglCdsProbe $abi -OutputDirectory $directory
        if (!$gl.foreground -or ($gl.arguments -join ' ') -cne "--wgl-cds-probe $abi" -or
            'NRFullscreenMode=1' -cnotin $gl.source) { throw 'WGL display arguments.' }
        $qpc = 0
        $trace = @(
            @{event='started'; api='gl'; hwnd=33}
            foreach ($stage in 'baseline','test','enter','leave','final') {
                $qpc += 5
                $sample = @{event='wgl_cds'; hwnd=33; thread=44; stage=$stage; abi=$abi; display=1; qpc=$qpc
                    width=3840; height=2160; hz=120; bpp=32; refresh=@(120000,1001); display_changes=0; unchanged=1}
                if ($stage -in 'test','enter','leave') {
                    $sample += @{flags=@{test=2; enter=4; leave=0}[$stage]; result=0; call_qpc=$qpc-2; return_qpc=$qpc-1}
                }
                $sample
            }
            @{event='finished'}
        ) | ForEach-Object { [pscustomobject]$_ }
        $traceLog = foreach ($action in 'enter','leave') {
            "10:20:30:041 [   44] | INFO  | NR-WGL-FSE/2 action=virtual-$action display=\\.\DISPLAY1 requested=3840x2160 observed=3840x2160 hz=120 result=0"
        }
        $log = $traceLog -join [Environment]::NewLine
        $readback = Get-PipelineWglCds $trace $log $abi
        if (!$readback.paired -or !$readback.unchanged) { throw 'WGL display pair not verified.' }
        foreach ($badLog in '', $traceLog[0], ($log + [Environment]::NewLine + $traceLog[1]),
                 $log.Replace('44]', '43]'), $log.Replace('DISPLAY1','DISPLAY2'), $log.Replace('virtual-leave','native'),
                 $log.Replace('requested=3840','requested=1920')) {
            try { $null = Get-PipelineWglCds $trace $badLog $abi }
            catch { continue }
            throw 'Accepted missing, ambiguous or foreign WGL log.'
        }
        foreach ($bad in @{result=-1},@{flags=4},@{refresh=@(120,1)},@{display_changes=1},@{thread=77},@{return_qpc=4}) {
            $copy = $trace.Clone()
            $copy[2] = $trace[2].PSObject.Copy()
            foreach ($key in $bad.Keys) { $copy[2].$key = $bad[$key] }
            try { $null = Get-PipelineWglCds $copy $log $abi }
            catch { continue }
            throw 'Accepted an inconsistent WGL CDS_TEST observation.'
        }
    }
    Write-Host 'STATIC: paired WGL CDS A/W, same-thread proxy evidence and stable desktop passed.'
    $reset = @{ ExclusiveAt=60; WindowedAt=120; ModeProbe=$true; FullscreenMode='Borderless';
        ExclusiveWidth=1920; ExclusiveHeight=1080; Api='dx9' }
    foreach ($api in 'dx9','dx9ex','dx9on12') {
        $reset.Api = $api
        $p = & $inspect -OutputDirectory $directory @reset
        if (!$p.foreground -or ($p.arguments -join ' ') -cne
            '--exclusive-at 60 --exclusive-width 1920 --exclusive-height 1080 --windowed-at 120 --mode-probe') {
            throw 'Missing controlled D3D9 reset arguments.'
        }
    }
    foreach ($bad in @{Api='dx11'},@{ModeProbe=$false},@{FullscreenMode='Follow'},@{Exclusive=$true}) {
        $invalid = $reset.Clone()
        foreach ($key in $bad.Keys) { $invalid[$key] = $bad[$key] }
        try { $null = & $inspect -OutputDirectory $directory @invalid }
        catch { continue }
        throw 'Unexpected acceptance of an invalid D3D9 reset request.'
    }
    $observations = @(
        [pscustomobject]@{event='started'; api='dx9on12'; hwnd=10; mode_probe=$true; exclusive_startup=0
            windowed_width=3840; windowed_height=2160; exclusive_width=1920; exclusive_height=1080}
        foreach ($stage in 'before_create','created','enter','presented','settled','leave','released') {
            $virtual = [int]($stage -in 'enter','presented','settled')
            $width,$height = if ($virtual) { 1920,1080 } else { 3840,2160 }
            $sample = @{event='display_mode'; hwnd=10; stage=$stage; hr=0; has_chain=1; requested_exclusive=$virtual
                frame=@{before_create=0; created=0; enter=60; presented=60; settled=90; leave=120; released=130}[$stage]
                requested_width=$width; requested_height=$height; requested_hz=120 * $virtual; chain_ex_qi_hr=0
                pp_hr=0; pp_width=$width; pp_height=$height; pp_hz=120 * $virtual; pp_hwnd=10; pp_windowed=1 - $virtual
                desktop_matches_initial=1; monitor_rect=@(0,0,3840,2160); desktop_refresh=@(120,1)}
            foreach ($face in 'display','chain_display','display_ex','chain_display_ex') {
                $sample["${face}_hr"] = 0
                $sample["${face}_width"] = $width
                $sample["${face}_height"] = $height
                $sample["${face}_hz"] = 120
            }
            [pscustomobject]$sample
        }
        [pscustomobject]@{event='finished'}
    )
    $null = & $inspect -OutputDirectory $directory @reset
    foreach ($field in 'pp_windowed','pp_hz','display_width','chain_display_height','display_ex_width',
                        'chain_display_ex_hr','desktop_matches_initial') {
        $observations[5].$field++
        try { $null = & $inspect -OutputDirectory $directory @reset; throw "Bad D3D9 readback accepted: $field" }
        catch { if ($_.Exception.Message -notmatch 'D3D9 virtual readback failed: settled frame 90') { throw } }
        $observations[5].$field--
    }
    $observations[6].pp_windowed = 0
    try { $null = & $inspect -OutputDirectory $directory @reset; throw 'Missing D3D9 restoration accepted.' }
    catch { if ($_.Exception.Message -notmatch 'D3D9 virtual readback failed: leave frame 120') { throw } }
    $readback = (Get-Content -LiteralPath (Join-Path $directory 'display-mode.json') -Raw | ConvertFrom-Json).d3d9_readback
    if ($readback.verified -or !$readback.failure) { throw 'Lost D3D9 failure evidence.' }
    $observations = $null
    foreach ($mode in 'none','default','allowed','disallowed') {
        $p = & $inspect -OutputDirectory $directory -Api vk -VkFse $mode
        if ($p.foreground -or ($p.arguments -join ' ') -cne "--vk-fse $mode") { throw 'Wrong Vulkan hint.' }
    }

    $observations = @(
        @{event='started'; hwnd=10; mode_probe=$true; exclusive_startup=1}
        @{event='display_mode'; hwnd=10; frame=0; stage='before_create'}
        @{event='display_mode'; hwnd=10; frame=0; stage='created'}
        @{event='display_mode'; hwnd=10; frame=20; stage='leave'}
        @{event='display_mode'; hwnd=10; frame=50; stage='enter'}
        @{event='display_mode'; hwnd=10; frame=70; stage='reposition'}
        @{event='display_mode'; hwnd=10; frame=80; stage='released'}
        @{event='finished'}
    ) | ForEach-Object { [pscustomobject]$_ }
    $dx = @{ Exclusive=$true; WindowedAt=20; ExclusiveAt=50; RepositionAt=70; ModeProbe=$true; FullscreenMode='Borderless' }
    $p = & $inspect -OutputDirectory $directory @dx
    if (!$p.foreground -or ($p.arguments -join ' ') -cne '--exclusive --exclusive-at 50 --windowed-at 20 --mode-probe --reposition-at 70' -or
        ($p.source -join ',') -cne 'SourceMaxFrameLatency=0,[RenoDX.DLSS5],NRFullscreenMode=1') { throw 'Wrong Direct3D plan.' }
    $observations[4].frame = 51
    try { $null = & $inspect -OutputDirectory $directory @dx; throw 'Wrong scheduled frame accepted.' }
    catch { if ($_.Exception.Message -notmatch 'Missing scheduled display transition') { throw } }

    $observations = @(
        @{event='started'; hwnd=10; vk_fse_requested='application'}
        @{event='vk_fse'; hwnd=10; requested='application'; attempt='none'; physical_exclusive=$null; api_acquired=0}
        @{event='vk_fse_window'; hwnd=10; foreground=1}
        @{event='finished'; vk_fse_requested='application'; vk_fse_api_acquired=0; vk_fse_fallback=1}
    ) | ForEach-Object { [pscustomobject]$_ }
    $p = & $inspect -OutputDirectory $directory -Api vk -VkFse application -FullscreenMode Follow
    $receipt = Get-Content -LiteralPath (Join-Path $directory 'display-mode.json') -Raw | ConvertFrom-Json
    if (!$p.foreground -or $p.source[-1] -cne 'NRFullscreenMode=0' -or !$receipt.ended.vk_fse_fallback -or
        $null -ne $receipt.observations[0].physical_exclusive) { throw 'Wrong Vulkan observation or fallback.' }
    $recovered = @(
        @{event='started'; api='vk'; pid=10; hwnd=20; qpc_frequency=10000}
        @{event='metadata'; stage='initial'; frame=0; hwnd=20; vk_swapchain_generation=1; mastering_max_nits=1000;
            qpc=10; return_qpc=11}
        @{event='vk_surface'; stage='invalidated'; operation='present'; frame=1; hwnd=20; vk_swapchain_generation=1;
            qpc=12; return_qpc=13; vk_result=-1000001004; client_width=3840; client_height=2160; swapchain=90}
        @{event='vk_surface'; stage='rebuilt'; frame=1; hwnd=20; qpc=14; return_qpc=15; prior_generation=1;
            vk_swapchain_generation=2; vk_image_extent=@(3840,2160); vk_result=0; old_swapchain=90}
        @{event='metadata_reapply'; stage='initial'; frame=1; hwnd=20; vk_swapchain_generation=2; mastering_max_nits=1000;
            qpc=16; return_qpc=17}
        @{event='vk_surface'; stage='presented'; frame=1; hwnd=20; qpc=18; return_qpc=19; hr=0;
            vk_swapchain_generation=2; vk_image_extent=@(3840,2160)}
        @{event='window_view'; api='vk'; hwnd=20; stage='before_exit'; present_qpc=24; return_qpc=26; qpc=30}
        @{event='finished'}
    ) | ForEach-Object { [pscustomobject]$_ }
    $captures = @(
        @{type='session'; source_pid=10; source_window=20; processor_pid=30; generation=2; session_qpc=15;
            api=0x20000; frequency=10000; width=3840; height=2160}
        @{type='frame'; source_pid=10; processor_pid=30; generation=2; session_qpc=15; sequence=8; redraw=$false;
            present_result=0; source_qpc=25; metadata_kind=2; mastering_max_nits=1000; metadata_result=0}
    ) | ForEach-Object { [pscustomobject]$_ }
    $AbruptAt = 0
    $FullscreenMode = 'Borderless'
    $VkFse = ''
    Save-PipelineDisplayEvidence $recovered $directory $captures
    $metadata = (Get-Content -LiteralPath (Join-Path $directory 'display-mode.json') -Raw | ConvertFrom-Json).vulkan_metadata
    if ($metadata.Count -ne 2 -or $metadata[0].observed_frames -ne 0 -or $metadata[1].acknowledged_frames -ne 1) {
        throw 'Vulkan metadata acknowledgement leaked across chains.'
    }
    # A window manager can retain the 4K client after a 960x540 request.
    # The source must still create and identify a fresh swapchain.
    $ResizeAt = 180
    $resize = @(
        @{event='vk_resize'; stage='requested'; frame=180; hwnd=20; qpc=20; return_qpc=21;
            requested_width=960; requested_height=540; client_width=3840; client_height=2160;
            vk_swapchain_generation=2; swapchain=91}
        @{event='vk_resize'; stage='rebuilt'; frame=180; hwnd=20; qpc=22; return_qpc=23;
            requested_width=960; requested_height=540; client_width=3840; client_height=2160;
            vk_image_extent=@(3840,2160); vk_surface_extent=@(3840,2160); vk_result=0;
            prior_generation=2; vk_swapchain_generation=3; old_swapchain=91; swapchain=92}
    ) | ForEach-Object { [pscustomobject]$_ }
    $resized = $recovered[0..5] + $resize + $recovered[6..7]
    Save-PipelineDisplayEvidence $resized $directory $captures
    $receipt = Get-Content -LiteralPath (Join-Path $directory 'display-mode.json') -Raw | ConvertFrom-Json
    if (($receipt.observations.event -join ',') -ne 'vk_surface,vk_surface,vk_surface,vk_resize,vk_resize,window_view' -or
        $receipt.vulkan_metadata[1].observed_frames -ne 0) { throw 'Scheduled Vulkan replacement lost its chain boundary.' }
    $bad = @{frame=181; hwnd=21; prior_generation=1; vk_swapchain_generation=2; old_swapchain=90; swapchain=91;
        vk_result=-1; vk_image_extent=@(960,540); vk_surface_extent=@(960,540); requested_width=3840}
    foreach ($field in $bad.Keys) {
        $original = $resize[1].$field
        $resize[1].$field = $bad[$field]
        try { Assert-PipelineVulkanResize $resized $resize $ResizeAt; throw "Invalid resize $field accepted." }
        catch { if ($_.Exception.Message -notmatch '(Unbound|Inconsistent) Vulkan resize') { throw } }
        $resize[1].$field = $original
    }
    $resize[1].vk_surface_extent = @([uint32]::MaxValue,[uint32]::MaxValue)
    Assert-PipelineVulkanResize $resized $resize $ResizeAt
    $recovered[5].frame++
    try { Save-PipelineDisplayEvidence $recovered $directory $captures; throw 'Skipped Vulkan frame accepted.' }
    catch { if ($_.Exception.Message -notmatch 'same-frame recovery') { throw } }
    $observations = @(
        @{event='started'; api='gl'; pid=50; hwnd=10; qpc_frequency=10000}
        @{event='window_view'; api='gl'; stage='before_exit'; hwnd=10; present_qpc=100; return_qpc=150; qpc=170;
            gl_viewport=@(0,0,1280,720); wm_client_rect=@(0,0,3840,2160)}
        @{event='finished'}
    ) | ForEach-Object { [pscustomobject]$_ }
    $null = & $inspect -OutputDirectory $directory -Api gl -FullscreenMode Borderless
    $view = $observations[1]
    if ($null -ne $view.capture) { throw 'Capture inferred from the viewport or client size.' }
    $session = [pscustomobject]@{type='session'; source_pid=50; processor_pid=76; session_qpc=19; generation=3;
        source_window=10; frequency=10000; api=0x10000; width=3840; height=2160}
    $frame = [pscustomobject]@{type='frame'; source_pid=50; processor_pid=76; session_qpc=19; generation=3;
        sequence=7; source_qpc=100; redraw=$false; present_result=0}
    $match = Get-PipelineWindowCapture $view $observations[0] @($session,$frame)
    if ($match.width -ne 3840 -or $match.height -ne 2160 -or $match.sequence -ne 7 -or $view.gl_viewport[2] -ne 1280) {
        throw 'Wrong captured frame or viewport.'
    }
    foreach ($bad in @(@($frame),@($session,$frame,$session),@($session,$frame,$frame))) {
        if ($null -ne (Get-PipelineWindowCapture $view $observations[0] $bad)) { throw 'Ambiguous capture accepted.' }
    }
    foreach ($field in 'processor_pid','generation','source_window','session_qpc','frequency','api','source_pid') {
        $session.$field++
        if ($null -ne (Get-PipelineWindowCapture $view $observations[0] @($session,$frame))) { throw "Incorrect $field accepted." }
        $session.$field--
    }
    $frame.source_qpc = 150
    if ($null -ne (Get-PipelineWindowCapture $view $observations[0] @($session,$frame))) { throw 'Late capture accepted.' }

    $observations = $null
    foreach ($bad in @(
        @{LegacyApi='dx8'; Api='vk'; Adapter='d3d8to9'; error='d3d8to9 requires'}
        @{LegacyApi='ddraw'; Api='dx9'; Adapter='dgVoodoo'; error='dgVoodoo fixture expects'}
        @{LegacyApi='dx7'; Api='vk'; Adapter='DXVK'; error='DXVK fixture requires'}
        @{LegacyApi='dx7'; Format='p8'; Adapter='dgVoodoo'; error='requires an RGB target'}
        @{LegacyApi='ddraw'; Present='flip'; Adapter='dgVoodoo'; error='Flip requires'}
        @{LegacyApi='glide3'; WindowedAt=50; Adapter='dgVoodoo'; error='only the initial window mode'}
    )) {
        $reason = $bad.error
        $bad.Remove('error')
        try { $null = & $inspect -Fixture unused -AdapterDirectory unused -OutputDirectory $directory @bad }
        catch { if ($_.Exception.Message -match $reason) { continue }; throw }
        throw 'Unexpected acceptance of an invalid legacy route.'
    }
    $null = & $inspect -Api vk -OutputDirectory $directory
    '{"pid":35,"hwnd":10}' | Set-Content -LiteralPath (Join-Path $directory 'foreground.json')
    $Format = $Present = ''
    foreach ($LegacyApi in 'dx8','dx8.1','ddraw','dx7','glide2','glide3') {
        $start = @{event='started'; api=$LegacyApi; pid=35; hwnd=10; bits=32; runtime='local'; hidden=0}
        $end = @{event='finished'; api=$LegacyApi; quit=0; frames=3}
        if ($LegacyApi -in 'dx8','dx8.1') {
            $start.d3d8_sdk_version = if ($LegacyApi -eq 'dx8') { 120 } else { 220 }
            $start.d3d8_device_type = 'HAL'
        } elseif ($LegacyApi -in 'ddraw','dx7') {
            $start += @{ddraw_local=1; d3dimm_loaded=0; device='d3d7_hal'; format='xrgb8888'; present_requested='blt'}
            $end += @{blts=3; flips=0; draws=3}
        } else {
            $start += @{glide_module="$($LegacyApi)x.dll"; glide_boards=1}
            $end += @{lfb_writes=3; swap_calls=3}
        }
        Assert-LegacyFixture @($start,$end) $directory 32
        $start.hwnd = 11
        try { Assert-LegacyFixture @($start,$end) $directory 32 }
        catch { if ($_.Exception.Message -match 'window identity') { continue }; throw }
        throw 'Unexpected acceptance of an unrelated legacy window.'
    }
    Write-Host 'STATIC: legacy adapter routing, foreground identity and API-specific receipts passed.'
    Write-Host 'STATIC: display modes, transition order, Vulkan FSE, GL viewport and frame binding passed.'
    $outcome = 'Passed'
} finally { Complete-TestOutput $directory $outcome }
