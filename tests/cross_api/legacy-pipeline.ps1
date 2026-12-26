# Dot-source for the fixture pipeline and portable-game staging. The legacy API
# is what the application calls. Api is the renderer ReShade must actually see.
# ./tests/cross_api/pipeline.ps1 -LegacyApi dx8 -Adapter d3d8to9 -Api dx9 -Architecture x86 -Fixture <exe> -AdapterDirectory <x86> -UpgradeD3D9
# ./tests/cross_api/pipeline.ps1 -LegacyApi dx8.1 -Adapter DXVK -Api vk -Architecture x86 -Fixture <exe> -AdapterDirectory <x32>
# ./tests/cross_api/pipeline.ps1 -LegacyApi dx7 -Adapter dgVoodoo -Api dx11 -Fixture <exe> -AdapterDirectory <x86> -AdapterConfig <conf> -Format rgb565 -Present blt
# ./tests/cross_api/pipeline.ps1 -LegacyApi glide2 -Adapter dgVoodoo -Api dx11 -Fixture <exe> -AdapterDirectory <x86> -AdapterConfig <conf> -Width 640 -Height 480 -Exclusive -ModeProbe
# Add -StageOnly for a CPU-only rehearsal. No adapter is downloaded or installed.

function Get-LegacyAdapterInputs {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory)][ValidateSet('ddraw','dx2','dx3','dx5','dx6','dx7','dx8','dx8.1','glide2','glide3')][string]$LegacyApi,
        [Parameter(Mandatory)][ValidateSet('dx9','dx11','dx12','vk')][string]$Api,
        [Parameter(Mandatory)][ValidateSet('d3d8to9','dgVoodoo','DXVK')][string]$Adapter,
        [Parameter(Mandatory)][string]$AdapterDirectory,
        [Parameter(Mandatory)][ValidateSet('x86','x86-laa','x64')][string]$Architecture,
        [string]$AdapterConfig
    )
    $project = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../..'))
    . (Join-Path $project 'tools/project-paths.ps1')
    $eight = $LegacyApi -in 'dx8','dx8.1'
    switch ($Adapter) {
        'd3d8to9' {
            if (!$eight -or $Api -ne 'dx9' -or $AdapterConfig) { throw 'd3d8to9 requires DX8 to DX9 and no adapter config.' }
            $names = @('d3d8.dll')
        }
        'DXVK' {
            if (!$eight -or $Api -ne 'vk') { throw 'The DXVK fixture requires DX8 to Vulkan.' }
            $names = @('d3d8.dll','d3d9.dll')
        }
        'dgVoodoo' {
            if ($Api -notin 'dx11','dx12') { throw 'This dgVoodoo fixture expects DX11 or DX12.' }
            $names = switch ($LegacyApi) {
                'ddraw'  { 'DDraw.dll' }
                'glide2' { 'Glide2x.dll' }
                'glide3' { 'Glide3x.dll' }
                default  { if ($eight) { 'D3D8.dll' } else { 'DDraw.dll','D3DImm.dll' } }
            }
            if (!$AdapterConfig) { $AdapterConfig = Join-Path $AdapterDirectory 'dgVoodoo.conf' }
        }
    }
    $files = [ordered]@{}
    foreach ($name in $names) { $files[$name] = Join-Path $AdapterDirectory $name }
    if ($AdapterConfig) {
        $configName = if ($Adapter -eq 'DXVK') { 'dxvk.conf' } else { 'dgVoodoo.conf' }
        $files[$configName] = $AdapterConfig
    }
    foreach ($name in @($files.Keys)) {
        $path = Resolve-NexusProjectPath -Root $project -Path $files[$name]
        if ([IO.Path]::GetRelativePath($project,$path) -notmatch '^(\.local|tmp|build|artifacts)[\\/]' -or
            !(Test-Path -LiteralPath $path -PathType Leaf)) { throw "Missing project-owned legacy adapter input: $name" }
        $files[$name] = $path
        if ([IO.Path]::GetExtension($name) -ine '.dll') { continue }
        $image = [Reflection.PortableExecutable.PEReader]::new([IO.File]::OpenRead($path))
        try {
            $machine = if ($Architecture -eq 'x64') { 'Amd64' } else { 'I386' }
            $magic = if ($Architecture -eq 'x64') { 'PE32Plus' } else { 'PE32' }
            if (!$image.PEHeaders.IsDll -or $image.PEHeaders.CoffHeader.Machine -ne $machine -or
                $image.PEHeaders.PEHeader.Magic -ne $magic) { throw "Wrong $Architecture adapter image: $name" }
        } finally { $image.Dispose() }
    }
    return $files
}

function Get-LegacyPipelinePlan {
    if (!$LegacyApi -and !$Adapter -and !$AdapterDirectory -and !$AdapterConfig -and !$Format -and !$Present) { return }
    if (!$LegacyApi -or !$Adapter -or !$AdapterDirectory -or !$Fixture) {
        throw 'Supply LegacyApi, Adapter, AdapterDirectory and an explicit legacy Fixture together.'
    }
    if ($SwitchAt -or $AbruptAt -or $VkFse -or $NoVulkanSemaphore -or $Vendor -or $Signal -or
        $NoMetadata -or $MetadataChangeAt -or $MetadataClearAt -or $ClientResizeAt -or $ClientRestoreAt) {
        throw 'Requested source option is not implemented by the legacy fixture.'
    }
    $source = $LegacyApi.ToLowerInvariant()
    if ($source -notin 'dx8','dx8.1' -and ($ResizeAt -or $ClientWidth -or $ClientHeight)) {
        throw 'Independent client size and scheduled resize require the D3D8 fixture.'
    }
    if ([bool]$ClientWidth -ne [bool]$ClientHeight) { throw 'Both legacy client dimensions are required.' }
    if ($source -in 'glide2','glide3' -and ($ExclusiveAt -or $WindowedAt -or $RepositionAt)) {
        throw 'The Glide fixture supports only the initial window mode.'
    }
    $options = @('--runtime','local')
    if ($source -in 'ddraw','dx7') {
        $pixel = if ($Format) { $Format.ToLowerInvariant() } else { 'xrgb8888' }
        $operation = if ($Present) { $Present.ToLowerInvariant() } else { 'blt' }
        if ($pixel -eq 'p8' -and $source -eq 'dx7') { throw 'DX7 HAL requires an RGB target.' }
        if ($operation -eq 'flip' -and !$Exclusive -and !$ExclusiveAt) { throw 'Flip requires an exclusive request.' }
        $options += @('--format',$pixel,'--present',$operation)
    } elseif ($Format -or $Present) {
        throw 'Format and Present require a DirectDraw or DX7 fixture.'
    }
    $files = Get-LegacyAdapterInputs -LegacyApi $source -Api $Api -Adapter $Adapter -Architecture $Architecture -AdapterDirectory $AdapterDirectory -AdapterConfig $AdapterConfig
    return @{ inputs=$files; arguments=$options; receipt=[ordered]@{
        source_api=$source; adapter=$Adapter; renderer_api=$Api; runtime='local'; files=@($files.Keys)
    }}
}

function Assert-LegacyFixture($Events, [string]$Directory, [int]$Bits) {
    $first = $Events[0]
    $last = $Events[-1]
    $foreground = Get-Content -LiteralPath (Join-Path $Directory 'foreground.json') -Raw | ConvertFrom-Json
    if ($first.api -ne $LegacyApi -or $first.runtime -ne 'local' -or $first.bits -ne $Bits -or $first.hidden -or
        $first.hwnd -ne $foreground.hwnd -or $first.pid -ne $foreground.pid -or $last.event -ne 'finished' -or
        $last.api -ne $LegacyApi -or $last.quit -or $last.frames -lt 2) {
        throw 'Missing the expected local API, window identity or clean legacy fixture shutdown.'
    }
    if ($LegacyApi -in 'ddraw','dx7') {
        $pixel = if ($Format) { $Format } else { 'xrgb8888' }
        $operation = if ($Present) { $Present } else { 'blt' }
        if (!$first.ddraw_local -or ($first.d3dimm_loaded -and !$first.d3dimm_local) -or
            $first.format -ne $pixel -or $first.present_requested -ne $operation -or
            ($last.blts + $last.flips) -ne $last.frames -or ($operation -eq 'flip') -ne ($last.flips -gt 0) -or
            ($LegacyApi -eq 'dx7' -and ($first.device -ne 'd3d7_hal' -or $last.draws -lt $last.frames))) {
            throw 'Unexpected DirectDraw runtime, input format, draw or presentation counters.'
        }
    } elseif ($LegacyApi -in 'dx8','dx8.1') {
        if ($first.d3d8_sdk_version -ne @{dx8=120;'dx8.1'=220}[$LegacyApi] -or $first.d3d8_device_type -ne 'HAL') {
            throw 'Wrong Direct3D 8 SDK or device.'
        }
    } else {
        # grBufferSwap returns void. Count attempts only. Actual display is
        # attributed separately from the carrier trace and PresentMon.
        if ($first.glide_module -ne "$($LegacyApi)x.dll" -or $first.glide_boards -lt 1 -or
            $last.lfb_writes -ne $last.frames -or $last.swap_calls -ne $last.frames) {
            throw 'Missing Glide runtime, LFB upload or swap calls.'
        }
    }
}
