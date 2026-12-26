# ReShade 6.9.1, after apply-bridge-hdr.ps1. Only transform independent, fresh build inputs.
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
    'dxgi/dxgi.cpp' = '05A9D7DD85C572DF28DBC5F9492887E6B0EED726BFC415504F5B53C69B50B3AB'
    'dxgi/dxgi_swapchain.cpp' = '852EE2191BBC172A2ADB61B6E4A9467EC572249D04153DD753CDC998CD8BE1BF'
    'dxgi/dxgi_swapchain.hpp' = '031A53F0E9A25AEE204E5D280EDB823254D09F69496C3C3200D4C7CF72F1FB92'
    'd3d9/d3d9.cpp' = '4F027A62AFC5A30893B1D7759016C5CA51CEC349085625EDD867FC32AFD10746'
    'd3d9/d3d9_device.cpp' = '68307B65AE5B0E47AFC660AE1579410469F8DA356F1F632F9FFCFF678649F132'
    'd3d9/d3d9_swapchain.cpp' = '1FAA0ABF3CE406BB6F002403A771429841C44CC8BB5D037FC5C3EC9C85B0B6E7'
    'd3d9/d3d9_swapchain.hpp' = '0F4E8D9676B5C2FB940EA3CF816F3DA3E08CDA11F6727842ED7BC63B12BF99BE'
    'nexus_virtual_fullscreen.hpp' = $null
}
# Preflight every file before writing any. A previous run or a linked dependency must never be a patch target.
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
        throw "Review the bridge fullscreen adaptation against this ReShade source: $name"
    }
    $source[$name] = [IO.File]::ReadAllText($path)
}

function Edit-FullscreenSource([string]$Anchor, [string]$Replacement, [int]$Count = 1) {
    $anchor = $Anchor.Replace("`r`n", "`n")
    if ([regex]::Matches($source[$file], [regex]::Escape($anchor)).Count -ne $Count) {
        throw "Unexpected ReShade fullscreen anchor in $file - $anchor"
    }
    $source[$file] = $source[$file].Replace($anchor, $Replacement.Replace("`r`n", "`n"))
}

$source['nexus_virtual_fullscreen.hpp'] = @'
#pragma once

#include <windows.h>
#include <atomic>

// NR Nexus, explicit opt-in only. Scope is the actual add-on dispatch, including nested creations.
namespace nexus_fullscreen
{
	// Odd generations accept virtual exclusive transitions. A pending Create,
	// Reset or SetFullscreenState must not commit across a trip through Follow.
	inline std::atomic<ULONG> policy { 0 };

	// Only the selected application chain inside this exact Present can request
	// a physical transition. Do not keep a chain or a callback across frames.
	struct presentation
	{
		static inline thread_local presentation *current = nullptr;
		presentation *const parent = current;
		const void *const subject;
		HWND window = nullptr;
		ULONG requested = 0;

		explicit presentation(const void *object) noexcept : subject(object) { current = this; }
		~presentation() { current = parent; }
		static bool select(const void *object, HWND target) noexcept
		{
			if (!object || !target || !current || current->subject != object || current->parent)
				return false;
			const auto generation = policy.load();
			if (!(generation & 1))
				return false;
			current->window = target;
			current->requested = generation;
			return true;
		}
	};

	struct request
	{
		static inline thread_local request *current = nullptr;
		request *const parent = current;
		const void *const subject;
		bool marked = false;

		explicit request(const void *object) noexcept : subject(object) { current = this; }
		~request() { current = parent; }
		static bool mark(const void *object) noexcept
		{
			if (object == nullptr || current == nullptr || current->subject != object)
				return false;
			current->marked = true;
			return true;
		}
	};

	template <typename Callback>
	bool dispatch(const void *subject, bool exclusive, bool *tag, Callback callback)
	{
		request scope(exclusive && tag != nullptr ? subject : nullptr);
		const bool handled = callback();
		if (tag != nullptr)
			*tag = handled && scope.marked;
		return handled;
	}

	// Only live, confirmed virtual chains enter this list. No allocations, COM casts or third-party private data.
	class registration
	{
		registration *next = nullptr;
		static inline registration *head = nullptr;
	protected:
		static inline SRWLOCK lock = SRWLOCK_INIT;
		std::atomic<const void *> subject { nullptr };
		void attach(const void *object) noexcept
		{
			if (!subject.load())
			{
				next = head;
				head = this;
			}
			subject = object;
		}
	public:
		static void set_policy(bool enabled) noexcept
		{
			AcquireSRWLockExclusive(&lock);
			if (bool(policy.load() & 1) != enabled)
			{
				++policy;
				while (head != nullptr)
				{
					auto *entry = head;
					head = entry->next;
					entry->next = nullptr;
					entry->subject = nullptr;
				}
			}
			ReleaseSRWLockExclusive(&lock);
		}
		void clear() noexcept
		{
			if (!subject.load())
				return;
			AcquireSRWLockExclusive(&lock);
			for (registration **entry = &head; *entry != nullptr; entry = &(*entry)->next)
				if (*entry == this)
				{
					*entry = next;
					next = nullptr;
					subject = nullptr;
					break;
				}
			ReleaseSRWLockExclusive(&lock);
		}
		~registration() { clear(); }
		static bool read(const void *object) noexcept
		{
			AcquireSRWLockShared(&lock);
			const registration *entry = head;
			while (entry != nullptr && entry->subject.load() != object)
				entry = entry->next;
			ReleaseSRWLockShared(&lock);
			return entry != nullptr;
		}
	};

	template <typename Mode>
	class state final : public registration
	{
		Mode value = {};
	public:
		bool active() const noexcept { return subject.load() != nullptr; }
		void commit(const void *object, const Mode &mode, ULONG generation) noexcept
		{
			AcquireSRWLockExclusive(&lock);
			if ((generation & 1) && policy.load() == generation)
			{
				value = mode;
				attach(object);
			}
			ReleaseSRWLockExclusive(&lock);
		}
		bool update(const Mode &mode) noexcept
		{
			if (!active())
				return false;
			AcquireSRWLockExclusive(&lock);
			const bool valid = active();
			if (valid)
				value = mode;
			ReleaseSRWLockExclusive(&lock);
			return valid;
		}
		bool snapshot(Mode &mode) const noexcept
		{
			if (!active())
				return false;
			AcquireSRWLockShared(&lock);
			const bool valid = active();
			if (valid)
				mode = value;
			ReleaseSRWLockShared(&lock);
			return valid;
		}
	};
}
'@

$file = 'dxgi/dxgi_swapchain.hpp'
Edit-FullscreenSource '#include <mutex>' @'
#include <mutex>
#include "../nexus_virtual_fullscreen.hpp"
'@
Edit-FullscreenSource 'UINT _sync_interval = UINT_MAX;' @'
UINT _sync_interval = UINT_MAX;
	nexus_fullscreen::state<DXGI_SWAP_CHAIN_FULLSCREEN_DESC> _nexus;
	void nexus_confirm_creation(ULONG generation);
	void nexus_finish_present(const nexus_fullscreen::presentation &frame, HRESULT result, UINT flags);
	std::atomic<ULONG> _nexus_requests { 0 };
'@

$file = 'dxgi/dxgi.cpp'
Edit-FullscreenSource 'extern bool is_windows7();' @'
extern bool is_windows7();

#if RESHADE_ADDON
#ifdef _M_IX86
#pragma comment(linker, "/EXPORT:ReShadeNexusVirtualFullscreenV1=_ReShadeNexusVirtualFullscreenV1@4")
#pragma comment(linker, "/EXPORT:ReShadeNexusReadVirtualFullscreenV1=_ReShadeNexusReadVirtualFullscreenV1@4")
#pragma comment(linker, "/EXPORT:ReShadeNexusSetFullscreenPolicyV1=_ReShadeNexusSetFullscreenPolicyV1@4")
#pragma comment(linker, "/EXPORT:ReShadeNexusSelectFullscreenV1=_ReShadeNexusSelectFullscreenV1@8")
#define NR_FULLSCREEN_API extern "C"
#else
#define NR_FULLSCREEN_API extern "C" __declspec(dllexport)
#endif
NR_FULLSCREEN_API BOOL WINAPI ReShadeNexusVirtualFullscreenV1(const void *subject)
{
	return nexus_fullscreen::request::mark(subject);
}
NR_FULLSCREEN_API BOOL WINAPI ReShadeNexusReadVirtualFullscreenV1(reshade::api::swapchain *subject)
{
	return nexus_fullscreen::registration::read(subject);
}
NR_FULLSCREEN_API void WINAPI ReShadeNexusSetFullscreenPolicyV1(BOOL enabled)
{
	nexus_fullscreen::registration::set_policy(enabled != FALSE);
}
NR_FULLSCREEN_API BOOL WINAPI ReShadeNexusSelectFullscreenV1(reshade::api::swapchain *subject, HWND window)
{
	return nexus_fullscreen::presentation::select(subject, window);
}
#undef NR_FULLSCREEN_API
#endif
'@
# The optional result exists only for the two HWND creation APIs. Resizes and composition cannot opt in.
Edit-FullscreenSource 'DXGI_SWAP_CHAIN_DESC &internal_desc, UINT &sync_interval)' 'DXGI_SWAP_CHAIN_DESC &internal_desc, UINT &sync_interval, bool *nexus_request)'
Edit-FullscreenSource 'DXGI_SWAP_CHAIN_FULLSCREEN_DESC *fullscreen_desc, HWND window)' 'DXGI_SWAP_CHAIN_FULLSCREEN_DESC *fullscreen_desc, HWND window, bool *nexus_request)'
Edit-FullscreenSource 'DXGI_SWAP_CHAIN_DESC &desc, [[maybe_unused]] UINT &sync_interval)' 'DXGI_SWAP_CHAIN_DESC &desc, [[maybe_unused]] UINT &sync_interval, bool *nexus_request)'
Edit-FullscreenSource '[[maybe_unused]] HWND window = nullptr)' '[[maybe_unused]] HWND window = nullptr, bool *nexus_request = nullptr)'
Edit-FullscreenSource 'return modify_swapchain_desc(api, desc, sync_interval);' 'return modify_swapchain_desc(api, desc, sync_interval, nexus_request);'
Edit-FullscreenSource 'return modify_swapchain_desc(api, desc, sync_interval, fullscreen_desc, window);' 'return modify_swapchain_desc(api, desc, sync_interval, fullscreen_desc, window, nexus_request);'
foreach ($window in 'internal_desc.OutputWindow', 'window') {
    $call = "reshade::invoke_addon_event<reshade::addon_event::create_swapchain>(api, desc, $window)"
    Edit-FullscreenSource "if ($call)" "if (nexus_fullscreen::dispatch(&desc, desc.fullscreen_state, nexus_request, [&] { return $call; }))"
}
Edit-FullscreenSource '[[maybe_unused]] bool desc_modified)' '[[maybe_unused]] bool desc_modified, ULONG nexus_generation = 0)'
Edit-FullscreenSource 'swapchain_proxy->_is_desc_modified = desc_modified;' @'
swapchain_proxy->_is_desc_modified = desc_modified;
	if (nexus_generation && !orig_desc.Windowed)
		swapchain_proxy->nexus_confirm_creation(nexus_generation);
'@
Edit-FullscreenSource "DXGI_SWAP_CHAIN_DESC desc = *pDesc;`n`tUINT sync_interval = UINT_MAX;`n`tconst bool modified = dump_and_modify_swapchain_desc(direct3d_version, desc, sync_interval);" @'
DXGI_SWAP_CHAIN_DESC desc = *pDesc;
	const auto nexus_generation = nexus_fullscreen::policy.load();
	bool nexus_request = false;
	UINT sync_interval = UINT_MAX;
	const bool modified = dump_and_modify_swapchain_desc(direct3d_version, desc, sync_interval, &nexus_request);
'@
Edit-FullscreenSource 'desc.BufferUsage, sync_interval, *pDesc, modified);' 'desc.BufferUsage, sync_interval, *pDesc, modified, nexus_request && desc.Windowed ? nexus_generation : 0);'
Edit-FullscreenSource 'const bool modified = dump_and_modify_swapchain_desc(direct3d_version, desc, sync_interval, &fullscreen_desc, hWnd);' @'
const auto nexus_generation = nexus_fullscreen::policy.load();
	bool nexus_request = false;
	const bool modified = dump_and_modify_swapchain_desc(direct3d_version, desc, sync_interval, &fullscreen_desc, hWnd, &nexus_request);
'@
Edit-FullscreenSource 'pFullscreenDesc->RefreshRate : DXGI_RATIONAL { 0, 1 }, pDesc->Format },' @'
pFullscreenDesc->RefreshRate : DXGI_RATIONAL { 0, 1 }, pDesc->Format,
				nexus_request && pFullscreenDesc ? pFullscreenDesc->ScanlineOrdering : DXGI_MODE_SCANLINE_ORDER_UNSPECIFIED,
				nexus_request && pFullscreenDesc ? pFullscreenDesc->Scaling : DXGI_MODE_SCALING_UNSPECIFIED },
'@
$anchor = @'
			pFullscreenDesc == nullptr || pFullscreenDesc->Windowed,
			pDesc->SwapEffect,
			pDesc->Flags
		}, modified);
'@
Edit-FullscreenSource $anchor ($anchor.Replace('modified);', 'modified, nexus_request && fullscreen_desc.Windowed ? nexus_generation : 0);'))

$file = 'dxgi/dxgi_swapchain.cpp'
foreach ($flags in 'Flags','PresentFlags') {
    $present = if ($flags -eq 'Flags') { 'on_present(Flags);' } else { 'on_present(PresentFlags, pPresentParameters);' }
    Edit-FullscreenSource "`t$present" (@'
#if RESHADE_ADDON
	nexus_fullscreen::presentation nexus_present(_impl);
	const auto nexus_requests = _nexus_requests.load();
#endif
'@ + "`n`t$present")
    $finish = "on_finish_present(hr, $flags);"
    Edit-FullscreenSource $finish ($finish + "`n" + (@'
#if RESHADE_ADDON
	if (nexus_present.requested && nexus_requests == _nexus_requests.load())
		nexus_finish_present(nexus_present, hr, PRESENT_FLAGS);
#endif
'@).Replace('PRESENT_FLAGS', $flags))
}
Edit-FullscreenSource 'DXGI_SWAP_CHAIN_DESC &desc, UINT &sync_interval);' 'DXGI_SWAP_CHAIN_DESC &desc, UINT &sync_interval, bool *nexus_request = nullptr);'
Edit-FullscreenSource 'DXGI_SWAP_CHAIN_FULLSCREEN_DESC *fullscreen_desc, HWND window);' 'DXGI_SWAP_CHAIN_FULLSCREEN_DESC *fullscreen_desc, HWND window, bool *nexus_request = nullptr);'
Edit-FullscreenSource "DXGISwapChain::~DXGISwapChain()`n{`n`ton_reset(false);" @'
DXGISwapChain::~DXGISwapChain()
{
	on_reset(false);
#if RESHADE_ADDON
	_nexus.clear();
#endif
'@
Edit-FullscreenSource 'HRESULT STDMETHODCALLTYPE DXGISwapChain::SetFullscreenState(BOOL Fullscreen, IDXGIOutput *pTarget)' @'
#if RESHADE_ADDON
void DXGISwapChain::nexus_confirm_creation(ULONG generation)
{
	BOOL exclusive = TRUE;
	if (_orig->GetFullscreenState(&exclusive, nullptr) == S_OK && !exclusive)
		_nexus.commit(_impl, { _orig_desc.BufferDesc.RefreshRate, _orig_desc.BufferDesc.ScanlineOrdering, _orig_desc.BufferDesc.Scaling, FALSE }, generation);
}

void DXGISwapChain::nexus_finish_present(const nexus_fullscreen::presentation &frame, HRESULT result, UINT flags)
{
	// A flip-model transition requires the application to release its views
	// and resize its buffers. Never synthesize that work or wait on a separate
	// message pump. Only a foreground blt chain can leave exclusive mode here.
	const auto generation = frame.requested;
	if (frame.subject != _impl || result != S_OK || (flags & (DXGI_PRESENT_TEST | DXGI_PRESENT_DO_NOT_WAIT)) ||
		!_is_initialized || _orig_desc.Windowed >= 0 || _nexus.active() ||
		g_in_dxgi_runtime || generation != nexus_fullscreen::policy.load() || !(generation & 1))
		return;
	const auto requests = _nexus_requests.load();
	DXGI_SWAP_CHAIN_DESC desc = {};
	if (_orig->GetDesc(&desc) != S_OK ||
		(desc.SwapEffect != DXGI_SWAP_EFFECT_DISCARD && desc.SwapEffect != DXGI_SWAP_EFFECT_SEQUENTIAL) ||
		!desc.OutputWindow || desc.OutputWindow != frame.window || GetAncestor(desc.OutputWindow, GA_ROOTOWNER) != desc.OutputWindow ||
		GetWindowThreadProcessId(desc.OutputWindow, nullptr) != GetCurrentThreadId() ||
		GetForegroundWindow() != desc.OutputWindow || !IsWindowVisible(desc.OutputWindow) || IsIconic(desc.OutputWindow))
		return;
	BOOL exclusive = FALSE;
	if (_orig->GetFullscreenState(&exclusive, nullptr) != S_OK || !exclusive ||
		requests != _nexus_requests.load() || generation != nexus_fullscreen::policy.load())
		return;

	// All Present callbacks and ReShade device locks have unwound. The mode
	// change can still synchronously dispatch WM_SIZE or another game request.
	g_in_dxgi_runtime = true;
	const HRESULT hr = _orig->SetFullscreenState(FALSE, nullptr);
	g_in_dxgi_runtime = false;
	if (hr == S_OK && _orig->GetFullscreenState(&exclusive, nullptr) == S_OK && !exclusive &&
		_is_initialized && requests == _nexus_requests.load())
		_nexus.commit(_impl, { desc.BufferDesc.RefreshRate, desc.BufferDesc.ScanlineOrdering, desc.BufferDesc.Scaling, FALSE }, generation);
}
#endif
HRESULT STDMETHODCALLTYPE DXGISwapChain::SetFullscreenState(BOOL Fullscreen, IDXGIOutput *pTarget)
'@
Edit-FullscreenSource "if (reshade::invoke_addon_event<reshade::addon_event::set_fullscreen_state>(_impl, Fullscreen != FALSE, hmonitor))`n`t{`n`t`t_orig_desc.Windowed = !Fullscreen;" @'
const auto nexus_generation = nexus_fullscreen::policy.load();
	const auto nexus_serial = ++_nexus_requests;
	bool nexus_request = false;
	if (nexus_fullscreen::dispatch(_impl, Fullscreen != FALSE, &nexus_request, [&] {
		return reshade::invoke_addon_event<reshade::addon_event::set_fullscreen_state>(_impl, Fullscreen != FALSE, hmonitor);
	}))
	{
		if (nexus_request)
		{
			BOOL exclusive = TRUE;
			HRESULT result = _orig->GetFullscreenState(&exclusive, nullptr);
			if (result == S_OK && exclusive)
			{
				const bool previous = g_in_dxgi_runtime;
				g_in_dxgi_runtime = true;
				result = _orig->SetFullscreenState(FALSE, nullptr);
				g_in_dxgi_runtime = previous;
				if (result == S_OK)
					result = _orig->GetFullscreenState(&exclusive, nullptr);
			}
			if (result != S_OK || exclusive)
			{
				_nexus.clear();
				return result == S_OK ? DXGI_ERROR_NOT_CURRENTLY_AVAILABLE : result;
			}
			if (!_nexus.active() && nexus_serial == _nexus_requests.load())
				_nexus.commit(_impl, { _orig_desc.BufferDesc.RefreshRate, _orig_desc.BufferDesc.ScanlineOrdering, _orig_desc.BufferDesc.Scaling, FALSE }, nexus_generation);
			return S_OK;
		}
		_nexus.clear();
		_orig_desc.Windowed = !Fullscreen;
'@
Edit-FullscreenSource "const HRESULT hr = _orig->SetFullscreenState(Fullscreen, pTarget);`n`tg_in_dxgi_runtime = was_in_dxgi_runtime;" @'
const HRESULT hr = _orig->SetFullscreenState(Fullscreen, pTarget);
	g_in_dxgi_runtime = was_in_dxgi_runtime;
#if RESHADE_ADDON
	if (hr == S_OK)
		_nexus.clear();
#endif
'@
Edit-FullscreenSource "if (_orig_desc.Windowed >= 0)`n`t{`n`t`tif (pFullscreen != nullptr)" @'
const bool nexus_active = _nexus.active();
	if (nexus_active || _orig_desc.Windowed >= 0)
	{
		if (pFullscreen != nullptr)
'@
Edit-FullscreenSource '*pFullscreen = !_orig_desc.Windowed;' '*pFullscreen = nexus_active || !_orig_desc.Windowed;'
Edit-FullscreenSource 'if (!_orig_desc.Windowed)' 'if (nexus_active || !_orig_desc.Windowed)'
Edit-FullscreenSource "if (_orig_desc.Windowed >= 0)`n`t{`n`t`tpDesc->Windowed = _orig_desc.Windowed;" @'
DXGI_SWAP_CHAIN_FULLSCREEN_DESC nexus_mode;
	if (_nexus.snapshot(nexus_mode))
	{
		pDesc->Windowed = FALSE;
		pDesc->BufferDesc.RefreshRate = nexus_mode.RefreshRate;
		pDesc->BufferDesc.ScanlineOrdering = nexus_mode.ScanlineOrdering;
		pDesc->BufferDesc.Scaling = nexus_mode.Scaling;
	}
	else if (_orig_desc.Windowed >= 0)
	{
		pDesc->Windowed = _orig_desc.Windowed;
'@
Edit-FullscreenSource "HRESULT STDMETHODCALLTYPE DXGISwapChain::ResizeTarget(const DXGI_MODE_DESC *pNewTargetParameters)`n{" @'
HRESULT STDMETHODCALLTYPE DXGISwapChain::ResizeTarget(const DXGI_MODE_DESC *pNewTargetParameters)
{
#if RESHADE_ADDON
	if (_nexus.active())
	{
		if (pNewTargetParameters == nullptr)
			return DXGI_ERROR_INVALID_CALL;
		// The application still resizes its back buffers via ResizeBuffers. Do not resize the physical desktop.
		const DXGI_SWAP_CHAIN_FULLSCREEN_DESC mode = { pNewTargetParameters->RefreshRate, pNewTargetParameters->ScanlineOrdering, pNewTargetParameters->Scaling, FALSE };
		if (_nexus.update(mode))
			return S_OK;
	}
#endif
'@
Edit-FullscreenSource 'return static_cast<IDXGISwapChain1 *>(_orig)->GetFullscreenDesc(pDesc);' @'
const HRESULT hr = static_cast<IDXGISwapChain1 *>(_orig)->GetFullscreenDesc(pDesc);
#if RESHADE_ADDON
	if (hr == S_OK && pDesc != nullptr)
		_nexus.snapshot(*pDesc);
#endif
	return hr;
'@

$file = 'd3d9/d3d9_swapchain.hpp'
Edit-FullscreenSource '#include "d3d9_impl_swapchain.hpp"' @'
#include "d3d9_impl_swapchain.hpp"
#include "../nexus_virtual_fullscreen.hpp"
'@
Edit-FullscreenSource 'bool _extended_interface = false;' @'
bool _extended_interface = false;

	struct nexus_mode
	{
		D3DDISPLAYMODEEX display;
		UINT refresh_rate;
	};
	nexus_fullscreen::state<nexus_mode> _nexus;
	void nexus_confirm_creation(const D3DPRESENT_PARAMETERS &original, const D3DDISPLAYMODEEX *mode, ULONG generation);
'@

$file = 'd3d9/d3d9.cpp'
# Only an upgrade requested by the Nexus frontend is retried. Keep
# unmodified presentation parameters available if the Ex runtime rejects it.
$upgrade = 'reshade::invoke_addon_event<reshade::addon_event::create_device>(reshade::api::device_api::d3d9, api_version)'
Edit-FullscreenSource "if ($upgrade && api_version > 0x9000)" @'
bool nexus_upgrade = false;
	if (nexus_fullscreen::dispatch(&api_version, true, &nexus_upgrade, [&] { return reshade::invoke_addon_event<reshade::addon_event::create_device>(reshade::api::device_api::d3d9, api_version); }) &&
		api_version > 0x9000 && !nexus_upgrade)
'@
Edit-FullscreenSource 'const HRESULT hr = trampoline(pD3D, Adapter, DeviceType, hFocusWindow, BehaviorFlags, &pp, ppReturnedDeviceInterface);' @'
HRESULT hr;
#if RESHADE_ADDON >= 2
	if (nexus_upgrade && api_version == 0x9001 && ppReturnedDeviceInterface != nullptr)
	{
		com_ptr<IDirect3D9Ex> ex;
		hr = Direct3DCreate9Ex(D3D_SDK_VERSION, &ex);
		if (SUCCEEDED(hr))
		{
			D3DPRESENT_PARAMETERS candidate = pp;
			D3DDISPLAYMODEEX mode = { sizeof(mode), pp.BackBufferWidth, pp.BackBufferHeight,
				pp.FullScreen_RefreshRateInHz, pp.BackBufferFormat, D3DSCANLINEORDERING_UNKNOWN };
			if (mode.Format == D3DFMT_A8R8G8B8)
				mode.Format = D3DFMT_X8R8G8B8;
			if (mode.Format == D3DFMT_A1R5G5B5)
				mode.Format = D3DFMT_X1R5G5B5;
			IDirect3DDevice9Ex *device = nullptr;
			hr = ex->CreateDeviceEx(Adapter, DeviceType, hFocusWindow, BehaviorFlags, &candidate,
				pp.Windowed ? nullptr : &mode, &device);
			if (SUCCEEDED(hr))
			{
				pp = candidate;
				*ppReturnedDeviceInterface = device;
			}
		}
		if (FAILED(hr))
		{
			reshade::log::message(reshade::log::level::warning,
				"NR-D3D9-EX/2 upgrade failed hr=%08lx windowed=%u; retrying the original D3D9 device.", hr, pp.Windowed);
			hr = trampoline(pD3D, Adapter, DeviceType, hFocusWindow, BehaviorFlags, &pp, ppReturnedDeviceInterface);
		}
	}
	else
#endif
		hr = trampoline(pD3D, Adapter, DeviceType, hFocusWindow, BehaviorFlags, &pp, ppReturnedDeviceInterface);
'@
Edit-FullscreenSource '[[maybe_unused]] HWND focus_window)' '[[maybe_unused]] HWND focus_window, bool *nexus_request)'
Edit-FullscreenSource 'D3DDISPLAYMODEEX &fullscreen_desc, IDirect3D9 *d3d, UINT adapter_index, HWND focus_window)' 'D3DDISPLAYMODEEX &fullscreen_desc, IDirect3D9 *d3d, UINT adapter_index, HWND focus_window, bool *nexus_request)'
Edit-FullscreenSource 'dump_and_modify_present_parameters(pp, d3d, adapter_index, focus_window);' 'dump_and_modify_present_parameters(pp, d3d, adapter_index, focus_window, nexus_request);'
$call = 'reshade::invoke_addon_event<reshade::addon_event::create_swapchain>(reshade::api::device_api::d3d9, desc, window)'
Edit-FullscreenSource "if ($call)" "if (nexus_fullscreen::dispatch(&desc, desc.fullscreen_state, nexus_request, [&] { return $call; }))"
Edit-FullscreenSource 'HWND device_window, bool use_software_rendering)' 'HWND device_window, bool use_software_rendering, const D3DPRESENT_PARAMETERS *nexus_original, const D3DDISPLAYMODEEX *nexus_mode, ULONG nexus_generation)'
Edit-FullscreenSource 'device_proxy->_implicit_swapchain = Direct3DSwapChain9::wrap(device_proxy, swapchain);' @'
device_proxy->_implicit_swapchain = Direct3DSwapChain9::wrap(device_proxy, swapchain);
	if (nexus_original != nullptr)
		device_proxy->_implicit_swapchain->nexus_confirm_creation(*nexus_original, nexus_mode, nexus_generation);
'@
Edit-FullscreenSource 'pp.hDeviceWindow : hFocusWindow, use_software_rendering);' 'pp.hDeviceWindow : hFocusWindow, use_software_rendering, nexus_request && pp.Windowed ? pPresentationParameters : nullptr, nexus_mode, nexus_generation);' 2

$file = 'd3d9/d3d9_device.cpp'
Edit-FullscreenSource 'IDirect3D9 *d3d, UINT adapter_index, HWND focus_window);' 'IDirect3D9 *d3d, UINT adapter_index, HWND focus_window, bool *nexus_request = nullptr);' 2
Edit-FullscreenSource '_implicit_swapchain->on_reset(true);' @'
_implicit_swapchain->on_reset(true);
	_implicit_swapchain->_nexus.clear();
'@ 2
Edit-FullscreenSource '_implicit_swapchain->on_init(true);' @'
if (nexus_request && pp.Windowed)
			_implicit_swapchain->nexus_confirm_creation(*pPresentationParameters, nexus_mode, nexus_generation);
		_implicit_swapchain->on_init(true);
'@ 2

foreach ($file in 'd3d9/d3d9.cpp','d3d9/d3d9_device.cpp') {
    $reset = $file -eq 'd3d9/d3d9_device.cpp'
    $args9 = if ($reset) { '_d3d.get(), _cp.AdapterOrdinal, _cp.hFocusWindow' } else { 'pD3D, Adapter, hFocusWindow' }
    $suffix = if ($reset) { "`n`n`t// Release all resources before performing reset" } else { '' }
    foreach ($ex in $false, $true) {
        $mode = if ($ex) { 'pFullscreenDisplayMode' } else { 'nullptr' }
        $prefix = if ($ex) { 'pp, fullscreen_mode' } else { 'pp' }
        $call = "dump_and_modify_present_parameters($prefix, $args9"
        Edit-FullscreenSource "$call);$suffix" "const auto nexus_generation = nexus_fullscreen::policy.load();`n`tbool nexus_request = false;`n`tconst D3DDISPLAYMODEEX *nexus_mode = $mode;`n`t$call, &nexus_request);$suffix"
    }
}

$file = 'd3d9/d3d9_swapchain.cpp'
Edit-FullscreenSource 'HRESULT STDMETHODCALLTYPE Direct3DSwapChain9::GetDisplayMode(D3DDISPLAYMODE *pMode)' @'
void Direct3DSwapChain9::nexus_confirm_creation(const D3DPRESENT_PARAMETERS &original, const D3DDISPLAYMODEEX *mode, ULONG generation)
{
	D3DPRESENT_PARAMETERS actual = {};
	if (original.Windowed || _orig->GetPresentParameters(&actual) != D3D_OK || !actual.Windowed)
		return;
	D3DDISPLAYMODEEX display = { sizeof(display), original.BackBufferWidth, original.BackBufferHeight,
		original.FullScreen_RefreshRateInHz, original.BackBufferFormat, D3DSCANLINEORDERING_UNKNOWN };
	if (mode != nullptr)
		display = *mode;
	_nexus.commit(static_cast<reshade::api::swapchain *>(this), { display, original.FullScreen_RefreshRateInHz }, generation);
}

HRESULT STDMETHODCALLTYPE Direct3DSwapChain9::GetDisplayMode(D3DDISPLAYMODE *pMode)
'@
Edit-FullscreenSource 'return _orig->GetPresentParameters(pPresentationParameters);' @'
const HRESULT hr = _orig->GetPresentParameters(pPresentationParameters);
	nexus_mode mode;
	if (hr == D3D_OK && pPresentationParameters != nullptr && _nexus.snapshot(mode))
	{
		pPresentationParameters->Windowed = FALSE;
		pPresentationParameters->FullScreen_RefreshRateInHz = mode.refresh_rate;
	}
	return hr;
'@
foreach ($ex in $false, $true) {
    $call = if ($ex) { 'static_cast<IDirect3DSwapChain9Ex *>(_orig)->GetDisplayModeEx(pMode, pRotation)' } else { '_orig->GetDisplayMode(pMode)' }
    $result = @'
const HRESULT hr = GET_MODE;
	nexus_mode mode;
	if (hr == D3D_OK && pMode != nullptr && _nexus.snapshot(mode))
	{
		if (mode.display.Width && mode.display.Height)
		{
			pMode->Width = mode.display.Width;
			pMode->Height = mode.display.Height;
		}
		if (mode.display.Format != D3DFMT_UNKNOWN)
			pMode->Format = mode.display.Format;
		if (mode.display.RefreshRate)
			pMode->RefreshRate = mode.display.RefreshRate;
	}
	return hr;
'@
    if ($ex) {
        $result = $result.Replace('pMode->RefreshRate = mode.display.RefreshRate;', @'
pMode->RefreshRate = mode.display.RefreshRate;
		if (mode.display.ScanLineOrdering != D3DSCANLINEORDERING_UNKNOWN)
			pMode->ScanLineOrdering = mode.display.ScanLineOrdering;
'@)
    }
    Edit-FullscreenSource "return $call;" ($result.Replace('GET_MODE', $call))
}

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
[pscustomobject]@{ rule = 'bridge-fullscreen/3'; files = @($files) }
