/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include "../../bridge/official_dxgi/compat.hpp"

#include <cstdio>
#include <cstdlib>
#include "parity_receipt.hpp"

namespace bridge = renodx::addons::dlss5::bridge;
namespace official = bridge::official_dxgi;
namespace detail = official::detail;
extern "C" __declspec(dllexport) const char* ReShadeVersion = "6.9.1";

namespace {
void Check(bool pass, const char* why) {
  if (pass) return;
  std::fprintf(stderr, "FAIL %s\n", why);
  std::exit(1);
}

// The fixture publishes the public COM surface and association that
// ReShade creates before init_swapchain, without a DXGI runtime.
struct Output final : IDXGIOutput {
  ULONG references = 1;
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
    *out = nullptr;
    if (id != IID_IUnknown && id != __uuidof(IDXGIOutput)) return E_NOINTERFACE;
    *out = static_cast<IDXGIOutput*>(this);
    AddRef();
    return S_OK;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++references; }
  ULONG STDMETHODCALLTYPE Release() override { return --references; }
  HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetParent(REFIID, void**) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetDesc(DXGI_OUTPUT_DESC*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetDisplayModeList(DXGI_FORMAT, UINT, UINT*, DXGI_MODE_DESC*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE FindClosestMatchingMode(const DXGI_MODE_DESC*, DXGI_MODE_DESC*, IUnknown*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE WaitForVBlank() override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE TakeOwnership(IUnknown*, BOOL) override { return E_NOTIMPL; }
  void STDMETHODCALLTYPE ReleaseOwnership() override {}
  HRESULT STDMETHODCALLTYPE GetGammaControlCapabilities(DXGI_GAMMA_CONTROL_CAPABILITIES*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetGammaControl(const DXGI_GAMMA_CONTROL*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetGammaControl(DXGI_GAMMA_CONTROL*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetDisplaySurface(IDXGISurface*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetDisplaySurfaceData(IDXGISurface*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetFrameStatistics(DXGI_FRAME_STATISTICS*) override { return E_NOTIMPL; }
};

struct Swap final : IDXGISwapChain4 {
  ULONG references = 1;
  Swap* native = nullptr;
  IDXGISwapChain* reverse = nullptr;
  official::Chain* subject = nullptr;
  HWND window = reinterpret_cast<HWND>(123);
  BOOL exclusive = FALSE;
  bool host_cache = false, lost = false, reject_snapshot = false, selected = false;
  UINT role = 0, presents = 0, targets = 0, writes = 0, sets = 0;
  HRESULT metadata_result = S_OK;
  HRESULT color_result = S_OK;
  HRESULT resize_result = DXGI_ERROR_INVALID_CALL;
  DXGI_RATIONAL refresh{60000, 1001};
  HRESULT output_result = E_NOTIMPL;
  IDXGIOutput* containing = nullptr;
  DXGI_COLOR_SPACE_TYPE signal = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
  UINT color_resets = 0;
  bridge::HdrMetadata snapshot{};

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
    *out = nullptr;
    if (id == detail::UNWRAPPED && native) {
      *out = static_cast<IDXGISwapChain*>(native);
      native->AddRef();
      return S_OK;
    }
    if (id != IID_IUnknown && id != __uuidof(IDXGISwapChain) && id != __uuidof(IDXGISwapChain4)
        && !(native && id == detail::RESHADE_CHAIN)) return E_NOINTERFACE;
    *out = static_cast<IDXGISwapChain4*>(this);
    AddRef();
    return S_OK;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++references; }
  ULONG STDMETHODCALLTYPE Release() override { return --references; }
  HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID id, UINT* length, void* out) override {
    if (native) return native->GetPrivateData(id, length, out);
    if (id == detail::RESHADE_CHAIN && *length == sizeof(reverse)) {
      std::memcpy(out, &reverse, sizeof(reverse));
    } else if (id == bridge::HDR_ROLE && *length == sizeof(role)) {
      std::memcpy(out, &role, sizeof(role));
    } else if (id == bridge::HDR_SNAPSHOT && *length == sizeof(snapshot)) {
      std::memcpy(out, &snapshot, sizeof(snapshot));
    } else {
      return DXGI_ERROR_NOT_FOUND;
    }
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID id, UINT length, const void* input) override {
    if (native) return native->SetPrivateData(id, length, input);
    if (id != bridge::HDR_SNAPSHOT) return E_FAIL;
    ++writes;
    if (!length && !input) {
      snapshot = {};
      return S_OK;
    }
    if (length != sizeof(snapshot) || !input || reject_snapshot) return E_FAIL;
    std::memcpy(&snapshot, input, sizeof(snapshot));
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE SetFullscreenState(BOOL active, IDXGIOutput*) override {
    ++sets;
    if (native) {
      host_cache = official::Set(subject, active != FALSE);
      if (host_cache) return S_OK;
      return native->SetFullscreenState(active, nullptr);
    }
    exclusive = active;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetFullscreenState(BOOL* active, IDXGIOutput** output) override {
    if (active) *active = native ? host_cache || native->exclusive : exclusive;
    if (output) *output = nullptr;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetDesc(DXGI_SWAP_CHAIN_DESC* desc) override {
    if (!desc) return E_POINTER;
    *desc = {};
    desc->OutputWindow = window;
    desc->SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    desc->Windowed = native ? !(host_cache || native->exclusive) : !exclusive;
    desc->BufferDesc.Width = 1920;
    desc->BufferDesc.Height = 1080;
    desc->BufferDesc.RefreshRate = native ? refresh : DXGI_RATIONAL{0, 1};
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetFullscreenDesc(DXGI_SWAP_CHAIN_FULLSCREEN_DESC* desc) override {
    if (!desc) return E_POINTER;
    *desc = {};
    desc->Windowed = !(native ? native->exclusive : exclusive);
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE ResizeTarget(const DXGI_MODE_DESC*) override {
    ++targets;
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE Present(UINT, UINT) override {
    ++presents;
    selected = official::Select(subject, window);
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE Present1(UINT sync, UINT flags, const DXGI_PRESENT_PARAMETERS*) override {
    return Present(sync, flags);
  }
  HRESULT STDMETHODCALLTYPE ResizeBuffers(UINT, UINT, UINT, DXGI_FORMAT, UINT) override {
    official::Release(subject, true);
    if (lost) return DXGI_ERROR_DEVICE_REMOVED;
    // A successful, unmodified ResizeBuffers drops the host's original
    // description override. The physical chain is windowed.
    if (resize_result == S_OK) {
      refresh = {0, 1};
    }
    Check(detail::Attach(GetModuleHandleW(nullptr), subject, native, window, {}, true), "resize rebind");
    return resize_result;
  }
  HRESULT STDMETHODCALLTYPE ResizeBuffers1(UINT c, UINT w, UINT h, DXGI_FORMAT f, UINT flags,
                                           const UINT*, IUnknown* const*) override {
    return ResizeBuffers(c, w, h, f, flags);
  }
  HRESULT STDMETHODCALLTYPE SetHDRMetaData(DXGI_HDR_METADATA_TYPE, UINT, void*) override { return metadata_result; }
  HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetParent(REFIID, void**) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetDevice(REFIID, void**) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetBuffer(UINT, REFIID, void**) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetContainingOutput(IDXGIOutput** result) override {
    *result = containing;
    if (*result) {
      (*result)->AddRef();
    }
    return output_result;
  }
  HRESULT STDMETHODCALLTYPE GetFrameStatistics(DXGI_FRAME_STATISTICS*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetLastPresentCount(UINT*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetDesc1(DXGI_SWAP_CHAIN_DESC1*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetHwnd(HWND*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetCoreWindow(REFIID, void**) override { return E_NOTIMPL; }
  BOOL STDMETHODCALLTYPE IsTemporaryMonoSupported() override { return FALSE; }
  HRESULT STDMETHODCALLTYPE GetRestrictToOutput(IDXGIOutput**) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetBackgroundColor(const DXGI_RGBA*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetBackgroundColor(DXGI_RGBA*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetRotation(DXGI_MODE_ROTATION) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetRotation(DXGI_MODE_ROTATION*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetSourceSize(UINT, UINT) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetSourceSize(UINT*, UINT*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetMaximumFrameLatency(UINT) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetMaximumFrameLatency(UINT*) override { return E_NOTIMPL; }
  HANDLE STDMETHODCALLTYPE GetFrameLatencyWaitableObject() override { return nullptr; }
  HRESULT STDMETHODCALLTYPE SetMatrixTransform(const DXGI_MATRIX_3X2_F*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetMatrixTransform(DXGI_MATRIX_3X2_F*) override { return E_NOTIMPL; }
  UINT STDMETHODCALLTYPE GetCurrentBackBufferIndex() override { return 1; }
  HRESULT STDMETHODCALLTYPE CheckColorSpaceSupport(DXGI_COLOR_SPACE_TYPE, UINT*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetColorSpace1(DXGI_COLOR_SPACE_TYPE space) override {
    if (signal == space) return color_result;
    ++color_resets;
    official::Release(subject, true);
    const auto role_before = native->role;
    native->role = 0;
    if (SUCCEEDED(color_result)) signal = space;
    native->role = role_before;
    Check(detail::Attach(GetModuleHandleW(nullptr), subject, native, window, {}, true), "color rebind");
    return color_result;
  }
};

__declspec(noinline) void Exercise(IDXGISwapChain4* app, Swap* native, Swap* proxy) {
  auto* chain = proxy->subject;
  BOOL fullscreen = FALSE;
  DXGI_SWAP_CHAIN_DESC desc{};
  DXGI_SWAP_CHAIN_FULLSCREEN_DESC mode{};
  Check(official::Attached(chain) && official::Read(chain) && official::Get(chain)
            && app->GetFullscreenState(&fullscreen, nullptr) == S_OK
            && fullscreen && app->GetDesc(&desc) == S_OK && !desc.Windowed && app->GetFullscreenDesc(&mode) == S_OK
            && !mode.Windowed && mode.RefreshRate.Denominator == 1001 && !native->exclusive, "first visible reads");
  Check(app->GetCurrentBackBufferIndex() == 1 && !official::Set(chain, true), "untouched slots and init notification");
  Output monitor;
  IDXGIOutput* target = &monitor;
  fullscreen = FALSE;
  Check(app->GetFullscreenState(&fullscreen, &target) == E_NOTIMPL && !target && !fullscreen,
        "output lookup failure cannot publish fullscreen success");
  proxy->output_result = S_OK;
  Check(app->GetFullscreenState(nullptr, &target) == DXGI_ERROR_NOT_FOUND && !target, "missing target is not success");
  proxy->containing = &monitor;
  Check(app->GetFullscreenState(nullptr, &target) == S_OK && target == &monitor && monitor.references == 2,
        "target-only query transfers one reference");
  target->Release();
  Check(app->GetFullscreenState(&fullscreen, nullptr) == S_OK && fullscreen && monitor.references == 1,
        "no target requested");
  proxy->output_result = DXGI_ERROR_NOT_CURRENTLY_AVAILABLE;
  Check(app->GetFullscreenState(nullptr, &target) == DXGI_ERROR_NOT_CURRENTLY_AVAILABLE
            && !target && monitor.references == 1, "failed lookup cannot leak an output reference");
  proxy->containing = nullptr;
  constexpr auto pq = DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
  Check(app->SetColorSpace1(pq) == S_OK && proxy->color_resets == 1 && official::Attached(chain)
            && official::Read(chain) && official::Get(chain), "first PQ change retains virtual exclusive");
  proxy->resize_result = S_OK;
  Check(app->ResizeBuffers(2, 0, 0, DXGI_FORMAT_UNKNOWN, 0) == S_OK && !proxy->refresh.Numerator
            && app->GetDesc(&desc) == S_OK && desc.BufferDesc.RefreshRate.Numerator == 60000
            && desc.BufferDesc.RefreshRate.Denominator == 1001 && app->GetFullscreenDesc(&mode) == S_OK
            && mode.RefreshRate.Numerator == 60000 && mode.RefreshRate.Denominator == 1001,
        "resize preserves exact explicit creation rate after color rebind");
  proxy->resize_result = DXGI_ERROR_INVALID_CALL;
  DXGI_MODE_DESC requested{};
  requested.RefreshRate = {120, 1};
  requested.Scaling = DXGI_MODE_SCALING_CENTERED;
  Check(app->ResizeTarget(nullptr) == DXGI_ERROR_INVALID_CALL && app->ResizeTarget(&requested) == S_OK
            && app->GetFullscreenDesc(&mode) == S_OK && mode.RefreshRate.Numerator == 120
            && app->GetDesc(&desc) == S_OK && desc.BufferDesc.Scaling == requested.Scaling
            && !proxy->targets && !native->targets, "no physical target resize");
  Check(app->ResizeBuffers(2, 0, 0, DXGI_FORMAT_UNKNOWN, 0) == DXGI_ERROR_INVALID_CALL
            && app->ResizeBuffers1(2, 0, 0, DXGI_FORMAT_UNKNOWN, 0, nullptr, nullptr) == DXGI_ERROR_INVALID_CALL
            && official::Read(chain) && app->GetFullscreenDesc(&mode) == S_OK && mode.RefreshRate.Numerator == 120,
        "failed resize preserves committed mode");
  Check(app->SetFullscreenState(FALSE, nullptr) == S_OK && !official::Read(chain) && !official::Get(chain),
        "game leaves exclusive");
  Check(app->SetFullscreenState(TRUE, nullptr) == S_OK && official::Read(chain) && official::Get(chain)
            && !native->exclusive && proxy->host_cache && app->GetDesc(&desc) == S_OK
            && !desc.BufferDesc.RefreshRate.Numerator && app->GetFullscreenDesc(&mode) == S_OK
            && !mode.RefreshRate.Numerator, "new Set without target rate does not revive a previous request");
  // A measured physical rate alone cannot establish a request in this mode.
  proxy->refresh = {75, 1};
  proxy->resize_result = S_OK;
  Check(app->ResizeBuffers1(2, 0, 0, DXGI_FORMAT_UNKNOWN, 0, nullptr, nullptr) == S_OK
            && app->GetDesc(&desc) == S_OK && !desc.BufferDesc.RefreshRate.Numerator
            && app->GetFullscreenDesc(&mode) == S_OK && !mode.RefreshRate.Numerator,
        "do not infer a requested rate from a physical description");
  official::Mode(false);
  Check(!official::Read(chain) && !official::Get(chain) && app->GetDesc(&desc) == S_OK && desc.Windowed
            && app->ResizeTarget(&requested) == E_NOTIMPL && proxy->targets == 1, "Follow masks only our old Set");
  official::Mode(true);
  Check(!official::Read(chain) && !official::Get(chain), "old generation cannot revive");
  native->exclusive = TRUE;
  Check(app->Present(1, 0) == S_OK && proxy->selected && app->Present1(1, 0, nullptr) == S_OK
            && proxy->presents == 2 && native->exclusive && !official::Read(chain), "flip remains physical");
  native->exclusive = FALSE;
  DXGI_HDR_METADATA_HDR10 value{};
  value.MaxContentLightLevel = 700;
  Check(app->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_HDR10, sizeof(value), &value) == S_OK && !native->writes,
        "unmarked chain remains untouched");
  native->role = bridge::HDR_SOURCE;
  Check(app->SetColorSpace1(pq) == S_OK && proxy->color_resets == 1 && official::Attached(chain)
            && app->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_HDR10, sizeof(value), &value) == S_OK,
        "HDR10 after repeated request with unchanged signal");
  value.MaxContentLightLevel = 1200;
  Check(bridge::ReadSourceMetadata(*native).value.MaxContentLightLevel == 700, "snapshot owns data");
  proxy->color_result = E_FAIL;
  Check(app->SetColorSpace1(DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709) == E_FAIL && proxy->color_resets == 2
            && official::Attached(chain) && !official::Read(chain) && !official::Get(chain)
            && bridge::ReadSourceMetadata(*native).value.MaxContentLightLevel == 700, "failed color change rebinds");
  Check(app->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_NONE, 0, nullptr) == S_OK
            && bridge::ReadSourceMetadata(*native).kind == bridge::HdrMetadataKind::CLEAR, "metadata clear");
  Check(app->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_HDR10, 1, &value) == S_OK
            && bridge::ReadSourceMetadata(*native).kind == bridge::HdrMetadataKind::UNKNOWN, "invalid metadata");
  native->reject_snapshot = true;
  Check(app->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_HDR10, sizeof(value), &value) == S_OK
            && native->writes == 5 && !native->snapshot.value.MaxContentLightLevel, "failed snapshot clears stale data");
  native->role = bridge::HDR_FORWARD;
  Check(app->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_NONE, 0, nullptr) == S_OK && native->writes == 5,
        "does not claim carrier forwarding");
  proxy->lost = true;
  Check(app->ResizeBuffers(2, 0, 0, DXGI_FORMAT_UNKNOWN, 0) == DXGI_ERROR_DEVICE_REMOVED
            && !official::Attached(chain) && !official::Read(chain)
            && detail::bindings.empty(), "no init after lost device retires hook");
}

__declspec(noinline) void ExerciseInitialHdr(IDXGISwapChain4* app, Swap* native, Swap* proxy) {
  // A game may send its metadata before the first Present and may never
  // call SetColorSpace1 when the chain already has the requested signal.
  constexpr auto pq = DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
  proxy->signal = pq;
  proxy->color_result = S_OK;
  native->role = bridge::HDR_SOURCE;
  native->reject_snapshot = false;
  const auto before = proxy->color_resets;
  DXGI_HDR_METADATA_HDR10 value{};
  value.MaxContentLightLevel = 950;
  Check(app->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_HDR10, sizeof(value), &value) == S_OK
            && bridge::ReadSourceMetadata(*native).value.MaxContentLightLevel == 950
            && official::Attached(proxy->subject) && !official::Read(proxy->subject), "metadata without SetColorSpace1");
  value.MaxContentLightLevel = 600;
  Check(app->SetColorSpace1(pq) == S_OK && before == proxy->color_resets
            && app->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_HDR10, sizeof(value), &value) == S_OK
            && bridge::ReadSourceMetadata(*native).value.MaxContentLightLevel == 600, "first request keeps PQ");
  Check(app->SetColorSpace1(DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709) == S_OK && app->SetColorSpace1(pq) == S_OK
            && before + 2 == proxy->color_resets && official::Attached(proxy->subject), "SDR to PQ rebind");
  value.MaxContentLightLevel = 1350;
  Check(app->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_HDR10, sizeof(value), &value) == S_OK
            && bridge::ReadSourceMetadata(*native).value.MaxContentLightLevel == 1350, "first metadata after PQ change");
}

__declspec(noinline) void CheckOverlayForwarding(IDXGISwapChain4* app, Swap* proxy) {
  BOOL fullscreen = TRUE;
  DXGI_SWAP_CHAIN_DESC desc{};
  DXGI_SWAP_CHAIN_FULLSCREEN_DESC mode{};
  Check(app->GetFullscreenState(&fullscreen, nullptr) == S_OK && !fullscreen
            && app->GetDesc(&desc) == S_OK && desc.Windowed
            && app->GetFullscreenDesc(&mode) == S_OK && mode.Windowed, "overlay forwards original windowed reads");
  const auto targets = proxy->targets;
  DXGI_MODE_DESC target{};
  target.RefreshRate = {144, 1};
  Check(app->ResizeTarget(&target) == E_NOTIMPL && proxy->targets == targets + 1, "overlay forwards ResizeTarget");
  Check(app->Present(1, 0) == S_OK && !proxy->selected, "overlay forwards Present without policy");
  Check(app->SetFullscreenState(TRUE, nullptr) == S_OK && proxy->native->exclusive
            && app->SetFullscreenState(FALSE, nullptr) == S_OK && !proxy->native->exclusive,
        "overlay forwards both fullscreen transitions");
}
}  // namespace

int main() {
  const auto module = GetModuleHandleW(nullptr);
  Check(official::Initialize(module), "official version");
  official::Mode(true);
  auto native = std::make_unique<Swap>();
  auto proxy = std::make_unique<Swap>();
  auto other = std::make_unique<Swap>();
  auto* chain = reinterpret_cast<official::Chain*>(static_cast<uintptr_t>(42));
  proxy->subject = chain;
  detail::Identity identity{};
  native->reverse = reinterpret_cast<IDXGISwapChain*>(static_cast<uintptr_t>(1));
  Check(!detail::Verify(module, native.get(), &identity), "reject malformed private data");
  native->reverse = proxy.get();
  proxy->native = other.get();
  Check(!detail::Verify(module, native.get(), &identity), "reject wrong unwrapped chain");
  proxy->native = native.get();
  Check(detail::Verify(module, native.get(), &identity), "verified proxy");

  // Same dimensions and visibility. Only the overlay's method probe must see
  // the unmodified host table, even while the add-on is still loaded.
  for (const bool probe : {false, true}) {
    WNDCLASSW wc{};
    wc.hInstance = module;
    wc.lpfnWndProc = DefWindowProcW;
    wc.lpszClassName = probe ? L"EOSOVHDummyWindowClass" : L"NexusHiddenOutput";
    Check(RegisterClassW(&wc) != 0, "register hidden window");
    auto window = CreateWindowW(wc.lpszClassName, L"", WS_POPUP, 0, 0, 2, 2, nullptr, nullptr, module, nullptr);
    Check(window != nullptr, "create hidden window");
    const bool attached = detail::Attach(module, chain, native.get(), window, {}, false);
    void** seen = nullptr;
    Check(detail::Copy(proxy.get(), &seen) && (seen == identity.base) == probe && attached != probe,
          "overlay probe keeps host methods and a hidden game output still binds");
    official::Release(chain, false);
    Check(DestroyWindow(window) && UnregisterClassW(wc.lpszClassName, module), "release hidden window");
  }
  reshade::api::swapchain_desc desc{};
  desc.fullscreen_state = true;
  desc.fullscreen_refresh_rate = 60000.f / 1001.f;
  desc.back_buffer.texture.width = 1920;
  desc.back_buffer.texture.height = 1080;
  official::Create(official::Type::d3d11, desc, proxy->window, true);
  Check(detail::Attach(module, chain, native.get(), proxy->window, detail::creation, false), "install on game face");
  Check(!detail::Attach(module, chain, native.get(), proxy->window, {}, false), "no double owner");
  Exercise(proxy.get(), native.get(), proxy.get());
  void** table = nullptr;
  Check(detail::Copy(proxy.get(), &table) && table == identity.base && native->references == 1
            && proxy->references == 1 && other->references == 1, "restore vtable and COM references");
  Check(!detail::Attach(module, chain, native.get(), proxy->window, {}, true), "reject unrelated resize event");
  official::Mode(false);
  Check(detail::Attach(module, chain, native.get(), proxy->window, {}, false), "Follow still observes source metadata");
  ExerciseInitialHdr(proxy.get(), native.get(), proxy.get());
  auto outstanding = detail::Find(chain);
  official::Release(chain, false);
  official::Shutdown();
  Check(!official::Attached(chain) && detail::owner_lease && detail::host_lease && !detail::retained,
        "active caller retains code through device shutdown");
  outstanding.reset();
  official::Shutdown();
  Check(!detail::owner_lease && !detail::host_lease && !detail::retained, "normal unload releases leases");
  ReShadeVersion = "6.9.2";
  Check(!official::Initialize(module), "unknown version refused");
  ReShadeVersion = "6.9.1 UNOFFICIAL";
  Check(official::Initialize(module), "same version source build");
  official::Mode(true);
  official::Create(official::Type::d3d11, desc, proxy->window, true);
  const auto stale = detail::creation;
  official::Mode(false);
  official::Mode(true);
  proxy->host_cache = false;
  Check(detail::Attach(module, chain, native.get(), proxy->window, stale, false)
            && official::Attached(chain) && !official::Read(chain) && !official::Get(chain), "reject stale creation");
  official::Release(chain, false);
  official::Create(official::Type::d3d11, desc, proxy->window, true);
  Check(detail::Attach(module, chain, native.get(), proxy->window, detail::creation, false)
            && official::Read(chain) && official::Get(chain) && !native->exclusive, "active before overlay");
  // An overlay can copy our live table and forward every slot it does not own.
  detail::Table foreign{};
  Check(detail::Copy(proxy.get(), &table) && table != identity.base
            && detail::Copy(table, &foreign) && detail::Exchange(proxy.get(), table, foreign.data()),
        "fixture installs a forwarding overlay");
  Check(!official::Attached(chain) && !official::Read(chain) && !official::Get(chain), "foreign owner invalidates reads");
  CheckOverlayForwarding(proxy.get(), proxy.get());
  official::Release(chain, false);
  official::Shutdown();
  Check(detail::Copy(proxy.get(), &table) && table == foreign.data() && detail::retained
            && detail::owner_lease && detail::host_lease, "do not overwrite a foreign owner or unload its prior target");
  CheckOverlayForwarding(proxy.get(), proxy.get());
  Check(detail::Exchange(proxy.get(), foreign.data(), identity.base), "fixture restores its own table");
  nr::test::cross_api::Receipt("official-dxgi");
}
