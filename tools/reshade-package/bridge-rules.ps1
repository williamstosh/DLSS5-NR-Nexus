# Source adaptations are applied only to fresh ReShade build inputs.
# Keep older lab hosts identifiable independently of the current production requirement.
function Assert-BridgeReShadeRules {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory)]$Receipt,
        [string]$SourceDirectory,
        [switch]$RequireBridge,
        [switch]$RequireVulkanMetadata,
        [switch]$RequireBridgeV3,
        [switch]$RequireBridgeV4,
        [switch]$RequireBridgeV5,
        [switch]$RequireBridgeV6
    )
    $compiler = if ($Receipt.PSObject.Properties['compatibility']) { $Receipt.compatibility }
    $hdr = if ($Receipt.PSObject.Properties['bridgeHdr']) { $Receipt.bridgeHdr }
    if (($RequireBridge -or $RequireVulkanMetadata -or $RequireBridgeV3 -or $RequireBridgeV4 -or $RequireBridgeV5 -or
        $RequireBridgeV6) -and (!$compiler -or !$hdr)) {
        throw 'This operation needs ReShade built with -BridgeSupport.'
    }
    if ($hdr -is [Collections.IDictionary]) { $hdr = [pscustomobject]$hdr }
    $version = 0
    if ($hdr) {
        if ($hdr.rule -cnotmatch '^bridge-hdr-metadata/([1-6])\z') { throw 'Unrecognized ReShade HDR bridge rule.' }
        $version = [int]$Matches[1]
    }
    $fullscreen = $version -ge 3
    if ($RequireBridgeV6 -and $version -ne 6) { throw 'This operation requires a ReShade bridge v6 build.' }
    if ($RequireBridgeV5 -and $version -ne 5) { throw 'This operation requires a ReShade bridge v5 build.' }
    if ($RequireBridgeV4 -and $version -ne 4) { throw 'This operation requires a ReShade bridge v4 build.' }
    if ($RequireBridgeV3 -and $version -ne 3) { throw 'This operation requires a ReShade bridge v3 build.' }
    if ($hdr -and $version -lt 4 -and $hdr.PSObject.Properties['wglFullscreen']) {
        throw 'Archived ReShade metadata cannot include v4 WGL fullscreen changes.'
    }
    if ($hdr -and !$fullscreen -and ($hdr.PSObject.Properties['fullscreen'] -or $hdr.PSObject.Properties['vulkanFullscreen'] -or
        $hdr.PSObject.Properties['metadataRule'])) {
        throw 'Archived ReShade metadata cannot include v3 fullscreen changes.'
    }
    if ($null -ne $compiler -and (
        $compiler.rule -cne 'd3d10-system-compiler/1' -or $compiler.file -cne 'source/hook_manager.cpp' -or
        $compiler.original -cne '926B0A0D376A9A985E0E809D68F670BBDE27041722AFC5573B413E13D9F89A83' -or
        $compiler.effective -cne '095A36604405F90F75536477EDA13181E31F00E420377232432495A9DB545CA7' -or
        ($SourceDirectory -and $compiler.effective -cne (Get-FileHash -LiteralPath (Join-Path $SourceDirectory $compiler.file)).Hash))) {
        throw 'ReShade D3D10 compatibility receipt does not match the reviewed source adaptation.'
    }
    if ($null -ne $hdr -and (!$compiler -or
        $hdr.file -cne 'source/dxgi/dxgi_swapchain.cpp' -or
        $hdr.beforeSha256 -cne 'B19C22715595B2F6063CFC78785441B1F94C1FFBFB16DF2EF81A00ED3247973E' -or
        $hdr.afterSha256 -cne '852EE2191BBC172A2ADB61B6E4A9467EC572249D04153DD753CDC998CD8BE1BF' -or
        ($SourceDirectory -and !$fullscreen -and $hdr.afterSha256 -cne (Get-FileHash -LiteralPath (Join-Path $SourceDirectory $hdr.file)).Hash))) {
        throw 'ReShade HDR bridge receipt does not match the reviewed source adaptation.'
    }
    if (!$hdr) { return }
    if ($hdr.rule -ceq 'bridge-hdr-metadata/1') {
        if ($SourceDirectory -or $RequireVulkanMetadata) {
            throw 'This archived bridge supports DXGI metadata only. Rebuild with -BridgeSupport for Vulkan HDR metadata.'
        }
        return
    }
    if ($hdr.vulkan.file -cne 'source/vulkan/vulkan.cpp' -or
        $hdr.vulkan.beforeSha256 -cne '7E6BCD7CDC3720CCE0E7E59B560BCF47025352E74FAC5DF92E1217E0C4865471' -or
        $hdr.vulkan.afterSha256 -cne '54038AC46460585F7470977A185AE347AFBF77C17BDB452C17FFECEC55535B01' -or
        $hdr.glad.file -cne 'deps/glad.vcxproj' -or
        $hdr.glad.beforeSha256 -cne 'C6A396282372B7892268E16470ED3A1C9010402DC90D924AE350E9A2A330612C' -or
        $hdr.glad.afterSha256 -cne 'F26C5875E13A80982D002793265F9B7AFFAF31F99CEDC31C5040A449E356D1F1' -or
        ($SourceDirectory -and !$fullscreen -and ($hdr.vulkan.afterSha256 -cne (Get-FileHash -LiteralPath (Join-Path $SourceDirectory $hdr.vulkan.file)).Hash -or
            $hdr.glad.afterSha256 -cne (Get-FileHash -LiteralPath (Join-Path $SourceDirectory $hdr.glad.file)).Hash))) {
        throw 'ReShade Vulkan HDR metadata receipt does not match the reviewed layer and GLAD adaptations.'
    }
    if ($fullscreen) { Assert-BridgeFullscreenRules $hdr $SourceDirectory }
    if ($version -ge 4) { Assert-BridgeWglFullscreenRules $hdr $SourceDirectory }
}

function New-BridgeReShadeReceipt {
    param(
        [Parameter(Mandatory)][string]$RunDirectory,
        [Parameter(Mandatory)][string]$Revision,
        [Parameter(Mandatory)]$Compatibility
    )
    $patch = @{ RunDirectory=$RunDirectory; Revision=$Revision }
    $source = Join-Path $RunDirectory 'source'
    $hdr = & (Join-Path $PSScriptRoot 'apply-bridge-hdr.ps1') @patch
    $build = [pscustomobject]@{ compatibility=$Compatibility; bridgeHdr=$hdr }
    # Verify the actual intermediate files before the next two steps replace them.
    Assert-BridgeReShadeRules -Receipt $build -SourceDirectory $source -RequireVulkanMetadata
    $hdr.metadataRule = $hdr.rule
    $hdr.fullscreen = & (Join-Path $PSScriptRoot 'apply-bridge-fullscreen.ps1') @patch
    $hdr.vulkanFullscreen = & (Join-Path $PSScriptRoot 'apply-bridge-vk-fullscreen.ps1') @patch
    $hdr.rule = 'bridge-hdr-metadata/6'
    # Verify the Direct3D and Vulkan outputs before the independent WGL pass.
    Assert-BridgeFullscreenRules $hdr $source
    $hdr.wglFullscreen = & (Join-Path $PSScriptRoot 'apply-bridge-wgl-fullscreen.ps1') @patch
    Assert-BridgeReShadeRules -Receipt $build -SourceDirectory $source -RequireBridgeV6
    return $hdr
}

function Assert-BridgeFullscreenRules($Hdr, [string]$SourceDirectory) {
    $vk = $Hdr.vulkanFullscreen
    $d3dRule = switch -CaseSensitive ($Hdr.rule) {
        'bridge-hdr-metadata/6' { 'bridge-fullscreen/3' }
        'bridge-hdr-metadata/5' { 'bridge-fullscreen/2' }
        default { 'bridge-fullscreen/1' }
    }
    $vkRules = if ($d3dRule -ceq 'bridge-fullscreen/3') { 'bridge-vulkan-fullscreen/1', 'bridge-vulkan-fullscreen/2' } else { 'bridge-vulkan-fullscreen/1' }
    if ($Hdr.metadataRule -cne 'bridge-hdr-metadata/2' -or $Hdr.fullscreen.rule -cne $d3dRule -or
        $vk.rule -cnotin $vkRules -or $vk.swapchain.file -cne 'source/vulkan/vulkan_hooks_swapchain.cpp' -or
        $vk.device.file -cne 'source/vulkan/vulkan_hooks_device.cpp' -or $vk.dispatch.file -cne $Hdr.vulkan.file -or
        $vk.glad.file -cne $Hdr.glad.file) {
        throw 'Unexpected ReShade bridge fullscreen rule or file mapping.'
    }
    # The three repeated inputs must start at the verified HDR output, not the archive.
    $expected = @{
        'source/dxgi/dxgi.cpp' = @('05A9D7DD85C572DF28DBC5F9492887E6B0EED726BFC415504F5B53C69B50B3AB',
            '6C2A41815E9F6814272E2AF5F805DF3F5DFEEA10EC090445553C3078E1EDAF13')
        'source/dxgi/dxgi_swapchain.cpp' = @($Hdr.afterSha256,
            '9AFB4EA0CE1E4063C7EE9FC6BCC92DD998322A84DFD89358A72F945AC4589FB0')
        'source/dxgi/dxgi_swapchain.hpp' = @('031A53F0E9A25AEE204E5D280EDB823254D09F69496C3C3200D4C7CF72F1FB92',
            'A52F9F249684092510E6BE353354C79840D7FBD5ED6289A59FF58F60D3C93933')
        'source/d3d9/d3d9.cpp' = @('4F027A62AFC5A30893B1D7759016C5CA51CEC349085625EDD867FC32AFD10746',
            '3AA5AF8425F3051DBF67A7D050AA21D75B7E492715D976A798C5462D542D7DD5')
        'source/d3d9/d3d9_device.cpp' = @('68307B65AE5B0E47AFC660AE1579410469F8DA356F1F632F9FFCFF678649F132',
            '0328845431BC5A5D2A547555BB09E60139969469FB80059D43CECAB5911102A8')
        'source/d3d9/d3d9_swapchain.cpp' = @('1FAA0ABF3CE406BB6F002403A771429841C44CC8BB5D037FC5C3EC9C85B0B6E7',
            'BABC3361FA79037097977D5FB3E7A5BAB39B1CFA3274E5386C6F299123D30D63')
        'source/d3d9/d3d9_swapchain.hpp' = @('0F4E8D9676B5C2FB940EA3CF816F3DA3E08CDA11F6727842ED7BC63B12BF99BE',
            '5B418815AE107DE97C4548337356FCA67ED2C56D3F8508B4F70218BA71614B48')
        'source/nexus_virtual_fullscreen.hpp' = @($null,
            '86A965090C9FA8B6C9E7497A30167E99E9EA3E626D7B3F5CBA877DF8661FBE91')
        'source/vulkan/vulkan.cpp' = @($Hdr.vulkan.afterSha256,
            'A199A12D6D376149E22082293A2BA336265F8F8ED84D50710E20AFAA2FDA4FFB')
        'deps/glad.vcxproj' = @($Hdr.glad.afterSha256,
            '7E715A65B1ECF247A5EA9F5B06BAB0075C4C41BD666D87EA5DA735545D0BBE13')
        'source/vulkan/vulkan_hooks_device.cpp' = @('DB51A548F9D6277F29D53416F216E295EF78C36F574187EBEB9F99FC78F4E980',
            '6773587A042057FF263780B382C3BBEC2E32DC19FE40AB656BC18846076064EB')
        'source/vulkan/vulkan_hooks_swapchain.cpp' = @('97569D099E094AB71DB596B0F1946FC881DE99E138F31C07BF1EC4D9DA056B7F',
            '073FB2E16E8DEDC85812FB0294BF1DD1ACD792E22107E7BB1E7AA235CEB2DB7C')
    }
    if ($d3dRule -ceq 'bridge-fullscreen/2') {
        $expected['source/d3d9/d3d9.cpp'][1] = '9FD62117CA03D307B1FA4769D7ECCD4C07CEB900E3B8D0B00B23A5D1CE705BB8'
    } elseif ($d3dRule -ceq 'bridge-fullscreen/3') {
        # v6 embeds the complete fullscreen header. Its standalone WSI branches
        # compile out of ReShade. Preserve the original archived digest as well.
        $sharedHeader = '1F26F48A5F1B843CD1D6214DC48FBBCB065A5024238BC9337A54E597F1321ADC'
        if ($vk.rule -ceq 'bridge-vulkan-fullscreen/2') {
            $expected['source/vulkan/vulkan.cpp'][1] = '41CA0D4BB62C977C943D5D07B3AC69AF84A7A5E71E4E3944A222672B5A165D59'
            $expected['source/vulkan/vulkan_hooks_device.cpp'][1] = '055F34F67B92102E16F2BA488F938AD114571A755C2E7C9157A7C65E028AE6F8'
            $expected['source/vulkan/vulkan_hooks_swapchain.cpp'][1] = 'EABBC37F85B02965616F8D949595E095E5B279872B90EA7A82D04497C8156611'
        } elseif ($vk.dispatch.afterSha256 -ceq $sharedHeader) {
            $expected['source/vulkan/vulkan.cpp'][1] = $sharedHeader
            $expected['source/vulkan/vulkan_hooks_device.cpp'][1] = '435BAB1BF940F69A0A7E01CF49B663AFC1F4ABD174D837A410F11350095EE18F'
            $expected['source/vulkan/vulkan_hooks_swapchain.cpp'][1] = '6BAC11667ED508C86FE20F673D36A4AA92E20F9B10D74D91DA4E36755C851F27'
        }
        $expected['source/dxgi/dxgi.cpp'][1] = '175E489B9B7FE117A59AE742067266B2385A9FC4AE346001847A0D2208D019D9'
        $expected['source/dxgi/dxgi_swapchain.cpp'][1] = 'D2728B4F7E16A116868E6379EEEC7E618A89E20CEF120FB720AD4EC722CD201B'
        $expected['source/dxgi/dxgi_swapchain.hpp'][1] = 'E26C322CC9E2D4605103EA4C8452CAEB4F6F10B36ADEC0604842BC74363A6792'
        $expected['source/d3d9/d3d9.cpp'][1] = '6AAC9D238DF65BA2C4F79DBA949CBCF8D536FB13E1CB01B81D18DE0E4A7FD895'
        $expected['source/d3d9/d3d9_device.cpp'][1] = '14FE552C918FC9F164B81C8DB0187D9E7232FFD879BAFEB08C4A86CA0383E3E5'
        $expected['source/d3d9/d3d9_swapchain.cpp'][1] = 'A75F8769FF18F12B30D22788B4EFEBA9AE717F949D92C1B47A8199B10200B286'
        $expected['source/d3d9/d3d9_swapchain.hpp'][1] = 'E641E4760430F579E017359B3DEBC676B234FC5BAE7EF1628A5125EFD3DA109A'
        $expected['source/nexus_virtual_fullscreen.hpp'][1] = '796747F94CA8A1B40A0885968EA6BEDA70340A94EDF9CD86511272202D23B42C'
    }
    $files = @($Hdr.fullscreen.files) + @($vk.dispatch, $vk.glad, $vk.device, $vk.swapchain)
    Assert-BridgeFullscreenFiles $files $expected $SourceDirectory
}

function Assert-BridgeWglFullscreenRules($Hdr, [string]$SourceDirectory) {
    $allowed = switch -CaseSensitive ($Hdr.rule) {
        'bridge-hdr-metadata/4' { 'bridge-wgl-fullscreen/1' }
        'bridge-hdr-metadata/5' { 'bridge-wgl-fullscreen/2' }
        'bridge-hdr-metadata/6' { 'bridge-wgl-fullscreen/3', 'bridge-wgl-fullscreen/4', 'bridge-wgl-fullscreen/5' }
        default { throw 'Unrecognized WGL fullscreen version.' }
    }
    if (!$Hdr.PSObject.Properties['wglFullscreen'] -or !$Hdr.wglFullscreen -or
        $Hdr.wglFullscreen.rule -cnotin $allowed) {
        throw 'Missing or unexpected WGL fullscreen rule.'
    }
    $wglRule = $Hdr.wglFullscreen.rule
    $expected = @{
        'source/addon.cpp' = @('4AEE16F6255684428BFBBEAF00FFCBAAB50A80B59CA4745EAF265D6371A823F6',
            '8AD713CC861E06F131994087CCF351D1D93713DAE7A49B4E7D7FC0B6AE348239')
        'source/dll_main.cpp' = @('D90628F7AF89A036E97B70EE9D85B2510A2618981AF8ECE5529C3C4E9C3F875B',
            '75093FC340ED8FD34CD17E578A975D233F58088F39FE6271CD822C057E2E315E')
        'source/nexus_wgl_fullscreen.hpp' = @($null,
            'A2F886FCA9CF77AA2AC8CE390C3DBE743A79A2DEDD9AE8E3C3DB9D9CCDE1727D')
    }
    if ($wglRule -ceq 'bridge-wgl-fullscreen/2') {
        $expected['source/nexus_wgl_fullscreen.hpp'][1] = 'C6C843FBE6F368131EB9C3ED04ADA65B0C034763A159D88917BC24B86FBB92FB'
    } elseif ($wglRule -cin 'bridge-wgl-fullscreen/3','bridge-wgl-fullscreen/4','bridge-wgl-fullscreen/5') {
        $expected['source/dll_main.cpp'][1] = 'F9BF080B52ED5410899202CFFF2A34FBACD9C80F7F841B8E2F294426EA421545'
        $expected['source/nexus_wgl_fullscreen.hpp'][1] = if ($wglRule -ceq 'bridge-wgl-fullscreen/3') {
            '492A4431EC97E90C28CF2C459C5F6F23EE697E75858FCB682B921EC128AE8DFA'
        } else {
            '817CA51C017CD69127732C39789BBAE455124678AAC7D03F762B3998F652DA9C'
        }
        $expected['source/opengl/opengl_hooks_wgl.cpp'] = @('8555A67F3FE3AC99A790D898754F83C69E20E26703D67942784BFCA203350113',
            'B64A74F3A194AEC033C25C87A3D087E968171B89513E844AF8F3AC2EAB84610B')
        $expected['source/nexus_wgl_swap.hpp'] = @($null,
            'E0DFD7046473735BC94B1376D2F4284C8CFA172F6FB3593912D7890C165A0A97')
        if ($wglRule -cin 'bridge-wgl-fullscreen/4','bridge-wgl-fullscreen/5') {
            $expected['source/opengl/opengl_hooks_wgl.cpp'][1] = '350C15C18D581690AFAE9FBA1F49C30EF3FEB6E5FEAA1C02CEF61F9E2288A556'
            $expected['source/nexus_wgl_swap.hpp'][1] = '38DA85E1BA7BC81C74AD2F2D86A501F565E3121BEEE4AB80F5DB91250306749F'
        }
        if ($wglRule -ceq 'bridge-wgl-fullscreen/5') {
            $expected['source/opengl/opengl_hooks_wgl.cpp'][1] = '1FE5548DE41A1ED84053DFECA3E6C2700EDAE5EFB380B8AC47FBFB1A03E918CF'
            $expected['source/nexus_wgl_fullscreen.hpp'][1] = 'BEA9B9B1F9BD5C0EDE6B44AACACD380445F8ED4C540DBEEEC1A99E962EE21721'
        }
    }
    Assert-BridgeFullscreenFiles $Hdr.wglFullscreen.files $expected $SourceDirectory
}

function Assert-BridgeFullscreenFiles($Files, $Expected, [string]$SourceDirectory) {
    foreach ($file in $files) {
        $hashes = $expected[$file.file]
        if (!$hashes -or $file.file -cnotin $expected.Keys -or $hashes[0] -cne $file.beforeSha256 -or
            $hashes[1] -cne $file.afterSha256 -or
            ($SourceDirectory -and (Get-FileHash -LiteralPath (Join-Path $SourceDirectory $file.file)).Hash -cne $hashes[1])) {
            throw "ReShade bridge fullscreen change differs from the reviewed source: $($file.file)"
        }
        $expected.Remove($file.file)
    }
    if ($expected.Count) { throw 'Incomplete ReShade bridge fullscreen file set.' }
}

function Get-BridgeV6Exports {
    'ReShadeNexusSetFullscreenPolicyV1', 'ReShadeNexusSelectFullscreenV1', 'ReShadeNexusDelegateWglSwap'
}

function Get-BridgeFullscreenExports([string]$Rule) {
    'ReShadeNexusVirtualFullscreenV1', 'ReShadeNexusReadVirtualFullscreenV1'
    if ($Rule -ceq 'bridge-hdr-metadata/6') { Get-BridgeV6Exports }
}

function Assert-BridgeReShadeFullscreenImage {
    param(
        [Parameter(Mandatory)][byte[]]$Bytes,
        [Parameter(Mandatory)][ValidateSet('bridge-hdr-metadata/3','bridge-hdr-metadata/4','bridge-hdr-metadata/5','bridge-hdr-metadata/6', IgnoreCase = $false)][string]$Rule
    )
    # Inspect raw PE data without loading a game proxy into the packaging process.
    $pe = [Reflection.PortableExecutable.PEReader]::new([IO.MemoryStream]::new($Bytes, $false))
    try {
        $directory = $pe.PEHeaders.PEHeader.ExportTableDirectory
        $table = $pe.GetSectionData($directory.RelativeVirtualAddress).GetReader(0, 40)
        $table.Offset = 20
        $functions = $table.ReadInt32()
        $count = $table.ReadInt32()
        $entries = $pe.GetSectionData($table.ReadInt32()).GetReader(0, 4*$functions)
        $names = $pe.GetSectionData($table.ReadInt32()).GetReader(0, 4*$count)
        $ordinals = $pe.GetSectionData($table.ReadInt32()).GetReader(0, 2*$count)
        $required = Get-BridgeFullscreenExports -Rule $Rule
        $v6Exports = Get-BridgeV6Exports
        for ($i = 0; $i -lt $count; $i++) {
            $name = $pe.GetSectionData($names.ReadInt32()).GetReader()
            $index = $ordinals.ReadUInt16()
            $symbol = $name.ReadUTF8($name.IndexOf(0))
            if ($symbol -cin $v6Exports -and $Rule -cne 'bridge-hdr-metadata/6') {
                throw "ReShade bridge v6 export does not match ${Rule}: $symbol"
            }
            if ($symbol -cnotin $required) { continue }
            $entries.Offset = 4*$index
            $target = $entries.ReadInt32()
            if (!$target -or ($target -ge $directory.RelativeVirtualAddress -and
                $target -lt $directory.RelativeVirtualAddress + $directory.Size) -or !$pe.GetSectionData($target).Length) {
                throw "ReShade bridge export missing or forwarded: $symbol"
            }
            $required = @($required | Where-Object { $_ -cne $symbol })
        }
        if ($required.Count) { throw "Missing ReShade bridge exports for ${Rule}: $required" }
        $section = $pe.GetSectionData('.rdata')
        $data = [Text.Encoding]::Latin1.GetString($section.GetReader().ReadBytes($section.Length))
        if (!$data.Contains('NR-VK-FSE/1 create')) {
            throw 'Missing ReShade bridge Vulkan fullscreen implementation marker.'
        }
        if ($data.Contains('NR-WGL-FSE/1 policy=') -ne ($Rule -ceq 'bridge-hdr-metadata/4') -or
            $data.Contains('NR-WGL-FSE/2 policy=') -ne ($Rule -cin 'bridge-hdr-metadata/5','bridge-hdr-metadata/6') -or
            $data.Contains('NR-DXVK-FSE/1 policy=') -ne ($Rule -ceq 'bridge-hdr-metadata/6') -or
            $data.Contains('NR-WGL-PFD/1') -ne ($Rule -ceq 'bridge-hdr-metadata/6')) {
            throw "ReShade bridge WGL fullscreen implementation marker does not match $Rule."
        }
        if ($data.Contains('NR-D3D9-EX/2') -ne ($Rule -cin 'bridge-hdr-metadata/5','bridge-hdr-metadata/6')) {
            throw "ReShade bridge D3D9Ex implementation marker does not match $Rule."
        }
    } finally { $pe.Dispose() }
}
