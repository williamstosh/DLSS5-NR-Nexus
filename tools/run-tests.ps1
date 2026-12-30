[CmdletBinding()]
param(
    [ValidateSet('all','scene-legacy','scene-legacy-graph','scene-legacy-camera','scene-legacy-controls','scene-legacy-snapshot','scene-legacy-layers','scene-legacy-dx10','scene-legacy-dx9','scene-legacy-gl',
        'scene-rule-dx11','scene-database-capture-cost-dx11','scene-database-report','scene-database-report-flow',
        'scene-upstream','scene-fsr2-dx12','scene-layers-dx12','scene-composition-dx12','scene-vulkan-cpu','scene-vulkan-estimator','scene-engine','scene-camera-dx11','scene-graph-dx11','scene-audit-dx11','scene-feed-dx11','scene-ue4-dx11','scene-taa-dx11','scene-receipts-dx11','cross-api-bridge','cross-api-color','cross-api-sr','cross-api-depth','cross-api-source-tuning','cross-api-fullscreen','cross-api-borderless','cross-api-vk-fullscreen','cross-api-wgl-fullscreen','update','update-lifecycle','report','branding','ui','ui-controller-input','layer-view','layer-view-native','layer-view-consumed','layer-view-fg-observation','dev-control','presets','unicode-input','native','lastgasp','sdr-policy','hdr-policy','scope','config','constants','control-mask','control-mask-execution','vulkan-control-mask','vulkan-look-accumulation','foveated-nr','fg-xefg','fg-native','driver-limiter-policy','look-motion-ring','lifecycle','bridge-motion','dx11-present-native','stage-plan','edit-reuse-policy','present-frame-policy','capability-policy','adaptive-resolution','copy-slots','temporal-guides','standalone-camera','standalone-xefg','standalone-vfg','temporal-baked-gui-dx11','temporal-baked-gui-dx12','standalone-depth-dx11','host-gui-dx12','temporal-submission','temporal-media','temporal-opti-ffx','temporal-ffx-vulkan','sr-policy','sr-driver','sr-provider-resolution','sr-ffx-dx12','sr-ffx-vk','sr-fsr2-dx12','sr-fsr2-dx11','sr-fsr2-vk','sr-fsr3-dx11','sr-xess-dx12','sr-xess-vk')]
    [string[]]$Suite = @('all'),
    [string]$SourceRoot = (Split-Path $PSScriptRoot -Parent),
    [string]$HostRoot = (Join-Path (Split-Path $PSScriptRoot -Parent) '.local/renodx'),
    [string]$ShaderIncludeDirectory = (Join-Path (Split-Path $PSScriptRoot -Parent) 'build/dlss5.include'),
    [string]$VulkanIncludeDirectory = $(if ($env:VULKAN_SDK) { Join-Path $env:VULKAN_SDK 'Include' }),
    [string]$BuildProject = (Join-Path (Split-Path $PSScriptRoot -Parent) 'build/dlss5.vcxproj'),
    [string]$OutputDirectory = (Join-Path (Split-Path $PSScriptRoot -Parent) ('tmp/tests/' + [guid]::NewGuid().ToString('N'))),
    [string]$VcVars64,
    [string[]]$ResumeSoftwareAll,
    [switch]$OrdinaryAllOnly,
    [string]$DetoursLibrary,
    [string]$PythonExecutable,
    [ValidateSet('Auto','Quick','Full','None')][string]$UiPreview = 'Auto',
    [ValidateSet('Auto','Off','On')][string]$DevControlMode = 'Auto',
    [ValidateSet('inline-restore-roi','control-mask','control-mask-safety','control-mask-safety-hardware','control-mask-capture','control-mask-native-ngx','control-mask-native-ngx-toggle','control-mask-native-ngx-toggle-rgb','control-mask-native-ngx-cost','nr-evaluate-cadence','control-mask-native-ngx-motion','control-mask-native-ngx-resize','nr-edit-reuse-history','nr-edit-reuse-cache','nr-edit-reuse-cost','nr-edit-reuse-jitter','control-mask-native-ngx-fg','temporal-guides-native','sr-runtime-dx12','video-sr','video-sr-hardware','sdr-hdr','sdr-hdr-hardware','video-runtime-dx12','bridge-xefg-private-provider','bridge-xefg-original-warm','original-proxy-warm','present-original-handoff','gpu-pass-diagnostics','native-required-menu','native-owner-idle','native-options-resume','native-options-delayed','native-reflex-shared-sleep','native-guide-contract','present-guide-models','late-bridge-ownership','core-parameter-family','xefg-present-handoff','xefg-ordinary-receipt-first-signal','adaptive-fg-service','adaptive-inline','adaptive-resource-strategy','adaptive-resource-strategy-native','adaptive-status','lifecycle-log-routing','output-framerate-registration','output-framerate-sdk','vulkan-recorded-use-contract','native-present-decision','native-renderer-source','native-mfg-ordering','private-streamline-retirement','trace-metadata','stage-chain','stage-resolution','foveated-stage-resolution','foveated-stage-hdr-relative','foveated-stage-hdr-scrgb','foveated-stage-hdr10','stage-resolution-hardware','same-stage-resolution','same-stage-resolution-hardware','render-stage-resolution','render-stage-resolution-hardware','present-stage-resolution','present-stage-resolution-hardware','hdr-brightness-protection','hdr-brightness-protection-hardware','native-prefg-resolution','native-prefg-resolution-hardware','native-frame-identity','same-stage-model-pair','same-stage-mixed-pair','source-lifecycle','feature-switch','feature-switch-hardware','f5-mixed','present-chain','present-chain-hardware','present-chain-scrgb','present-chain-hdr10','native-full','native-full-hardware','nr-edit-reuse-contracts','nr-edit-reuse-contracts-public','nr-edit-reuse-render-contracts','look-chain-exit','look-chain-exit-replay','look-chain-replay-capture','nr-edit-reuse-present-contracts','ordinary-scene-depth','ordinary-sr-guides','nr-edit-reuse-present-diagnostic','nr-edit-reuse-present-native','nr-edit-reuse-xefg-contracts','nr-edit-reuse-native-contracts','foveated-native-prefg','foveated-xefg-prefg','foveated-xefg-prefg-hdr10','native-frame-source','nr-fg-output-marker','fg-consumer-capture','xefg-present-probe','dlss-mfg-phase-probe','foveated-nr-native','foveated-nr-roi-native','foveated-nr-budget-native','foveated-nr-budget-paired-native','foveated-nr-global-coexist-native','foveated-nr-host-cost-native','foveated-nr-host-cost-v6-relative-native')]
    [string[]]$NativeCase = @(),
    [ValidateSet('45','60')][string]$NativeNrCadenceHz = '60',
    [string]$LookChainReplayInput,
    [string]$LookChainReplayRois,
    [ValidateSet('Images','Timing')][string]$LookChainReplayMode = 'Images',
    [ValidateSet('foveated-upscaled','foveated-upscaled-monitor','present-fx','mixed-present','render-stage','present-guide-return-failure','uniform-cost','sr-runtime-vk','sr-provider-vk','sr-xess-provider-vk')][string]$VulkanCase,
    [switch]$VulkanNativeNgx,
    [string]$VulkanFfxDirectory,
    [string]$NativeNgxProjectIdPath,
    [string]$NativeNgxSdkLibraryDirectory,
    [string]$NativeXeFgSdkRoot,
    [string]$NativeReShadeHostPath,
    [string]$HostGuiShaderDirectory,
    [string]$FidelityFxIncludeDirectory = (Join-Path (Split-Path $PSScriptRoot -Parent) '.local/temporal/fidelityfx-v1.1.4/ffx-api/include'),
    [string]$NativeNgxRuntimePath = $(if ($env:NR_NEXUS_NGX_RUNTIME_DIR) { Join-Path $env:NR_NEXUS_NGX_RUNTIME_DIR 'nvngx_dlssnr.dll' }),
    [string]$NativeNgxSrRuntimePath,
    [ValidateNotNullOrEmpty()][string]$TemporalCompanionPath,
    [switch]$NvofSupplement,
    [ValidateNotNullOrEmpty()][string]$NativeNgxVideoRuntimePath,
    [ValidateNotNullOrEmpty()][string]$NativeFfxSrRuntimePath,
    [ValidateNotNullOrEmpty()][string]$NativeXessSrRuntimePath,
    [ValidateSet('dlaa','sr','stage-resolution','same-stage-resolution','render-stage-resolution','present-stage-resolution','ordinary-watchdog','ordinary-present-watchdog','ordinary-present-prequeue','edit-reuse-production','foveated-upscaled','foveated-upscaled-sdr-dual','adaptive','adaptive-hardware','adaptive-native-ngx','adaptive-native-snippet','sr-runtime-dx11','sr-runtime-dx11-single')][string[]]$BridgeCase = @(),
    [ValidateNotNullOrEmpty()][string]$NativeFsr3Dx11SdkDirectory,
    [switch]$BuildOnly,
    [ValidateSet('Standard','Full','Acceptance')][string]$RetentionMode = $(if ($env:NR_NEXUS_TEST_RETENTION) { $env:NR_NEXUS_TEST_RETENTION } else { 'Standard' }),
    [switch]$SoftwareOnly,
    [switch]$SceneHardware,
    [ValidateSet('nvidia','amd')][string]$LegacyDx9Vendor = 'nvidia'
)
$previousRetention = $env:NR_NEXUS_TEST_RETENTION
$testWorkspaceStarted = $false
try {
$RetentionMode = @('Standard','Full','Acceptance') | Where-Object { $_ -ieq $RetentionMode } | Select-Object -First 1
$env:NR_NEXUS_TEST_RETENTION = $RetentionMode
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$repositoryRoot = Split-Path $PSScriptRoot -Parent
$testRoot = Join-Path $repositoryRoot 'tests'
. (Join-Path $testRoot 'test-support.ps1')
$SourceRoot = [IO.Path]::GetFullPath($SourceRoot)
if ($SourceRoot.TrimEnd('\','/') -ne $repositoryRoot.TrimEnd('\','/') -and $UiPreview -in @('Quick','Full')) {
    throw 'Explicit UI preview requires this checkout as SourceRoot; run the preview entry in the target checkout.'
}
$HostRoot = [IO.Path]::GetFullPath($HostRoot)
$ShaderIncludeDirectory = [IO.Path]::GetFullPath($ShaderIncludeDirectory)
$vulkanGuideReturn = $Suite -contains 'vulkan-control-mask' -and $VulkanCase -eq 'present-guide-return-failure'
if ($vulkanGuideReturn -and !$BuildOnly -and (!$TemporalCompanionPath -or $SoftwareOnly)) {
    throw 'Vulkan guide return uses a native GPU and the matching -TemporalCompanionPath.'
}
$vulkanEstimator = $Suite -contains 'scene-vulkan-estimator'
if ($vulkanEstimator -and !$BuildOnly -and !$SoftwareOnly -and !$TemporalCompanionPath) {
    throw 'scene-vulkan-estimator requires the matching -TemporalCompanionPath and -ShaderIncludeDirectory.'
}
if ($NvofSupplement -and ($Suite -notcontains 'temporal-submission' -or $SoftwareOnly -or (!$BuildOnly -and !$TemporalCompanionPath))) {
    throw '-NvofSupplement requires temporal-submission, a native NVIDIA GPU and the matching -TemporalCompanionPath.'
}
if ($TemporalCompanionPath) {
    if ($Suite -notcontains 'temporal-submission' -and !$vulkanGuideReturn -and !$vulkanEstimator) {
        throw '-TemporalCompanionPath requires temporal-submission, scene-vulkan-estimator or Vulkan present-guide-return-failure.'
    }
    $TemporalCompanionPath = (Resolve-Path -LiteralPath $TemporalCompanionPath).Path
    $temporalGuidesShader = (Resolve-Path -LiteralPath (Join-Path $ShaderIncludeDirectory 'embed/temporal_guides.cso')).Path
    if ($NvofSupplement) {
        $nvofShader = (Resolve-Path -LiteralPath (Join-Path $ShaderIncludeDirectory 'embed/temporal_nvof.cso')).Path
    }
    if ((Split-Path $TemporalCompanionPath -Leaf) -ne 'nexus-temporal.dll' -or
        -not (Test-Path -LiteralPath $TemporalCompanionPath -PathType Leaf) -or
        -not (Test-Path -LiteralPath $temporalGuidesShader -PathType Leaf)) {
        throw 'Specify a built nexus-temporal.dll and the matching -ShaderIncludeDirectory.'
    }
}
$sources = [ordered]@{
    'scene-upstream'='run-scene-feed-upstream-tests'
    'scene-vulkan-cpu'='temporal_vulkan_device_tests'
    'scene-vulkan-estimator'='temporal_vulkan_estimator_tests'
    'scene-engine'='scene_engine_tests'
    'scene-fsr2-dx12'='scene_fsr2_dx12_tests'
    'scene-layers-dx12'='scene_layers_dx12_tests'
    'scene-composition-dx12'='scene_composition_dx12_tests'
    'scene-camera-dx11'='scene_camera_dx11_tests'
    'scene-graph-dx11'='scene_graph_dx11_tests'
    'scene-rule-dx11'='scene_rule_dx11_tests'
    'scene-database-capture-cost-dx11'='scene_database_capture_cost_tests'
    'scene-database-report'='scene_database_report_tests'
    'scene-database-report-flow'='scene_database_report_flow_tests'
    'scene-audit-dx11'='scene_audit_dx11_tests'
    'scene-feed-dx11'='scene_feed_dx11_tests'
    'scene-ue4-dx11'='scene_ue4_dx11_tests'
    'scene-taa-dx11'='scene_taa_dx11_tests'
    'scene-receipts-dx11'='scene_receipts_dx11_tests'
    update='update_tests'
    'update-lifecycle'='update_addon_lifecycle_tests'
    report='report_flow_tests'; ui='ui_layout_tests'
    'ui-controller-input'='ui_controller_input_tests'
    presets='preset_store_tests'
    'unicode-input'='unicode_input_tests'
    branding='branding_tests'
    native='native_contract_tests'; 'sdr-policy'='present_sdr_restore_policy_tests'
    lastgasp='lastgasp_tests'
    'hdr-policy'='present_hdr_pedestal_policy_tests'; scope='present_restore_scope_tests'
    config='present_restore_configuration_tests'; constants='present_hdr_runtime_constants_tests'
    'control-mask'='control_mask_contract_tests'
    'control-mask-execution'='control_mask_execution_tests'
    'vulkan-control-mask'='vulkan_control_mask_tests'
    'vulkan-look-accumulation'='vulkan_look_accumulation_tests'
    'foveated-nr'='foveated_nr_tests'
    'fg-xefg'='fg_xefg_tests'; 'fg-native'='fg_native_tests'
    'driver-limiter-policy'='streamline_driver_takeover_tests'
    'look-motion-ring'='look_motion_ring_tests'
    lifecycle='fg_lifecycle_tests'; 'bridge-motion'='d3d11_bridge_motion_tests'
    'dx11-present-native'='d3d11_late_present_tests'
    'stage-plan'='stage_plan_tests'
    'edit-reuse-policy'='edit_reuse_policy_tests'
    'present-frame-policy'='present_frame_policy_tests'
    'capability-policy'='capability_policy_tests'
    'adaptive-resolution'='adaptive_resolution_tests'
    'copy-slots'='copy_slots_tests'
    'temporal-guides'='temporal_guides_tests'
    'standalone-camera'='standalone_camera_source_tests'
    'standalone-xefg'='standalone_xefg_owner_tests'
    'standalone-vfg'='standalone_vfg_window_tests'
    'temporal-baked-gui-dx11'='temporal_fg_dx12_tests'
    'temporal-baked-gui-dx12'='temporal_dxgi_frontend_tests'
    'standalone-depth-dx11'='standalone_depth_dx11_tests'
    'host-gui-dx12'='host_gui_dx12_tests'
    'temporal-submission'='temporal_guide_submission_tests'
    'temporal-media'='temporal_media_tests'
    'temporal-opti-ffx'='temporal_opti_ffx_contract_tests'
    'temporal-ffx-vulkan'='temporal_ffx_vulkan_limit_tests'
    'layer-view'='layer_view_tests'
    'layer-view-native'='layer_view_native_tests'
    'layer-view-consumed'='layer_view_consumed_tests'
    'layer-view-fg-observation'='layer_view_fg_observation_tests'
    'cross-api-bridge'='parity'
    'cross-api-color'='color'
    'cross-api-sr'='sr'
    'cross-api-depth'='depth_delivery'
    'cross-api-source-tuning'='source_tuning'
    'cross-api-fullscreen'='lifecycle'
    'cross-api-borderless'='source_borderless'
    'cross-api-vk-fullscreen'='vk_fullscreen'
    'cross-api-wgl-fullscreen'='wgl_fullscreen'
    'sr-policy'='sr_policy_tests'
    'sr-driver'='sr_driver_tests'
    'sr-provider-resolution'='sr_provider_resolution_tests'
    'sr-ffx-dx12'='sr_ffx_dx12_tests'
    'sr-ffx-vk'='sr_ffx_vk_tests'
    'sr-fsr2-dx12'='sr_fsr2_dx12_tests'
    'sr-fsr2-dx11'='sr_fsr2_dx11_tests'
    'sr-fsr2-vk'='sr_fsr2_vk_tests'
    'sr-fsr3-dx11'='sr_fsr3_dx11_tests'
    'sr-xess-dx12'='sr_xess_dx12_tests'
    'sr-xess-vk'='sr_xess_vk_tests'
}
# Each legacy fixture maps to tests/scene_legacy_<case>_tests.cpp.
$legacyScene = [ordered]@{
    'scene-legacy-graph'    = @{ evidence='MOCK'; link=@('d3d9.lib','d3d10.lib','opengl32.lib','user32.lib') }
    'scene-legacy-camera'   = @{ evidence='CPU'; link=@() }
    'scene-legacy-controls' = @{ evidence='CPU'; link=@('opengl32.lib') }
    'scene-legacy-snapshot' = @{ evidence='WARP'; link=@('d3d10.lib','user32.lib') }
    'scene-legacy-layers'   = @{ evidence='WARP'; link=@('d3d10.lib','opengl32.lib','user32.lib') }
    'scene-legacy-dx10'     = @{ evidence='WARP'; link=@('d3d10.lib','d3d10_1.lib','d3d11.lib','dxgi.lib','dxguid.lib','user32.lib') }
    'scene-legacy-dx9'      = @{ evidence='NATIVE_GPU'; link=@('d3d9.lib','d3d11.lib','dxgi.lib','user32.lib') }
    'scene-legacy-gl'       = @{ evidence='NATIVE_GPU'; link=@('d3d11.lib','d3d12.lib','dxgi.lib','user32.lib','gdi32.lib','opengl32.lib') }
}
$legacyNative = @($legacyScene.Keys | Where-Object { $legacyScene[$_].evidence -eq 'NATIVE_GPU' })
foreach ($key in $legacyScene.Keys) { $sources[$key] = $key.Replace('-','_') + '_tests' }
if ($Suite -contains 'scene-legacy') {
    $Suite = @((@($Suite -ne 'scene-legacy') + @($legacyScene.Keys | Where-Object { $_ -notin $legacyNative })) | Select-Object -Unique)
}
if ($SoftwareOnly -and !$BuildOnly -and @($Suite | Where-Object { $_ -in $legacyNative }).Count) {
    throw 'scene-legacy-dx9 and scene-legacy-gl require a native GPU. Select scene-legacy for CPU, mock and WARP tests.'
}
$executionPolicySuites = @('edit-reuse-policy','present-frame-policy','capability-policy')
$dependencyCheckedSuites = $executionPolicySuites + @('adaptive-resolution')
$crossApiSuites = @($sources.Keys -clike 'cross-api-*')
$vulkanSceneSuites = @($sources.Keys -clike 'scene-vulkan-*')
$vulkanEstimatorCases = [ordered]@{
    'scene-feed' = 'PASS Vulkan native -> forced AMD -> discovery off: native -> forced AMD, native depth=0.75 pixels=32768'
    'mixed-native' = 'Vulkan_estimated_motion_native_depth=1 native_motion_fixed_plane=1'
}
$sceneLiveSuites = @('scene-layers-dx12','scene-composition-dx12')
$sceneSuites = $sceneLiveSuites + @($legacyScene.Keys) + @('scene-engine','scene-fsr2-dx12','scene-database-report','scene-database-report-flow') +
    @($sources.Keys -clike 'scene-*-dx11') + $vulkanSceneSuites
$layerViewSuites = @('layer-view','layer-view-native','layer-view-consumed','layer-view-fg-observation')
$macroSuites = $layerViewSuites + $crossApiSuites + $sceneSuites + @('ui-controller-input','fg-native','look-motion-ring','bridge-motion','dx11-present-native','adaptive-resolution','vulkan-control-mask','update','update-lifecycle','lastgasp','temporal-guides','temporal-submission','standalone-camera','standalone-xefg','standalone-vfg','temporal-baked-gui-dx11','temporal-baked-gui-dx12','temporal-media','temporal-opti-ffx','temporal-ffx-vulkan','sr-policy','sr-driver','sr-provider-resolution','sr-ffx-dx12','sr-ffx-vk','sr-fsr2-dx12','sr-fsr2-dx11','sr-fsr2-vk','sr-fsr3-dx11','sr-xess-dx12','sr-xess-vk')
$isAllRequest = $Suite.Count -eq 1 -and $Suite[0] -ceq 'all'
# All is the complete software regression entry. The preflight calls this
# same runner for its ordinary component and consumes its exact receipts.
$standardAllParameters = @('Suite','SoftwareOnly','OutputDirectory','BuildProject','ShaderIncludeDirectory',
    'PythonExecutable','VulkanIncludeDirectory','ResumeSoftwareAll','DevControlMode','UiPreview','RetentionMode','SourceRoot','HostRoot')
if ($isAllRequest -and $SoftwareOnly -and !$OrdinaryAllOnly -and !$BuildOnly -and
    !$NativeCase.Count -and !$BridgeCase.Count -and $DevControlMode -in @('Auto','Off') -and
    $UiPreview -in @('Auto','None') -and $RetentionMode -eq 'Standard' -and
    !@($PSBoundParameters.Keys | Where-Object { $_ -notin $standardAllParameters }).Count -and
    $SourceRoot -ieq $repositoryRoot -and $HostRoot -ieq (Join-Path $repositoryRoot '.local/renodx')) {
    $full = @{Mode='Software';OutputDirectory=$OutputDirectory;BuildProject=$BuildProject;ShaderIncludeDirectory=$ShaderIncludeDirectory
        PythonExecutable=$PythonExecutable;VulkanIncludeDirectory=$VulkanIncludeDirectory}
    if ($ResumeSoftwareAll) { $full.ResumeFrom=$ResumeSoftwareAll; $full.RefreshChangedAll=$true }
    & (Join-Path $PSScriptRoot 'run-release-preflight.ps1') @full
    return
}
if ($SceneHardware -and ($SoftwareOnly -or @($Suite | Where-Object { $_ -notin ($sceneLiveSuites + @('temporal-submission')) }).Count)) {
    throw '-SceneHardware requires explicitly selecting scene-composition-dx12, scene-layers-dx12 or temporal-submission, without -SoftwareOnly.'
}
if ($SceneHardware -and $Suite -contains 'temporal-submission' -and !$TemporalCompanionPath -and !$BuildOnly) {
    throw 'Native resolved depth requires the matching -TemporalCompanionPath and -ShaderIncludeDirectory.'
}
if ($SoftwareOnly -and @($NativeCase | Where-Object { $_ -in @('video-sr-hardware','sdr-hdr-hardware') }).Count) {
    throw 'The selected HDR color/delivery cases require a hardware D3D12 device.'
}
if ($Suite -contains 'all') {
    $optIn = @('vulkan-look-accumulation','dx11-present-native','scene-database-capture-cost-dx11') + @($vulkanSceneSuites | Where-Object { $_ -cne 'scene-vulkan-cpu' }) + $legacyNative
    $Suite = @($sources.Keys | Where-Object { $_ -notin $optIn -or $Suite -contains $_ })
}
if ($DevControlMode -ne 'Auto') {
    if (-not @($Suite | Where-Object { $_ -in $macroSuites }).Count) {
        throw '-DevControlMode Off/On requires a suite with explicit ordinary/DEV support, including temporal-guides, standalone-camera or standalone-xefg.'
    }
    if ($env:CL -match 'NR_NEXUS_DEV_CONTROL\b' -or $env:_CL_ -match 'NR_NEXUS_DEV_CONTROL\b') {
        throw 'Explicit DEV control mode cannot be combined with NR_NEXUS_DEV_CONTROL in CL or _CL_.'
    }
    . (Join-Path $PSScriptRoot 'check-release-experiment-parity.ps1') -SourceRoot $SourceRoot
    $parityInputs = Get-ReleaseParityBuildContext -SourceRoot $SourceRoot -HostRoot $HostRoot
}
if ($BuildOnly -and @($Suite | Where-Object { $_ -in @('config','constants','lifecycle','ui') }).Count) {
    throw '-BuildOnly requires explicitly selecting native/policy/scope/fg-xefg/fg-native/bridge-motion suites.'
}
if ($NativeCase.Count -and $Suite -notcontains 'fg-native') { throw '-NativeCase requires -Suite fg-native (or all).' }
if ($PSBoundParameters.ContainsKey('NativeNrCadenceHz') -and $NativeCase -notcontains 'nr-evaluate-cadence') {
    throw '-NativeNrCadenceHz requires -NativeCase nr-evaluate-cadence.'
}
if ($SoftwareOnly -and $NativeCase -contains 'nr-evaluate-cadence') {
    throw 'NR Evaluate cadence requires a hardware D3D12 device.'
}
$renderEditCache = $env:NR_NEXUS_TEST_NR_CACHE_ROUTE -ceq 'render' -and $NativeCase -contains 'nr-edit-reuse-cache'
$presentEditNative = $NativeCase -contains 'nr-edit-reuse-present-native'
if ($presentEditNative -and $SoftwareOnly) { throw 'Native NGX Present x2 requires a hardware D3D12 device.' }
$srRuntimeDx12 = $NativeCase -contains 'sr-runtime-dx12'
if ($srRuntimeDx12 -and $SoftwareOnly) { throw 'Native DLSS SR requires a hardware D3D12 device.' }
$videoRuntimeDx12 = $NativeCase -contains 'video-runtime-dx12'
if ($videoRuntimeDx12 -and $SoftwareOnly) { throw 'Native VSR requires a hardware D3D12 device.' }
if ($videoRuntimeDx12 -and -not $NativeNgxVideoRuntimePath -and -not $BuildOnly) {
    throw 'video-runtime-dx12 requires -NativeNgxVideoRuntimePath pointing to nvngx_vsr.dll.'
}
if ($NativeNgxVideoRuntimePath -and -not $videoRuntimeDx12) {
    throw '-NativeNgxVideoRuntimePath requires -NativeCase video-runtime-dx12.'
}
$vulkanXess = $VulkanCase -eq 'sr-xess-provider-vk'
if ($vulkanXess -and -not $NativeXessSrRuntimePath) {
    throw 'sr-xess-provider-vk requires -NativeXessSrRuntimePath pointing to the Intel libxess.dll.'
}
if ($NativeFfxSrRuntimePath -and -not $srRuntimeDx12) {
    throw '-NativeFfxSrRuntimePath requires -NativeCase sr-runtime-dx12.'
}
if ($NativeXessSrRuntimePath -and -not ($srRuntimeDx12 -or $vulkanXess)) {
    throw '-NativeXessSrRuntimePath requires -NativeCase sr-runtime-dx12 or -VulkanCase sr-xess-provider-vk.'
}
$originalHandoff = $NativeCase -contains 'present-original-handoff'
if ($originalHandoff -and -not $BuildOnly -and -not $NativeReShadeHostPath) {
    $NativeReShadeHostPath = $env:NR_NEXUS_TEST_RESHADES_DLL
    if (-not $NativeReShadeHostPath) { throw 'present-original-handoff requires -NativeReShadeHostPath to a project-owned full ReShade Add-on DLL.' }
}
if ($srRuntimeDx12 -or $vulkanXess -or $videoRuntimeDx12 -or $originalHandoff) {
    . (Join-Path $PSScriptRoot 'project-paths.ps1')
    function Resolve-SrProviderRuntime([string]$Path, [string]$FileName, [string]$Publisher) {
        $resolved = Resolve-NexusProjectPath -Root $repositoryRoot -Path $Path
        if ([IO.Path]::GetRelativePath($repositoryRoot, $resolved) -notmatch '^(\.local|build|tmp|artifacts)[\\/]' -or
            [IO.Path]::GetFileName($resolved) -ine $FileName -or -not (Test-Path -LiteralPath $resolved -PathType Leaf)) {
            throw "Provide a project-owned $FileName fixture."
        }
        $signature = Get-AuthenticodeSignature -LiteralPath $resolved
        if ($signature.Status -ne 'Valid' -or $signature.SignerCertificate.Subject -notmatch $Publisher) {
            throw "Invalid provider signature for $FileName."
        }
        return $resolved
    }
    if ($NativeNgxVideoRuntimePath) {
        $NativeNgxVideoRuntimePath = Resolve-SrProviderRuntime $NativeNgxVideoRuntimePath 'nvngx_vsr.dll' '^CN="?NVIDIA Corporation[ ,"]'
    }
    if ($NativeFfxSrRuntimePath) {
        $NativeFfxSrRuntimePath = Resolve-SrProviderRuntime $NativeFfxSrRuntimePath 'amd_fidelityfx_dx12.dll' '^CN="?Advanced Micro Devices[ ,"]'
    }
    if ($NativeXessSrRuntimePath) {
        $NativeXessSrRuntimePath = Resolve-SrProviderRuntime $NativeXessSrRuntimePath 'libxess.dll' '^CN="?Intel Corporation[ ,"]'
    }
    if ($NativeReShadeHostPath) {
        $NativeReShadeHostPath = Resolve-NexusProjectPath -Root $repositoryRoot -Path $NativeReShadeHostPath
        if ([IO.Path]::GetExtension($NativeReShadeHostPath) -ine '.dll' -or
            -not (Test-Path -LiteralPath $NativeReShadeHostPath -PathType Leaf)) {
            throw 'SR proxy validation requires a project-owned full ReShade Add-on DLL.'
        }
    }
}
$replayLookChain = $NativeCase -contains 'look-chain-exit-replay'
if ($replayLookChain -and $SoftwareOnly) { throw 'Look chain replay requires real native NR on a hardware D3D12 device.' }
if ($replayLookChain -and -not $BuildOnly) {
    if (-not $LookChainReplayInput -or -not (Test-Path -LiteralPath $LookChainReplayInput -PathType Container)) {
        throw 'Look chain replay requires -LookChainReplayInput pointing to a complete DEV capture directory.'
    }
    $LookChainReplayInput = (Resolve-Path -LiteralPath $LookChainReplayInput).Path
    if ($LookChainReplayMode -eq 'Images') {
        if (-not $LookChainReplayRois -or -not (Test-Path -LiteralPath $LookChainReplayRois -PathType Leaf) -or -not $PythonExecutable) {
            throw 'Look chain image replay requires -LookChainReplayRois and -PythonExecutable for reduction before raw cleanup.'
        }
        $LookChainReplayRois = (Resolve-Path -LiteralPath $LookChainReplayRois).Path
    }
}
$resourceStrategyNative = $NativeCase -contains 'adaptive-resource-strategy-native'
$foveatedNrNative = @($NativeCase | Where-Object { $_ -in @('foveated-nr-native','foveated-nr-roi-native','foveated-nr-budget-native','foveated-nr-budget-paired-native','foveated-nr-global-coexist-native','foveated-nr-host-cost-native','foveated-nr-host-cost-v6-relative-native') }).Count -gt 0
if ($foveatedNrNative -and $SoftwareOnly) { throw 'Foveated NR native comparison needs physical D3D12, not WARP.' }
if ($resourceStrategyNative -and $SoftwareOnly) { throw 'Native adaptive resource strategy requires a hardware D3D12 device.' }
if (@($NativeCase | Where-Object {
            $_ -in @('nr-edit-reuse-history','nr-edit-reuse-jitter') -or ($_ -eq 'nr-edit-reuse-cache' -and -not $renderEditCache)
        }).Count -and -not $BuildOnly -and -not $PythonExecutable) {
    throw 'NR edit experiments require -PythonExecutable with NumPy and Pillow for paired analysis before raw cleanup.'
}
if ($VulkanCase -and $Suite -notcontains 'vulkan-control-mask') { throw '-VulkanCase requires -Suite vulkan-control-mask (or all).' }
if ($VulkanNativeNgx -and $Suite -notcontains 'vulkan-control-mask') { throw '-VulkanNativeNgx requires -Suite vulkan-control-mask (or all).' }
if ($VulkanNativeNgx -and $SoftwareOnly) { throw '-VulkanNativeNgx requires a native Vulkan GPU.' }
$vulkanSr = $vulkanXess -or $VulkanCase -in @('sr-runtime-vk','sr-provider-vk')
if (($vulkanSr -or $VulkanCase -eq 'uniform-cost') -and -not $VulkanNativeNgx) { throw "$VulkanCase requires -VulkanNativeNgx." }
$vkProviderInputs = @()
if ($vulkanXess) { $vkProviderInputs += $NativeXessSrRuntimePath }
if ($VulkanCase -eq 'sr-provider-vk') {
    if (-not $VulkanFfxDirectory) { throw 'sr-provider-vk requires -VulkanFfxDirectory with the AMD loader and upscaler.' }
    foreach ($dll in @('amd_fidelityfx_loader_vk.dll','amd_fidelityfx_upscaler_vk.dll')) {
        $path = (Resolve-Path -LiteralPath (Join-Path $VulkanFfxDirectory $dll) -ErrorAction Stop).Path
        if (-not (Test-Path -LiteralPath $path -PathType Leaf)) { throw "Missing Vulkan provider input: $dll" }
        $vkProviderInputs += $path
    }
} elseif ($VulkanFfxDirectory) { throw '-VulkanFfxDirectory requires -VulkanCase sr-provider-vk.' }
$bridgeCases = if ($BridgeCase.Count) { $BridgeCase }
        elseif ($SoftwareOnly -and $isAllRequest) {
        $corePlan = & (Join-Path $PSScriptRoot 'ci-core.ps1') -PlanOnly
        @(@('', 'ordinary-present-prequeue') + @($corePlan.bridgeCases) | Select-Object -Unique)
    }
    elseif ($SoftwareOnly) { @('', 'ordinary-present-prequeue') }
    else { @('') }
$bridgeNativeNgx = @($bridgeCases | Where-Object { $_ -in @('adaptive-native-ngx','adaptive-native-snippet','sr-runtime-dx11','sr-runtime-dx11-single') }).Count -gt 0
if ($NativeFsr3Dx11SdkDirectory) {
    if ($Suite -notcontains 'bridge-motion' -or $BridgeCase -notcontains 'sr-runtime-dx11') {
        throw '-NativeFsr3Dx11SdkDirectory requires -Suite bridge-motion -BridgeCase sr-runtime-dx11.'
    }
    . (Join-Path $PSScriptRoot 'project-paths.ps1')
    # A project or explicitly supplied same-volume SDK is a read-only compiler
    # input. Only our linked test fixture is created in the output directory.
    $sdkPath = [IO.Path]::GetFullPath($NativeFsr3Dx11SdkDirectory, $repositoryRoot)
    if ([IO.Path]::GetPathRoot($sdkPath) -ine [IO.Path]::GetPathRoot($repositoryRoot)) {
        throw 'The DX11 FidelityFX SDK must be on the same volume as the checkout.'
    }
    $NativeFsr3Dx11SdkDirectory = $sdkPath
    $fsr3Libraries = @('backend_dx11','fsr3','fsr3upscaler','frameinterpolation','opticalflow') | ForEach-Object {
        Resolve-NexusProjectPath -Root $NativeFsr3Dx11SdkDirectory -Path "libs/ffx_${_}_x64.lib"
    }
    $fsr3Headers = @('ffx_fsr3.h','ffx_interface.h','backends/dx11/ffx_dx11.h') | ForEach-Object {
        Resolve-NexusProjectPath -Root $NativeFsr3Dx11SdkDirectory -Path "FidelityFX/host/$_"
    }
    foreach ($inputFile in ($fsr3Libraries + $fsr3Headers)) {
        if (-not (Test-Path -LiteralPath $inputFile -PathType Leaf)) { throw "Missing DX11 FidelityFX input: $inputFile" }
    }
}
if ($SoftwareOnly -and @($BridgeCase | Where-Object { $_ -in @('adaptive-hardware','adaptive-native-ngx','adaptive-native-snippet','sr-runtime-dx11','sr-runtime-dx11-single') }).Count) {
    throw 'Explicit Bridge hardware cases conflict with -SoftwareOnly; no hardware or WARP fallback is permitted.'
}
$nativeNgxCases = @('control-mask-native-ngx','control-mask-native-ngx-toggle','control-mask-native-ngx-toggle-rgb',
    'nr-evaluate-cadence',
    'control-mask-native-ngx-cost','control-mask-native-ngx-motion','control-mask-native-ngx-resize','control-mask-native-ngx-fg','temporal-guides-native','sr-runtime-dx12','bridge-xefg-private-provider','bridge-xefg-original-warm','original-proxy-warm','present-original-handoff',
    'look-chain-exit-replay','nr-edit-reuse-history','nr-edit-reuse-cache','nr-edit-reuse-cost','nr-edit-reuse-jitter','nr-edit-reuse-present-native',
    'adaptive-resource-strategy-native','foveated-nr-native','foveated-nr-roi-native','foveated-nr-budget-native','foveated-nr-budget-paired-native','foveated-nr-global-coexist-native','foveated-nr-host-cost-native','foveated-nr-host-cost-v6-relative-native')
$dx11PresentNative = $Suite -contains 'dx11-present-native'
if ($dx11PresentNative) {
    if ($SoftwareOnly) { throw 'DX11 Present color requires a hardware GPU, the NGX Runtime and a full ReShade Add-on host.' }
    if (-not $NativeReShadeHostPath -or -not (Test-Path -LiteralPath $NativeReShadeHostPath -PathType Leaf)) {
        throw 'DX11 Present color requires -NativeReShadeHostPath to a project-owned full ReShade Add-on DLL.'
    }
    $NativeReShadeHostPath = (Resolve-Path -LiteralPath $NativeReShadeHostPath).Path
}
$usesNativeNgx = $dx11PresentNative -or $bridgeNativeNgx -or $VulkanNativeNgx -or (@($NativeCase | Where-Object { $_ -in $nativeNgxCases }).Count -gt 0)
if (@($Suite | Where-Object { $_ -in @('fg-native','vulkan-control-mask','bridge-motion','dx11-present-native') }).Count -gt 0 -and ($usesNativeNgx -or $videoRuntimeDx12 -or $NativeNgxSdkLibraryDirectory)) {
    if (-not $NativeNgxSdkLibraryDirectory -or
        -not (Test-Path -LiteralPath (Join-Path $NativeNgxSdkLibraryDirectory 'nvsdk_ngx_s.lib') -PathType Leaf)) {
        throw 'Native NGX support requires -NativeNgxSdkLibraryDirectory containing nvsdk_ngx_s.lib; omit it for WARP+MOCK cases.'
    }
    $NativeNgxSdkLibraryDirectory = (Resolve-Path -LiteralPath $NativeNgxSdkLibraryDirectory).Path
}
if ($usesNativeNgx) {
    if (-not $NativeNgxProjectIdPath -or -not (Test-Path -LiteralPath $NativeNgxProjectIdPath -PathType Leaf)) {
        throw 'Selected native NGX cases require -NativeNgxProjectIdPath to an existing ProjectID file.'
    }
    if (-not $NativeNgxRuntimePath -or -not (Test-Path -LiteralPath $NativeNgxRuntimePath -PathType Leaf)) {
        throw 'Selected native NGX cases require -NativeNgxRuntimePath or NR_NEXUS_NGX_RUNTIME_DIR.'
    }
    $NativeNgxProjectIdPath = (Resolve-Path -LiteralPath $NativeNgxProjectIdPath).Path
    $NativeNgxRuntimePath = (Resolve-Path -LiteralPath $NativeNgxRuntimePath).Path
    if ($NativeNgxSrRuntimePath) {
        $NativeNgxSrRuntimePath = (Resolve-Path -LiteralPath $NativeNgxSrRuntimePath).Path
    }
    if ($bridgeNativeNgx -and (-not $NativeNgxSrRuntimePath -or -not (Test-Path -LiteralPath $NativeNgxSrRuntimePath -PathType Leaf))) {
        throw 'Bridge native NGX requires the existing SR Runtime via -NativeNgxSrRuntimePath.'
    }
    if ($renderEditCache -and (-not $NativeNgxSrRuntimePath -or -not (Test-Path -LiteralPath $NativeNgxSrRuntimePath -PathType Leaf))) {
        throw 'Native NGX Render x2 requires the existing SR Runtime via -NativeNgxSrRuntimePath.'
    }
    if ($presentEditNative -and (-not $NativeNgxSrRuntimePath -or -not (Test-Path -LiteralPath $NativeNgxSrRuntimePath -PathType Leaf))) {
        throw 'Native NGX Present x2 requires the existing SR Runtime via -NativeNgxSrRuntimePath.'
    }
    if (($resourceStrategyNative -or $foveatedNrNative -or $srRuntimeDx12 -or $vulkanSr) -and (-not $NativeNgxSrRuntimePath -or -not (Test-Path -LiteralPath $NativeNgxSrRuntimePath -PathType Leaf))) {
        throw 'The selected native NGX fixture requires the existing SR Runtime via -NativeNgxSrRuntimePath.'
    }
}
if ($BridgeCase -and $Suite -notcontains 'bridge-motion') { throw '-BridgeCase requires -Suite bridge-motion (or all).' }
$productionHeaderSuites = @('vulkan-control-mask','fg-native','bridge-motion','dx11-present-native','look-motion-ring')
if (@($Suite | Where-Object { $_ -in $productionHeaderSuites }).Count -gt 0) {
    # These fixtures compile the actual add-on header, including Intel SDK
    # types and generated Vulkan bytecode even when SDK operations are mocked.
    $productionInputs = Get-TestProjectInputs $BuildProject $SourceRoot $HostRoot $ShaderIncludeDirectory
    $productionNgx = $productionInputs.Libraries | Where-Object {
        [IO.Path]::GetFileName($_) -ieq 'nvsdk_ngx_s.lib'
    } | Select-Object -First 1
    if (-not $productionNgx) { throw 'Use the current Release build project containing the production NGX link input.' }
}
$partialAll = $null
$partialVerified = @{}
$partialSuites = [ordered]@{}
$partialProofs = [ordered]@{}
if ($ResumeSoftwareAll) {
    if (!$isAllRequest -or !$SoftwareOnly -or $DevControlMode -cne 'Off' -or $BuildOnly -or
        $UiPreview -cne 'None' -or $RetentionMode -cne 'Standard' -or $NativeCase.Count -or $BridgeCase.Count -or
        $SourceRoot -ine $repositoryRoot -or $HostRoot -ine (Join-Path $repositoryRoot '.local/renodx') -or
        $PSBoundParameters.ContainsKey('VcVars64') -or $PSBoundParameters.ContainsKey('DetoursLibrary')) {
        throw 'Partial All resume is only for the standard ordinary Software All invocation.'
    }
    . (Join-Path $PSScriptRoot 'release-ui-cache.ps1')
    . (Join-Path $PSScriptRoot 'release-all-resume.ps1')
    $partialAll = Get-ReleaseAllResumeOrigin $ResumeSoftwareAll $repositoryRoot @{
        BuildProject=$BuildProject;ShaderIncludeDirectory=$ShaderIncludeDirectory
        PythonExecutable=$PythonExecutable;VulkanIncludeDirectory=$VulkanIncludeDirectory
    }
}
$vulkanGpuSuites = @('vulkan-control-mask','vulkan-look-accumulation','scene-vulkan-estimator')
# The FFX and FSR 2 fixtures share dispatch code across APIs. The Vulkan
# provider fixtures use mock resources and run under -SoftwareOnly.
$vulkanHeaderSuites = @('layer-view-consumed','scene-vulkan-cpu','cross-api-bridge','cross-api-color','cross-api-fullscreen','cross-api-vk-fullscreen','temporal-ffx-vulkan','sr-ffx-dx12','sr-ffx-vk','sr-fsr2-dx12','sr-fsr2-dx11','sr-fsr2-vk','sr-xess-vk')
if (@($Suite | Where-Object { $_ -in $productionHeaderSuites -or $_ -in $vulkanGpuSuites -or $_ -in $vulkanHeaderSuites }).Count -gt 0) {
    if (-not $PSBoundParameters.ContainsKey('VulkanIncludeDirectory') -and -not $env:VULKAN_SDK) {
        $VulkanIncludeDirectory = & (Join-Path $PSScriptRoot 'setup-vulkan-headers.ps1')
    }
    if (-not $VulkanIncludeDirectory -or -not (Test-Path -LiteralPath (Join-Path $VulkanIncludeDirectory 'vulkan/vulkan.h'))) {
        throw 'Vulkan fixtures require -VulkanIncludeDirectory or VULKAN_SDK.'
    }
    $VulkanIncludeDirectory = [IO.Path]::GetFullPath($VulkanIncludeDirectory)
}
$testWorkspaceStarted = $true
$OutputDirectory = Initialize-TestOutput $OutputDirectory
if (-not $DetoursLibrary) { $DetoursLibrary = Join-Path $HostRoot 'external/Detours/lib.X64/detours.lib' }
$parameters = @{ SourceRoot=$SourceRoot; HostRoot=$HostRoot; ShaderIncludeDirectory=$ShaderIncludeDirectory
    BuildProject=$BuildProject; VcVars64=$VcVars64 }
Initialize-TestBuild $VcVars64
$compiler = (Get-Command cl.exe -CommandType Application).Path
$common = @('/nologo','/std:c++20','/EHsc','/W4','/O2','/MT','/utf-8','/DNOMINMAX','/DWIN32_LEAN_AND_MEAN')
$includes = @($SourceRoot, "$HostRoot/src", "$HostRoot/src/addons/dlss5",
    "$HostRoot/external/Detours/src", "$HostRoot/external/reshade", "$HostRoot/external/Streamline/include")
if ($VulkanIncludeDirectory) { $includes += $VulkanIncludeDirectory }
$libraries = @($DetoursLibrary,'uuid.lib','advapi32.lib','d3d11.lib','d3d12.lib','dxgi.lib','dxguid.lib')
function Get-RequestedSuiteCases([string]$item) {
    switch ($item) {
        'fg-native' {
            if ($NativeCase.Count) { $NativeCase }
            else { 'test', 'f5-mixed', 'control-mask', 'adaptive-fg-service', 'adaptive-inline', 'present-guide-models', 'late-bridge-ownership' }
        }
        'temporal-submission' {
            if (!$SceneHardware) { 'test' }
            if ($TemporalCompanionPath) {
                if ($SceneHardware) { 'resolved-depth-hardware' } else { 'resolved-depth' }
            }
            if ($NvofSupplement) { 'nvof-supplement' }
        }
        'scene-vulkan-estimator' { $vulkanEstimatorCases.Keys }
        'bridge-motion' { $bridgeCases }
        'dx11-present-native' { 'neutral', 'missing-marker', 'guided' }
        'vulkan-control-mask' {
            if (-not $VulkanCase) { 'test', 'evaluate-recovery', 'evaluate-recovery-hdr', 'foveated-upscaled', 'mixed-present', 'render-stage' }
            elseif (-not $vulkanSr -and $VulkanCase -ne 'uniform-cost') { $VulkanCase }
            if ($VulkanNativeNgx) {
                if ($VulkanCase -eq 'uniform-cost') { 'native-ngx-uniform-100', 'native-ngx-uniform-75', 'native-ngx-uniform-67', 'native-ngx-uniform-100-return' }
                elseif ($vulkanSr) { $VulkanCase }
                else { 'native-ngx' }
            }
        }
        default { 'test' }
    }
}
. (Join-Path $testRoot 'test-inputs.ps1')
function Use-CompletedReleaseSuite([string]$Name, [string[]]$Arguments, [string]$Directory, [string[]]$InputPaths, [string[]]$Cases, [string[]]$DispatchInputs) {
    if (!$partialAll) { return $false }
    $request = @{}
    if ($Arguments) { $request.Arguments=$Arguments; $request.Directory=$Directory; $request.InputPaths=$InputPaths; $request.Cases=$Cases }
    if ($DispatchInputs) { $request.DispatchInputs=$DispatchInputs }
    $source = Read-ReleaseAllPassedSuite $partialAll $Name $partialVerified @request
    if (!$source) { return $false }
    $partialSuites[$Name] = $source
    $partialProofs[$Name] = @{arguments=@($Arguments);directory=$Directory;inputPaths=@($InputPaths);cases=@($Cases)
        dispatchInputs=@($DispatchInputs);origin=$source}
    @{checkpoint=$ResumeSoftwareAll[0];checkpoints=@($ResumeSoftwareAll);suites=$partialSuites;proofs=$partialProofs} | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $OutputDirectory 'resumed-suites.json') -Encoding utf8
    Write-Host "Software All reused previously passed $Name from $source"
    return $true
}
foreach ($item in $Suite) {
    $directory = Join-Path $OutputDirectory $item
    # Only delegated suites can be considered before their own compiled plan.
    $delegate = switch ($item) {
        'update' { 'run-update-tests.ps1' }
        'update-lifecycle' { 'run-update-lifecycle-tests.ps1' }
        'scene-upstream' { 'run-scene-feed-upstream-tests.ps1' }
        'ui-controller-input' { 'run-ui-controller-input-tests.ps1' }
        'unicode-input' { 'run-unicode-input-tests.ps1' }
        'report' { 'run-report-tests.ps1' }
        'config' { 'run-present-restore-configuration-tests.ps1' }
        'constants' { 'run-present-hdr-runtime-constants-tests.ps1' }
        'lifecycle' { 'run-fg-lifecycle-tests.ps1' }
        'ui' { 'run-ui-layout-tests.ps1' }
        'dev-control' { 'run-ui-layout-tests.ps1' }
    }
    if ($delegate -and (Use-CompletedReleaseSuite $item -DispatchInputs @((Join-Path $testRoot $delegate),(Join-Path $testRoot 'test-support.ps1')))) { continue }
    if ($item -in @('update','update-lifecycle')) {
        $updateEntry = $delegate
        $updateInputs = @{}
        if ($item -eq 'update-lifecycle') {
            $updateInputs.BuildProject = $BuildProject
            $updateInputs.ShaderIncludeDirectory = $ShaderIncludeDirectory
        }
        & (Join-Path $testRoot $updateEntry) -SourceRoot $SourceRoot -HostRoot $HostRoot `
            -OutputDirectory $directory -VcVars64 $VcVars64 -PythonExecutable $PythonExecutable `
            -DevControlMode $DevControlMode -BuildOnly:$BuildOnly @updateInputs
        continue
    }
    if ($item -eq 'scene-upstream') {
        if ($BuildOnly) { throw '-BuildOnly is not supported for scene-upstream.' }
        & (Join-Path $testRoot 'run-scene-feed-upstream-tests.ps1') -SourceRoot $SourceRoot -OutputDirectory $directory -VcVars64 $VcVars64
        continue
    }
    if ($item -eq 'ui-controller-input') {
        & (Join-Path $testRoot 'run-ui-controller-input-tests.ps1') -SourceRoot $SourceRoot -HostRoot $HostRoot `
            -OutputDirectory $directory -VcVars64 $VcVars64 -DetoursLibrary $DetoursLibrary -DevControlMode $DevControlMode -BuildOnly:$BuildOnly
        continue
    }
    if ($item -eq 'unicode-input') {
        if ($BuildOnly) { throw '-BuildOnly is not supported for unicode-input.' }
        & (Join-Path $testRoot 'run-unicode-input-tests.ps1') -SourceRoot $SourceRoot -OutputDirectory $directory -VcVars64 $VcVars64
        continue
    }
    if ($item -eq 'presets') {
        if (!$partialAll -or !(Use-CompletedReleaseSuite 'presets' -DispatchInputs @((Join-Path $testRoot 'run-preset-store-tests.ps1'),(Join-Path $testRoot 'test-support.ps1')))) {
            & (Join-Path $testRoot 'run-preset-store-tests.ps1') -SourceRoot $SourceRoot -HostRoot $HostRoot -OutputDirectory $directory -VcVars64 $VcVars64
        }
        if (!$partialAll -or !(Use-CompletedReleaseSuite 'profiles' -DispatchInputs @((Join-Path $testRoot 'run-profile-store-tests.ps1'),(Join-Path $testRoot 'test-support.ps1')))) {
            & (Join-Path $testRoot 'run-profile-store-tests.ps1') -SourceRoot $SourceRoot -HostRoot $HostRoot -OutputDirectory (Join-Path $OutputDirectory 'profiles') -VcVars64 $VcVars64
        }
        if (!$partialAll -or !(Use-CompletedReleaseSuite 'preset-dialog' -DispatchInputs @((Join-Path $testRoot 'run-preset-dialog-tests.ps1'),(Join-Path $testRoot 'test-support.ps1')))) {
            & (Join-Path $testRoot 'run-preset-dialog-tests.ps1') -OutputDirectory (Join-Path $OutputDirectory 'preset-dialog') -VcVars64 $VcVars64
        }
        continue
    }
    if ($item -in @('report','config','constants','lifecycle','ui','dev-control')) {
        if ($BuildOnly) { throw '-BuildOnly is supported for native/policy/scope/fg-xefg/fg-native/bridge-motion; select these explicitly.' }
        $entry = $delegate
        if ($item -eq 'report') {
            & (Join-Path $testRoot $entry) @parameters -OutputDirectory $directory -PythonExecutable $PythonExecutable
        } elseif ($item -eq 'dev-control') {
            & (Join-Path $testRoot $entry) @parameters -OutputDirectory $directory -DevControlOnly
            & (Join-Path $testRoot 'run-dev-control-pipe-tests.ps1') -SourceRoot $SourceRoot -HostRoot $HostRoot -OutputDirectory (Join-Path $directory 'pipe') -VcVars64 $VcVars64
        } else {
            & (Join-Path $testRoot $entry) @parameters -OutputDirectory $directory
        }
        continue
    }
    $auditShaderJob = $null
    $name = $sources[$item]
    # Standalone fixtures resolve production headers relative to their source file.
    $sourceFile = if ($item -in $crossApiSuites) { Join-Path $SourceRoot "tests/cross_api/$name.cpp" }
        elseif ($item -in $vulkanSceneSuites -or $item -in $legacyScene.Keys) { Join-Path $SourceRoot "tests/$name.cpp" }
        else { Join-Path $testRoot "$name.cpp" }
    $exe = Join-Path $directory "$name.exe"
    $arguments = $common + @($includes | ForEach-Object { "/I$_" })
    $explicitMode = $DevControlMode -ne 'Auto' -and $item -in $macroSuites
    if ($item -in $dependencyCheckedSuites) {
        $msvcInclude = Join-Path $env:VCToolsInstallDir 'include'
        $ucrtInclude = Join-Path $env:WindowsSdkDir "Include/$($env:WindowsSDKVersion.TrimEnd('\'))/ucrt"
        $arguments = $common + @('/X', '/Y-', "/I$SourceRoot", "/I$msvcInclude", "/I$ucrtInclude")
        if (-not $explicitMode) { $arguments += '/UNR_NEXUS_DEV_CONTROL' }
    }
    if ($item -in @('control-mask-execution','layer-view-consumed') -or $item -in $vulkanGpuSuites) {
        $arguments += "/I$HostRoot/external/reshade/include"
    }
    $link = $libraries
    $auditInputs = @()
    if ($item -in $vulkanSceneSuites) {
        $arguments = @($common | Where-Object { $_ -ne '/MT' }) + @('/MD','/bigobj',
            "/I$VulkanIncludeDirectory", "/I$HostRoot/external/DLSS/include", "/I$HostRoot/external/reshade/include")
        $link = @('d3d12.lib','dxgi.lib','dxguid.lib')
    } elseif ($item -in $legacyScene.Keys) {
        $arguments = $common + @('/WX','/permissive-','/Zc:__cplusplus','/DUNICODE','/D_UNICODE',"/I$SourceRoot",
            '/external:W0',"/external:I$HostRoot/external/reshade/include","/external:I$HostRoot/external/reshade",
            "/external:I$HostRoot/src")
        if ($item -eq 'scene-legacy-gl') { $arguments += @("/I$SourceRoot/bridge", "/I$SourceRoot/tests") }
        $link = $legacyScene[$item].link
    } elseif ($item -in $sceneSuites) {
        $arguments += "/I$HostRoot/external/json/include"
        $link = @('d3d11.lib','dxgi.lib','dxguid.lib','d3dcompiler.lib','user32.lib')
        if ($item -in 'scene-engine','scene-camera-dx11') { $link = @('user32.lib') }
        if ($item -in 'scene-fsr2-dx12','scene-database-report') { $link = @() }
        if ($item -eq 'scene-database-report-flow') {
            # The report lifecycle fixture uses the actual add-on and its installed SDK headers.
            $project = Get-TestProjectInputs $BuildProject $SourceRoot $HostRoot $ShaderIncludeDirectory
            $arguments = $common + @('/bigobj','/Gy','/Gw','/DNDEBUG','/DWIN32=1','/DRESHADE_ADDON=2') +
                @($project.Includes | ForEach-Object { "/I$_" })
            $link = @($project.Libraries) + $link + @('d3d12.lib','psapi.lib')
        }
        if ($item -in $sceneLiveSuites) {
            $native = Join-Path $SourceRoot 'third_party/mfg-unlocker/source/native'
            if (!$SceneHardware) { $arguments += '/DNR_NEXUS_TEST_WARP_ONLY' }
            $arguments += @("/I$ShaderIncludeDirectory", "/I$native",
                            "/I$SourceRoot/temporal/scene_host", "/I$HostRoot/external/reshade/include")
            $inputs = if ($item -eq 'scene-layers-dx12') { 'layers.h' } else { 'compose.h','movers.h' }
            foreach ($inputName in $inputs) {
                $auditInputs += (Resolve-Path -LiteralPath (Join-Path $ShaderIncludeDirectory "scene_feed_dxbc/$inputName")).Path
            }
            $link = @('d3d11.lib','d3d12.lib','dxgi.lib','dxguid.lib','user32.lib')
            if ($item -eq 'scene-layers-dx12') { $link += 'd3dcompiler.lib' }
        }
        if ($item -in 'scene-taa-dx11','scene-layers-dx12') { $link += 'advapi32.lib' }
        if ($item -eq 'scene-receipts-dx11') { $link += 'd3d12.lib' }
    }
    if ($item -in 'scene-audit-dx11','scene-taa-dx11','sr-fsr2-dx11','sr-fsr2-dx12','sr-fsr2-vk','sr-fsr3-dx11') {
        if ($DevControlMode -eq 'On' -and $item -notin $sceneSuites) {
            $arguments += "/I$HostRoot/external/json/include"
        }
        # Use private headers from the current HLSL even when the add-on has not been rebuilt.
        $fxc = (Resolve-Path -LiteralPath (Join-Path $SourceRoot '.local/shader-tools/fxc.exe')).Path
        $embed = (Resolve-Path -LiteralPath (Join-Path (Split-Path $BuildProject -Parent) 'Release/embed_file.exe')).Path
        $upstream = Join-Path $SourceRoot 'third_party/mfg-unlocker/source/native/scene_feed/shaders'
        $auditInputs = @($fxc, $embed, (Join-Path $upstream 'compose.hlsl'), (Join-Path $upstream 'compose_layout.hlsli'),
                         (Join-Path $SourceRoot 'shaders/scene_audit_phase.hlsli'),
                         (Join-Path $SourceRoot 'shaders/scene_depth_camera.hlsli'))
        $auditShaderJob = {
            $headers = Join-Path $directory 'embed'
            [void][IO.Directory]::CreateDirectory($headers)
            foreach ($shader in 'scene_audit_decode','scene_audit_luma','scene_audit_motion','scene_depth_ms') {
                $hlsl = Join-Path $SourceRoot "shaders/$shader.cs_5_0.hlsl"
                $cso = Join-Path $directory "$shader.cso"
                $header = Join-Path $headers "$shader.h"
                Register-TestDisposable -Directory $directory -Path $cso
                & $fxc $hlsl /T cs_5_0 /D __SHADER_TARGET_MAJOR=5 /D __SHADER_TARGET_MINOR=0 /Gec /nologo /O3 /Qstrip_reflect /E main /Fo $cso
                if ($LASTEXITCODE) { throw "Scene audit shader compilation failed: $shader" }
                & $embed $cso $header
                if ($LASTEXITCODE -or !(Test-Path -LiteralPath $header -PathType Leaf)) { throw "Scene audit embedding failed: $shader" }
            }
        }
        $auditInputs += @('scene_audit_decode','scene_audit_luma','scene_audit_motion','scene_depth_ms') |
            ForEach-Object { Join-Path $SourceRoot "shaders/$_.cs_5_0.hlsl" }
        $arguments += "/I$directory"
    }
    if ($item -in @('cross-api-color','cross-api-sr','cross-api-source-tuning','temporal-ffx-vulkan','sr-policy','sr-driver')) { $link = @() }
    if ($item -in @('sr-policy','cross-api-sr')) { $arguments += "/I$HostRoot/external/DLSS/include" }
    if ($item -in @('cross-api-bridge','cross-api-color')) { $arguments += "/I$HostRoot/external/reshade/include" }
    if ($item -eq 'cross-api-bridge') {
        $arguments += '/DNR_NEXUS_CARRIER_HOST'
        $link = @('d3d11.lib','d3d12.lib','dxgi.lib','dxguid.lib','opengl32.lib','gdi32.lib','user32.lib')
    }
    if ($item -in @('cross-api-fullscreen','cross-api-borderless','cross-api-vk-fullscreen','cross-api-wgl-fullscreen')) {
        $arguments += @('/permissive-','/WX','/DNDEBUG','/Zc:__cplusplus','/DUNICODE','/D_UNICODE')
        $link = @('user32.lib')
        if ($item -in 'cross-api-fullscreen','cross-api-vk-fullscreen') {
            $arguments += @('/external:W0', "/external:I$SourceRoot/tests", "/external:I$HostRoot/external/reshade/include")
        }
        if ($item -eq 'cross-api-fullscreen') {
            # The frontend is compiled into the lifecycle double. Do not load graphics drivers at startup.
            . (Join-Path $PSScriptRoot 'reshade-package/dx9-headers.ps1')
            $arguments += @('/bigobj', "/external:I$(Resolve-BridgeD3D9Headers -Root $SourceRoot)",
                            "/external:I$HostRoot/src", "/I$ShaderIncludeDirectory", "/I$HostRoot/external/json/include")
            $link += @('gdi32.lib','opengl32.lib','d3d11.lib','d3d12.lib','dxgi.lib','d3dcompiler.lib','version.lib','delayimp.lib',
                '/DELAYLOAD:opengl32.dll','/DELAYLOAD:d3d11.dll','/DELAYLOAD:d3d12.dll','/DELAYLOAD:dxgi.dll','/DELAYLOAD:d3dcompiler_47.dll')
        }
    }
    if ($item -in @('sr-provider-resolution','sr-ffx-dx12','sr-ffx-vk','sr-fsr2-dx12','sr-fsr2-dx11','sr-fsr2-vk','sr-fsr3-dx11','sr-xess-dx12','sr-xess-vk')) {
        $arguments += @('/DWIN32=1', "/I$HostRoot/external/gtl/include")
        $link += 'user32.lib'
    }
    if ($item -in @('sr-provider-resolution','sr-ffx-dx12','sr-ffx-vk') -or ($item -eq 'fg-native' -and $srRuntimeDx12)) {
        $ffxHeaders = @('ffx_api/ffx_upscale.h')
        if ($item -eq 'sr-ffx-vk') {
            $ffxHeaders += @('ffx_api/vk/ffx_api_vk.h','ffx_api/ffx_framegeneration.h')
        } elseif ($item -ne 'sr-provider-resolution') {
            $ffxHeaders += 'ffx_api/dx12/ffx_api_dx12.h'
        }
        if (-not @($ffxHeaders | Where-Object { -not (Test-Path -LiteralPath (Join-Path $FidelityFxIncludeDirectory $_) -PathType Leaf) }).Count) {
            $arguments += "/I$([IO.Path]::GetFullPath($FidelityFxIncludeDirectory))"
            if ($item -eq 'fg-native') { $arguments += '/DNR_NEXUS_TEST_FFX_SR' }
        } elseif ($item -ne 'fg-native' -or $NativeFfxSrRuntimePath) {
            throw 'FFX SR tests require the pinned FidelityFX 1.1.4 public headers; prepare temporal dependencies first.'
        }
    }
    if ($item -eq 'foveated-nr') { $link = @('d3d12.lib','dxgi.lib','d3dcompiler.lib') }
    if ($item -eq 'vulkan-look-accumulation') {
        $arguments += "/I$ShaderIncludeDirectory"
        $link = @('d3d12.lib','dxgi.lib')
    }
    if ($item -in @('standalone-vfg','standalone-xefg','temporal-baked-gui-dx11','temporal-baked-gui-dx12','standalone-depth-dx11','host-gui-dx12','temporal-submission')) {
        $link += @('d3dcompiler.lib','user32.lib')
    }
    if ($item -in @('standalone-vfg','temporal-baked-gui-dx11','temporal-baked-gui-dx12')) {
        # The production DX11 frontend also compiles the shared FFX window entry points.
        $ffxApiInclude = [IO.Path]::GetFullPath($FidelityFxIncludeDirectory)
        $ffxSdk = Join-Path (Split-Path (Split-Path $ffxApiInclude -Parent) -Parent) 'sdk'
        $vfgFfxLibraries = @('bin/ffx_sdk/ffx_backend_dx12_x64.lib', 'bin/ffx_sdk/ffx_opticalflow_x64.lib',
            'bin/ffx_sdk/ffx_frameinterpolation_x64.lib', 'libs/pix/bin/x64/WinPixEventRuntime.lib') |
            ForEach-Object { Join-Path $ffxSdk $_ }
        $arguments = @($arguments | Where-Object { $_ -ne '/MT' }) + @('/MD', "/I$ffxApiInclude", "/I$ffxSdk/include", "/I$ShaderIncludeDirectory")
        $link += $vfgFfxLibraries
    }
    if ($item -in @('host-gui-dx12','standalone-xefg','temporal-submission')) { $arguments += "/I$ShaderIncludeDirectory" }
    if ($item -eq 'lastgasp') { $arguments += "/I$HostRoot/external/json/include" }
    if ($item -in @('standalone-xefg','standalone-vfg','temporal-baked-gui-dx11','temporal-baked-gui-dx12')) {
        $intelSdkRoot = if ($NativeXeFgSdkRoot) { $NativeXeFgSdkRoot } else { Join-Path $SourceRoot '.local/temporal/intel-xess-v3.0.2' }
        if (-not (Test-Path -LiteralPath (Join-Path $intelSdkRoot 'inc/xess_fg/xefg_swapchain_d3d12.h'))) {
            throw "$item requires the pinned Intel XeSS public headers; prepare temporal dependencies first."
        }
        $arguments += @("/I$intelSdkRoot/inc", "/I$HostRoot/external/DLSS/include")
    }
    if ($item -eq 'temporal-media') {
        $link += @('mf.lib','mfplat.lib','mfreadwrite.lib','mfuuid.lib','ole32.lib','user32.lib')
    }
    if ($item -eq 'temporal-opti-ffx') {
        if (-not (Test-Path -LiteralPath (Join-Path $FidelityFxIncludeDirectory 'ffx_api/ffx_framegeneration.h'))) {
            throw 'temporal-opti-ffx requires the pinned FidelityFX 1.1.4 public headers; prepare temporal dependencies first.'
        }
        $arguments += "/I$([IO.Path]::GetFullPath($FidelityFxIncludeDirectory))"
        $link += @('user32.lib','d3dcompiler.lib','psapi.lib')
    }
    if ($item -in $dependencyCheckedSuites -or $item -in @('branding','sdr-policy','hdr-policy','scope','stage-plan','control-mask','temporal-guides')) { $link = @() }
    if ($item -in $productionHeaderSuites) {
        $arguments += @('/bigobj','/Gy','/Gw','/DNDEBUG','/DWIN32=1','/DRESHADE_ADDON=1')
        if ($item -eq 'bridge-motion' -and $NativeFsr3Dx11SdkDirectory) { $arguments += '/DNR_NEXUS_TEST_FSR3_DX11_SDK' }
        $arguments += @($productionInputs.Includes | ForEach-Object { "/I$_" } | Where-Object { $_ -notin $arguments })
        $automaticNativeDev = $item -eq 'fg-native' -and @($NativeCase | Where-Object {
            $_ -in @('inline-restore-roi','nr-edit-reuse-contracts','nr-edit-reuse-native-contracts','native-frame-source',
                'nr-fg-output-marker','fg-consumer-capture','xefg-present-probe','dlss-mfg-phase-probe')
        }).Count -gt 0
        $automaticBridgeDev = $item -eq 'bridge-motion' -and @($BridgeCase | Where-Object {
            $_ -in @('adaptive','adaptive-hardware','adaptive-native-ngx','adaptive-native-snippet')
        }).Count -gt 0
        if (-not $explicitMode -and ($automaticNativeDev -or $automaticBridgeDev)) { $arguments += '/DNR_NEXUS_DEV_CONTROL' }
        if ($item -eq 'fg-native' -and $NativeCase -contains 'xefg-present-probe') {
            $arguments += '/DNR_NEXUS_TEST_XEFG_PRESENT_PROBE'
        }
        if ($item -eq 'vulkan-control-mask') { $arguments += "/I$VulkanIncludeDirectory" }
        $link += @('user32.lib','gdi32.lib','ole32.lib','psapi.lib','d3dcompiler.lib')
        $ngxLink = $productionNgx
        if (($item -in @('fg-native','vulkan-control-mask','dx11-present-native') -or ($item -eq 'bridge-motion' -and $bridgeNativeNgx)) -and $NativeNgxSdkLibraryDirectory) {
            $arguments += '/DNR_NEXUS_TEST_NATIVE_NGX'
            $ngxLink = Join-Path $NativeNgxSdkLibraryDirectory 'nvsdk_ngx_s.lib'
        }
        # Native DLAA references these static SDK exports even when the
        # selected regression uses only mocked model evaluation.
        $link += $ngxLink
        if ($item -eq 'fg-native' -and $NativeXeFgSdkRoot) {
            $sdkRoot = (Resolve-Path -LiteralPath $NativeXeFgSdkRoot).Path
            foreach ($header in @('inc/xell/xell_d3d12.h','inc/xess_fg/xefg_swapchain_d3d12.h')) {
                if (-not (Test-Path -LiteralPath (Join-Path $sdkRoot $header))) {
                    throw "Missing official XeFG SDK header: $header"
                }
            }
            $arguments += @('/DNR_NEXUS_TEST_INTEL_SDK', "/I$sdkRoot/inc/xell", "/I$sdkRoot/inc/xess_fg")
        }
        if ($item -eq 'fg-native' -and $foveatedNrNative) {
            $arguments += '/DNR_NEXUS_TEST_FOVEATED_NR_NATIVE'
        }
        $link += 'mfuuid.lib'
        if ($item -eq 'dx11-present-native') { $link += 'shell32.lib' }
    }
    if ($explicitMode -and $DevControlMode -eq 'On') { $arguments += '/DNR_NEXUS_DEV_CONTROL' }
    if ($explicitMode -and $DevControlMode -eq 'Off') { $arguments += '/UNR_NEXUS_DEV_CONTROL' }
    if ($item -in $layerViewSuites) { $arguments += @('/UNDEBUG','/DRESHADE_ADDON=2',"/I$ShaderIncludeDirectory") }
    if ($item -eq 'branding') { $arguments += '/DRENODX_DLSS5_DEBUG' }
    $arguments += @($sourceFile, "/Fo$directory/$name.obj", "/Fe$exe",
        '/sourceDependencies', "$directory/dependencies.json", '/link', '/OPT:REF', '/OPT:ICF') + $link
    $requestedCases = @(Get-RequestedSuiteCases $item)
    $resolvedLinkInputs = @(Get-ReleaseTestLinkInputs $link)
    $requestedInputs = @($sourceFile) + $auditInputs + @($resolvedLinkInputs)
    if ($item -eq 'branding') { $requestedInputs += @((Join-Path $testRoot 'run-branding-check-tests.ps1'),(Join-Path $PSScriptRoot 'check-branding.ps1')) }
    if (Use-CompletedReleaseSuite $item -Arguments $arguments -Directory $directory -InputPaths $requestedInputs -Cases $requestedCases) { continue }
    $directory = Initialize-TestOutput $directory
    if ($item -eq 'branding') {
        & (Join-Path $testRoot 'run-branding-check-tests.ps1') -OutputDirectory $directory
    }
    if ($auditShaderJob) { & $auditShaderJob }
    $arguments | ConvertTo-Json | Set-Content -LiteralPath "$directory/arguments.json" -Encoding utf8
    Register-TestCompilerOutput $directory -ObjectPath @(Join-Path $directory "$name.obj") -ExecutablePath $exe
    if (($item -in $vulkanSceneSuites -or $item -in $legacyScene.Keys) -and !($item -ceq 'scene-vulkan-cpu' -and $explicitMode)) { Register-TestDisposable $directory $exe 'fixture-executable' }
    & $compiler @arguments *> "$directory/compile.log"
    if ($LASTEXITCODE -ne 0) { throw "Compile/link failed: $item; see $directory/compile.log" }
    $recordIdentity = $explicitMode -or ($SoftwareOnly -and $DevControlMode -eq 'Off')
    if ($recordIdentity) { $executableHash = (Get-FileHash -LiteralPath $exe).Hash }
    $dependencyFile = Join-Path $directory 'dependencies.json'
    $inputPaths = @($sourceFile, $PSCommandPath, (Join-Path $testRoot 'test-support.ps1'), (Join-Path $testRoot 'test-inputs.ps1')) + $auditInputs + $resolvedLinkInputs
    if ($item -eq 'branding') { $inputPaths += @((Join-Path $testRoot 'run-branding-check-tests.ps1'),(Join-Path $PSScriptRoot 'check-branding.ps1')) }
    if ($item -in $vulkanSceneSuites -or $item -in $legacyScene.Keys) { $inputPaths += $exe }
    if ($TemporalCompanionPath -and ($item -in 'temporal-submission','scene-vulkan-estimator' -or ($item -eq 'vulkan-control-mask' -and $vulkanGuideReturn))) {
        $inputPaths += @($TemporalCompanionPath, $temporalGuidesShader)
        if ($item -eq 'temporal-submission' -and $NvofSupplement) { $inputPaths += $nvofShader }
    }
    if ($item -in @('standalone-vfg','temporal-baked-gui-dx11','temporal-baked-gui-dx12')) { $inputPaths += $vfgFfxLibraries }
    if ($item -eq 'foveated-nr' -or ($item -eq 'fg-native' -and $foveatedNrNative)) {
        $inputPaths += @('shaders/foveated_nr_probe.hlsl','shaders/foveated_nr_math.hlsli') | ForEach-Object { Join-Path $SourceRoot $_ }
    }
    if ($item -eq 'foveated-nr') {
        $inputPaths += @('shaders/foveated_nr_guides.cs_5_1.hlsl',
                        'shaders/foveated_nr_sdr_encode.cs_5_1.hlsl','shaders/foveated_nr_sdr_decode.cs_5_1.hlsl',
                        'shaders/legacy_encode.cs_5_1.hlsl','shaders/legacy_decode.cs_5_1.hlsl','shaders/legacy_common.hlsli',
                        'shaders/codec_math.hlsli','shaders/vk_binding.hlsli') | ForEach-Object { Join-Path $SourceRoot $_ }
    }
    if ($item -eq 'host-gui-dx12' -and $HostGuiShaderDirectory) {
        $HostGuiShaderDirectory = (Resolve-Path -LiteralPath $HostGuiShaderDirectory).Path
        $inputPaths += @('imgui_vs_4_0.cso','imgui_ps_4_0.cso') | ForEach-Object {
            (Resolve-Path -LiteralPath (Join-Path $HostGuiShaderDirectory $_)).Path
        }
    }
    if ($item -in $productionHeaderSuites) {
        $inputPaths += @((Resolve-Path -LiteralPath $BuildProject).Path, (Resolve-Path -LiteralPath $ngxLink).Path)
    }
    $providerFixture = $null
    $fsr3Fixture = $null
    if ($item -eq 'bridge-motion' -and $NativeFsr3Dx11SdkDirectory) {
        $fixtureSource = Join-Path $testRoot 'sr_fsr3_dx11_sdk.cpp'
        $fsr3Fixture = Join-Path $directory 'nexus-test-fsr3-dx11.dll'
        $fixtureObject = Join-Path $directory 'nexus-test-fsr3-dx11.obj'
        $fixtureDependencies = Join-Path $directory 'nexus-test-fsr3-dx11.dependencies.json'
        Register-TestCompilerOutput $directory -ObjectPath $fixtureObject -ExecutablePath $fsr3Fixture
        Register-TestDisposable -Directory $directory -Path $fsr3Fixture -Kind 'sdk-test-image'
        $fixtureArguments = @($common | Where-Object { $_ -ne '/MT' }) + @('/LD','/MD','/DNDEBUG',
            "/I$NativeFsr3Dx11SdkDirectory", $fixtureSource, "/Fo$fixtureObject", "/Fe$fsr3Fixture",
            '/sourceDependencies', $fixtureDependencies, '/link', '/INCREMENTAL:NO',
            'd3d11.lib','dxgi.lib','dxguid.lib','uuid.lib','d3dcompiler.lib','user32.lib') + $fsr3Libraries
        $fixtureArguments | ConvertTo-Json | Set-Content -LiteralPath "$directory/nexus-test-fsr3-dx11.arguments.json" -Encoding utf8
        & $compiler @fixtureArguments *> (Join-Path $directory 'nexus-test-fsr3-dx11.compile.log')
        if ($LASTEXITCODE -ne 0) { throw "Compile/link failed: $fsr3Fixture" }
        $fsr3FixtureHash = (Get-FileHash -LiteralPath $fsr3Fixture).Hash
        $inputPaths += @($fixtureSource) + $fsr3Libraries
        $inputPaths += @((Get-Content -LiteralPath $fixtureDependencies -Raw | ConvertFrom-Json).Data.Includes)
    }
    if ($item -eq 'temporal-opti-ffx') {
        $fixtureSource = Join-Path $testRoot 'temporal_opti_caller_fixture.cpp'
        $providerFixture = Join-Path $directory 'nexus-test-opti-caller.dll'
        $fixtureObject = Join-Path $directory 'nexus-test-opti-caller.obj'
        $fixtureDependencies = Join-Path $directory 'nexus-test-opti-caller.dependencies.json'
        Register-TestCompilerOutput $directory -ObjectPath $fixtureObject -ExecutablePath $providerFixture
        Register-TestDisposable -Directory $directory -Path $providerFixture -Kind 'synthetic-caller-image'
        $fixtureArguments = $common + @('/LD', $fixtureSource, "/Fo$fixtureObject", "/Fe$providerFixture",
            '/sourceDependencies', $fixtureDependencies, '/link', '/INCREMENTAL:NO')
        & $compiler @fixtureArguments *> (Join-Path $directory 'nexus-test-opti-caller.compile.log')
        if ($LASTEXITCODE -ne 0) { throw "Compile/link failed: $providerFixture" }
        $providerFixtureHash = (Get-FileHash -LiteralPath $providerFixture).Hash
        $inputPaths += $fixtureSource
        $inputPaths += @((Get-Content -LiteralPath $fixtureDependencies -Raw | ConvertFrom-Json).Data.Includes)
    }
    if ($item -eq 'bridge-motion' -and $bridgeCases -contains 'ordinary-present-prequeue') {
        # Separate real loader identity for the two mocked model Providers.
        # Its name is intentionally not a vendor runtime discovery name.
        $fixtureSource = Join-Path $testRoot 'native_runtime_fixture.cpp'
        $providerFixture = Join-Path $directory 'nexus-test-runtime-image.dll'
        $fixtureObject = Join-Path $directory 'nexus-test-runtime-image.obj'
        $fixtureDependencies = Join-Path $directory 'nexus-test-runtime-image.dependencies.json'
        Register-TestCompilerOutput $directory -ObjectPath $fixtureObject -ExecutablePath $providerFixture
        Register-TestDisposable -Directory $directory -Path $providerFixture -Kind 'synthetic-runtime-image'
        $fixtureArguments = $common + @('/LD', $fixtureSource, "/Fo$fixtureObject", "/Fe$providerFixture",
            '/sourceDependencies', $fixtureDependencies, '/link', '/INCREMENTAL:NO',
            'd3d12.lib', 'dxgi.lib', 'dxguid.lib', 'uuid.lib')
        & $compiler @fixtureArguments *> (Join-Path $directory 'nexus-test-runtime-image.compile.log')
        if ($LASTEXITCODE -ne 0) { throw "Compile/link failed: $providerFixture" }
        $providerFixtureHash = (Get-FileHash -LiteralPath $providerFixture).Hash
        $inputPaths += $fixtureSource
        $inputPaths += @((Get-Content -LiteralPath $fixtureDependencies -Raw | ConvertFrom-Json).Data.Includes)
    }
    if ($explicitMode) {
        $inputPaths += @((Join-Path $repositoryRoot 'host/lock.json'), (Join-Path $repositoryRoot 'host/tools.lock.json'),
            (Join-Path $PSScriptRoot 'check-release-experiment-parity.ps1'), (Join-Path $testRoot 'test-support.ps1'))
        if ($item -notin $crossApiSuites -and $item -notin $sceneSuites -and $item -notin @('adaptive-resolution','temporal-guides','temporal-ffx-vulkan','sr-policy','sr-driver')) { $inputPaths += $DetoursLibrary }
    }
    if ($item -in $dependencyCheckedSuites) {
        $policyChecker = Join-Path $PSScriptRoot 'check-execution-policy-dependencies.ps1'
        $inputPaths += $policyChecker
        & $policyChecker -DependencyFile $dependencyFile -SourceRoot $SourceRoot -Suite $item
    }
    if ($item -eq 'dx11-present-native') {
        $markerPath = Join-Path $SourceRoot 'distribution/NR Nexus.fx'
        $inputPaths += $markerPath
    }
    $dependencies = (Get-Content -LiteralPath $dependencyFile -Raw | ConvertFrom-Json).Data.Includes
    $hashes = @($inputPaths + $dependencies | Sort-Object -Unique | ForEach-Object {
        @{path=$_; sha256=(Get-FileHash -LiteralPath $_).Hash}
    })
    $hashes | ConvertTo-Json | Set-Content -LiteralPath "$directory/inputs.json" -Encoding utf8
    $skipVulkanRun = -not $BuildOnly -and $SoftwareOnly -and $item -in $vulkanGpuSuites
    if ($skipVulkanRun) {
        Write-Host "$item compiled; execution skipped under -SoftwareOnly because it requires a native Vulkan GPU and loader."
    }
    if ($item -eq 'dx11-present-native') {
        $dx11Cases = @('neutral', 'missing-marker', 'guided')
        @($NativeReShadeHostPath, $NativeNgxRuntimePath) | ForEach-Object {
            @{path=$_; sha256=(Get-FileHash -LiteralPath $_).Hash}
        } | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $directory 'native-runtime-inputs.json') -Encoding utf8
    }
    if (-not $BuildOnly -and -not $skipVulkanRun) {
        if ($item -eq 'bridge-motion') {

            foreach ($case in $bridgeCases) {
                $bridgeArguments = @()
                $suffix = ''
                if ($case) { $bridgeArguments += "--$case"; $suffix = "-$case" }
                if ($case -in @('adaptive-native-ngx','adaptive-native-snippet','sr-runtime-dx11','sr-runtime-dx11-single')) {
                    $runtimeLink = Join-Path $directory 'nvngx_dlssnr.dll'
                    $srRuntimeLink = Join-Path $directory 'NR-Nexus/nvngx_dlss.dll'
                    if ((Test-Path -LiteralPath $runtimeLink) -or (Test-Path -LiteralPath $srRuntimeLink)) {
                        throw 'Bridge native NGX Runtime link target already exists; no existing file is replaced.'
                    }
                    $nrLinked = $false
                    $srLinked = $false
                    try {
                        Add-TestReadOnlyInputLink -Directory $directory -Source $NativeNgxRuntimePath -Destination $runtimeLink -SharedFixtureRoot (Get-TestSharedNgxDepot)
                        $nrLinked = $true
                        Add-TestReadOnlyInputLink -Directory $directory -Source $NativeNgxSrRuntimePath -Destination $srRuntimeLink -SharedFixtureRoot (Get-TestSharedNgxDepot -SuperResolution)
                        $srLinked = $true
                        @($NativeNgxRuntimePath, $NativeNgxSrRuntimePath) | ForEach-Object {
                            @{ path=$_; sha256=(Get-FileHash -LiteralPath $_).Hash }
                        } | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $directory 'native-ngx-runtime-inputs.json') -Encoding utf8
                        Invoke-TestProcess $exe $directory $case (@($bridgeArguments) + $NativeNgxProjectIdPath) -TimeoutMilliseconds 90000
                    } finally {
                        if ($srLinked -and (Test-Path -LiteralPath $srRuntimeLink)) { Remove-TestReadOnlyInputLink -Directory $directory -Path $srRuntimeLink }
                        if ($nrLinked -and (Test-Path -LiteralPath $runtimeLink)) { Remove-TestReadOnlyInputLink -Directory $directory -Path $runtimeLink }
                    }
                    continue
                }
                if ($case -eq 'adaptive-hardware') {
                    Invoke-TestProcess $exe $directory $case $bridgeArguments -TimeoutMilliseconds 90000
                    continue
                }
                if ($case -in @('adaptive','foveated-upscaled','foveated-upscaled-sdr-dual')) {
                    Invoke-TestProcess $exe $directory "warp$suffix" (@('--warp') + $bridgeArguments)
                    continue
                }
                if ($case -eq 'edit-reuse-production') {
                    $stdout = Join-Path $directory 'warp-edit-reuse-production.stdout.log'
                    Invoke-TestProcess $exe $directory 'warp-edit-reuse-production' @('--warp','--edit-reuse-production')
                    $dev = [int]($arguments -ccontains '/DNR_NEXUS_DEV_CONTROL')
                    $receipts = @(Get-Content -LiteralPath $stdout | Where-Object {
                        $_ -ceq "PASS case=bridge-edit-reuse-production evidence=WARP+MOCK dev=$dev"
                    })
                    if ($receipts.Count -ne 1) {
                        Complete-TestOutput $directory -Outcome Failed
                        throw "Missing or ambiguous Bridge production edit reuse receipt: $stdout"
                    }
                    continue
                }
                if (-not $SoftwareOnly) { Invoke-TestProcess $exe $directory "hardware$suffix" $bridgeArguments }
                Invoke-TestProcess $exe $directory "warp$suffix" (@('--warp') + $bridgeArguments)
            }
        } elseif ($item -eq 'dx11-present-native') {
            foreach ($case in $dx11Cases) {
                $runDirectory = Initialize-TestOutput (Join-Path $directory $case)
                try {
                    $hostLink = Join-Path $runDirectory 'ReShade64.dll'
                    Add-TestReadOnlyInputLink -Directory $runDirectory -Source $NativeReShadeHostPath -Destination $hostLink
                    $runtimeLink = Join-Path $runDirectory 'nvngx_dlssnr.dll'
                    $runtimeAsset = @{
                        Directory=$runDirectory; Source=$NativeNgxRuntimePath; Destination=$runtimeLink
                        SharedFixtureRoot=(Get-TestSharedNgxDepot)
                    }
                    Add-TestReadOnlyInputLink @runtimeAsset
                    foreach ($generated in @('ReShade.ini','Preset.ini','Witness.fx')) {
                        Register-TestDisposable -Directory $runDirectory -Path (Join-Path $runDirectory $generated) -Kind 'fixture-source'
                    }
                    $fixtureArguments = @($hostLink, $NativeNgxProjectIdPath, $runDirectory) | ForEach-Object { '"' + $_ + '"' }
                    if ($case -ne 'neutral') { $fixtureArguments += '--guided' }
                    if ($case -eq 'guided') { $fixtureArguments += '"' + (Split-Path $markerPath -Parent) + '"' }
                    Invoke-TestProcess $exe $runDirectory 'same-buffer' $fixtureArguments -TimeoutMilliseconds 65000
                } catch {
                    Complete-TestOutput $runDirectory -Outcome Failed
                    throw
                }
                Complete-TestOutput $runDirectory
            }
        } elseif ($item -eq 'fg-native' -and $NativeCase.Count) {
            foreach ($case in $NativeCase) {
                if ($case -eq 'video-runtime-dx12') {
                    # Run in its own process with only VSR, even if other cases use NR and DLSS.
                    $videoLink = Join-Path $directory 'NR-Nexus/nvngx_vsr.dll'
                    Add-TestReadOnlyInputLink -Directory $directory -Source $NativeNgxVideoRuntimePath -Destination $videoLink
                    try {
                        @{ path=$NativeNgxVideoRuntimePath; sha256=(Get-FileHash -LiteralPath $videoLink).Hash } |
                            ConvertTo-Json | Set-Content -LiteralPath (Join-Path $directory 'video-runtime-input.json') -Encoding utf8
                        Invoke-TestProcess $exe $directory $case @("--$case") -TimeoutMilliseconds 90000
                        $lines = @(Get-Content -LiteralPath (Join-Path $directory "$case.stdout.log"))
                        if (@($lines -ceq 'PASS case=video-runtime-dx12 evidence=NATIVE_NGX+NATIVE_GPU').Count -ne 1) {
                            throw 'Missing or ambiguous native VSR receipt.'
                        }
                    } finally {
                        if (Test-Path -LiteralPath $videoLink) { Remove-TestReadOnlyInputLink -Directory $directory -Path $videoLink }
                    }
                } elseif ($case -in $nativeNgxCases) {
                    $temporalLinks = @()
                    if ($case -eq 'temporal-guides-native') {
                        $runtimeInputs = foreach ($entry in (Get-TestTemporalRuntimeInputs -Root $SourceRoot -BuildProject $BuildProject)) {
                            $destination = Resolve-NexusProjectPath -Root $SourceRoot -Path (Join-Path $directory $entry.relative)
                            $hash = (Get-FileHash -LiteralPath $entry.source).Hash
                            if ($entry.sha256 -and $hash -ine $entry.sha256) {
                                throw "Temporal test input differs from the lock: $($entry.relative)"
                            }
                            Add-TestReadOnlyInputLink -Directory $directory -Source $entry.source -Destination $destination
                            $temporalLinks += $destination
                            @{path=$entry.relative; sha256=$hash}
                        }
                        $runtimeInputs | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $directory 'temporal-runtime-inputs.json') -Encoding utf8
                    }
                    $runtimeLink = Join-Path $directory 'nvngx_dlssnr.dll'
                    $srRuntimeLink = if ($NativeNgxSrRuntimePath) { Join-Path $directory 'NR-Nexus/nvngx_dlss.dll' } else { $null }
                    $srLinked = $false
                    if (Test-Path -LiteralPath $runtimeLink) { throw "Runtime link target already exists: $runtimeLink" }
                    if ($srRuntimeLink -and (Test-Path -LiteralPath $srRuntimeLink)) { throw "Runtime link target already exists: $srRuntimeLink" }
                    Add-TestReadOnlyInputLink -Directory $directory -Source $NativeNgxRuntimePath -Destination $runtimeLink -SharedFixtureRoot (Get-TestSharedNgxDepot)
                    try {
                        if ($srRuntimeLink) {
                            Add-TestReadOnlyInputLink -Directory $directory -Source $NativeNgxSrRuntimePath -Destination $srRuntimeLink -SharedFixtureRoot (Get-TestSharedNgxDepot -SuperResolution)
                            $srLinked = $true
                        }
                        @($NativeNgxRuntimePath, $NativeNgxSrRuntimePath) | Where-Object { $_ } | ForEach-Object {
                            @{ path=$_; sha256=(Get-FileHash -LiteralPath $_).Hash }
                        } | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $directory 'native-ngx-runtime-inputs.json') -Encoding utf8
                        $nativeArgument = "--$case"
                        if ($case -eq 'nr-evaluate-cadence') {
                            Invoke-TestProcess $exe $directory $case @($nativeArgument, ('"' + $NativeNgxProjectIdPath + '"'), $NativeNrCadenceHz) -TimeoutMilliseconds 90000
                        } elseif ($case -in @('foveated-nr-native','foveated-nr-roi-native','foveated-nr-budget-native','foveated-nr-budget-paired-native','foveated-nr-global-coexist-native','foveated-nr-host-cost-native','foveated-nr-host-cost-v6-relative-native')) {
                            $shaderPath = Join-Path $SourceRoot 'shaders/foveated_nr_probe.hlsl'
                            Invoke-TestProcess $exe $directory $case @($nativeArgument, ('"' + $NativeNgxProjectIdPath + '"'), ('"' + $shaderPath + '"')) -TimeoutMilliseconds 90000
                        } elseif ($case -eq 'present-original-handoff') {
                            $hostHash = (Get-FileHash -LiteralPath $NativeReShadeHostPath).Hash
                            @{ path=$NativeReShadeHostPath; sha256=$hostHash } | ConvertTo-Json |
                                Set-Content -LiteralPath (Join-Path $directory 'handoff-host-input.json') -Encoding utf8
                            $variantFailures = [Collections.Generic.List[string]]::new()
                            foreach ($variant in @('hot','cold','core-live','core-idle','cold-recording-face','cold-native-sdk-tag','cold-unbound-sr-layout','cold-single-pass-host-face')) {
                                $name = if ($variant -eq 'hot') { $case } else { "$case-$variant" }
                                $variantDirectory = Join-Path $directory "$case-variants/$variant"
                                $variantExe = Join-Path $variantDirectory ([IO.Path]::GetFileName($exe))
                                $linkedInputs = @($exe, $runtimeLink, $srRuntimeLink) | Where-Object { $_ }
                                $createdLinks = [Collections.Generic.List[string]]::new()
                                $variantOutputs = @()
                                try {
                                    [void][IO.Directory]::CreateDirectory($variantDirectory)
                                    foreach ($inputPath in $linkedInputs) {
                                        $childLink = Join-Path $variantDirectory ([IO.Path]::GetRelativePath($directory, $inputPath))
                                        Add-TestReadOnlyInputLink -Directory $directory -Source $inputPath -Destination $childLink
                                        $createdLinks.Add($childLink)
                                    }
                                    $plannedOutputs = @("$name.stdout.log", "$name.stderr.log", "$name.json") | ForEach-Object {
                                        Join-Path $variantDirectory $_
                                    }
                                    foreach ($variantOutput in $plannedOutputs) {
                                        if (Test-Path -LiteralPath $variantOutput) { throw "Variant output already exists: $variantOutput" }
                                    }
                                    $variantOutputs = $plannedOutputs
                                    # Each proxy writes its own log and configuration alongside the module.
                                    $hostLink = Join-Path $variantDirectory 'ReShade64.dll'
                                    Add-TestReadOnlyInputLink -Directory $directory -Source $NativeReShadeHostPath -Destination $hostLink
                                    $createdLinks.Add($hostLink)
                                    Register-TestDisposable -Directory $directory -Path (Join-Path $variantDirectory 'ReShade.ini') -Kind 'fixture-source'
                                    Invoke-TestProcess $variantExe $variantDirectory $name @(
                                        $nativeArgument, ('"' + $NativeNgxProjectIdPath + '"'), $variant
                                    ) -Environment @{NR_NEXUS_TEST_RESHADES_DLL=$hostLink} -TimeoutMilliseconds 90000 -DeferFailureCleanup
                                    if ((Get-FileHash -LiteralPath $hostLink).Hash -cne $hostHash) { throw 'ReShade host changed during handoff validation.' }
                                } catch {
                                    $variantFailures.Add($_.Exception.Message)
                                } finally {
                                    $variantState = $global:NexusTestOutputs[$directory]
                                    if (Test-TestOutputOwnerActive 0 $variantState $directory) {
                                        throw "Variant process still owns its files; leaving evidence in $variantDirectory. $($variantFailures -join '; ')"
                                    }
                                    foreach ($childLink in $createdLinks) {
                                        try {
                                            if (Test-Path -LiteralPath $childLink) { Remove-TestReadOnlyInputLink -Directory $directory -Path $childLink }
                                        } catch {
                                            $variantFailures.Add("Failed to remove variant link ${childLink}: $($_.Exception.Message)")
                                        }
                                    }
                                    foreach ($variantOutput in $variantOutputs) {
                                        try {
                                            if (Test-Path -LiteralPath $variantOutput) {
                                                $destination = Join-Path $directory ([IO.Path]::GetFileName($variantOutput))
                                                Move-Item -LiteralPath $variantOutput -Destination $destination -ErrorAction Stop
                                            }
                                        } catch {
                                            $variantFailures.Add("Failed to collect variant output ${variantOutput}: $($_.Exception.Message)")
                                        }
                                    }
                                }
                            }
                            if ($variantFailures.Count) { throw ($variantFailures -join [Environment]::NewLine) }
                        } elseif ($case -eq 'look-chain-exit-replay') {
                            $replayDirectory = Join-Path $directory ("look-chain-replay-" + $LookChainReplayMode.ToLowerInvariant())
                            if (Test-Path -LiteralPath $replayDirectory) { throw "Replay result already exists: $replayDirectory" }
                            [void][IO.Directory]::CreateDirectory($replayDirectory)
                            Invoke-TestProcess $exe $replayDirectory "$case-input" @(
                                '--look-chain-replay-check', ('"' + $LookChainReplayInput + '"')
                            ) -TimeoutMilliseconds 30000 -DeferFailureCleanup
                            $resultDirectory = Join-Path $replayDirectory 'result'
                            [void][IO.Directory]::CreateDirectory($resultDirectory)
                            Invoke-TestProcess $exe $replayDirectory $case @(
                                $nativeArgument, ('"' + $NativeNgxProjectIdPath + '"'),
                                ('"' + $LookChainReplayInput + '"'), ('"' + $resultDirectory + '"'),
                                $LookChainReplayMode.ToLowerInvariant()
                            ) -TimeoutMilliseconds 120000 -DeferFailureCleanup
                            if ($LookChainReplayMode -eq 'Images') {
                                $reducer = Join-Path $PSScriptRoot 'offline/look_chain_replay.py'
                                $quality = Join-Path $replayDirectory 'quality.json'
                                & $PythonExecutable -B $reducer $LookChainReplayInput $resultDirectory $LookChainReplayRois $quality
                                if ($LASTEXITCODE -ne 0) { throw 'Look chain image reduction failed; keep the invalid evidence for diagnosis.' }
                                Get-ChildItem -LiteralPath $resultDirectory -Filter '*.raw' -File | ForEach-Object {
                                    Register-TestDisposable -Directory $directory -Path $_.FullName -Kind 'look-chain-replay-raw'
                                }
                            }
                        } elseif ($case -eq 'nr-edit-reuse-jitter') {
                            try {
                                Invoke-TestProcess $exe $directory $case @($nativeArgument, $NativeNgxProjectIdPath) -TimeoutMilliseconds 90000 -DeferFailureCleanup
                            } finally {
                                $calibrationDirectory = Join-Path $directory 'jitter-calibration'
                                if (Test-Path -LiteralPath $calibrationDirectory -PathType Container) {
                                    Get-ChildItem -LiteralPath $calibrationDirectory -File | Where-Object {
                                        $_.Extension -in @('.rgba16f','.r32f','.rg16f')
                                    } | ForEach-Object {
                                        Register-TestDisposable -Directory $directory -Path $_.FullName -Kind 'sr-jitter-raw'
                                    }
                                }
                            }
                            & $PythonExecutable (Join-Path $PSScriptRoot 'offline/sr_jitter.py') --input $directory
                            if ($LASTEXITCODE -ne 0) { throw 'SR jitter calibration failed or is inconclusive; see sr-jitter-analysis.json.' }
                        } elseif ($case -in @('nr-edit-reuse-history','nr-edit-reuse-cache','nr-edit-reuse-cost') -and
                                  -not ($renderEditCache -and $case -eq 'nr-edit-reuse-cache')) {
                            $cacheCostExperiment = $case -eq 'nr-edit-reuse-cost'
                            $cacheExperiment = $case -in @('nr-edit-reuse-cache','nr-edit-reuse-cost')
                            $conditionVariable = if ($cacheExperiment) { 'NR_NEXUS_TEST_NR_CACHE_CONDITION' } else { 'NR_NEXUS_TEST_NR_HISTORY_CONDITION' }
                            $previousCondition = [Environment]::GetEnvironmentVariable($conditionVariable)
                            $conditions = if ($cacheExperiment) { @('baseline','cache') } else { @('baseline','baseline-repeat','x2-compose','x2-reset') }
                            try {
                                foreach ($condition in $conditions) {
                                    [Environment]::SetEnvironmentVariable($conditionVariable, $condition)
                                    try {
                                        Invoke-TestProcess $exe $directory "$case-$condition" @($nativeArgument, $NativeNgxProjectIdPath) -TimeoutMilliseconds 90000 -DeferFailureCleanup
                                    } finally {
                                        $conditionDirectory = Join-Path $directory $(if ($cacheCostExperiment) { "cost-$condition" } elseif ($cacheExperiment -and $condition -eq 'baseline') { 'cache-baseline' } else { $condition })
                                        if ((Test-Path -LiteralPath $conditionDirectory -PathType Container) -and
                                            $global:NexusTestOutputs[$directory].status -eq 'Running') {
                                            Get-ChildItem -LiteralPath $conditionDirectory -File | Where-Object {
                                                $_.Extension -in @('.rgba16f','.r10g10b10a2','.r32f','.rg16f','.r8','.r32u')
                                            } | ForEach-Object {
                                                Register-TestDisposable -Directory $directory -Path $_.FullName -Kind 'nr-history-raw'
                                            }
                                        }
                                    }
                                }
                                if (-not $cacheCostExperiment) {
                                    $analysisScript = if ($cacheExperiment) { 'offline/nr_edit_cache.py' } else { 'offline/nr_edit_reuse.py' }
                                    & $PythonExecutable (Join-Path $PSScriptRoot $analysisScript) --input $directory
                                    if ($LASTEXITCODE -ne 0) {
                                        Complete-TestOutput $directory -Outcome Failed
                                        throw 'NR edit paired analysis failed; see the analysis JSON and preserved failure sample.'
                                    }
                                }
                            } finally {
                                [Environment]::SetEnvironmentVariable($conditionVariable, $previousCondition)
                            }
                        } elseif ($case -eq 'sr-runtime-dx12') {
                            $providers = @{ FFX=$NativeFfxSrRuntimePath; XeSS=$NativeXessSrRuntimePath }
                            $providerInputs = @(foreach ($name in $providers.Keys) {
                                if ($providers[$name]) {
                                    @{ provider=$name; path=$providers[$name]; sha256=(Get-FileHash -LiteralPath $providers[$name]).Hash }
                                }
                            })
                            ConvertTo-Json -InputObject $providerInputs | Set-Content -LiteralPath (Join-Path $directory 'sr-provider-inputs.json') -Encoding utf8
                            $environment = @{
                                NR_NEXUS_TEST_FFX_SR_PATH=$NativeFfxSrRuntimePath
                                NR_NEXUS_TEST_XESS_SR_PATH=$NativeXessSrRuntimePath
                                NR_NEXUS_TEST_RESHADES_DLL=''
                            }
                            if ($NativeReShadeHostPath) {
                                # ReShade writes its configuration and log beside the DLL. Isolate both from the source depot.
                                $hostLink = Join-Path $directory 'sr-proxy/ReShade64.dll'
                                Add-TestReadOnlyInputLink -Directory $directory -Source $NativeReShadeHostPath -Destination $hostLink
                                $temporalLinks += $hostLink
                                Register-TestDisposable -Directory $directory -Path (Join-Path $directory 'sr-proxy/ReShade.ini') -Kind 'fixture-source'
                                $hostHash = (Get-FileHash -LiteralPath $hostLink).Hash
                                @{ path=$NativeReShadeHostPath; sha256=$hostHash } | ConvertTo-Json |
                                    Set-Content -LiteralPath (Join-Path $directory 'sr-host-input.json') -Encoding utf8
                                $environment.NR_NEXUS_TEST_RESHADES_DLL = $hostLink
                            }
                            Invoke-TestProcess $exe $directory $case @($nativeArgument, ('"' + $NativeNgxProjectIdPath + '"')) -Environment $environment -TimeoutMilliseconds 90000
                            $lines = @(Get-Content -LiteralPath (Join-Path $directory "$case.stdout.log"))
                            if (@($lines -ceq 'PASS case=sr-runtime-dx12 evidence=NATIVE_NGX+NATIVE_GPU').Count -ne 1) {
                                throw 'Missing or ambiguous native DLSS SR runtime receipt.'
                            }
                            if ($NativeReShadeHostPath -and (
                                @($lines -ceq 'SR proxy native_first=passed proxy_first=passed guides=MOCK').Count -ne 1 -or
                                (Get-FileHash -LiteralPath $NativeReShadeHostPath).Hash -cne $hostHash)) {
                                throw 'Missing or ambiguous bidirectional SR proxy receipt or changed ReShade host.'
                            }
                            foreach ($entry in $providerInputs) {
                                if (@($lines -ceq "SR provider=$($entry.provider) OFF_ON_OFF=passed").Count -ne 1 -or
                                    (Get-FileHash -LiteralPath $entry.path).Hash -cne $entry.sha256) {
                                    throw "Missing or ambiguous SR receipt or changed provider input: $($entry.provider)"
                                }
                            }
                        } else {
                            Invoke-TestProcess $exe $directory $case @($nativeArgument, ('"' + $NativeNgxProjectIdPath + '"')) -TimeoutMilliseconds 90000
                            if ($case -eq 'adaptive-resource-strategy-native') {
                                $receipt = 'PASS resource-strategy-native evidence=NATIVE_GPU+NATIVE_NGX strategies=0,2,3 levels=4 history=reset+4 alpha=preserved'
                                $receipts = @(Get-Content -LiteralPath (Join-Path $directory "$case.stdout.log") |
                                    Where-Object { $_ -ceq $receipt })
                                $nativeReport = Join-Path $directory 'adaptive-resource-strategy-native.json'
                                if ($receipts.Count -ne 1 -or -not (Test-Path -LiteralPath $nativeReport -PathType Leaf)) {
                                    throw 'Missing or ambiguous native adaptive resource strategy receipt or report.'
                                }
                                $report = Get-Content -LiteralPath $nativeReport -Raw | ConvertFrom-Json
                                if ($report.status -cne 'Passed' -or $report.equal_to_strategy_zero -ne $true -or
                                    $report.cases.Count -ne 3 -or $report.comparisons.Count -ne 24) {
                                    throw 'Native adaptive resource strategy did not confirm all three conditions and four tiers.'
                                }
                            }
                        }
                    } catch {
                        if ($case -in @('nr-edit-reuse-history','nr-edit-reuse-cache','nr-edit-reuse-cost','nr-edit-reuse-jitter')) { Complete-TestOutput $directory -Outcome Failed }
                        throw
                    } finally {
                        foreach ($temporalLink in $temporalLinks) {
                            if (Test-Path -LiteralPath $temporalLink) { Remove-TestReadOnlyInputLink -Directory $directory -Path $temporalLink }
                        }
                        if (Test-Path -LiteralPath $runtimeLink) { Remove-TestReadOnlyInputLink -Directory $directory -Path $runtimeLink }
                        if ($srLinked -and (Test-Path -LiteralPath $srRuntimeLink)) { Remove-TestReadOnlyInputLink -Directory $directory -Path $srRuntimeLink }
                    }
                } elseif ($case -eq 'look-chain-replay-capture') {
                    Invoke-TestProcess $exe $directory $case @("--$case") -DeferFailureCleanup
                    Get-ChildItem -LiteralPath $directory -Directory -Filter 'nr-replay-*' | ForEach-Object {
                        Get-ChildItem -LiteralPath $_.FullName -File -Filter '*.raw' | ForEach-Object {
                            Register-TestDisposable -Directory $directory -Path $_.FullName -Kind 'look-chain-replay-raw'
                        }
                    }
                } elseif ($case -eq 'fg-consumer-capture') {
                    $consumerPassed = $false
                    try {
                        Invoke-TestProcess $exe $directory $case @("--$case") -DeferFailureCleanup
                        $consumerPassed = $true
                    } finally {
                        $consumerRaw = Join-Path $directory 'fg-consumer-evidence'
                        if ((Test-Path -LiteralPath $consumerRaw -PathType Container) -and
                            !((Get-Item -LiteralPath $consumerRaw).Attributes -band [IO.FileAttributes]::ReparsePoint)) {
                            $captureDirs = @($consumerRaw) + @(Get-ChildItem -LiteralPath $consumerRaw -Directory -Attributes !ReparsePoint |
                                Where-Object Name -Match '^nr-(hdr|video)-[0-9]+-[0-9]+-[0-9]+$' |
                                Select-Object -ExpandProperty FullName)
                            @(Get-ChildItem -LiteralPath $captureDirs -Filter '*.raw' -File -Attributes !ReparsePoint | ForEach-Object {
                                Register-TestDisposable -Directory $directory -Path $_.FullName -Kind 'fg-consumer-raw'
                                @{path=[IO.Path]::GetRelativePath($directory, $_.FullName); bytes=$_.Length; sha256=(Get-FileHash -LiteralPath $_.FullName).Hash}
                            }) | ConvertTo-Json -Depth 3 | Set-Content -LiteralPath (Join-Path $directory 'fg-consumer-raw-inputs.json') -Encoding utf8
                        }
                        if (-not $consumerPassed) { Complete-TestOutput $directory -Outcome Failed }
                    }
                } else {
                    $timeout = if ($case -eq 'output-framerate-sdk') { 180000 } else { 45000 }
                    Invoke-TestProcess $exe $directory $case @("--$case") -TimeoutMilliseconds $timeout
                    if ($case -in @('video-sr','video-sr-hardware','sdr-hdr','sdr-hdr-hardware')) {
                        $lines = @(Get-Content -LiteralPath (Join-Path $directory "$case.stdout.log"))
                        $label = if ($case -like 'video-sr*') { 'PASS NVIDIA VSR color and delivery' } else { 'PASS case=sdr-hdr' }
                        $evidence = if ($case -like '*-hardware') { 'NATIVE_GPU+MOCK' } else { 'WARP+MOCK' }
                        if (@($lines -ceq "$label evidence=$evidence").Count -ne 1) {
                            throw "Missing or ambiguous HDR/VSR receipt for $case."
                        }
                    }
                }
            }
        } elseif ($item -eq 'temporal-baked-gui-dx11') {
            Invoke-TestProcess $exe $directory 'fsr-hudless' @('--fsr-hudless')
            Invoke-TestProcess $exe $directory 'dx11-hdr-gui-baked' @('--dx11-hdr-gui-baked')
        } elseif ($item -eq 'temporal-baked-gui-dx12') {
            Invoke-TestProcess $exe $directory 'baked-gui' @('--baked-gui')
        } elseif ($item -eq 'temporal-media') {
            Invoke-TestProcess $exe $directory 'test' @('--cpu')
        } elseif ($item -eq 'scene-feed-dx11') {
            try {
                Invoke-TestProcess $exe $directory 'test' -DeferFailureCleanup
            } finally {
                foreach ($capture in Get-ChildItem -LiteralPath $directory -Directory -Filter 'capture-*') {
                    foreach ($plane in Get-ChildItem -LiteralPath $capture.FullName -File -Filter '*.bin') {
                        Register-TestDisposable -Directory $directory -Path $plane.FullName -Kind 'synthetic-plane'
                    }
                }
            }
        } elseif ($item -eq 'temporal-submission' -and $TemporalCompanionPath) {
            if (!$SceneHardware) { Invoke-TestProcess $exe $directory 'test' }
            $resolvedCase = if ($SceneHardware) { 'resolved-depth-hardware' } else { 'resolved-depth' }
            Invoke-TestProcess $exe $directory $resolvedCase @("--$resolvedCase", $TemporalCompanionPath, $temporalGuidesShader)
            if ($SceneHardware) {
                $lines = @(Get-Content -LiteralPath (Join-Path $directory "$resolvedCase.stdout.log"))
                if (@($lines -ceq 'PASS NATIVE_GPU mirrored depth viewport and independent native motion').Count -ne 1) {
                    throw 'Missing or ambiguous native resolved-depth receipt.'
                }
            }
            if ($NvofSupplement) {
                $inputs = @($TemporalCompanionPath, $temporalGuidesShader, $nvofShader) | ForEach-Object { '"' + $_ + '"' }
                Invoke-TestProcess $exe $directory 'nvof-supplement' (@('--nvof-supplement') + $inputs)
                $lines = Get-Content -LiteralPath "$directory/nvof-supplement.stdout.log"
                if (@($lines -ceq 'PASS NATIVE_GPU NVOF startup, same-frame native completion and continuous native recovery').Count -ne 1) {
                    throw 'Missing or ambiguous NVOF supplement receipt.'
                }
            }
        } elseif ($item -eq 'temporal-opti-ffx') {
            Invoke-TestProcess $exe $directory 'test' @($providerFixture)
        } elseif ($item -eq 'foveated-nr') {
            Invoke-TestProcess $exe $directory 'geometry-warp' @(('"' + (Join-Path $SourceRoot 'shaders/foveated_nr_probe.hlsl') + '"'))
        } elseif ($item -eq 'standalone-depth-dx11') {
            $depthShader = Join-Path $SourceRoot 'shaders/bridge_depth.cs_5_0.hlsl'
            Invoke-TestProcess $exe $directory 'test' @($depthShader, (Join-Path $SourceRoot 'shaders/bridge_motion.cs_5_0.hlsl'))
        } elseif ($item -eq 'scene-legacy-dx9') {
            Invoke-TestProcess $exe $directory 'test' @($LegacyDx9Vendor.ToLowerInvariant())
        } elseif ($item -eq 'scene-vulkan-cpu') {
            Invoke-TestProcess $exe $directory 'test' @('--cpu')
            $receipt = @(Get-Content -LiteralPath "$directory/test.stdout.log" |
                Where-Object { $_ -cmatch '^PASS CPU Vulkan scene guide selection,' })
            if ($receipt.Count -ne 1) { throw "Missing or ambiguous CPU receipt: $directory/test.stdout.log" }
        } elseif ($item -eq 'scene-vulkan-estimator') {
            $assets = Split-Path -Parent $TemporalCompanionPath
            $guideArguments = @($TemporalCompanionPath, $temporalGuidesShader, $assets) | ForEach-Object { '"' + $_ + '"' }
            foreach ($case in $vulkanEstimatorCases.Keys) {
                Invoke-TestProcess $exe $directory $case ($guideArguments + $case)
                $lines = @(Get-Content -LiteralPath "$directory/$case.stdout.log")
                if (@($lines -ceq $vulkanEstimatorCases[$case]).Count -ne 1 -or
                    @($lines -cmatch '^PASS NATIVE_GPU Vulkan source to actual AMD OF/depth to Vulkan guides\.').Count -ne 1) {
                    throw "Missing or ambiguous Vulkan estimator receipt: $directory/$case.stdout.log"
                }
            }
        } elseif ($item -eq 'vulkan-control-mask' -and $VulkanCase) {
            if ($vulkanGuideReturn) {
                Invoke-TestProcess $exe $directory $VulkanCase @("--$VulkanCase", ('"' + $TemporalCompanionPath + '"'))
            } elseif (-not $vulkanSr -and $VulkanCase -ne 'uniform-cost') {
                Invoke-TestProcess $exe $directory $VulkanCase @("--$VulkanCase")
            }
        } elseif ($item -in $sceneLiveSuites -and $SceneHardware) {
            Invoke-TestProcess $exe $directory 'test' @('--hardware')
            $receipt = @(Get-Content -LiteralPath (Join-Path $directory 'test.stdout.log') | Where-Object { $_ -ceq "PASS $item evidence=NATIVE_GPU" })
            if ($receipt.Count -ne 1) { throw "Missing or ambiguous native scene receipt: $directory/test.stdout.log" }
        } elseif ($item -eq 'host-gui-dx12' -and $HostGuiShaderDirectory) {
            Invoke-TestProcess $exe $directory 'test' @($HostGuiShaderDirectory)
        } else {
            Invoke-TestProcess $exe $directory 'test'
            if ($item -in $executionPolicySuites) {
                $policyName = $item.ToLowerInvariant().Replace('-', ' ')
                $receipts = @(Get-Content -LiteralPath (Join-Path $directory 'test.stdout.log') |
                    Where-Object { $_ -cmatch ('^PASS ' + $policyName + ' evidence=CPU cases=[1-9][0-9]*$') })
                if ($receipts.Count -ne 1) { throw "Missing or ambiguous CPU receipt: $directory/test.stdout.log" }
            }
            if ($item -eq 'fg-native') {
                Invoke-TestProcess $exe $directory 'f5-mixed' @('--f5-mixed')
                Invoke-TestProcess $exe $directory 'control-mask' @('--control-mask')
                Invoke-TestProcess $exe $directory 'adaptive-fg-service' @('--adaptive-fg-service')
                Invoke-TestProcess $exe $directory 'adaptive-inline' @('--adaptive-inline')
                Invoke-TestProcess $exe $directory 'present-guide-models' @('--present-guide-models')
                Invoke-TestProcess $exe $directory 'late-bridge-ownership' @('--late-bridge-ownership')
            }
            if ($item -eq 'vulkan-control-mask') {
                Invoke-TestProcess $exe $directory 'evaluate-recovery' @('--evaluate-recovery')
                Invoke-TestProcess $exe $directory 'evaluate-recovery-hdr' @('--evaluate-recovery-hdr')
                Invoke-TestProcess $exe $directory 'foveated-upscaled' @('--foveated-upscaled')
                Invoke-TestProcess $exe $directory 'mixed-present' @('--mixed-present')
                Invoke-TestProcess $exe $directory 'render-stage' @('--render-stage')
            }
        }
        if ($item -eq 'vulkan-control-mask' -and $VulkanNativeNgx) {
            $runtimeLink = Join-Path $directory 'nvngx_dlssnr.dll'
            $srRuntimeLink = Join-Path $directory 'NR-Nexus/nvngx_dlss.dll'
            if (Test-Path -LiteralPath $runtimeLink) { throw "Runtime link target already exists: $runtimeLink" }
            if ($vulkanSr -and (Test-Path -LiteralPath $srRuntimeLink)) { throw "SR Runtime link target already exists: $srRuntimeLink" }
            $srLinked = $false
            $vkProviderLinks = @()
            Add-TestReadOnlyInputLink -Directory $directory -Source $NativeNgxRuntimePath -Destination $runtimeLink -SharedFixtureRoot (Get-TestSharedNgxDepot)
            try {
                $case = if ($vulkanSr) { $VulkanCase } else { 'native-ngx' }
                $runtimeInputs = @($NativeNgxRuntimePath)
                if ($vulkanSr) {
                    Add-TestReadOnlyInputLink -Directory $directory -Source $NativeNgxSrRuntimePath -Destination $srRuntimeLink -SharedFixtureRoot (Get-TestSharedNgxDepot -SuperResolution)
                    $srLinked = $true
                    $runtimeInputs += $NativeNgxSrRuntimePath
                }
                foreach ($inputDll in $vkProviderInputs) {
                    $inputLink = Join-Path $directory ([IO.Path]::GetFileName($inputDll))
                    Add-TestReadOnlyInputLink -Directory $directory -Source $inputDll -Destination $inputLink
                    $vkProviderLinks += $inputLink
                    $runtimeInputs += $inputDll
                }
                $runtimeInputs | ForEach-Object {
                    @{ path=$_; sha256=(Get-FileHash -LiteralPath $_).Hash }
                } | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $directory 'native-ngx-runtime-inputs.json') -Encoding utf8
                if ($VulkanCase -eq 'uniform-cost') {
                    # Each measurement restarts the same public SDK fixture to keep
                    # model/geometry creation outside the warmed timestamp interval.
                    foreach ($arm in @('100','75','67','100')) {
                        $label = "native-ngx-uniform-$arm"
                        if (Test-Path -LiteralPath (Join-Path $directory "$label.stdout.log")) { $label += '-return' }
                        Invoke-TestProcess $exe $directory $label @("--native-ngx-uniform-$arm", $NativeNgxProjectIdPath) -TimeoutMilliseconds 90000
                    }
                } else {
                    Invoke-TestProcess $exe $directory $case @("--$case", $NativeNgxProjectIdPath) -TimeoutMilliseconds 90000
                }
            } finally {
                foreach ($inputLink in $vkProviderLinks) {
                    Remove-TestReadOnlyInputLink -Directory $directory -Path $inputLink
                }
                if ($srLinked -and (Test-Path -LiteralPath $srRuntimeLink)) { Remove-TestReadOnlyInputLink -Directory $directory -Path $srRuntimeLink }
                if (Test-Path -LiteralPath $runtimeLink) { Remove-TestReadOnlyInputLink -Directory $directory -Path $runtimeLink }
            }
        }
        foreach ($inputHash in $hashes) {
            if ((Get-FileHash -LiteralPath $inputHash.path).Hash -ne $inputHash.sha256) { throw "Test input changed: $($inputHash.path)" }
        }
    }
    $result = @{suite=$item; build='passed'; run=$(if ($BuildOnly -or $skipVulkanRun) { 'not_run' } else { 'passed' })}
    if ($recordIdentity) {
        if ((Get-FileHash -LiteralPath $exe).Hash -cne $executableHash) { throw "Test EXE changed: $exe" }
        $cases = @(Get-RequestedSuiteCases $item)
        $result['buildIdentity'] = [ordered]@{
            mode=$DevControlMode; source=$parityInputs; compiler=$compiler
            compilerSha256=(Get-FileHash -LiteralPath $compiler).Hash
            compilerEnvironment=@{CL=$env:CL; _CL_=$env:_CL_; INCLUDE=$env:INCLUDE; LIB=$env:LIB}
            argumentsSha256=(Get-FileHash -LiteralPath (Join-Path $directory 'arguments.json')).Hash
            inputsSha256=(Get-FileHash -LiteralPath (Join-Path $directory 'inputs.json')).Hash
            dependenciesSha256=(Get-FileHash -LiteralPath $dependencyFile).Hash
            executableSha256=$executableHash; executable=[IO.Path]::GetFileName($exe)
            softwareOnly=[bool]$SoftwareOnly; cases=@($cases)
            runtimeEnvironment=@(Get-ChildItem Env:NR_NEXUS_TEST_* | Where-Object Name -NotIn @('NR_NEXUS_TEST_RETENTION','NR_NEXUS_TEST_KEEP_RAW') |
                Sort-Object Name | ForEach-Object { "$($_.Name)=$($_.Value)" })
        }
    }
    if ($item -in $dependencyCheckedSuites) { $result.dependency_policy = 'passed' }
    if ($fsr3Fixture) {
        if ((Get-FileHash -LiteralPath $fsr3Fixture).Hash -cne $fsr3FixtureHash) { throw "SDK fixture changed: $fsr3Fixture" }
        $result['fsr3Dx11Fixture'] = @{ name = [IO.Path]::GetFileName($fsr3Fixture); sha256 = $fsr3FixtureHash }
    }
    if ($providerFixture) {
        if ((Get-FileHash -LiteralPath $providerFixture).Hash -cne $providerFixtureHash) {
            throw "Test fixture DLL changed: $providerFixture"
        }
        $result['providerFixture'] = @{ name = [IO.Path]::GetFileName($providerFixture); sha256 = $providerFixtureHash }
    }
    if ($skipVulkanRun) { $result.skip_reason = 'software_only_native_gpu_required' }
    if ($item -eq 'dx11-present-native' -and $result.run -eq 'passed') {
        $result.evidence = 'NATIVE_NGX'
    }
    if ($item -in $layerViewSuites -and $result.run -eq 'passed') { $result.evidence = 'CPU' }
    if ($item -in $legacyScene.Keys -and $result.run -eq 'passed') {
        $result.evidence = $legacyScene[$item].evidence
        if ($item -eq 'scene-legacy-dx9') { $result.vendor = $LegacyDx9Vendor.ToLowerInvariant() }
    }
    if ($item -in $sceneLiveSuites -or ($item -eq 'temporal-submission' -and $SceneHardware)) {
        $result.sceneHardware = [bool]$SceneHardware
        if ($result.run -eq 'passed') { $result.evidence = if ($SceneHardware) { 'NATIVE_GPU' } else { 'WARP' } }
    }
    if ($item -in $vulkanSceneSuites -and $result.run -eq 'passed') {
        $result.evidence = if ($item -eq 'scene-vulkan-cpu') { 'CPU' } else { 'NATIVE_GPU' }
    }
    if ($item -eq 'temporal-ffx-vulkan' -and $result.run -eq 'passed') {
        $receipt = @(Get-Content -LiteralPath (Join-Path $directory 'test.stdout.log') |
            Where-Object { $_ -cmatch '^PASS ffx Vulkan output limit evidence=MOCK calls=[1-9][0-9]* owned_i=[1-9][0-9]*$' })
        if ($receipt.Count -ne 1) { throw "Missing or ambiguous mocked Vulkan output limit receipt: $directory/test.stdout.log" }
        $result.evidence = 'MOCK'
    }
    if ($item -eq 'vulkan-look-accumulation' -and $result.run -eq 'passed') {
        $receipt = @(Get-Content -LiteralPath (Join-Path $directory 'test.stdout.log') |
            Where-Object { $_ -cmatch '^PASS vulkan look accumulation evidence=NATIVE_GPU: [1-9][0-9]* fence-proved Vulkan submissions;' })
        if ($receipt.Count -ne 1) { throw "Missing or ambiguous native Vulkan receipt: $directory/test.stdout.log" }
        $result.evidence = 'NATIVE_GPU'
    }
    $result | ConvertTo-Json -Depth 9 | Set-Content -LiteralPath "$directory/result.json" -Encoding utf8
    if (-not $BuildOnly) { Complete-TestOutput $directory }
}
if (-not $BuildOnly) { Complete-TestOutput $OutputDirectory }
Write-Host "Test outputs: $OutputDirectory"
if ($Suite -contains 'ui' -and -not $BuildOnly -and $UiPreview -ne 'None') {
    $previewMode = $UiPreview
    if ($previewMode -eq 'Auto') {
        $uiChanges = @(& git --no-optional-locks -C $SourceRoot diff --name-only HEAD -- ui)
        $uiChanges += @(& git --no-optional-locks -C $SourceRoot ls-files --others --exclude-standard -- ui)
        # These headers also contain rendering/business code. Trigger on UI
        # hunks rather than forcing captures for every edit to the monolith.
        $mixedDiff = @(& git --no-optional-locks -C $SourceRoot diff --unified=0 HEAD -- dlssnr.hpp preset_runtime.hpp profile_runtime.hpp brand.h)
        $uiChanges += @($mixedDiff | Where-Object {
            $_ -match '^@@.*\b(Draw[A-Z]\w*|OnOverlay|\w*Ui\w*)\b' -or
            $_ -match '^[+-](?![+-]).*(ImGui::|ui::|\bui_\w+|\bNR_NEXUS_NAME\b)'
        })
        $previewMode = $(if ($uiChanges.Count) { 'Quick' } else { 'None' })
        if ($SourceRoot.TrimEnd('\','/') -ne $repositoryRoot.TrimEnd('\','/')) {
            $previewMode = 'None'
            Write-Host 'Custom SourceRoot tested; invoke preview-ui.ps1 from that checkout to preview the same source.'
        }
    }
    if ($previewMode -ne 'None') {
        & (Join-Path $PSScriptRoot 'preview-ui.ps1') -Mode $previewMode -PythonExecutable $PythonExecutable `
            -HostRoot $HostRoot -ShaderIncludeDirectory $ShaderIncludeDirectory -BuildProject $BuildProject -VcVars64 $VcVars64 -RetentionMode $RetentionMode
    }
}

} catch {
    if ($OutputDirectory -and (Test-Path -LiteralPath (Join-Path $OutputDirectory 'artifact-lifecycle.json'))) {
        if ($testWorkspaceStarted) {
            foreach ($item in $Suite) {
                Complete-TestOutput (Join-Path $OutputDirectory $item) -Outcome Failed
            }
        }
        Complete-TestOutput $OutputDirectory -Outcome Failed
    }
    throw
} finally {
    $env:NR_NEXUS_TEST_RETENTION = $previousRetention
}
