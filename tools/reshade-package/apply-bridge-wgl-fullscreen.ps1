# ReShade 6.9.1. Only adapt an independent, freshly extracted source tree.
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
$root = Join-Path $run.FullName 'source/source'
$inputs = [ordered]@{
    'dll_main.cpp' = 'D90628F7AF89A036E97B70EE9D85B2510A2618981AF8ECE5529C3C4E9C3F875B'
    'addon.cpp' = '4AEE16F6255684428BFBBEAF00FFCBAAB50A80B59CA4745EAF265D6371A823F6'
    'opengl/opengl_hooks_wgl.cpp' = '8555A67F3FE3AC99A790D898754F83C69E20E26703D67942784BFCA203350113'
    'nexus_wgl_fullscreen.hpp' = $null
    'nexus_wgl_swap.hpp' = $null
}
$source = @{}
foreach ($name in $inputs.Keys) {
    $path = Join-Path $root $name
    if (!$inputs[$name]) {
        if (Test-Path -LiteralPath $path) { throw "Unexpected existing ReShade staging file: $name" }
        continue
    }
    $item = Get-Item -LiteralPath $path
    while ($null -ne $item) {
        if (($item.Attributes -band [IO.FileAttributes]::ReparsePoint) -or $item.LinkType) {
            throw 'The ReShade staging input must be an independent writable source.'
        }
        $item = if ($item -is [IO.FileInfo]) { $item.Directory } else { $item.Parent }
    }
    if ((Get-FileHash -LiteralPath $path).Hash -cne $inputs[$name]) {
        throw "Review the WGL fullscreen adaptation against this ReShade source: $name"
    }
    $source[$name] = [IO.File]::ReadAllText($path)
}
function Add-WglSource([string]$File, [string]$Anchor, [string]$Code) {
    if ([regex]::Matches($source[$File], [regex]::Escape($Anchor)).Count -ne 1) {
        throw "Unexpected ReShade WGL fullscreen anchor in $File - $Anchor"
    }
    $source[$File] = $source[$File].Replace($Anchor, $Anchor + "`n" + $Code.Replace("`r`n", "`n"))
}

$source['nexus_wgl_fullscreen.hpp'] = [IO.File]::ReadAllText((Join-Path $PSScriptRoot '../../bridge/wgl_fullscreen.hpp'))
$source['nexus_wgl_swap.hpp'] = [IO.File]::ReadAllText((Join-Path $PSScriptRoot '../../bridge/wgl_swap.hpp'))
Add-WglSource 'dll_main.cpp' '#include <delayimp.h> // Delay-load helpers' @'
#if RESHADE_ADDON >= 2 && !defined(RESHADE_TEST_APPLICATION)
#define NR_NEXUS_WGL_FULLSCREEN_HOST 1
#include "nexus_wgl_fullscreen.hpp"
#endif
'@
# This anchor is inside both the graphics and OpenGL gates. The existing
# g_exit_event is created only when this instance also has input hooks.
Add-WglSource 'dll_main.cpp' 'reshade::hooks::register_module(get_system_path() / L"opengl32.dll");' @'
#ifdef NR_NEXUS_WGL_FULLSCREEN_HOST
						if (is_opengl && g_exit_event && !streamline && !config.get("INSTALL", "HookDirectX"))
							renodx::addons::dlss5::bridge::wgl::Attach(config);
						else if (g_exit_event && !streamline && (_wcsicmp(module_name.c_str(), L"ReShade32") == 0 ||
							_wcsicmp(module_name.c_str(), L"ReShade64") == 0))
							renodx::addons::dlss5::bridge::wgl::AttachDxvk(config);
#endif
'@
$wgl = 'opengl/opengl_hooks_wgl.cpp'
Add-WglSource $wgl '#include <algorithm> // std::any_of, std::find_if' @'
#if RESHADE_ADDON >= 2 && !defined(RESHADE_TEST_APPLICATION)
#include "../nexus_wgl_swap.hpp"
#include "../nexus_wgl_fullscreen.hpp"
#define NR_NEXUS_WGL_DELEGATE 1
#ifdef _M_IX86
#pragma comment(linker, "/EXPORT:ReShadeNexusWglExclusiveV1=_ReShadeNexusWglExclusiveV1@4")
extern "C"
#else
extern "C" __declspec(dllexport)
#endif
BOOL WINAPI ReShadeNexusWglExclusiveV1(HWND window)
{
	return renodx::addons::dlss5::bridge::wgl::ReadExclusive(window);
}
#ifdef _M_IX86
#pragma comment(linker, "/EXPORT:ReShadeNexusDelegateWglSwap=_ReShadeNexusDelegateWglSwap@8")
extern "C"
#else
extern "C" __declspec(dllexport)
#endif
BOOL WINAPI ReShadeNexusDelegateWglSwap(const void *chain, HDC dc)
{
	return renodx::addons::dlss5::bridge::wgl::SwapScope::Delegate(chain, dc);
}
#endif
'@
# SetPixelFormat is too late to influence GDI's cached selection. Respect an
# explicit exchange request and retain the driver's complete original fallback.
$choose = 'const int format = reshade::hooks::call(wglChoosePixelFormat)(hdc, ppfd);'
$chooseArb = 'if (!reshade::hooks::call(wglChoosePixelFormatARB)(hdc, piAttribIList, pfAttribFList, nMaxFormats, piFormats, nNumFormats))'
foreach ($anchor in $choose, $chooseArb) {
    if ([regex]::Matches($source[$wgl], [regex]::Escape($anchor)).Count -ne 1) {
        throw "Expected one pixel format selection: $anchor"
    }
}
$source[$wgl] = $source[$wgl].Replace($choose, @'
int format = reshade::hooks::call(wglChoosePixelFormat)(hdc, ppfd);
#ifdef NR_NEXUS_WGL_DELEGATE
	if (format && renodx::addons::dlss5::bridge::wgl::PreferCopy())
	{
		const DWORD error = GetLastError();
		const int native_format = format;
		format = renodx::addons::dlss5::bridge::wgl::PreferredPixelFormat(format, ppfd,
			[hdc](int index, PIXELFORMATDESCRIPTOR *pfd) {
				return DescribePixelFormat(hdc, index, sizeof(*pfd), pfd);
			});
		reshade::log::message(reshade::log::level::info, "NR-WGL-PFD/1 GDI native=%d selected=%d", native_format, format);
		SetLastError(error);
	}
#endif
'@)
$source[$wgl] = $source[$wgl].Replace($chooseArb, @'
#ifdef NR_NEXUS_WGL_DELEGATE
	if (renodx::addons::dlss5::bridge::wgl::PreferCopy() &&
		renodx::addons::dlss5::bridge::wgl::ChooseCopy(piAttribIList, pfAttribFList, nMaxFormats, piFormats, nNumFormats,
			[hdc, pfAttribFList](const int *preferred, int *selected, UINT *matches) {
				return reshade::hooks::call(wglChoosePixelFormatARB)(hdc, preferred, pfAttribFList, 1, selected, matches);
			}, renodx::addons::dlss5::bridge::wgl::UnformattedWindow(hdc)))
	{
		reshade::log::message(reshade::log::level::info, "NR-WGL-PFD/1 ARB selected=%d", *piFormats);
	}
	else
#endif
	if (!reshade::hooks::call(wglChoosePixelFormatARB)(hdc, piAttribIList, pfAttribFList, nMaxFormats, piFormats, nNumFormats))
'@)
# A native swap can promote the source OpenGL window above the physical
# carrier on NVIDIA. Keep ReShade's flush and finish events on either route.
Add-WglSource $wgl 'wgl_swapchain *swapchain = nullptr;' @'
#ifdef NR_NEXUS_WGL_DELEGATE
	bool delegated = false;
#endif
'@
$before = @'
	if (swapchain != nullptr)
		swapchain->on_present();
'@
$after = @'
	if (swapchain != nullptr)
	{
#ifdef NR_NEXUS_WGL_DELEGATE
		renodx::addons::dlss5::bridge::wgl::SwapScope swap(
			static_cast<reshade::api::swapchain *>(swapchain), g_opengl_context, hdc);
#endif
		swapchain->on_present();
#ifdef NR_NEXUS_WGL_DELEGATE
		delegated = swap.Complete(g_opengl_context);
		if (delegated)
			static_cast<reshade::opengl::device_impl *>(g_opengl_context->get_device())->_dispatch_table.Flush();
#endif
	}
'@
$source[$wgl] = $source[$wgl].Replace("`r`n", "`n")
$before = $before.Replace("`r`n", "`n")
if ([regex]::Matches($source[$wgl], [regex]::Escape($before)).Count -ne 1) {
    throw 'Expected one WGL swap dispatch.'
}
$source[$wgl] = $source[$wgl].Replace($before, $after)
$nativeSwap = 'const BOOL result = trampoline(hdc);'
if ([regex]::Matches($source[$wgl], [regex]::Escape($nativeSwap)).Count -ne 1) {
    throw 'Expected one native WGL swap.'
}
$source[$wgl] = $source[$wgl].Replace($nativeSwap, @'
const BOOL result =
#ifdef NR_NEXUS_WGL_DELEGATE
		delegated ? TRUE :
#endif
		trampoline(hdc);
'@)
Add-WglSource 'addon.cpp' '#include <cstring> // std::strlen' @'
#if RESHADE_ADDON >= 2 && !defined(RESHADE_TEST_APPLICATION)
#include "nexus_wgl_fullscreen.hpp"
#endif
'@
# The shared cache is not thread-safe. Consume the completed writer's local
# values instead of re-entering global_config() from a USER32 callback.
Add-WglSource 'addon.cpp' 'config.set(section != nullptr ? section : std::string(), key != nullptr ? key : std::string(), elements);' @'
#if RESHADE_ADDON >= 2 && !defined(RESHADE_TEST_APPLICATION)
		if (runtime == nullptr)
			renodx::addons::dlss5::bridge::wgl::Update(section, key, elements);
#endif
'@
Add-WglSource 'addon.cpp' 'config.remove_key(section != nullptr ? section : std::string(), key != nullptr ? key : std::string());' @'
#if RESHADE_ADDON >= 2 && !defined(RESHADE_TEST_APPLICATION)
		if (runtime == nullptr)
			renodx::addons::dlss5::bridge::wgl::Update(section, key, {});
#endif
'@

$files = foreach ($name in $inputs.Keys) {
    $path = Join-Path $root $name
    $contents = $source[$name].Replace("`r`n", "`n")
    if ($null -eq $inputs[$name]) {
        $stream = [IO.File]::Open($path, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write)
        try { $stream.Write([Text.Encoding]::UTF8.GetBytes($contents)) } finally { $stream.Dispose() }
    } else {
        [IO.File]::WriteAllText($path, $contents, [Text.UTF8Encoding]::new($false))
    }
    [ordered]@{ file = "source/$name"; beforeSha256 = $inputs[$name]; afterSha256 = (Get-FileHash -LiteralPath $path).Hash }
}
[pscustomobject]@{ rule = 'bridge-wgl-fullscreen/4'; files = @($files) }
