function Assert-PipelineSourceSignal([string]$Signal, [string]$Encoding, $Binding) {
    $space = switch ($Signal) { 'hdr10' {12} 'scrgb' {1} default {0} }
    $format = switch ($Signal) {
        'hdr10' {24} 'sdr10' {24} 'scrgb' {10}
        default { if ($Encoding -ceq 'sRGB BT.709 D65 RGBA8') {28} else {87} }
    }
    if ($Binding.color -ne $space -or $Binding.format -ne $format) {
        throw "Bridge signal differs from source: expected format/space $format/$space, got $($Binding.format)/$($Binding.color)."
    }
}

function Get-PipelineDisplayPlan([string]$FixtureApi = $Api, [int]$ResetWidth, [int]$ResetHeight, [string]$Cds,
                                 [switch]$BridgeSource, [string]$ReceiptProbe) {
    $options = @()
    $level = $null
    if (($BridgeSource -and $DpiUnaware) -and ($Api -ne 'gl' -or $FullscreenMode -ne 'Follow' -or $LegacyApi -or
            $Exclusive -or $ExclusiveAt -or $WindowedAt -or $ModeProbe -or $WglCdsProbe -or $SourceBorderless -or
            $PreserveSourceSize -or $AutoResizeClient -or $RepositionAt -or $ResizeAt -or $SwitchAt -or $AbruptAt -or
            $ClientWidth -or $ClientHeight -or $ClientResizeAt -or $ClientRestoreAt)) {
        throw 'DpiUnaware requires one stable OpenGL window with FullscreenMode Follow.'
    }
    if ($BridgeSource -and $SourceBorderless) {
        if ($FixtureApi -notin 'dx10','dx10.1','dx11','dx12') { throw 'SourceBorderless requires the native DXGI fixture.' }
        $options += '--borderless'
    }
    if ($BridgeSource -and $AutoResizeClient) {
        if ($FixtureApi -notin 'dx10','dx10.1','dx11' -or $SwitchAt -or $IdleProbe) {
            throw 'AutoResizeClient requires a single DX10, DX10.1 or DX11 source without an idle probe.'
        }
        $options += '--auto-resize-client'
    }
    if ($BridgeSource -and $UseStartupResizeStyle) {
        if (!$AutoResizeClient -or !$ResizeAt -or $SourceBorderless -or $ClientWidth -or $ClientHeight -or $ClientResizeAt -or
            $FullscreenMode -ne 'Borderless') {
            throw 'UseStartupResizeStyle is a decorated-window negative control. Select Borderless, AutoResizeClient and ResizeAt without an independent client size.'
        }
        $options += '--use-startup-resize-style'
    }
    if ($BridgeSource -and $ResizeRestoreAt) {
        if (!$AutoResizeClient -or !$ResizeAt -or $ResizeRestoreAt -le $ResizeAt -or
            $ResizeRestoreAt -in $RepositionAt,$ClientResizeAt,$ClientRestoreAt) {
            throw 'ResizeRestoreAt requires AutoResizeClient and a separate frame after ResizeAt.'
        }
        $options += @('--resize-restore-at',$ResizeRestoreAt)
    }
    if ($BridgeSource -and $Dx10FeatureLevel) {
        if ($FixtureApi -ne 'dx10.1') { throw 'Dx10FeatureLevel requires the D3D10.1 device creation entry point.' }
        # A numeric 10.0 in a splatted hashtable can arrive as "10".
        $level = if ($Dx10FeatureLevel -eq '10') { '10.0' } else { $Dx10FeatureLevel }
        $options += @('--dx10-feature-level',$level)
    }
    $direct = $Exclusive -or $ExclusiveAt -or $WindowedAt -or $ModeProbe -or $RepositionAt
    if ($direct -and ($FixtureApi -in 'gl','vk' -or $SwitchAt)) { throw 'Mode probes require one Direct3D window.' }
    if (($Exclusive -or $ExclusiveAt) -and $AbruptAt) { throw 'An exclusive test must exit cleanly.' }
    if (($Exclusive -and $ExclusiveAt -and (!$WindowedAt -or $WindowedAt -ge $ExclusiveAt)) -or
        (!$Exclusive -and $WindowedAt -and (!$ExclusiveAt -or $ExclusiveAt -ge $WindowedAt))) {
        throw 'Alternate entering and leaving exclusive mode, starting in the requested initial mode.'
    }
    if ($RepositionAt -and $RepositionAt -in $ExclusiveAt,$WindowedAt,$ResizeAt,$ClientResizeAt,$ClientRestoreAt) {
        throw 'Reposition the window on a separate frame from mode or size changes.'
    }
    $resizes = @($ResizeAt)
    if ($BridgeSource -and $ResizeRestoreAt) { $resizes += $ResizeRestoreAt }
    foreach ($at in $resizes) {
        if ($at -and (($Exclusive -and (!$WindowedAt -or $at -le $WindowedAt)) -or
            ($ExclusiveAt -and $at -ge $ExclusiveAt -and ($Exclusive -or !$WindowedAt -or $at -le $WindowedAt)))) {
            throw 'Schedule the buffer resize on a windowed frame after any transition.'
        }
    }
    if ($VkFse -and $FixtureApi -ne 'vk') { throw 'VkFse requires Vulkan.' }
    if ($Cds) {
        if ($FixtureApi -ne 'gl' -or $FullscreenMode -ne 'Borderless' -or $NoWglProxy -or $SwitchAt -or
            $ResizeAt -or $ClientResizeAt -or $ClientRestoreAt -or $AbruptAt) {
            throw 'WglCdsProbe requires GL, Borderless, the WGL companion and one stable window with a clean exit.'
        }
        $options += @('--wgl-cds-probe', $Cds.ToUpperInvariant())
    }
    if ($VkFse -eq 'application' -and ($SwitchAt -or $ResizeAt -or $AbruptAt)) {
        throw 'Application-controlled Vulkan FSE requires a single unresized window and clean exit.'
    }
    if ($FullscreenMode -and $SourceWindowed) { throw 'Choose FullscreenMode or legacy SourceWindowed.' }
    if ($Exclusive) { $options += '--exclusive' }
    if ($ExclusiveAt) { $options += @('--exclusive-at',$ExclusiveAt) }
    if ($ResetWidth -or $ResetHeight) {
        if (!$ResetWidth -or !$ResetHeight -or $FixtureApi -notin 'dx9','dx9ex','dx9on12' -or
            !$ModeProbe -or $FullscreenMode -ne 'Borderless' -or $Exclusive -or !$ExclusiveAt) {
            throw 'ExclusiveWidth and ExclusiveHeight require a D3D9 Borderless ModeProbe with ExclusiveAt.'
        }
        $options += @('--exclusive-width',$ResetWidth,'--exclusive-height',$ResetHeight)
    }
    if ($WindowedAt) { $options += @('--windowed-at',$WindowedAt) }
    if ($ModeProbe) { $options += '--mode-probe' }
    if ($RepositionAt) { $options += @('--reposition-at',$RepositionAt) }
    if ($VkFse) { $options += @('--vk-fse',$VkFse.ToLowerInvariant()) }
    $source = @("SourceMaxFrameLatency=$SourceMaxFrameLatency")
    if ($BridgeSource -and $PreserveSourceSize) {
        if ($Api -notin 'dx10','dx10.1','dx11','dx12' -or $FullscreenMode -ne 'Borderless') {
            throw 'PreserveSourceSize requires a DXGI bridge and FullscreenMode Borderless.'
        }
        $source += 'SourcePreserveSize=1'
    }
    if (!$FullscreenMode) { $source += "SourceWindowed=$([int]$SourceWindowed.IsPresent)" }
    if ($SourceSyncInterval -ge 0) { $source += "SourceSyncInterval=$SourceSyncInterval" }
    if ($BridgeSource -and $SceneFields) {
        $dx10 = $FixtureApi -in 'dx10','dx10.1'
        if ($FixtureApi -notin 'dx10','dx10.1','dx11','dx12','vk' -or $LegacyApi -or $SwitchAt -or $AbruptAt -or
                ($DepthScene -and !$dx10 -and $FixtureApi -ne 'dx12') -or ($DepthCamera -and !$dx10) -or
                ($Signal -and $Signal -ne 'sdr8')) {
            throw 'SceneFields needs one DXGI/Vulkan SDR8 window with clean exit, optional DX10/12 depth or DX10 camera.'
        }
        if ($dx10 -and $DepthSamples -gt 1) { throw 'DX10 scene MRTs and the DSV must all be single-sample.' }
        $options += '--scene-fields'
    }
    if ($BridgeSource -and $SceneHud) {
        if (!$EmbeddedFsr2 -or $FixtureApi -ne 'dx12') { throw 'SceneHud uses DX12 EmbeddedFsr2.' }
        $options += '--scene-hud'
    }
    if ($SceneCutAt) {
        if ((!$SceneFields -or $FixtureApi -ne 'dx11') -and (!$EmbeddedFsr2 -or $FixtureApi -ne 'dx12')) {
            throw 'SceneCutAt uses DX11 SceneFields or DX12 EmbeddedFsr2.'
        }
        $options += @('--scene-cut-at',$SceneCutAt)
    }
    if ($Fsr2DepthDirection) {
        if (!$EmbeddedFsr2 -or $FixtureApi -ne 'dx12') { throw 'Fsr2DepthDirection uses DX12 EmbeddedFsr2.' }
        $options += @('--fsr2-depth-direction', $Fsr2DepthDirection.ToLowerInvariant())
    }
    if ($ReceiptProbe) {
        if (!$EmbeddedFsr2 -or $FixtureApi -ne 'dx12' -or $Fsr2DepthDirection -notin 'Forward','Reversed' -or $SceneCutAt -or $ResizeAt) {
            throw 'Fsr2ReceiptProbe uses fixed DX12 EmbeddedFsr2 with explicit depth direction.'
        }
        $options += @('--fsr2-receipt-probe', $ReceiptProbe.ToLowerInvariant())
    }
    if ($BridgeSource -and $SceneMotionSnorm) {
        if (!$SceneFields -or $FixtureApi -ne 'dx12') { throw 'SceneMotionSnorm requires DX12 SceneFields.' }
        $options += '--scene-motion-snorm'
    }
    if ($BridgeSource -and $MappedDepthCamera -and (!$DepthCamera -or $FixtureApi -ne 'dx11')) {
        throw 'MappedDepthCamera requires a DX11 DepthCamera.'
    }
    if ($BridgeSource -and ($SourceDepthDX9 -or $SourceDepthGL -or $SourceDepthDX10 -or $DevDepthDX10 -or $DepthSamples -or $DepthReversed -or
            $SourceDepthDX11 -or $DepthScene -or $DepthCamera -or $DepthGapAt -or $DepthGapFrames -or $DepthGapAction -or
            $DepthClearBeforePresent -or $null -ne $DepthViewportMax -or $DepthComplementary -or $DevDepthDX11 -or $DevDepthDX11Gpu)) {
        $dx10 = $FixtureApi -in 'dx10','dx10.1'
        $singleDepth = $FixtureApi -in 'dx9ex','gl','dx12','vk'
        if (!$dx10 -and !$singleDepth -and $FixtureApi -ne 'dx11') { throw 'Depth controls require a supported Bridge source.' }
        if (($SourceDepthDX9 -and $FixtureApi -ne 'dx9ex') -or ($SourceDepthGL -and $FixtureApi -ne 'gl') -or
            (($SourceDepthDX10 -or $DevDepthDX10) -and !$dx10)) { throw 'Source depth settings must match the fixture API.' }
        if (!$dx10 -and (($DepthSamples -and (!$singleDepth -or $DepthSamples -ne 1)) -or ($DepthReversed -and !$singleDepth))) {
            throw 'This source does not support the requested depth samples/direction.'
        }
        if ($FixtureApi -ne 'dx11' -and ($SourceDepthDX11 -or $DevDepthDX11 -or $DevDepthDX11Gpu -or $DepthGapAction -or
                ($DepthClearBeforePresent -and $FixtureApi -ne 'gl') -or $null -ne $DepthViewportMax -or $DepthComplementary)) {
            throw 'Viewport, partition, gap action and DX11 diagnostics require DX11; a closing clear requires DX11 or OpenGL.'
        }
        if (($DepthSamples -or $DepthReversed) -and !$DepthScene) { throw 'DepthSamples and DepthReversed require DepthScene.' }
        if ($DepthCamera -and (!$DepthScene -or $FixtureApi -notin 'dx10','dx10.1','dx11','dx12','vk' -or
                $DepthComplementary -or ($Signal -and $Signal -ne 'sdr8'))) {
            throw 'DepthCamera requires DX10/10.1, DX11, DX12 or Vulkan DepthScene with the moving SDR8 pattern.'
        }
        if (($DevDepthDX10 -or $DevDepthDX11 -or $DevDepthDX11Gpu) -and !$DevControl) { throw 'Depth diagnostics require DevControl.' }
        if ($DepthScene -and ($SwitchAt -or $AbruptAt)) { throw 'DepthScene requires one window and a clean exit.' }
        if (($DepthClearBeforePresent -or $null -ne $DepthViewportMax) -and !$DepthScene) {
            throw 'A closing clear or depth viewport requires DepthScene.'
        }
        if ($DepthComplementary -and (!$DepthClearBeforePresent -or $null -eq $DepthViewportMax -or
            [single]$DepthViewportMax -le 0 -or [single]$DepthViewportMax -ge 1)) {
            throw 'DepthComplementary requires DepthClearBeforePresent and DepthViewportMax strictly between 0 and 1.'
        }
        if ($DepthGapAction -eq 'rewrite' -and !$DepthClearBeforePresent) { throw 'Rewrite requires DepthClearBeforePresent.' }
        if (($DepthGapAt -or $DepthGapFrames -or $DepthGapAction) -and
            (!$DepthScene -or !$DepthGapAt -or !$DepthGapFrames -or $IdleProbe)) {
            throw 'Specify DepthScene, DepthGapAt and DepthGapFrames together, without IdleProbe.'
        }
        if ($SourceDepthDX9) { $source += "SourceDepthDX9=$SourceDepthDX9" }
        if ($SourceDepthGL) { $source += "SourceDepthGL=$SourceDepthGL" }
        if ($SourceDepthDX10) { $source += "SourceDepthDX10=$SourceDepthDX10" }
        if ($DevDepthDX10) { $source += 'DevDepthDX10=1' }
        if ($SourceDepthDX11) { $source += "SourceDepthDX11=$SourceDepthDX11" }
        if ($DevDepthDX11 -or $DevDepthDX11Gpu) { $source += 'DevDepthDX11=1' }
        if ($DevDepthDX11Gpu) { $source += 'DevDepthDX11Gpu=1' }
        if ($DepthScene) { $options += '--depth-scene' }
        if ($DepthCamera) { $options += '--depth-camera' }
        if ($MappedDepthCamera) { $options += '--mapped-depth-camera' }
        if ($DepthSamples) { $options += @('--depth-samples',$DepthSamples) }
        if ($DepthReversed) { $options += '--depth-reversed' }
        if ($DepthClearBeforePresent) { $options += '--depth-clear-before-present' }
        if ($null -ne $DepthViewportMax) {
            if (![double]::IsFinite($DepthViewportMax)) { throw 'DepthViewportMax must be finite.' }
            $options += @('--depth-viewport-max',$DepthViewportMax.ToString('R',[CultureInfo]::InvariantCulture))
        }
        if ($DepthComplementary) { $options += '--depth-complementary' }
        if ($DepthGapAt) { $options += @('--depth-gap-at',$DepthGapAt,'--depth-gap-frames',$DepthGapFrames) }
        if ($DepthGapAction) { $options += @('--depth-gap-action',$DepthGapAction.ToLowerInvariant()) }
    }
    if ($BridgeSource -and $DpiUnaware) { $options += '--dpi-unaware' }
    if ($FullscreenMode) { $source += @('[RenoDX.DLSS5]',"NRFullscreenMode=$([int]($FullscreenMode -eq 'Borderless'))") }
    return @{ arguments=$options; source=$source; direct=$direct; dx10_feature_level=$level;
        foreground=($direct -or $FullscreenMode -eq 'Borderless' -or $VkFse -eq 'application') }
}

function Assert-PipelineAutoResize($Events, $CsvLines, [int]$AbruptAt, [int]$ResizeAt, [int]$RestoreAt, [bool]$StartupStyle) {
    $first = $Events[0]
    $last = $Events[-1]
    $changes = @($Events | Where-Object event -CEQ 'auto_resize_client')
    if (($RestoreAt -and $first.resize_restore_at -ne $RestoreAt) -or
        ($StartupStyle -and $first.resize_window_style -cne 'startup')) { throw 'Wrong source resize schedule or style.' }
    $original = if ($RestoreAt -and $first.PSObject.Properties['windowed_width']) {
        "$($first.windowed_width)/$($first.windowed_height)"
    } elseif ($RestoreAt) { "$($first.width)/$($first.height)" }
    if ($first.event -cne 'started' -or $first.api -notin 'dx10','dx10.1','dx11' -or !$first.auto_resize_client -or
        $first.wm_size_count -gt $last.wm_size_count -or $last.auto_resize_count -ne $changes.Count -or
        ($last.pending_wm_size -and $last.pending_wm_size -ne $last.wm_size_count) -or
        ($AbruptAt -and ($last.event -cne 'abrupt' -or $last.frames -ne $AbruptAt)) -or
        (!$AbruptAt -and ($last.event -cne 'finished' -or $last.quit)) -or !$last.frames) {
        throw 'Missing or incomplete automatic client resize receipt.'
    }
    # Limit memory during long x86 trials. Read only the affected frame
    # boundaries and the last submission, including deliberate abrupt exits.
    $frame = -1
    $index = $sequence = 0
    foreach ($line in $CsvLines) {
        if ($frame -lt 0) {
            if (!$line.StartsWith('frame,width,height,begin_qpc,present_qpc,return_qpc,status')) { throw 'Wrong source CSV.' }
            ++$frame
            continue
        }
        $changed = $index -lt $changes.Count -and $frame -eq $changes[$index].frame
        $manual = ($ResizeAt -and $frame -eq $ResizeAt) -or ($RestoreAt -and $frame -eq $RestoreAt)
        if ($changed -or $manual -or $frame -eq $last.frames - 1) {
            $fields = $line.Split(',')
            if ([int]$fields[0] -ne $frame -or [int]$fields[6] -lt 0) { throw 'Missing source Present at resize boundary.' }
            if ($manual) {
                $target = if ($frame -eq $ResizeAt) { '960/540' } else { $original }
                if ($changed -or "$($fields[1])/$($fields[2])" -ne $target) { throw 'Wrong application ResizeBuffers dimensions.' }
            }
            if ($changed) {
                $row = $changes[$index++]
                if ($row.hwnd -ne $first.hwnd -or $row.hr -ne 0 -or $row.wm_size_count -le $sequence -or
                    $row.wm_size_count -gt $last.wm_size_count -or $row.wm_size_qpc -le 0 -or $row.wm_size_qpc -gt $row.qpc -or
                    [long]$fields[3] -gt $row.qpc -or $row.qpc -gt $row.return_qpc -or $row.return_qpc -gt [long]$fields[4] -or
                    $row.width -ne [int]$fields[1] -or $row.height -ne [int]$fields[2] -or
                    ($row.width -eq $row.previous_width -and $row.height -eq $row.previous_height)) {
                    throw 'Unmatched WM_SIZE, ResizeBuffers or source frame.'
                }
                $sequence = $row.wm_size_count
            }
            if (!$AbruptAt -and $frame -eq $last.frames - 1 -and
                ($last.width -ne [int]$fields[1] -or $last.height -ne [int]$fields[2])) {
                throw 'Final source dimensions differ from the last rendered frame.'
            }
        }
        ++$frame
    }
    if ($frame -ne $last.frames -or $index -ne $changes.Count -or
        ($last.pending_wm_size -and $last.pending_wm_size -le $sequence)) {
        throw 'Incomplete source frames or resize timeline.'
    }
}

# A source resize and a borderless re-position are different operations.
# Compare the game notification count, actual DXGI dimensions, bridge receipt
# and restored client area. A changed monitor or DPI invalidates this A/B.
function Assert-PipelinePreservedResize($Events, [string]$SourceLog, [int]$ResizeAt, [int]$RestoreAt,
                                         [bool]$StartupStyle, $Records = $null) {
    $first = $Events[0]
    $last = $Events[-1]
    $views = @($Events | Where-Object event -CEQ 'display_mode')
    $before = $views[0]
    $end = $views[-2]
    $released = $views[-1]
    $moves = @($views | Where-Object stage -In 'resize','resize_restore')
    $count = 1 + [int]($RestoreAt -gt 0)
    if ($before.stage -cne 'before_create' -or $end.stage -cne 'before_exit' -or $released.stage -cne 'released' -or
        !$end.monitor_filled -or $moves.Count -ne $count -or $moves[0].frame -ne $ResizeAt -or
        ($RestoreAt -and $moves[1].frame -ne $RestoreAt) -or $first.resize_window_style -cne $(if ($StartupStyle) { 'startup' } else { 'current' })) {
        throw 'Missing application resize, final monitor coverage or release evidence.'
    }
    foreach ($view in $views) {
        if ($view.hwnd -ne $first.hwnd -or !$view.desktop_matches_initial -or $view.dpi -ne $before.dpi -or
            ($view.monitor_rect -join ',') -cne ($before.monitor_rect -join ',')) {
            throw 'Inconclusive resize trial: HWND, desktop, monitor or DPI changed.'
        }
    }
    $resets = [regex]::Matches($SourceLog, "NR-BRIDGE source_hwnd=$($first.hwnd) SourceBorderless=1 [^\r\n]*\baction=reset\b[^\r\n]*")
    if ($resets.Count -ne $count) { throw 'Missing or ambiguous borderless reset receipt.' }
    for ($i = 0; $i -lt $count; ++$i) {
        $move = $moves[$i]
        $mismatch = $move.width -ne $move.client_width -or $move.height -ne $move.client_height
        $sequence = 1 + $i * (1 + [int]$StartupStyle)
        $receipt = $resets[$i].Value
        if ($move.last_resize_hr -ne 0 -or $move.desc_hr -ne 0 -or $move.desc_hwnd -ne $first.hwnd -or
            $move.desc_width -ne $move.width -or $move.desc_height -ne $move.height -or $mismatch -ne $StartupStyle -or
            $move.wm_size_count -ne $sequence -or $move.pending_wm_size -ne $sequence -or
            $receipt -notmatch '\bhr=00000000\b' -or !$receipt.Contains("original=$($move.client_rect -join ',') ") -or
            $receipt -notmatch "\bsize_filtered=$([int](!$StartupStyle))\b") {
            throw "Incorrect application size, WM_SIZE count or bridge filtering at frame $($move.frame)."
        }
        if ($StartupStyle) {
            $resumed = @($Events | Where-Object { $_.event -eq 'auto_resize_client' -and $_.wm_size_count -eq $sequence + 1 })
            if ($resumed.Count -ne 1 -or $resumed[0].frame -le $move.frame -or
                $resumed[0].width -ne $end.client_width -or $resumed[0].height -ne $end.client_height) {
                throw 'Mismatched client size failed to reach the source.'
            }
        }
    }
    $target = $moves[-1]
    if ($last.auto_resize_count -ne $count * [int]$StartupStyle -or $last.wm_size_count -ne $count * (1 + [int]$StartupStyle) -or
        $released.client_width -ne $target.width -or $released.client_height -ne $target.height -or
        $before.style -ne $released.style -or $before.ex_style -ne $released.ex_style -or
        (!$StartupStyle -and ($end.width -ne $target.width -or $end.height -ne $target.height))) {
        throw 'Source dimensions, WM_SIZE count or restored client geometry do not match the application resize.'
    }
    if ($null -eq $Records) { return }
    $sessions = @($Records | Where-Object { $_.type -eq 'session' -and $_.source_pid -eq $first.pid -and
        $_.source_window -eq $first.hwnd } | Sort-Object session_qpc)
    if ($sessions.Count -ne $count + 1) { throw 'Unexpected Carrier session count during application resizes.' }
    for ($i = 0; $i -lt $sessions.Count; ++$i) {
        $session = $sessions[$i]
        $source = if (!$i) { $first } elseif ($StartupStyle) { $end } else { $moves[$i-1] }
        $begin = if (!$i) { 0 } else { $moves[$i-1].qpc }
        $limit = if ($i -lt $count) { $moves[$i].qpc } else { $end.qpc }
        $visible = $Records | Where-Object { $_.type -eq 'frame' -and $_.source_pid -eq $first.pid -and
            $_.session_qpc -eq $session.session_qpc -and $_.processor_pid -eq $session.processor_pid -and
            $_.generation -eq $session.generation -and $_.source_qpc -ge $begin -and $_.source_qpc -lt $limit -and
            !$_.redraw -and $_.visible -and $_.present_result -eq 0 -and
            $_.client_width -eq $end.client_width -and $_.client_height -eq $end.client_height } | Select-Object -First 1
        if (!$visible -or $session.width -ne $source.width -or $session.height -ne $source.height) {
            throw "Missing visible Carrier Present at expected source size in generation $($session.generation)."
        }
    }
}

function Assert-PipelineDxgiMetadata($Events, $Frames, [int]$ChangeAt, [int]$ClearAt, [bool]$FollowClient) {
    $updates = @($Events | Where-Object event -CEQ 'metadata')
    $schedule = @(0)
    $limitFrame = if ($FollowClient -and $Events[-1].event -eq 'abrupt') { $Events[-1].frames } else { [int]::MaxValue }
    if ($ChangeAt -and $ChangeAt -lt $limitFrame) { $schedule += $ChangeAt }
    if ($ClearAt -and $ClearAt -lt $limitFrame) { $schedule += $ClearAt }
    if ($FollowClient) {
        $schedule += @($Events | Where-Object event -In 'auto_resize_client','signal' | ForEach-Object frame)
        $schedule = @($schedule | Sort-Object -Unique)
    }
    if ($updates.Count -ne $schedule.Count) { throw 'Missing source metadata stage.' }
    for ($i = 0; $i -lt $updates.Count; ++$i) {
        $update = $updates[$i]
        $stage = if ($ClearAt -and $schedule[$i] -ge $ClearAt) { 'clear' }
            elseif ($ChangeAt -and $schedule[$i] -ge $ChangeAt) { 'change' } else { 'initial' }
        if ($update.stage -cne $stage -or ($FollowClient -and
            ($update.frame -ne $schedule[$i] -or $update.frame -ge $limitFrame -or $update.hr -ne 0))) {
            throw 'Incorrect source metadata stage or frame.'
        }
        $end = if ($i + 1 -lt $updates.Count) { $updates[$i + 1] }
        $limit = if ($end) { $end.qpc } else { [long]::MaxValue }
        $kind = if ($stage -eq 'clear') { 1 } else { 2 }
        $bound = @($Frames | Where-Object { $_.source_qpc -ge $update.return_qpc -and $_.source_qpc -lt $limit })
        # A startup resize may supersede the first tag before a Carrier has
        # acquired any frame. Its replacement must acknowledge the same stage.
        if ($FollowClient -and !$bound.Count -and $end -and $end.stage -ceq $stage) { continue }
        $accepted = @($bound | Where-Object { $_.metadata_kind -eq $kind -and $_.metadata_result -eq 0 -and
            ($kind -eq 1 -or $_.mastering_max_nits -eq $update.mastering_max_nits) })
        if (!$accepted.Count) { throw "Missing output metadata acknowledgement for $stage." }
    }
}

function Assert-PipelineDx10FeatureLevel($Started, [string]$Requested) {
    # Earlier fixtures only used the default 10.1 request and do not expose a readback.
    if (!$Requested -and !$Started.PSObject.Properties['dx10_feature_level']) { return }
    $expected = if ($Requested -eq '10.0') { 0xa000 } else { 0xa100 }
    if ($Started.api -cne 'dx10.1' -or $Started.dx10_feature_level_requested -ne $expected -or
        $Started.dx10_feature_level -ne $expected) { throw 'DX10.1 requested or actual feature level mismatch.' }
}

# A missing export alone could mean that no consumer requested depth. Require
# a live multisample candidate and a real color Present in the same session.
function Assert-PipelineDx10MsaaFallback($Started, [string]$SourceLog, $Records) {
    Assert-PipelineDx10FeatureLevel $Started '10.0'
    if ($Started.depth_samples -notin 2,4,8 -or $SourceLog -match 'NR-BRIDGE SourceDepthDX10=\d+ .*record_hr=') {
        throw 'FL10_0 MSAA must be rejected before recording a shared depth plane.'
    }
    $pattern = "NR-BRIDGE depth10 evidence=cpu_events source_hwnd=$($Started.hwnd) generation=(\d+) fl=a000 [^\r\n]+"
    foreach ($row in [regex]::Matches($SourceLog, $pattern)) {
        $generation = [uint64]$row.Groups[1].Value
        if ($row.Value -notmatch "\bsamples=$($Started.depth_samples)\b" -or
            $row.Value -notmatch '\bborrowed=[1-9]\d*\b' -or $row.Value -notmatch '\bposted_live=[1-9]\d*\b' -or
            $row.Value -notmatch '\bposted_sequence=([1-9]\d*)\b') { continue }
        $sequence = [uint64]$Matches[1]
        $binding = @($Records | Where-Object { $_.type -eq 'session' -and $_.source_pid -eq $Started.pid -and
            $_.source_window -eq $Started.hwnd -and $_.generation -eq $generation -and $_.api -eq 0xa000 })
        if ($binding.Count -ne 1) { continue }
        $frame = @($Records | Where-Object { $_.type -eq 'frame' -and $_.source_pid -eq $Started.pid -and
            $_.processor_pid -eq $binding[0].processor_pid -and $_.session_qpc -eq $binding[0].session_qpc -and
            $_.generation -eq $generation -and $_.sequence -eq $sequence -and !$_.redraw -and
            $_.visible -and $_.present_result -eq 0 })
        if ($frame.Count -eq 1) { return }
    }
    throw 'Missing FL10_0 multisample depth demand or correlated visible Carrier color Present.'
}

function Get-PipelineSceneName([string]$FixtureApi) {
    if ($FixtureApi -in 'dx10','dx10.1') { return 'dx10-mrt' }
    if ($FixtureApi -eq 'vk') { return 'vk-mrt' }
    if ($FixtureApi -eq 'dx12') { return 'dx12-mrt' }
    if ($FixtureApi -eq 'dx11') { return 'ue4-taa' }
    throw 'Unknown scene field API.'
}

# Source submissions only. Discovery, transport and actual consumption require the separate Bridge/Carrier receipts.
# The shader records an actual prior-history read marker after the scheduled
# camera cut; direction samples are independent and derive from the DSV SRV.
function Assert-PipelineFsr2Probes($Events, [int]$CutAt = 0, [string]$DepthDirection = '', [string]$ReceiptProbe,
                                   [switch]$SceneHud) {
    $start = $Events[0]
    $end = $Events[-1]
    if ($SceneHud) {
        # The source checks a status bar pixel in every composited frame.
        # This receipt covers the fixture independently of Carrier settings.
        $sample = @($Events | Where-Object event -ceq 'fsr2_hud_sample')
        if (!$start.scene_hud -or $sample.Count -ne 1 -or $sample[0].rgba.Count -ne 4 -or
            !$end.fsr2_hud_frames -or $end.fsr2_hud_frames -ne $end.frames) {
            throw 'Missing DX12 status bar swap-chain samples.'
        }
    }
    if ($ReceiptProbe) {
        $sample = @($Events | Where-Object event -ceq 'fsr2_receipt_sample')
        if ($start.fsr2_receipt_probe -cne $ReceiptProbe.ToLowerInvariant() -or $end.fsr2_receipt_frames -ne $end.frames -or $sample.Count -ne 1) {
            throw 'Missing actual FSR2 receipt probe source evidence.'
        }
        if ($ReceiptProbe -eq 'ReadOnly') {
            if (!$sample[0].read_only -or $sample[0].alias -or $sample[0].motion_x -ne 0 -or $sample[0].motion_y -ne 0 -or
                $end.fsr2_read_only_frames -ne ($end.frames - 1) -or $end.fsr2_alias_frames) {
                throw 'Missing retained SRV reads without current-frame barriers.'
            }
        } else {
            $offset = if ($ReceiptProbe -eq 'Overlap') { 0 } else { $sample[0].allocation_bytes }
            if (!$sample[0].alias -or !$sample[0].allocation_bytes -or $sample[0].after_offset -ne $offset -or
                $end.fsr2_alias_frames -ne $end.frames -or $end.fsr2_read_only_frames) {
                throw 'Missing actual incoming alias allocation interval.'
            }
        }
    }
    if ($CutAt) {
        $cut = @($Events | Where-Object event -ceq 'scene_cut')
        $probe = @($Events | Where-Object event -ceq 'fsr2_reset_probe' | Sort-Object frame)
        if ($start.fsr2_cut_at -ne $CutAt -or $cut.Count -ne 1 -or $cut[0].frame -ne $CutAt -or
            $cut[0].return_qpc -lt $cut[0].present_qpc -or $probe.Count -ne 2 -or $end.fsr2_cut_probe_frames -ne 2 -or
            $probe[0].frame -ne $CutAt -or $probe[1].frame -ne ($CutAt + 1) -or
            $probe[0].frame_index -ne 0 -or $probe[1].frame_index -ne 1 -or
            $probe[0].prior_read -ne 0 -or $probe[1].prior_read -ne 1) {
            throw 'Missing scheduled FSR2 cut and GPU history recovery proof.'
        }
    }
    if ($DepthDirection -and $start.fsr2_depth_direction -cne $DepthDirection.ToLowerInvariant()) {
        throw 'FSR2 source depth direction differs from the requested fixture.'
    }
    if ($DepthDirection -in 'Forward','Reversed') {
        $sample = @($Events | Where-Object event -ceq 'fsr2_depth_sample')
        $far = if ($DepthDirection -eq 'Reversed') {0} else {1}
        $near = if ($DepthDirection -eq 'Reversed') {0.75} else {0.25}
        if ($sample.Count -ne 1 -or $sample[0].distant -ne $far -or $sample[0].near -ne $near -or
            $end.fsr2_depth_frames -ne $end.frames) {
            throw 'Missing FSR2 real depth plane probe.'
        }
    }
}

function Assert-PipelineSceneFields($Events, [string]$FixtureApi = 'dx11', [bool]$Snorm = $false, [int]$CutAt = 0) {
    $start = $Events[0]
    $end = $Events[-1]
    if ($start.event -ne 'started' -or $start.api -ne $FixtureApi -or
            $start.scene_fields -ne (Get-PipelineSceneName $FixtureApi) -or
            $end.event -ne 'finished' -or $end.api -ne $FixtureApi -or $end.scene_fields_frames -ne $end.frames -or
            $end.scene_fields_resets -lt 1 -or $end.frames -le $end.scene_fields_resets) {
        throw 'Missing scene submissions or consecutive frames.'
    }
    if ($CutAt) {
        $cuts = @($Events | Where-Object event -eq 'scene_cut')
        if ($cuts.Count -ne 1 -or $cuts[0].frame -ne $CutAt -or $cuts[0].return_qpc -lt $cuts[0].present_qpc -or $end.scene_fields_resets -lt 2) {
            throw 'Missing scheduled source camera cut.'
        }
    }
    if ($FixtureApi -in 'dx10','dx10.1' -and $start.scene_motion_dxgi -ne 16) {
        throw 'DX10 source did not create an R32G32_FLOAT motion target.'
    }
    if ($Snorm -and $start.scene_motion_dxgi -ne 13) {
        throw 'DX12 source did not create an R16G16B16A16_SNORM motion target.'
    }
}

# Source-side binding only. Actual sampled/transported depth needs independent
# evidence from the bridge. A retained texture is not a valid frame in the gap.
function Assert-PipelineDepthScene($Events, [int]$GapAt, [int]$GapFrames, [int]$ResizeAt, [string]$GapAction,
                                   [bool]$ClosingClear, [Nullable[double]]$ViewportMax, [bool]$Complementary,
                                   [string]$FixtureApi = 'dx11', [int]$DepthSamples, [bool]$Reversed, [int]$RestoreAt,
                                   [bool]$Camera, [bool]$MappedCamera) {
    $first = $Events[0]
    $last = $Events[-1]
    $samples = @($Events | Where-Object event -CEQ 'depth_scene')
    $expectedDraws = if ($GapAction) { $last.frames } else { $last.frames - $GapFrames }
    if ($Camera -and ($first.depth_camera -isnot [bool] -or !$first.depth_camera -or
            $last.depth_camera_frames -ne $expectedDraws)) {
        throw 'Missing VS camera binding on a depth scene frame.'
    }
    if ($MappedCamera -and ($first.mapped_depth_camera -isnot [bool] -or !$first.mapped_depth_camera)) {
        throw 'Missing DX11 mapped camera upload mode.'
    }
    $dx10 = $FixtureApi -in 'dx10','dx10.1'
    $expectedSamples = if ($DepthSamples) { $DepthSamples } else { 1 }
    $compare = if ($Reversed) { 'GREATER' } else { 'LESS' }
    $sampleReceipt = $dx10 -or $FixtureApi -in 'dx9ex','gl','dx12','vk'
    if ($sampleReceipt -and ($first.depth_samples -ne $expectedSamples -or
            $first.depth_near -ne $(if ($Reversed) { 0.8 } else { 0.2 }) -or
            $first.depth_far -ne $(if ($Reversed) { 0.2 } else { 0.8 }))) {
        throw 'Unexpected source depth sample count or planes.'
    }
    if ($Complementary -and (!$ClosingClear -or $null -eq $ViewportMax -or $first.depth_complementary -isnot [bool] -or
        !$first.depth_complementary -or $last.depth_complementary_frames -ne $expectedDraws)) {
        throw 'Missing DX11 complementary depth passes.'
    }
    if ($GapAction -and ($first.depth_gap_action -cne $GapAction.ToLowerInvariant() -or
        $last.depth_action_frames -ne $GapFrames)) { throw 'Incorrect DX11 depth action or count.' }
    $observeViewport = $ClosingClear -or $null -ne $ViewportMax
    if ($observeViewport) {
        $maxDepth = [single]($ViewportMax ?? 1.0)
        $clears = if ($ClosingClear) { $expectedDraws } else { 0 }
        $far = if ($Complementary) { $maxDepth + 0.8 * (1.0 - $maxDepth) } else { $(if ($Reversed) { 0.2 } else { 0.8 }) * $maxDepth }
        if ($first.depth_clear_before_present -ne [int]$ClosingClear -or $last.depth_closing_clears -ne $clears -or
            $null -eq $first.depth_viewport_max -or [single]$first.depth_viewport_max -ne $maxDepth -or
            [math]::Abs($first.depth_near - $(if ($Reversed) { 0.8 } else { 0.2 }) * $maxDepth) -gt 1e-7 -or
            [math]::Abs($first.depth_far - $far) -gt 1e-7) {
            throw 'Unexpected DX11 viewport depth range or closing clear count.'
        }
    }
    $depthFormat = if ($FixtureApi -eq 'vk') { 'D32_SFLOAT' } else { 'D24S8' }
    if ($first.api -cne $FixtureApi -or $first.depth_scene -cne $depthFormat -or $first.depth_compare -cne $compare -or
        $first.depth_clear -ne [int](!$Reversed) -or $first.depth_gap_at -ne $GapAt -or $first.depth_gap_frames -ne $GapFrames -or
        $last.event -cne 'finished' -or $last.quit -or $last.frames -le ($GapAt + $GapFrames) -or
        $last.depth_draw_frames -ne $expectedDraws -or !$samples.Count) {
        throw "Missing or incomplete $FixtureApi depth fixture."
    }
    $initial = $first
    $firstGeneration = 1
    $resizedFrames = @{}
    foreach ($change in $Events | Where-Object event -CEQ 'auto_resize_client') {
        $rebuilt = @($samples | Where-Object frame -EQ $change.frame)
        if ($rebuilt.Count -ne 1 -or $rebuilt[0].width -ne $change.width -or $rebuilt[0].height -ne $change.height -or
            $rebuilt[0].present_qpc -lt $change.return_qpc) { throw 'Missing depth rebuild after automatic resize.' }
        $resizedFrames[$change.frame] = $true
        if (!$change.frame) {
            # A synchronous size change at creation replaces generation 1
            # before it can be presented.
            $firstGeneration = 2
            $initial = $change
        }
    }
    $generation = $firstGeneration - 1
    $previous = -1
    $bound = -1
    $previousAction = 'none'
    foreach ($row in $samples) {
        $inside = $row.frame -ge $GapAt -and $row.frame -lt ($GapAt + $GapFrames)
        $expected = [int](!$inside -or $GapAction)
        $action = if ($GapAction -and $inside) { $GapAction.ToLowerInvariant() } else { 'none' }
        if ($GapAction -and ($row.action -cne $action -or
            ($inside -and ($row.action_qpc -le 0 -or $row.action_return_qpc -lt $row.action_qpc -or
                $row.action_return_qpc -gt $row.present_qpc)) -or
            (!$inside -and ($row.action_qpc -ne 0 -or $row.action_return_qpc -ne 0)))) {
            throw 'DX11 depth action is missing, mistimed or outside the requested interval.'
        }
        if ($observeViewport) {
            $cleared = $ClosingClear -and $expected
            if ($Complementary -and (($expected -and ([single]$row.complement_min -ne $maxDepth -or
                $row.complement_max -ne 1 -or $row.split_x -ne [math]::Floor($row.width / 2))) -or
                (!$expected -and ($null -ne $row.complement_min -or $null -ne $row.complement_max -or $null -ne $row.split_x)))) {
                throw 'Wrong DX11 complementary depth range or partition.'
            }
            if (($expected -and ($null -eq $row.viewport_max -or [single]$row.viewport_max -ne $maxDepth)) -or
                (!$expected -and $null -ne $row.viewport_max) -or
                ($cleared -and ($row.clear_qpc -le 0 -or $row.clear_return_qpc -lt $row.clear_qpc -or
                    $row.clear_return_qpc -gt $row.present_qpc -or
                    ($action -ne 'none' -and $row.clear_return_qpc -gt $row.action_qpc))) -or
                (!$cleared -and ($row.clear_qpc -ne 0 -or $row.clear_return_qpc -ne 0))) {
                throw 'Missing DX11 viewport readback or invalid closing clear timeline.'
            }
        }
        if (($sampleReceipt -and $row.depth_samples -ne $expectedSamples) -or
            $row.hwnd -ne $first.hwnd -or $row.frame -le $previous -or $row.frame -ge $last.frames -or
            $row.present_qpc -le 0 -or $row.return_qpc -lt $row.present_qpc -or $row.hr -lt 0 -or
            $row.bound -ne $expected -or $row.generation -notin @($generation, ($generation + 1)) -or
            ($resizedFrames.ContainsKey($row.frame) -and $row.generation -eq $generation) -or
            ($row.generation -eq $generation -and $row.bound -eq $bound -and $action -ceq $previousAction)) {
            throw "Inconsistent $FixtureApi depth binding or generation."
        }
        if ($row.frame -eq $ResizeAt -and $ResizeAt -and
            ($row.generation -eq $generation -or $row.width -ne 960 -or $row.height -ne 540)) {
            throw "Missing $FixtureApi depth rebuild at ResizeBuffers."
        }
        if ($RestoreAt -and $row.frame -eq $RestoreAt -and $row.generation -eq $generation) {
            throw "Missing $FixtureApi depth rebuild at the second ResizeBuffers."
        }
        $generation, $previous, $bound = $row.generation, $row.frame, $row.bound
        $previousAction = $action
    }
    if ($samples[0].frame -ne 0 -or $samples[0].generation -ne $firstGeneration -or
        $samples[0].width -ne $initial.width -or $samples[0].height -ne $initial.height -or $generation -ne $last.depth_generations -or
        ($ResizeAt -and $ResizeAt -notin $samples.frame) -or
        ($RestoreAt -and $RestoreAt -notin $samples.frame) -or
        ($GapAt -and ($GapAt -notin $samples.frame -or ($GapAt + $GapFrames) -notin $samples.frame))) {
        throw "Missing $FixtureApi depth interval boundary."
    }
}

function Get-PipelineWindowCapture($View, $First, $Records) {
    if (!$Records) { return }
    # A GL transfer can retire later than SwapBuffers. Match the source QPC,
    # never the nearest submitted or displayed frame.
    $hits = @($Records | Where-Object { $_.type -eq 'frame' -and !$_.redraw -and $_.source_pid -eq $First.pid -and
        $_.source_qpc -ge $View.present_qpc -and $_.source_qpc -lt $View.return_qpc })
    if ($hits.Count -ne 1) { return }
    $hit = $hits[0]
    $apiId = if ($First.api -eq 'gl') { 0x10000 } else { 0x20000 }
    $bindings = @($Records | Where-Object { $_.type -eq 'session' -and $_.source_pid -eq $First.pid -and
        $_.processor_pid -eq $hit.processor_pid -and $_.generation -eq $hit.generation -and $_.session_qpc -eq $hit.session_qpc })
    if ($bindings.Count -ne 1) { return }
    $session = $bindings[0]
    if ($session.source_window -ne $View.hwnd -or $session.api -ne $apiId -or $session.frequency -ne $First.qpc_frequency -or
        $session.width -le 0 -or $session.height -le 0) { return }
    return [ordered]@{ source='NR-Nexus-Bridge.jsonl/session'; width=$session.width; height=$session.height;
        processor_pid=$hit.processor_pid; generation=$hit.generation; session_qpc=$hit.session_qpc;
        sequence=$hit.sequence; source_qpc=$hit.source_qpc; present_result=$hit.present_result }
}

function Get-PipelineVulkanMetadata($Events, $Records) {
    # A short-lived startup chain may never reach the Carrier. Its setter
    # must not inherit a later chain's acknowledgement of the same payload.
    $stages = @($Events | Where-Object event -In 'metadata','metadata_reapply','metadata_reset','vk_surface','vk_resize')
    for ($i = 0; $i -lt $stages.Count; ++$i) {
        $stage = $stages[$i]
        if ($stage.event -notin 'metadata','metadata_reapply') { continue }
        $limit = [long]::MaxValue
        for ($j = $i + 1; $j -lt $stages.Count; ++$j) {
            $next = $stages[$j]
            if ($next.hwnd -ne $stage.hwnd -or ($next.event -in 'vk_surface','vk_resize' -and $next.stage -ne 'rebuilt')) { continue }
            $limit = $next.qpc
            break
        }
        $bound = $accepted = $null
        if ($Records) {
            $sessions = @($Records | Where-Object { $_.type -eq 'session' -and $_.source_pid -eq $Events[0].pid -and
                $_.source_window -eq $stage.hwnd -and $_.api -eq 0x20000 -and $_.frequency -eq $Events[0].qpc_frequency } |
                ForEach-Object { "$($_.processor_pid)/$($_.generation)/$($_.session_qpc)" })
            $frames = @($Records | Where-Object { $_.type -eq 'frame' -and !$_.redraw -and $_.present_result -eq 0 -and
                $_.source_pid -eq $Events[0].pid -and $_.source_qpc -ge $stage.return_qpc -and $_.source_qpc -lt $limit -and
                "$($_.processor_pid)/$($_.generation)/$($_.session_qpc)" -in $sessions })
            $bound = $frames.Count
            $accepted = @($frames | Where-Object { $_.metadata_kind -eq 2 -and $_.metadata_result -eq 0 -and
                $_.mastering_max_nits -eq $stage.mastering_max_nits }).Count
        }
        [ordered]@{ event=$stage.event; stage=$stage.stage; vk_swapchain_generation=$stage.vk_swapchain_generation
            hwnd=$stage.hwnd; frame=$stage.frame; setter_return_qpc=$stage.return_qpc; mastering_max_nits=$stage.mastering_max_nits
            observed_frames=$bound; acknowledged_frames=$accepted }
    }
}

function Assert-PipelineVulkanResize($Events, $Resizes, [int]$Frame) {
    $windows = @($Events[0].hwnd)
    $phase = $Events | Where-Object { $_.event -eq 'phase' -and $_.frame -le $Frame } | Select-Object -Last 1
    if ($phase -and $phase.secondary) { $windows += $phase.secondary }
    if ($Events[0].api -ne 'vk' -or !$Frame -or $Resizes.Count -ne 2 * $windows.Count) {
        throw 'Incomplete Vulkan resize observations.'
    }
    for ($i = 0; $i -lt $windows.Count; ++$i) {
        $request = $Resizes[2 * $i]
        $next = $Resizes[2 * $i + 1]
        if ($request.stage -ne 'requested' -or $next.stage -ne 'rebuilt' -or
            $request.frame -ne $Frame -or $next.frame -ne $Frame -or
            $request.hwnd -ne $windows[$i] -or $next.hwnd -ne $request.hwnd -or
            $request.qpc -gt $request.return_qpc -or $request.return_qpc -gt $next.qpc -or $next.qpc -gt $next.return_qpc -or
            !$request.swapchain -or $request.swapchain -ne $next.old_swapchain -or !$next.swapchain -or
            $next.swapchain -eq $request.swapchain -or $next.vk_result -ne 0 -or
            $request.vk_swapchain_generation -ne $next.prior_generation -or $next.prior_generation -lt 1 -or
            $next.vk_swapchain_generation -ne ($next.prior_generation + 1)) {
            throw 'Unbound Vulkan resize replacement.'
        }
        # WM_WINDOWPOSCHANGING may legitimately retain the previous client size.
        $extent = $request.client_width,$request.client_height -join ','
        if (!$request.requested_width -or !$request.requested_height -or
            $request.requested_width -ne $next.requested_width -or $request.requested_height -ne $next.requested_height -or
            $request.client_width -lt 320 -or $request.client_width -gt 8192 -or
            $request.client_height -lt 128 -or $request.client_height -gt 8192 -or
            $request.client_width -ne $next.client_width -or $request.client_height -ne $next.client_height -or
            ($next.vk_image_extent -join ',') -ne $extent -or
            ($next.vk_surface_extent -join ',') -notin $extent,'4294967295,4294967295') {
            throw 'Inconsistent Vulkan resize extent.'
        }
    }
}

function Assert-PipelineVulkanRecovery($Events, $Changes, $Metadata) {
    $pending = $ready = $null
    foreach ($e in $Changes) {
        if ($e.hwnd -ne $Events[0].hwnd -or $e.return_qpc -lt $e.qpc) { throw 'Invalid Vulkan recovery identity or time.' }
        if ($e.stage -eq 'invalidated') {
            if ($pending -or $e.operation -notin 'acquire','present' -or $e.vk_result -notin -1000001004,1000001003 -or
                ($ready -and ($ready.frame -ne $e.frame -or $ready.vk_swapchain_generation -ne $e.vk_swapchain_generation))) {
                throw 'Invalid Vulkan surface invalidation.'
            }
            $pending = $e
            $ready = $null
        } elseif ($e.stage -eq 'rebuilt') {
            if (!$pending -or $pending.frame -ne $e.frame -or $pending.return_qpc -gt $e.qpc -or $e.vk_result -ne 0 -or
                $pending.swapchain -ne $e.old_swapchain -or $e.prior_generation -ne $pending.vk_swapchain_generation -or
                $e.vk_swapchain_generation -le $e.prior_generation -or $e.vk_image_extent[0] -ne $pending.client_width -or
                $e.vk_image_extent[1] -ne $pending.client_height) { throw 'Unbound Vulkan swapchain replacement.' }
            $ready = $e
            $pending = $null
            $initial = $Events | Where-Object { $_.event -in 'metadata','metadata_reset' -and
                $_.hwnd -eq $e.hwnd -and $_.return_qpc -le $e.qpc } | Select-Object -Last 1
            $replay = @($Metadata | Where-Object { $_.event -eq 'metadata_reapply' -and $_.hwnd -eq $e.hwnd -and
                $_.frame -eq $e.frame -and $_.vk_swapchain_generation -eq $e.vk_swapchain_generation })
            if ($initial -and $initial.event -eq 'metadata') {
                if ($replay.Count -ne 1 -or $replay[0].stage -ne $initial.stage -or
                    $replay[0].mastering_max_nits -ne $initial.mastering_max_nits) {
                    throw 'Missing Vulkan metadata on the replacement chain.'
                }
            } elseif ($replay.Count) { throw 'Vulkan metadata was reapplied after reset or without a source call.' }
        } elseif ($e.stage -eq 'presented') {
            if (!$ready -or $ready.frame -ne $e.frame -or $ready.return_qpc -gt $e.qpc -or $e.hr -notin 0,1 -or
                $e.vk_swapchain_generation -ne $ready.vk_swapchain_generation -or
                ($e.vk_image_extent -join ',') -ne ($ready.vk_image_extent -join ',')) {
                throw 'Missing Vulkan same-frame recovery.'
            }
            $ready = $null
        } else { throw 'Unknown Vulkan recovery stage.' }
    }
    if ($pending -or $ready) { throw 'Unfinished Vulkan recovery.' }
    foreach ($request in $Metadata) {
        if ($request.event -ne 'metadata_reapply') { continue }
        $matched = @($Changes | Where-Object { $_.stage -eq 'rebuilt' -and $_.frame -eq $request.frame -and
            $_.hwnd -eq $request.hwnd -and $_.vk_swapchain_generation -eq $request.vk_swapchain_generation -and
            $_.return_qpc -le $request.setter_return_qpc })
        if ($matched.Count -ne 1 -or ($request.observed_frames -and !$request.acknowledged_frames)) {
            throw 'Unbound Vulkan metadata reapplication or missing acknowledgement.'
        }
    }
}

function Assert-PipelineD3D9Readback($First, $Modes, [int]$ResetWidth, [int]$ResetHeight) {
    if ($First.exclusive_width -ne $ResetWidth -or $First.exclusive_height -ne $ResetHeight) {
        throw 'The source did not request the specified reset size.'
    }
    $desktop = $Modes[0].monitor_rect
    $nativeWidth = $desktop[2] - $desktop[0]
    $nativeHeight = $desktop[3] - $desktop[1]
    $nativeHz = $Modes[1].display_hz
    $windowedWidth,$windowedHeight = $First.windowed_width,$First.windowed_height
    $faces = @('display','chain_display')
    if ($First.api -in 'dx9ex','dx9on12') { $faces += 'display_ex','chain_display_ex' }
    $inExclusive = $presented = $restored = $false
    foreach ($mode in $Modes) {
        $where = "$($mode.stage) frame $($mode.frame)"
        if ($mode.desktop_matches_initial -ne 1 -or ($mode.monitor_rect -join ',') -ne ($desktop -join ',') -or
            ($mode.desktop_refresh -join ',') -ne ($Modes[0].desktop_refresh -join ',')) { throw "$where changed the physical desktop." }
        if ($mode.stage -in 'before_create','released') { continue }
        if ($mode.stage -eq 'enter') {
            if ($mode.hr -ne 0 -or $inExclusive -or $restored) { throw "$where invalid entry." }
            $inExclusive = $true
        } elseif ($mode.stage -in 'leave','auto_leave') {
            if ($mode.hr -ne 0 -or !$inExclusive) { throw "$where invalid return." }
            $inExclusive = $false
            $restored = $true
        } elseif ($inExclusive -and $mode.stage -eq 'presented' -and $mode.hr -eq 0) {
            $presented = $true
        }
        $width,$height,$hz = $nativeWidth,$nativeHeight,$nativeHz
        if ($inExclusive) {
            $width,$height,$hz = $ResetWidth,$ResetHeight,$mode.requested_hz
            if ($mode.requested_width -ne $width -or $mode.requested_height -ne $height -or $hz -ne $nativeHz) {
                throw "$where invalid reset extent or refresh."
            }
        } elseif ($mode.stage -eq 'resize') {
            $windowedWidth,$windowedHeight = $mode.requested_width,$mode.requested_height
        } elseif ($mode.requested_width -ne $windowedWidth -or $mode.requested_height -ne $windowedHeight) {
            throw "$where unexpected windowed backbuffer size."
        }
        if ($mode.has_chain -ne 1 -or $mode.requested_exclusive -ne [int]$inExclusive -or $hz -le 0 -or
            $mode.pp_hr -ne 0 -or $mode.pp_hwnd -ne $First.hwnd -or $mode.pp_windowed -ne [int](!$inExclusive) -or
            $mode.pp_width -ne $mode.requested_width -or $mode.pp_height -ne $mode.requested_height -or
            $mode.pp_hz -ne $mode.requested_hz -or (!$inExclusive -and $mode.pp_hz -ne 0)) {
            throw "$where GetPresentParameters disagrees with the requested mode."
        }
        if ($faces.Count -eq 4 -and $mode.chain_ex_qi_hr -ne 0) { throw "$where missing swapchain Ex interface." }
        foreach ($face in $faces) {
            if ($mode."${face}_hr" -ne 0 -or $mode."${face}_width" -ne $width -or
                $mode."${face}_height" -ne $height -or $mode."${face}_hz" -ne $hz) {
                throw "$where $face disagrees with the expected display mode."
            }
        }
    }
    if (!$presented -or !$restored -or $inExclusive) { throw 'No exclusive Present and windowed return pair.' }
}

function Get-PipelineWglCds($Events, [string]$Log, [string]$Abi) {
    $first = $Events[0]
    $calls = @($Events | Where-Object event -CEQ 'wgl_cds')
    if ($first.api -cne 'gl' -or $first.hwnd -le 0 -or $Events[-1].event -cne 'finished' -or
        $calls.Count -ne 5 -or ($calls.stage -join ',') -cne 'baseline,test,enter,leave,final') {
        throw 'Missing or out-of-order WGL desktop observations.'
    }
    $base = $calls[0]
    if ($base.thread -le 0 -or $base.display -le 0 -or $base.width -le 0 -or $base.height -le 0 -or $base.hz -le 1 -or
        $base.bpp -le 0 -or $base.qpc -le 0 -or $base.refresh.Count -ne 2 -or
        $base.refresh[0] -le 0 -or $base.refresh[1] -le 0) { throw 'Missing WGL primary desktop identity.' }
    $previous = 0
    foreach ($sample in $calls) {
        if ($sample.hwnd -ne $first.hwnd -or $sample.abi -cne $Abi -or $sample.thread -ne $base.thread -or
            $sample.display -ne $base.display -or $sample.width -ne $base.width -or $sample.height -ne $base.height -or
            $sample.hz -ne $base.hz -or $sample.bpp -ne $base.bpp -or $sample.refresh.Count -ne 2 -or
            $sample.refresh[0] -le 0 -or $sample.refresh[1] -le 0 -or
            [long]$sample.refresh[0] * $base.refresh[1] -ne [long]$base.refresh[0] * $sample.refresh[1] -or
            $sample.display_changes -ne $base.display_changes -or $sample.unchanged -ne 1 -or $sample.qpc -lt $previous) {
            throw 'WGL desktop, caller or window changed.'
        }
        if ($sample.stage -in 'test','enter','leave') {
            $flags = @{test=2; enter=4; leave=0}[$sample.stage]
            if ($sample.flags -ne $flags -or $sample.result -ne 0 -or $sample.call_qpc -lt $previous -or
                $sample.return_qpc -lt $sample.call_qpc -or $sample.return_qpc -gt $sample.qpc) {
                throw 'Invalid WGL CDS_TEST, entry or restoration receipt.'
            }
        }
        $previous = $sample.qpc
    }
    # USER32 can also return success for a redundant native mode request.
    # Only a unique same-thread pair in the companion log proves interception.
    $actions = [regex]::Matches($Log, '(?m)^[^\r\n]*NR-WGL-FSE/2 action=[^\r\n]*')
    $display = [regex]::Escape("\\.\DISPLAY$($base.display)")
    $size = "$($base.width)x$($base.height)"
    if ($actions.Count -ne 2) { throw 'Missing or ambiguous WGL interception events.' }
    foreach ($i in 0,1) {
        $action = @('enter','leave')[$i]
        $pattern = "\[\s*$($base.thread)\]\s*\|\s*INFO\s*\|\s*NR-WGL-FSE/2 action=virtual-$action " +
            "display=$display requested=$size observed=$size hz=$($base.hz) result=0\s*$"
        if ($actions[$i].Value -cnotmatch $pattern) { throw "Unmatched WGL virtual-$action event." }
    }
    return [ordered]@{abi=$Abi; thread=$base.thread; display=$base.display; width=$base.width; height=$base.height
        refresh=$base.refresh; cds_test=$calls[1].result; paired=$true; unchanged=$true}
}

function Save-PipelineDisplayEvidence($Events, [string]$Directory, $Records = $null) {
    $first = $Events[0]
    $last = $Events[-1]
    $modes = @($Events | Where-Object event -In 'display_mode','vk_fse','vk_fse_window','window_view','vk_surface','vk_resize','wgl_cds')
    $changes = @($modes | Where-Object event -EQ 'vk_surface')
    $resizes = @($modes | Where-Object event -EQ 'vk_resize')
    $views = @($modes | Where-Object event -EQ 'window_view')
    foreach ($view in $views) {
        $capture = Get-PipelineWindowCapture $view $first $Records
        $view | Add-Member -NotePropertyName capture -NotePropertyValue $capture -Force
    }
    # Preserve observations before validation, including fallback and API-level denials.
    $evidence = [ordered]@{ started=$first; observations=$modes; ended=$last; fullscreen_mode=$FullscreenMode }
    if ($changes.Count -or $resizes.Count) { $evidence.vulkan_metadata = @(Get-PipelineVulkanMetadata $Events $Records) }
    # Only the explicit virtual D3D9 reset is a readback assertion. Other
    # probes also exercise Follow, denied transitions and physical modes.
    $readbackFailure = $null
    if ($FullscreenMode -eq 'Borderless' -and (Get-Variable ExclusiveWidth -ValueOnly -ErrorAction Ignore)) {
        try {
            if ($first.api -ne $Api -or $Api -notin 'dx9','dx9ex','dx9on12') { throw 'Wrong D3D9 source API.' }
            Assert-PipelineD3D9Readback $first $modes $ExclusiveWidth $ExclusiveHeight
        }
        catch { $readbackFailure = $_.Exception.Message }
        $evidence.d3d9_readback = @{ verified=(!$readbackFailure); failure=$readbackFailure }
    }
    $evidence | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $Directory 'display-mode.json')
    if ($readbackFailure) { throw "D3D9 virtual readback failed: $readbackFailure" }
    if ($resizes.Count) { Assert-PipelineVulkanResize $Events $resizes $ResizeAt }
    if ($changes.Count) { Assert-PipelineVulkanRecovery $Events $changes $evidence.vulkan_metadata }
    if (!$AbruptAt -and $last.event -ne 'finished') { throw 'Missing fixture shutdown receipt.' }
    if ($views.Count) {
        if ($first.api -notin 'gl','vk' -or (!$AbruptAt -and $views[-1].stage -ne 'before_exit') -or
            @($views | Where-Object { $_.api -ne $first.api -or $_.hwnd -ne $first.hwnd -or
                $_.present_qpc -gt $_.return_qpc -or $_.return_qpc -gt $_.qpc }).Count) {
            throw 'Inconsistent source window observations.'
        }
        if (!$VkFse) { return }
    }
    if ($VkFse) {
        $calls = @($modes | Where-Object { $_.event -eq 'vk_fse' -and $_.hwnd -eq $first.hwnd })
        if ($first.vk_fse_requested -ne $VkFse -or !$calls.Count -or
            @($calls | Where-Object requested -NE $VkFse).Count -or
            (!$AbruptAt -and ($last.vk_fse_requested -ne $VkFse -or $last.vk_fse_api_acquired))) {
            throw 'Missing or inconsistent Vulkan FSE observations.'
        }
        if ($VkFse -eq 'application' -and !@($modes | Where-Object {
            $_.event -eq 'vk_fse_window' -and $_.hwnd -eq $first.hwnd }).Count) {
            throw 'Missing Vulkan application-controlled window receipt.'
        }
        return
    }
    if (!$first.mode_probe -or $first.exclusive_startup -ne [int]$Exclusive.IsPresent -or
        $modes.Count -lt 2 -or $modes[0].stage -ne 'before_create' -or $modes[1].stage -ne 'created' -or
        @($modes | Where-Object hwnd -NE $first.hwnd).Count -or (!$AbruptAt -and $modes[-1].stage -ne 'released')) {
        throw 'Missing or inconsistent Direct3D display-mode observations.'
    }
    foreach ($step in @{ enter=$ExclusiveAt; leave=$WindowedAt; reposition=$RepositionAt }.GetEnumerator()) {
        if ($step.Value -and (!$AbruptAt -or $step.Value -lt $AbruptAt) -and
            @($modes | Where-Object { $_.stage -eq $step.Key -and $_.frame -eq $step.Value }).Count -ne 1) {
            throw "Missing scheduled display transition: $($step.Key)"
        }
    }
}
