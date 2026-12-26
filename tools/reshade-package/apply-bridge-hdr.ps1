# Apply only to a fresh, separately extracted input of setup-bundled-reshade.ps1.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$RunDirectory,
    [Parameter(Mandatory)][string]$Revision
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$run = Get-Item -LiteralPath $RunDirectory
if ($Revision -cne '564c6c1b0c5fe5861ce3adc3ce8573ef9ecd492a' -or !$run.PSIsContainer -or
    $run.Name -notmatch '^\d{8}-\d{6}-\d{3}$' -or $run.Parent.Name -cne 'runs' -or
    (Test-Path -LiteralPath (Join-Path $run.FullName 'build-inputs.json'))) {
    throw 'Expected the fresh staging directory of the pinned ReShade build.'
}
function Get-BridgeHdrInput([string]$Relative, [string]$Expected) {
    $file = Get-Item -LiteralPath (Join-Path $run.FullName "source/$Relative")
    $item = $file
    while ($null -ne $item) {
        if (($item.Attributes -band [IO.FileAttributes]::ReparsePoint) -or $item.LinkType) {
            throw 'The ReShade staging input must be an independent writable source.'
        }
        $item = if ($item -is [IO.FileInfo]) { $item.Directory } else { $item.Parent }
    }
    if ((Get-FileHash -LiteralPath $file.FullName).Hash -cne $Expected) {
        throw "Review the bridge HDR metadata adaptation against this ReShade source: $Relative"
    }
    return [ordered]@{ file = $Relative; beforeSha256 = $Expected }
}
function Set-BridgeHdrInput($Record, [string]$Text) {
    $path = Join-Path $run.FullName "source/$($Record.file)"
    [IO.File]::WriteAllText($path, $Text, [Text.UTF8Encoding]::new($false))
    $Record.afterSha256 = (Get-FileHash -LiteralPath $path).Hash
}
function Edit-BridgeHdrInput([string]$Text, [string]$Anchor, [string]$Replacement) {
    if ([regex]::Matches($Text, [regex]::Escape($Anchor)).Count -ne 1) {
        throw "Unexpected ReShade HDR anchor: $Anchor"
    }
    return $Text.Replace($Anchor, $Replacement.Replace("`r`n", "`n"))
}

$dxgi = Get-BridgeHdrInput 'source/dxgi/dxgi_swapchain.cpp' 'B19C22715595B2F6063CFC78785441B1F94C1FFBFB16DF2EF81A00ED3247973E'
$vk = Get-BridgeHdrInput 'source/vulkan/vulkan.cpp' '7E6BCD7CDC3720CCE0E7E59B560BCF47025352E74FAC5DF92E1217E0C4865471'
$glad = Get-BridgeHdrInput 'deps/glad.vcxproj' 'C6A396282372B7892268E16470ED3A1C9010402DC90D924AE350E9A2A330612C'
$source = [IO.File]::ReadAllText((Join-Path $run.FullName "source/$($dxgi.file)"))
$anchor = '#if 0'
$handler = @'
#if RESHADE_ADDON
	// NR Nexus bridge HDR metadata v1. Untagged swap chains retain upstream behavior.
	constexpr GUID role_key = { 0x36be0906, 0x3fa7, 0x4cc4, { 0xb0, 0xac, 0xcc, 0xf1, 0x11, 0x7d, 0x57, 0xbc } };
	constexpr GUID frame_key = { 0xf81f427c, 0x0ca2, 0x4011, { 0xbc, 0xfb, 0xaa, 0x46, 0x88, 0x19, 0xd9, 0x4b } };
	UINT role = 0, bytes = sizeof(role);
	if (_orig->GetPrivateData(role_key, &bytes, &role) == S_OK && bytes == sizeof(role))
	{
		if (role == 0x4e520101) // Source: retain the request for this chain, not a borrowed pointer.
		{
			struct { UINT kind; DXGI_HDR_METADATA_HDR10 value; } snapshot = {};
			static_assert(sizeof(snapshot) == 32);
			if (Type == DXGI_HDR_METADATA_TYPE_HDR10 && Size == sizeof(snapshot.value) && pMetaData != nullptr)
			{
				snapshot.kind = 2;
				CopyMemory(&snapshot.value, pMetaData, sizeof(snapshot.value));
			}
			else if (Type == DXGI_HDR_METADATA_TYPE_NONE && Size == 0)
				snapshot.kind = 1;
			if (FAILED(_orig->SetPrivateData(frame_key, sizeof(snapshot), &snapshot)))
				_orig->SetPrivateData(frame_key, 0, nullptr);
		}
		else if (role == 0x4e520102) // Carrier: acknowledge only an actual owner call.
		{
			com_ptr<IDXGISwapChain4> target;
			if (const HRESULT hr = _orig->QueryInterface(&target); FAILED(hr))
				return hr;
			if (const HRESULT hr = target->SetHDRMetaData(Type, Size, pMetaData); hr != S_OK)
				return hr;
			role = 0x4e520103;
			return _orig->SetPrivateData(role_key, sizeof(role), &role);
		}
	}
#endif
'@
$patched = Edit-BridgeHdrInput $source $anchor ($handler + "`n" + $anchor)

# Extend GLAD's declarations only. Never request an additional extension on
# the game's VkDevice or advertise a function absent from the next layer.
$project = [IO.File]::ReadAllText((Join-Path $run.FullName "source/$($glad.file)"))
$project = Edit-BridgeHdrInput $project 'VK_EXT_host_query_reset;' 'VK_EXT_hdr_metadata;VK_EXT_host_query_reset;'
$vulkan = [IO.File]::ReadAllText((Join-Path $run.FullName "source/$($vk.file)"))
$entry = 'PFN_vkVoidFunction VKAPI_CALL vkGetDeviceProcAddr(VkDevice device, const char *pName)'
$wrapper = @'
#if RESHADE_ADDON && VK_EXT_hdr_metadata && !defined(RESHADE_TEST_APPLICATION)
#include "vulkan_impl_swapchain.hpp"

static void VKAPI_CALL bridge_SetHdrMetadataEXT(VkDevice device, uint32_t count, const VkSwapchainKHR *chains, const VkHdrMetadataEXT *metadata)
{
	const auto impl = g_vulkan_devices.at(dispatch_key_from_handle(device));
	const auto next = reinterpret_cast<PFN_vkSetHdrMetadataEXT>(impl->_dispatch_table.GetDeviceProcAddr(device, "vkSetHdrMetadataEXT"));
	if (next == nullptr)
		return;
	next(device, count, chains, metadata);
	if (impl->_dispatch_table.GetPrivateData == nullptr || chains == nullptr || metadata == nullptr)
		return;

	// The add-on owns one process-local VkHdrMetadataEXT per PQ swapchain.
	// Vulkan externally synchronizes the members of this swapchain array.
	constexpr GUID key = { 0x63c61e88, 0x418a, 0x4a5a, { 0x8f, 0x0f, 0xff, 0x36, 0x7f, 0x77, 0x70, 0x5f } };
	static_assert(sizeof(VkHdrMetadataEXT) == (sizeof(void *) == 8 ? 64 : 56));
	for (uint32_t i = 0; i < count; ++i)
	{
		const auto chain = impl->get_private_data_for_object<VK_OBJECT_TYPE_SWAPCHAIN_KHR, true>(chains[i]);
		if (chain == nullptr || chain->_orig != chains[i] || chain->_create_info.imageColorSpace != VK_COLOR_SPACE_HDR10_ST2084_EXT)
			continue;
		uint64_t slot = 0;
		chain->get_private_data(reinterpret_cast<const uint8_t *>(&key), &slot);
		if (slot != 0)
		{
			const VkHdrMetadataEXT snapshot = metadata[i].sType == VK_STRUCTURE_TYPE_HDR_METADATA_EXT && metadata[i].pNext == nullptr ?
				metadata[i] : VkHdrMetadataEXT{};
			std::memcpy(reinterpret_cast<void *>(static_cast<uintptr_t>(slot)), &snapshot, sizeof(snapshot));
		}
	}
}
#endif
'@
$vulkan = Edit-BridgeHdrInput $vulkan $entry ($wrapper + "`n`n" + $entry)
foreach ($handle in 'instance','device') {
    $lookup = "return trampoline($handle, pName);"
    $redirect = @"
const auto original = trampoline($handle, pName);
#if RESHADE_ADDON && VK_EXT_hdr_metadata && !defined(RESHADE_TEST_APPLICATION)
	if (original != nullptr && std::strcmp(pName, "vkSetHdrMetadataEXT") == 0)
		return reinterpret_cast<PFN_vkVoidFunction>(bridge_SetHdrMetadataEXT);
#endif
	return original;
"@
    $vulkan = Edit-BridgeHdrInput $vulkan $lookup $redirect
}

Set-BridgeHdrInput $dxgi $patched
Set-BridgeHdrInput $vk $vulkan
Set-BridgeHdrInput $glad $project
$dxgi.rule = 'bridge-hdr-metadata/2'
$dxgi.vulkan = $vk
$dxgi.glad = $glad
$dxgi
