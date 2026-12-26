/* Copyright (C) 2026. SPDX-License-Identifier: MIT */

#include <cstdio>
#include <cstdlib>

#include "../../bridge/frontend.cpp"
#include <vulkan_test_api_stubs.hpp>

namespace {
using bridge::SourceLatency;

void Check(bool condition, const char* what) {
  if (condition) return;
  std::fprintf(stderr, "FAIL source latency: %s\n", what);
  std::exit(1);
}

struct Device final : IDXGIDevice1 {
  ULONG references = 1;
  UINT latency = 3;
  UINT reads = 0;
  UINT writes = 0;
  UINT failed_read = 0;
  bool reject = false;
  bool ignore = false;

  HRESULT STDMETHODCALLTYPE GetMaximumFrameLatency(UINT* result) override {
    if (++reads == failed_read) return E_FAIL;
    *result = latency;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE SetMaximumFrameLatency(UINT value) override {
    ++writes;
    if (reject) return DXGI_ERROR_DEVICE_REMOVED;
    if (!ignore) latency = value;
    return S_OK;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++references; }
  ULONG STDMETHODCALLTYPE Release() override { return --references; }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void**) override { return E_NOINTERFACE; }
  HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetParent(REFIID, void**) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetAdapter(IDXGIAdapter**) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE CreateSurface(const DXGI_SURFACE_DESC*, UINT, DXGI_USAGE, const DXGI_SHARED_RESOURCE*,
                                          IDXGISurface**) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE QueryResourceResidency(IUnknown* const*, DXGI_RESIDENCY*, UINT) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetGPUThreadPriority(INT) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetGPUThreadPriority(INT*) override { return E_NOTIMPL; }
};

struct NativeChain {
  Device device;
  UINT flags = 0;
  UINT descriptions = 0;
  bool legacy = false;

  HRESULT GetDesc(DXGI_SWAP_CHAIN_DESC* desc) {
    ++descriptions;
    desc->Flags = flags;
    return S_OK;
  }
  HRESULT GetDevice(REFIID iid, void** address) {
    if (legacy || iid != __uuidof(IDXGIDevice1)) return E_NOINTERFACE;
    device.AddRef();
    *address = static_cast<IDXGIDevice1*>(&device);
    return S_OK;
  }
};

void TestControl() {
  for (const auto* invalid : {"", "-1", "1x", "1.0", "17", "4294967296"}) {
    Check(!SourceLatency::Parse(invalid), "invalid limit");
  }
  Check(SourceLatency::Parse({"1\0", 2}) == 1 && SourceLatency::Parse("16") == 16
            && !SourceLatency::Parse({"1\0" "2\0", 4}), "INI element boundaries");
  NativeChain chain;
  auto& device = chain.device;
  {
    SourceLatency control;
    Check(!control.Apply(&chain, 0) && !control.Apply(&chain, 17) && !chain.descriptions, "disabled");
    const auto result = control.Apply(&chain, 1);
    Check(result && result->result == S_OK && result->original == 3 && result->observed == 1, "read-back");
    Check(!control.Apply(&chain, 1) && device.writes == 1 && device.reads == 2, "no polling or repeated writes");
    control.Restore();
    Check(device.latency == 3 && device.references == 1, "suspend");
    Check(control.Apply(&chain, 2)->observed == 2, "resume");
    device.latency = 1;
    control.Restore();
    Check(!control.Apply(&chain, 2) && device.writes == 3 && device.latency == 1, "external owner");
  }
  {
    SourceLatency control;
    Check(control.Apply(&chain, 2)->result == S_FALSE && device.writes == 3, "never increase");
  }
  {
    SourceLatency control;
    chain.flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
    Check(control.Apply(&chain, 1)->result == DXGI_ERROR_UNSUPPORTED && device.writes == 3, "waitable chain");
  }
  {
    SourceLatency control;
    chain.flags = 0;
    chain.legacy = true;
    Check(control.Apply(&chain, 1)->result == E_NOINTERFACE && !control.Apply(&chain, 1), "old DXGI");
  }
  for (unsigned failure = 1; failure <= 4; ++failure) {
    NativeChain probe;
    probe.device.failed_read = failure <= 2 ? failure : 0;
    probe.device.reject = failure == 3;
    probe.device.ignore = failure == 4;
    SourceLatency control;
    Check(control.Apply(&probe, 1)->result != S_OK && !control.Apply(&probe, 1), "driver failure");
    Check(probe.device.references == 1 && probe.device.latency == 3, "failed write or verification restored");
  }
}

struct Adapter final : nr::test::vk::DeviceApiStubs {
  explicit Adapter(api::device_api value) : type(value) {}
  api::device_api get_api() const override { return type; }
  api::device_api type;
};

struct Source final : api::swapchain {
  explicit Source(Adapter* owner) : parent(owner) {}
  Adapter* parent;
  uint64_t state = 0;
  uint64_t get_native() const override { return 0; }
  void get_private_data(const uint8_t*, uint64_t* value) const override { *value = state; }
  void set_private_data(const uint8_t*, uint64_t value) override { state = value; }
  api::device* get_device() override { return parent; }
  void* get_hwnd() const override { return nullptr; }
  api::resource get_back_buffer(uint32_t) override { return {}; }
  uint32_t get_back_buffer_count() const override { return 1; }
  uint32_t get_current_back_buffer_index() const override { return 0; }
  bool check_color_space_support(api::color_space) const override { return false; }
  api::color_space get_color_space() const override { return api::color_space::srgb; }
  SourceLatency& Policy() { return static_cast<api::swapchain&>(*this).get_private_data<Output>()->latency; }
};

void TestRegistration(api::device_api type) {
  // Use the real source lifecycle with no window, device creation or Present.
  Adapter first(type), independent(type);
  Source game(&first), secondary(&first), other(&independent);
  NativeChain primary, separate;
  Init(&game, false);
  Check(game.Policy().Apply(&primary, 1)->result == S_OK, "first chain");
  Init(&other, false);
  Check(other.Policy().Apply(&separate, 1)->result == S_OK && primary.device.latency == 1, "independent devices");
  Init(&secondary, false);
  Check(primary.device.latency == 3 && primary.device.references == 1, "restore before secondary Present");
  Check(!secondary.Policy().Apply(&primary, 1) && !game.Policy().Apply(&primary, 1), "shared device inhibited");
  Destroy(&secondary, true);
  Init(&secondary, true);
  Check(!secondary.Policy().Apply(&primary, 1) && primary.device.writes == 2, "secondary resize");
  Destroy(&secondary, false);
  Destroy(&game, false);
  Check(separate.device.latency == 1, "unrelated owner unaffected");
  Destroy(&other, false);
  Check(separate.device.latency == 3 && separate.device.references == 1 && active_chains.empty(), "teardown");
}
}  // namespace

int main() {
  TestControl();
  accepting = true;
  source_max_frame_latency = 1;
  Check(!ControlsLatency(api::device_api::d3d12) && !ControlsLatency(api::device_api::opengl), "unrelated APIs");
  TestRegistration(api::device_api::d3d10);
  TestRegistration(api::device_api::d3d11);
  std::printf("PASS source latency evidence=CPU+MOCK bits=%zu config=1 ownership=1 multichain=1\n", sizeof(void*) * 8);
}
