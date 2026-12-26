# Apply only to a fresh pinned ReShade extraction, after apply-bridge-hdr.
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

$receipt = [ordered]@{rule='bridge-vulkan-fullscreen/1'}
function Read-VkFullscreenInput([string]$Name, [string]$Relative, [string]$Expected) {
    $file = Get-Item -LiteralPath (Join-Path $run.FullName "source/$Relative")
    $item = $file
    while ($null -ne $item) {
        if (($item.Attributes -band [IO.FileAttributes]::ReparsePoint) -or $item.LinkType) {
            throw 'The ReShade staging input must be an independent writable source.'
        }
        $item = if ($item -is [IO.FileInfo]) { $item.Directory } else { $item.Parent }
    }
    if ((Get-FileHash -LiteralPath $file.FullName).Hash -cne $Expected) {
        throw "Review the Vulkan fullscreen adaptation against this ReShade source: $Relative"
    }
    $receipt[$Name] = [ordered]@{file=$Relative;beforeSha256=$Expected}
    [IO.File]::ReadAllText($file.FullName)
}
function Edit-VkFullscreenInput([string]$Text, [string]$Anchor, [string]$Replacement, [int]$Count = 1) {
    if ([regex]::Matches($Text, [regex]::Escape($Anchor)).Count -ne $Count) {
        throw "Unexpected ReShade Vulkan fullscreen anchor: $Anchor"
    }
    $Text.Replace($Anchor, $Replacement.Replace("`r`n","`n"))
}

$swapchain = Read-VkFullscreenInput 'swapchain' 'source/vulkan/vulkan_hooks_swapchain.cpp' '97569D099E094AB71DB596B0F1946FC881DE99E138F31C07BF1EC4D9DA056B7F'
$device = Read-VkFullscreenInput 'device' 'source/vulkan/vulkan_hooks_device.cpp' 'DB51A548F9D6277F29D53416F216E295EF78C36F574187EBEB9F99FC78F4E980'
$dispatch = Read-VkFullscreenInput 'dispatch' 'source/vulkan/vulkan.cpp' '54038AC46460585F7470977A185AE347AFBF77C17BDB452C17FFECEC55535B01'
$glad = Read-VkFullscreenInput 'glad' 'deps/glad.vcxproj' 'F26C5875E13A80982D002793265F9B7AFFAF31F99CEDC31C5040A449E356D1F1'

# This only generates declarations for a prerequisite of the app-enabled
# extension. Do not request new features or change the game's enabled list.
$glad = Edit-VkFullscreenInput $glad 'VK_KHR_get_memory_requirements2;' 'VK_KHR_get_memory_requirements2;VK_KHR_get_surface_capabilities2;VK_KHR_surface_maintenance1;'
$contract = [IO.File]::ReadAllText((Join-Path $PSScriptRoot '../../bridge/vk_fullscreen.hpp')).Replace('#pragma once','')
$shared = @"
#if RESHADE_ADDON && VK_EXT_full_screen_exclusive && defined(_WIN32) && !defined(RESHADE_TEST_APPLICATION)
#define NR_NEXUS_VK_FULLSCREEN_LAYER 1
$contract
using nr_vk_fullscreen = renodx::addons::dlss5::bridge::VulkanFullscreen;
#endif
"@
$anchor = '#include "vulkan_impl_device.hpp"'
$device = Edit-VkFullscreenInput $device $anchor ($anchor + "`n" + $shared)
$swapchain = Edit-VkFullscreenInput $swapchain $anchor ($anchor + "`n" + $shared)
$dispatch = Edit-VkFullscreenInput $dispatch $anchor ($anchor + "`n" + $shared)

$anchor = 'reshade::invoke_addon_event<reshade::addon_event::init_device>(device_impl);'
$init = @'
#ifdef NR_NEXUS_VK_FULLSCREEN_LAYER
	nr_vk_fullscreen::InitDevice(device_impl, *pCreateInfo,
		vk.AcquireFullScreenExclusiveModeEXT != nullptr && vk.ReleaseFullScreenExclusiveModeEXT != nullptr);
#endif
'@
$device = Edit-VkFullscreenInput $device $anchor ($init + "`n`t" + $anchor)
$anchor = 'reshade::invoke_addon_event<reshade::addon_event::destroy_device>(device_impl);'
$destroy = @'
#ifdef NR_NEXUS_VK_FULLSCREEN_LAYER
	nr_vk_fullscreen::DestroyDevice(device_impl);
#endif
'@
$device = Edit-VkFullscreenInput $device $anchor ($anchor + "`n" + $destroy)

$anchor = 'dump_and_modify_swapchain_desc(create_info, hwnd);'
$prepare = @'
#ifdef NR_NEXUS_VK_FULLSCREEN_LAYER
	nr_vk_fullscreen::Request nr_request;
	const auto nr_mode = nr_vk_fullscreen::Mode(device_impl, hwnd);
	nr_request.Prepare(create_info, nr_mode);
#endif
'@
$swapchain = Edit-VkFullscreenInput $swapchain $anchor ($prepare + "`n`t" + $anchor)
$swapchain = Edit-VkFullscreenInput $swapchain 'pCreateInfo->pNext, VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO' 'create_info.pNext, VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO'
$anchor = 'reshade::vulkan::object_data<VK_OBJECT_TYPE_SWAPCHAIN_KHR> *swapchain_impl = nullptr;'
$apply = @'
#ifdef NR_NEXUS_VK_FULLSCREEN_LAYER
	nr_request.Apply(vk, device_impl->_physical_device, device, create_info);
	if (nr_mode)
		reshade::log::message(reshade::log::level::info,
			"NR-VK-FSE/1 create hwnd=%p policy=%u known=%u requested=%u submitted=%u override=%u present=%u",
			hwnd, nr_mode, unsigned(nr_request.known), nr_request.status.requested, nr_request.status.effective,
			unsigned(nr_request.status.applied), unsigned(create_info.presentMode));
#endif
'@
$swapchain = Edit-VkFullscreenInput $swapchain $anchor ($apply + "`n`t" + $anchor)
$anchor = 'reshade::invoke_addon_event<reshade::addon_event::init_swapchain>(swapchain_impl, false);'
$init = @'
#ifdef NR_NEXUS_VK_FULLSCREEN_LAYER
	swapchain_impl->hmonitor = nullptr;
	nr_vk_fullscreen::Init(swapchain_impl, nr_request.status);
#endif
'@
$swapchain = Edit-VkFullscreenInput $swapchain $anchor ($init + "`n`t" + $anchor)
$anchor = 'reshade::invoke_addon_event<reshade::addon_event::destroy_swapchain>(swapchain_impl, false);'
$destroy = @'
#ifdef NR_NEXUS_VK_FULLSCREEN_LAYER
		nr_vk_fullscreen::Destroy(swapchain_impl);
#endif
'@
$swapchain = Edit-VkFullscreenInput $swapchain $anchor ($anchor + "`n" + $destroy) 2

# Preserve per-swapchain results. A batch-level loss without pResults
# invalidates confidence in the acquisition state of the entire batch.
$anchor = 'if (result >= VK_SUCCESS && reshade::has_addon_event<reshade::addon_event::finish_present>())'
$lost = @'
#ifdef NR_NEXUS_VK_FULLSCREEN_LAYER
	if (result == VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT ||
		(present_info.pResults && (result == VK_ERROR_SURFACE_LOST_KHR || result == VK_ERROR_OUT_OF_DATE_KHR)))
	{
		for (uint32_t i = 0; i < present_info.swapchainCount; ++i)
		{
			const auto status = present_info.pResults ? present_info.pResults[i] : result;
			if (status == VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT)
				nr_vk_fullscreen::Lost(device_impl->get_private_data_for_object<VK_OBJECT_TYPE_SWAPCHAIN_KHR, true>(present_info.pSwapchains[i]), status);
		}
	}
#endif
'@
$swapchain = Edit-VkFullscreenInput $swapchain $anchor ($lost + "`n`t" + $anchor)
foreach ($call in 'Acquire','Release') {
    $acquire = if ($call -eq 'Acquire') { 'true' } else { 'false' }
    $entry = "VkResult VKAPI_CALL vk${call}FullScreenExclusiveModeEXT(VkDevice device, VkSwapchainKHR swapchain)"
    $start = $swapchain.IndexOf($entry, [StringComparison]::Ordinal)
    if ($start -lt 0) { throw "Missing $entry" }
    $stop = $swapchain.IndexOf("`n}", $start, [StringComparison]::Ordinal)
    $body = $swapchain.Substring($start, $stop - $start)
    $patch = @"
#ifdef NR_NEXUS_VK_FULLSCREEN_LAYER
	auto *const nr_chain = device_impl->get_private_data_for_object<VK_OBJECT_TYPE_SWAPCHAIN_KHR, true>(swapchain);
	if ($acquire && nr_chain && nr_vk_fullscreen::Block(nr_chain))
	{
		if (nr_vk_fullscreen::Record(nr_chain, true, VK_ERROR_INITIALIZATION_FAILED, true))
			reshade::log::message(reshade::log::level::info, "NR-VK-FSE/1 acquire declined chain=%p result=%d", swapchain, int(VK_ERROR_INITIALIZATION_FAILED));
		return VK_ERROR_INITIALIZATION_FAILED;
	}
#endif
"@
    $updated = Edit-VkFullscreenInput $body '#if RESHADE_ADDON' ($patch + "`n#if RESHADE_ADDON")
    $patch = @"
const auto nr_result = trampoline(device, swapchain);
#ifdef NR_NEXUS_VK_FULLSCREEN_LAYER
	if (nr_chain && nr_vk_fullscreen::Record(nr_chain, $acquire, nr_result, false) && nr_vk_fullscreen::Mode(device_impl, nr_chain->_hwnd))
		reshade::log::message(reshade::log::level::info, "NR-VK-FSE/1 native $call chain=%p result=%d", swapchain, int(nr_result));
#endif
	return nr_result;
"@
    $updated = Edit-VkFullscreenInput $updated 'return trampoline(device, swapchain);' $patch
    $swapchain = Edit-VkFullscreenInput $swapchain $body $updated
}

# Record mode loss returned by image acquisition as well as presentation.
# Keep loader lookup semantics: never manufacture an unavailable entry point.
$anchor = 'PFN_vkVoidFunction VKAPI_CALL vkGetDeviceProcAddr(VkDevice device, const char *pName)'
$wrappers = @'
#ifdef NR_NEXUS_VK_FULLSCREEN_LAYER
static VkResult VKAPI_CALL nr_acquire_next_image(VkDevice device, VkSwapchainKHR chain, uint64_t timeout,
	VkSemaphore semaphore, VkFence fence, uint32_t *index)
{
	const auto impl = g_vulkan_devices.at(dispatch_key_from_handle(device));
	const auto result = impl->_dispatch_table.AcquireNextImageKHR(device, chain, timeout, semaphore, fence, index);
	if (result == VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT)
		nr_vk_fullscreen::Lost(impl->get_private_data_for_object<VK_OBJECT_TYPE_SWAPCHAIN_KHR, true>(chain), result);
	return result;
}
static VkResult VKAPI_CALL nr_acquire_next_image2(VkDevice device, const VkAcquireNextImageInfoKHR *info, uint32_t *index)
{
	const auto impl = g_vulkan_devices.at(dispatch_key_from_handle(device));
	const auto result = impl->_dispatch_table.AcquireNextImage2KHR(device, info, index);
	if (result == VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT)
		nr_vk_fullscreen::Lost(impl->get_private_data_for_object<VK_OBJECT_TYPE_SWAPCHAIN_KHR, true>(info->swapchain), result);
	return result;
}
#endif
'@
$dispatch = Edit-VkFullscreenInput $dispatch $anchor ($wrappers + "`n`n" + $anchor)
$lookup = @'
#ifdef NR_NEXUS_VK_FULLSCREEN_LAYER
	if (original != nullptr && std::strcmp(pName, "vkAcquireNextImageKHR") == 0)
		return reinterpret_cast<PFN_vkVoidFunction>(nr_acquire_next_image);
	if (original != nullptr && std::strcmp(pName, "vkAcquireNextImage2KHR") == 0)
		return reinterpret_cast<PFN_vkVoidFunction>(nr_acquire_next_image2);
#endif
'@
$dispatch = Edit-VkFullscreenInput $dispatch 'return original;' ($lookup + "`n`treturn original;") 2
$anchor = 'const auto original = trampoline(instance, pName);'
$extension = @'
#ifdef NR_NEXUS_VK_FULLSCREEN_LAYER
	if (original != nullptr && std::strcmp(pName, "vkAcquireFullScreenExclusiveModeEXT") == 0)
		return reinterpret_cast<PFN_vkVoidFunction>(vkAcquireFullScreenExclusiveModeEXT);
	if (original != nullptr && std::strcmp(pName, "vkReleaseFullScreenExclusiveModeEXT") == 0)
		return reinterpret_cast<PFN_vkVoidFunction>(vkReleaseFullScreenExclusiveModeEXT);
#endif
'@
$dispatch = Edit-VkFullscreenInput $dispatch $anchor ($anchor + "`n" + $extension)

foreach ($name in 'device','swapchain','dispatch','glad') {
    $record = $receipt[$name]
    $path = Join-Path $run.FullName "source/$($record.file)"
    [IO.File]::WriteAllText($path, (Get-Variable -Name $name -ValueOnly), [Text.UTF8Encoding]::new($false))
    $record.afterSha256 = (Get-FileHash -LiteralPath $path).Hash
}
$receipt
