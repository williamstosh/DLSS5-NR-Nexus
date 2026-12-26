/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <windows.h>
#include <reshade.hpp>

#include "../../bridge/official_dx9/compat.hpp"
#include "parity_receipt.hpp"

#include <cstdlib>
#include <limits>

namespace bridge = renodx::addons::dlss5::bridge;
namespace official = bridge::official_dx9;
namespace detail = official::detail;
namespace api = reshade::api;
extern "C" __declspec(dllexport) const char* ReShadeVersion = "6.9.1";

namespace {
void Check(bool value, const char* what) {
  if (value) return;
  std::fprintf(stderr, "FAIL %s\n", what);
  std::exit(1);
}

// A C COM face with real signatures for the methods exercised here. All
// remaining IDirect3DDevice9Ex entries must stay untouched.
struct MockDevice {
  using Device = IDirect3DDevice9;
  const void* methods = nullptr;
  MockDevice* raw = nullptr;
  IDirect3DSwapChain9Ex* primary = nullptr;
  ULONG refs = 1;
  bool deny = false;
  UINT calls = 0;
  official::Chain* retire_on_display = nullptr;

  Device* Face() { return reinterpret_cast<Device*>(this); }
  static MockDevice* From(Device* face) { return reinterpret_cast<MockDevice*>(face); }
  static ULONG STDMETHODCALLTYPE AddRef(Device* face) { return ++From(face)->refs; }
  static ULONG STDMETHODCALLTYPE Release(Device* face) { return --From(face)->refs; }
  static HRESULT STDMETHODCALLTYPE Query(Device* face, REFIID id, void** out) {
    auto* self = From(face);
    if (id == bridge::official_dxgi::detail::UNWRAPPED && self->raw) {
      face = self->raw->Face();
    } else if (id != __uuidof(IUnknown) && id != __uuidof(Device)
               && !(id == detail::RESHADE_DEVICE && self->raw && !self->deny)) {
      return E_NOINTERFACE;
    }
    *out = face;
    AddRef(face);
    return S_OK;
  }
  static HRESULT STDMETHODCALLTYPE Primary(Device* face, UINT index, IDirect3DSwapChain9** out) {
    auto* self = From(face);
    Check(!self->raw, "proxy GetSwapChain is unsafe during construction");
    if (index || !self->primary) return D3DERR_INVALIDCALL;
    *out = self->primary;
    (*out)->AddRef();
    return S_OK;
  }
  static HRESULT STDMETHODCALLTYPE Display(Device* face, UINT index, D3DDISPLAYMODE* out) {
    auto* self = From(face);
    ++self->calls;
    if (index) return D3DERR_INVALIDCALL;
    if (auto* retiring = std::exchange(self->retire_on_display, nullptr)) {
      official::Release(retiring);
      official::Shutdown();
      Check(detail::records == 1 && detail::owner_lease && detail::host_lease, "peer holds in-flight target");
    }
    // Simulate the host's direct call bypassing the swap-chain COM table.
    return (self->raw ? self->raw : self)->primary->GetDisplayMode(out);
  }
  static HRESULT STDMETHODCALLTYPE DisplayEx(Device* face, UINT index, D3DDISPLAYMODEEX* out, D3DDISPLAYROTATION* rotation) {
    return index ? D3DERR_INVALIDCALL : From(face)->primary->GetDisplayModeEx(out, rotation);
  }
  static void STDMETHODCALLTYPE Unexpected() { Check(false, "unexpected device call"); }
};

template <size_t N>
constexpr auto Unused() {
  std::array<decltype(&MockDevice::Unexpected), N> slots{};
  slots.fill(&MockDevice::Unexpected);
  return slots;
}
constexpr struct {
  decltype(&MockDevice::Query) query = &MockDevice::Query;
  decltype(&MockDevice::AddRef) add = &MockDevice::AddRef;
  decltype(&MockDevice::Release) release = &MockDevice::Release;
  decltype(Unused<5>()) caps = Unused<5>();
  decltype(&MockDevice::Display) display = &MockDevice::Display;
  decltype(Unused<5>()) cursor = Unused<5>();
  decltype(&MockDevice::Primary) primary = &MockDevice::Primary;
  decltype(Unused<118>()) rest = Unused<118>();
  decltype(&MockDevice::DisplayEx) ex = &MockDevice::DisplayEx;
} DEVICE_TABLE{};
static_assert(sizeof(DEVICE_TABLE) == sizeof(detail::DeviceTable));

void ProbeDeviceShim(HMODULE module) {
  wchar_t path[MAX_PATH]{};
  Check(GetSystemDirectoryW(path, MAX_PATH) && !wcscat_s(path, L"\\APPHELP.DLL")
        && detail::SystemAppHelp(path), "system compatibility module");
  Check(!detail::SystemAppHelp(L"apphelp.dll") && !detail::SystemAppHelp(L".\\apphelp.dll")
        && !wcscat_s(path, L".old") && !detail::SystemAppHelp(path), "reject alternate compatibility paths");
  if (GetSystemWow64DirectoryW(path, MAX_PATH)) {
    Check(!wcscat_s(path, L"\\apphelp.dll") && detail::SystemAppHelp(path), "WOW64 compatibility module");
  }
  HMODULE unknown = nullptr;
  auto* method = std::bit_cast<void*>(&MockDevice::Query);
  Check(!detail::DeviceShim(0, method, unknown) && !unknown, "reject a non-system owner");
  // Model an already retained compatibility image without loading it or
  // invoking any system shim. The device's sole intercepted slot stays host-only.
  auto retained = module;
  detail::DeviceTable table{};
  Check(detail::Copy(&DEVICE_TABLE, &table), "fixture device table");
  const auto patched = detail::Intercept(table);
  for (size_t i = 0; i < table.size(); ++i) {
    const bool shim = i == 0 || i == 2 || i == 13 || i == 16 || i == 132;
    Check(detail::DeviceShim(i, table[i], retained) == shim && (!shim || table[i] == patched[i]),
          "only untouched shim slots may have a system owner");
  }
  Check(!detail::DeviceShim(0, table.data(), retained), "reject non-code address");
  auto* foreign = std::bit_cast<void*>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "GetCurrentProcessId"));
  Check(foreign && !detail::DeviceShim(0, foreign, retained), "reject mixed owners");
}

struct Native final : IDirect3DSwapChain9Ex {
  D3DPRESENT_PARAMETERS pp{.BackBufferWidth = 1920, .BackBufferHeight = 1080, .BackBufferFormat = D3DFMT_A8R8G8B8,
                           .hDeviceWindow = reinterpret_cast<HWND>(100), .Windowed = TRUE,
                           .PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE};
  HRESULT result = S_OK;
  ULONG refs = 1;
  bool deny = false;
  IUnknown* other = nullptr;
  MockDevice* device = nullptr;
  MockDevice* wrapper = nullptr;

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
    if (id != __uuidof(IUnknown) && id != __uuidof(IDirect3DSwapChain9)) return E_NOINTERFACE;
    *out = this;
    AddRef();
    return S_OK;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
  ULONG STDMETHODCALLTYPE Release() override { return --refs; }
  HRESULT STDMETHODCALLTYPE Present(const RECT*, const RECT*, HWND, const RGNDATA*, DWORD) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetFrontBufferData(IDirect3DSurface9*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetBackBuffer(UINT, D3DBACKBUFFER_TYPE, IDirect3DSurface9**) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetRasterStatus(D3DRASTER_STATUS*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9** out) override {
    *out = device->Face();
    (*out)->AddRef();
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetLastPresentCount(UINT*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetPresentStats(D3DPRESENTSTATS*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetPresentParameters(D3DPRESENT_PARAMETERS* out) override {
    if (!out) return D3DERR_INVALIDCALL;
    if (result == S_OK) *out = pp;
    return result;
  }
  HRESULT STDMETHODCALLTYPE GetDisplayMode(D3DDISPLAYMODE* out) override {
    if (!out) return D3DERR_INVALIDCALL;
    if (result == S_OK) *out = {3840, 2160, 120, D3DFMT_X8R8G8B8};
    return result;
  }
  HRESULT STDMETHODCALLTYPE GetDisplayModeEx(D3DDISPLAYMODEEX* out, D3DDISPLAYROTATION* rotation) override {
    if (!out || out->Size != sizeof(*out)) return D3DERR_INVALIDCALL;
    if (result == S_OK) {
      *out = {sizeof(*out), 3840, 2160, 120, D3DFMT_X8R8G8B8, D3DSCANLINEORDERING_PROGRESSIVE};
      if (rotation) *rotation = D3DDISPLAYROTATION_90;
    }
    return result;
  }
};
}  // namespace

// Exercise the actual pinned inheritance and COM declarations with inert
// fixture bodies. No ReShade binary, D3D runtime, window or device is loaded.
namespace reshade::d3d9 {
swapchain_impl::swapchain_impl(device_impl*, IDirect3DSwapChain9* face) : api_object_impl(face), _device(nullptr) {}
api::device* swapchain_impl::get_device() { return nullptr; }
void* swapchain_impl::get_hwnd() const { return static_cast<Native*>(_orig)->pp.hDeviceWindow; }
api::resource swapchain_impl::get_back_buffer(uint32_t) { return {}; }
}  // namespace reshade::d3d9

Direct3DSwapChain9::Direct3DSwapChain9(Direct3DDevice9*, IDirect3DSwapChain9* face) : swapchain_impl(nullptr, face) {}
Direct3DSwapChain9::~Direct3DSwapChain9() = default;
HRESULT STDMETHODCALLTYPE Direct3DSwapChain9::QueryInterface(REFIID id, void** out) {
  auto& native = *static_cast<Native*>(_orig);
  if (id == bridge::official_dxgi::detail::UNWRAPPED) {
    auto* raw = native.other ? native.other : _orig;
    raw->AddRef();
    *out = raw;
    return S_OK;
  }
  if (id == __uuidof(IUnknown) || id == __uuidof(IDirect3DSwapChain9) || (id == __uuidof(Direct3DSwapChain9) && !native.deny)) {
    *out = this;
    AddRef();
    return S_OK;
  }
  Check(id != __uuidof(IDirect3DSwapChain9Ex), "no constructor-time interface upgrade");
  return E_NOINTERFACE;
}
ULONG STDMETHODCALLTYPE Direct3DSwapChain9::AddRef() { return ++_ref; }
ULONG STDMETHODCALLTYPE Direct3DSwapChain9::Release() {
  const auto refs = --_ref;
  if (refs == 0) delete this;
  return refs;
}
HRESULT STDMETHODCALLTYPE Direct3DSwapChain9::Present(const RECT*, const RECT*, HWND, const RGNDATA*, DWORD) { return E_NOTIMPL; }
HRESULT STDMETHODCALLTYPE Direct3DSwapChain9::GetFrontBufferData(IDirect3DSurface9*) { return E_NOTIMPL; }
HRESULT STDMETHODCALLTYPE Direct3DSwapChain9::GetBackBuffer(UINT, D3DBACKBUFFER_TYPE, IDirect3DSurface9**) { return E_NOTIMPL; }
HRESULT STDMETHODCALLTYPE Direct3DSwapChain9::GetRasterStatus(D3DRASTER_STATUS*) { return E_NOTIMPL; }
HRESULT STDMETHODCALLTYPE Direct3DSwapChain9::GetDevice(IDirect3DDevice9** out) {
  *out = static_cast<Native*>(_orig)->wrapper->Face();
  (*out)->AddRef();
  return S_OK;
}
HRESULT STDMETHODCALLTYPE Direct3DSwapChain9::GetLastPresentCount(UINT*) { return E_NOTIMPL; }
HRESULT STDMETHODCALLTYPE Direct3DSwapChain9::GetPresentStats(D3DPRESENTSTATS*) { return E_NOTIMPL; }
HRESULT STDMETHODCALLTYPE Direct3DSwapChain9::GetPresentParameters(D3DPRESENT_PARAMETERS* pp) {
  return _orig->GetPresentParameters(pp);
}
HRESULT STDMETHODCALLTYPE Direct3DSwapChain9::GetDisplayMode(D3DDISPLAYMODE* mode) { return _orig->GetDisplayMode(mode); }
HRESULT STDMETHODCALLTYPE Direct3DSwapChain9::GetDisplayModeEx(D3DDISPLAYMODEEX* mode, D3DDISPLAYROTATION* rotation) {
  return static_cast<Native*>(_orig)->GetDisplayModeEx(mode, rotation);
}

namespace {
__declspec(noinline) void Probe(IDirect3DSwapChain9Ex* proxy, bool exclusive, UINT hz) {
  D3DPRESENT_PARAMETERS pp{};
  D3DDISPLAYMODE display{};
  D3DDISPLAYMODEEX ex{.Size = sizeof(ex)};
  D3DDISPLAYROTATION rotation{};
  const UINT width = exclusive ? 1920 : 3840;
  const UINT height = exclusive ? 1080 : 2160;
  Check(proxy->GetPresentParameters(&pp) == S_OK && pp.Windowed == !exclusive && pp.FullScreen_RefreshRateInHz == hz
        && pp.PresentationInterval == D3DPRESENT_INTERVAL_IMMEDIATE && pp.BackBufferFormat == D3DFMT_A8R8G8B8, "parameters");
  Check(proxy->GetDisplayMode(&display) == S_OK && display.Width == width && display.Height == height
        && display.RefreshRate == (hz ? hz : 120) && display.Format == D3DFMT_X8R8G8B8, "display mode");
  Check(proxy->GetDisplayModeEx(&ex, &rotation) == S_OK && ex.Width == width && ex.Height == height
        && ex.RefreshRate == display.RefreshRate && rotation == D3DDISPLAYROTATION_90
        && ex.ScanLineOrdering == D3DSCANLINEORDERING_PROGRESSIVE && ex.Format == display.Format, "display mode Ex");
  Check(proxy->GetPresentParameters(nullptr) == D3DERR_INVALIDCALL, "invalid output");
  Microsoft::WRL::ComPtr<IDirect3DDevice9> device;
  Check(proxy->GetDevice(&device) == D3D_OK, "device");
  D3DDISPLAYMODE via_device{};
  Check(device->GetDisplayMode(0, &via_device) == D3D_OK && via_device.Width == width && via_device.Height == height
        && via_device.RefreshRate == display.RefreshRate && via_device.Format == display.Format, "device mode");
  Check(device->GetDisplayMode(1, &via_device) == D3DERR_INVALIDCALL && via_device.Width == width, "secondary index");
  D3DDISPLAYMODEEX via_ex{.Size = sizeof(via_ex)};
  Check(static_cast<IDirect3DDevice9Ex*>(device.Get())->GetDisplayModeEx(0, &via_ex, &rotation) == D3D_OK
        && via_ex.Width == width && via_ex.Height == height && via_ex.RefreshRate == ex.RefreshRate
        && rotation == D3DDISPLAYROTATION_90, "original device Ex");
}

struct SharedFixture {
  Native native;
  Direct3DSwapChain9* proxy = Direct3DSwapChain9::wrap(nullptr, static_cast<IDirect3DSwapChain9*>(&native));
  MockDevice physical{.methods = &DEVICE_TABLE, .primary = &native};
  MockDevice device{.methods = &DEVICE_TABLE, .raw = &physical, .primary = proxy};

  SharedFixture() {
    native.device = &physical;
    native.wrapper = &device;
  }
  ~SharedFixture() {
    Check(device.refs == 1 && physical.refs == 1 && !proxy->Release(), "shared fixture references");
  }
  void Attach(HMODULE module, UINT refresh) {
    auto entry = std::make_shared<detail::Binding>();
    entry->chain = proxy;
    entry->request = {native.pp.hDeviceWindow, detail::policy.load(), 1920, 1080, refresh};
    Check(detail::Verify(module, *entry, &native), "same-table proxy identity");
    // Model the verified shim lease using only the CPU fixture image.
    Check(!entry->apphelp && GetModuleHandleExW(0, nullptr, &entry->apphelp), "fixture lease");
    Check(detail::Attach(module, entry) && official::VirtualExclusive(proxy) == true, "shared attach");
  }
};

HRESULT STDMETHODCALLTYPE PeerQuery(IDirect3DDevice9* device, UINT index, D3DDISPLAYMODE* mode) {
  return detail::DeviceDisplayMode(device, index, mode);
}

void ProbeSharedTable(HMODULE module) {
  detail::DeviceTable baseline{}, current{};
  Check(detail::Copy(&DEVICE_TABLE, &baseline), "initial shared table");
  const auto patched = detail::Intercept(baseline);
  for (const bool reverse : {false, true}) {
    Check(official::Initialize(module), "initialize shared route");
    official::Mode(true);
    SharedFixture a, b, peer;
    a.Attach(module, 75);
    b.Attach(module, 90);
    Check(a.device.methods == &DEVICE_TABLE && b.device.methods == &DEVICE_TABLE && peer.device.methods == &DEVICE_TABLE
          && detail::Copy(&DEVICE_TABLE, &current) && current == patched, "original vptr and all non-query slots preserved");
    Probe(a.proxy, true, 75);
    Probe(b.proxy, true, 90);
    Probe(peer.proxy, false, 0);
    auto& first = reverse ? b : a;
    auto& last = reverse ? a : b;
    official::Release(first.proxy);
    Probe(first.proxy, false, 0);
    Probe(last.proxy, true, reverse ? 75 : 90);
    peer.device.retire_on_display = last.proxy;
    Probe(peer.proxy, false, 0);
    Check(!peer.device.retire_on_display && detail::Copy(&DEVICE_TABLE, &current) && current == baseline,
          "last owner restored table during peer query");
    official::Shutdown();
    Check(!detail::records && !detail::owner_lease && !detail::host_lease, "shared leases released");
  }
  Check(official::Initialize(module), "foreign owner route");
  official::Mode(true);
  SharedFixture owner, peer;
  owner.Attach(module, 75);
  auto** base = const_cast<void**>(reinterpret_cast<void* const*>(&DEVICE_TABLE));
  const auto alternate = std::bit_cast<void*>(&PeerQuery);
  Check(detail::ExchangeDisplaySlot(module, base, patched[8], alternate) && !official::VirtualExclusive(owner.proxy),
        "foreign query takeover invalidates binding");
  official::Release(owner.proxy);
  official::Shutdown();
  Check(detail::Copy(&DEVICE_TABLE, &current) && current[8] == alternate && detail::host_lease && detail::owner_lease,
        "never overwrite a foreign query");
  Probe(peer.proxy, false, 0);
  Check(detail::ExchangeDisplaySlot(module, base, alternate, baseline[8]), "foreign owner restores query");
  official::Shutdown();
  Check(!detail::records && !detail::owner_lease && !detail::host_lease, "detached shared query cleaned up");
}
}  // namespace

int main() {
  const auto module = GetModuleHandleW(nullptr);
  ProbeDeviceShim(module);
  ProbeSharedTable(module);
  ReShadeVersion = "6.9.2";
  Check(!official::Initialize(module), "reject other versions");
  ReShadeVersion = "6.9.1";
  Check(official::Initialize(module), "initialize");
  Native native, other;
  auto* proxy = Direct3DSwapChain9::wrap(nullptr, static_cast<IDirect3DSwapChain9*>(&native));
  official::Chain* chain = proxy;
  auto* face = static_cast<IDirect3DSwapChain9Ex*>(proxy);
  MockDevice device{.methods = &DEVICE_TABLE, .primary = &native};
  MockDevice wrapper{.methods = &DEVICE_TABLE, .raw = &device, .primary = face};
  MockDevice unrelated{.methods = &DEVICE_TABLE, .primary = &other};
  native.device = &device;
  native.wrapper = &wrapper;
  void** original = nullptr;
  Check(detail::Face(chain) == face && detail::Copy(face, &original), "real public base conversion");
  api::swapchain_desc desc{};
  desc.back_buffer.texture.width = 1920;
  desc.back_buffer.texture.height = 1080;
  desc.fullscreen_state = true;
  desc.fullscreen_refresh_rate = 75;
  const auto request = [&] { official::Create(desc, native.pp.hDeviceWindow, true); };
  request();
  Check(!official::Init(chain) && !official::Attached(chain), "follow leaves table untouched");
  Probe(face, false, 0);
  official::Mode(true);
  native.deny = true;
  request();
  Check(!official::Init(chain), "proxy identity");
  native.deny = false;
  native.other = &other;
  request();
  Check(!official::Init(chain) && other.refs == 1 && native.refs == 1, "native controlling identity");
  native.other = nullptr;
  wrapper.deny = true;
  request();
  Check(!official::Init(chain), "device identity");
  wrapper.deny = false;
  wrapper.raw = &unrelated;
  request();
  Check(!official::Init(chain) && unrelated.refs == 1 && device.refs == 1, "device unwrapped identity");
  wrapper.raw = &device;
  device.primary = &other;
  request();
  Check(!official::Init(chain) && other.refs == 1, "same device but different implicit chain");
  device.primary = &native;
  native.pp.Windowed = FALSE;
  request();
  Check(!official::Init(chain), "native must be windowed");
  native.pp.Windowed = TRUE;
  Check(!official::Init(chain), "requests are consumed once");
  request();
  Check(official::Init(chain) && official::VirtualExclusive(chain) == true && official::Attached(chain), "initial attach");
  Check(wrapper.methods != &DEVICE_TABLE && device.methods == &DEVICE_TABLE, "only proxy device intercepted");
  detail::DeviceTable patched{}, unchanged{};
  Check(detail::Copy(wrapper.methods, &patched) && detail::Copy(device.methods, &unchanged)
        && patched == detail::Intercept(unchanged), "single device method replaced");
  Probe(face, true, 75);
  Probe(&native, false, 0);
  native.result = D3DERR_DEVICELOST;
  D3DPRESENT_PARAMETERS sentinel{.Windowed = TRUE};
  Check(detail::Face(chain)->GetPresentParameters(&sentinel) == D3DERR_DEVICELOST && sentinel.Windowed,
        "failure output preserved");
  D3DDISPLAYMODE lost{.Width = 77};
  Check(wrapper.Face()->GetDisplayMode(0, &lost) == D3DERR_DEVICELOST && lost.Width == 77, "device loss preserved");
  native.result = S_OK;
  desc.fullscreen_refresh_rate = 0;
  request();
  official::Release(chain);
  Check(wrapper.methods == &DEVICE_TABLE && wrapper.refs == 1 && device.refs == 1, "device table and refs at reset");
  Check(official::Init(chain) && official::VirtualExclusive(chain) == true, "request survives reset");
  Probe(face, true, 0);
  official::Mode(false);
  official::Mode(true);
  Check(official::Attached(chain) && official::VirtualExclusive(chain) == false, "do not revive stale virtual state");
  Probe(face, false, 0);
  request();
  official::Release(chain);
  official::Create(desc, native.pp.hDeviceWindow, false);
  Check(!official::Init(chain), "failed Reset followed by windowed ResetEx");
  void** table = nullptr;
  Check(detail::Copy(face, &table) && table == original && wrapper.methods == &DEVICE_TABLE, "restored original tables");
  request();
  official::Mode(false);
  official::Mode(true);
  Check(!official::Init(chain), "stale pending generation");
  desc.fullscreen_refresh_rate = std::numeric_limits<float>::infinity();
  request();
  Check(!official::Init(chain), "invalid refresh");
  desc.fullscreen_refresh_rate = 90;
  request();
  native.pp.BackBufferWidth = 1600;
  Check(!official::Init(chain), "size mismatch");
  native.pp.BackBufferWidth = 1920;
  request();
  Check(official::Init(chain), "re-attach");
  auto active = detail::Find(face);
  official::Release(chain);
  official::Shutdown();
  Check(detail::owner_lease && detail::host_lease && !official::Attached(chain), "active query lease");
  active.reset();
  official::Shutdown();
  Check(!detail::owner_lease && !detail::host_lease && native.refs == 1, "references released");
  Check(official::Initialize(module), "repeat load");
  official::Mode(true);
  request();
  Check(official::Init(chain), "repeat attachment");
  detail::Table foreign{};
  Check(detail::Copy(face, &table) && detail::Copy(original, &foreign)
        && detail::Exchange(face, table, foreign.data()), "fixture replaces table");
  Check(!official::Attached(chain) && !official::VirtualExclusive(chain), "ownership lost");
  official::Release(chain);
  official::Shutdown();
  Check(detail::owner_lease && detail::host_lease && detail::Copy(face, &table) && table == foreign.data()
        && wrapper.methods == &DEVICE_TABLE && device.refs == 1 && wrapper.refs == 1 && wrapper.calls,
        "do not overwrite a foreign table or unload its previous target");
  Check(detail::Exchange(face, foreign.data(), original) && !face->Release(), "fixture cleanup");
  std::printf("sdk=%u ptr=%zu fields=%zu/%zu/%zu\n", RESHADE_API_VERSION, sizeof(void*),
              offsetof(api::swapchain_desc, fullscreen_state), offsetof(api::swapchain_desc, fullscreen_refresh_rate),
              offsetof(api::swapchain_desc, sync_interval));
  nr::test::cross_api::Receipt("official-dx9");
}
