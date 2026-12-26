/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <d3d11.h>

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "../temporal_dxgi_native.hpp"
#include "../temporal_guides.hpp"
#include "../temporal/standalone_xefg_output_factory.hpp"

namespace dxgi = renodx::addons::dlss5::temporal_dxgi;
namespace guides = renodx::addons::dlss5::temporal_guides;
using Microsoft::WRL::ComPtr;

namespace {
unsigned checks = 0;
void Check(bool value, std::string_view message) {
  ++checks;
  if (!value) throw std::runtime_error(std::string(message));
}

// Identity-only COM fixture: no device, GPU or physical presenter is emulated.
struct SourceSwapchain : IDXGISwapChain2 {
  ULONG references = 1;
  HRESULT query_result = S_OK;
  HRESULT size_result = S_OK;
  SourceSwapchain* receiver = nullptr;
  BOOL exclusive = FALSE;
  HRESULT fullscreen_result = S_OK;
  unsigned fullscreen_queries = 0;
  UINT width = 96, height = 64;
  unsigned size_queries = 0;
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** output) override {
    if (output == nullptr) return E_POINTER;
    *output = nullptr;
    constexpr GUID unwrapped{0x7f2c9a11, 0x3b4e, 0x4d6a, {0x81, 0x2f, 0x5e, 0x9c, 0xd3, 0x7a, 0x1b, 0x42}};
    if (iid == unwrapped && receiver) return receiver->QueryInterface(IID_IUnknown, output);
    if (iid != IID_IUnknown && iid != __uuidof(IDXGISwapChain) && iid != __uuidof(IDXGISwapChain2)) return E_NOINTERFACE;
    if (FAILED(query_result)) return query_result;
    *output = static_cast<IDXGISwapChain2*>(this);
    AddRef();
    return S_OK;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++references; }
  ULONG STDMETHODCALLTYPE Release() override { return --references; }
  HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetParent(REFIID, void**) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetDevice(REFIID, void**) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE Present(UINT, UINT) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetBuffer(UINT, REFIID, void**) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetFullscreenState(BOOL, IDXGIOutput*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetFullscreenState(BOOL* actual, IDXGIOutput**) override {
    ++fullscreen_queries;
    *actual = exclusive;
    return fullscreen_result;
  }
  HRESULT STDMETHODCALLTYPE GetDesc(DXGI_SWAP_CHAIN_DESC*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE ResizeBuffers(UINT, UINT, UINT, DXGI_FORMAT, UINT) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE ResizeTarget(const DXGI_MODE_DESC*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetContainingOutput(IDXGIOutput**) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetFrameStatistics(DXGI_FRAME_STATISTICS*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetLastPresentCount(UINT*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetDesc1(DXGI_SWAP_CHAIN_DESC1*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetFullscreenDesc(DXGI_SWAP_CHAIN_FULLSCREEN_DESC*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetHwnd(HWND*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetCoreWindow(REFIID, void**) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE Present1(UINT, UINT, const DXGI_PRESENT_PARAMETERS*) override { return E_NOTIMPL; }
  BOOL STDMETHODCALLTYPE IsTemporaryMonoSupported() override { return FALSE; }
  HRESULT STDMETHODCALLTYPE GetRestrictToOutput(IDXGIOutput**) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetBackgroundColor(const DXGI_RGBA*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetBackgroundColor(DXGI_RGBA*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetRotation(DXGI_MODE_ROTATION) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetRotation(DXGI_MODE_ROTATION*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetSourceSize(UINT, UINT) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetSourceSize(UINT* out_width, UINT* out_height) override {
    ++size_queries;
    *out_width = width;
    *out_height = height;
    return size_result;
  }
  HRESULT STDMETHODCALLTYPE SetMaximumFrameLatency(UINT) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetMaximumFrameLatency(UINT*) override { return E_NOTIMPL; }
  HANDLE STDMETHODCALLTYPE GetFrameLatencyWaitableObject() override { return nullptr; }
  HRESULT STDMETHODCALLTYPE SetMatrixTransform(const DXGI_MATRIX_3X2_F*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetMatrixTransform(DXGI_MATRIX_3X2_F*) override { return E_NOTIMPL; }
};

guides::Frame Frame(dxgi::SourceSize size, uint64_t sequence) {
  return {.output = {.swapchain = 7, .device = 5, .generation = 1},
          .source = {.kind = guides::frame_policy::SourceKind::APPLICATION, .source = 7, .generation = 1, .sequence = sequence},
          .time = {.ticks = static_cast<int64_t>(sequence * 16'666'667)},
          .region = {.width = size.width, .height = size.height}};
}

void MockCases() {
  {
    using renodx::addons::dlss5::temporal_backend::standalone_xefg_output::PhysicalFullscreen;
    SourceSwapchain proxy, receiver;
    proxy.receiver = &receiver;
    proxy.exclusive = TRUE;
    PhysicalFullscreen physical;
    receiver.fullscreen_result = DXGI_STATUS_MODE_CHANGE_IN_PROGRESS;
    physical.Observe(physical.Read(&proxy));
    Check(!physical.LastConfirmedWindowed() && !physical.mode.Windowed() && physical.recheck,
          "an unavailable initial reading cannot establish a windowed receiver");
    receiver.fullscreen_result = S_OK;
    physical.Observe(physical.Read(&proxy), DXGI_STATUS_MODE_CHANGE_IN_PROGRESS);
    Check(physical.mode.Windowed() && physical.recheck && !proxy.fullscreen_queries && receiver.fullscreen_queries == 2,
          "an in-progress virtual exclusive request still has a windowed physical receiver");
    receiver.exclusive = TRUE;
    physical.Observe(physical.Read(&proxy, false));
    Check(physical.mode.exclusive && !physical.recheck && !proxy.fullscreen_queries, "the receiver completed a real transition");
    receiver.exclusive = FALSE;
    receiver.fullscreen_result = E_FAIL;
    physical.Observe(physical.Read(&proxy));
    Check(physical.mode.query == E_FAIL && physical.mode.exclusive && physical.recheck,
          "failed readback preserves the last confirmed exclusive state");
    receiver.fullscreen_result = S_OK;
    physical.Observe(physical.Read(&proxy));
    Check(physical.mode.Windowed() && !physical.recheck, "the receiver confirms windowed recovery");
    proxy.receiver = nullptr;
    physical.Observe(physical.Read(&proxy));
    Check(physical.mode.query == E_NOINTERFACE && !physical.mode.Windowed() && physical.LastConfirmedWindowed()
              && !proxy.fullscreen_queries,
          "lost receiver never falls back to the application's virtual fullscreen report");
    PhysicalFullscreen direct;
    direct.Observe(direct.Read(&proxy));
    Check(direct.mode.exclusive && proxy.fullscreen_queries == 1 && receiver.references == 1 && proxy.references == 1,
          "direct readback works without retaining an extra swapchain reference");
  }
  SourceSwapchain chain;
  auto size = dxgi::ReadSourceSize(&chain, 96, 64);
  Check(size && size->width == 96 && size->height == 64, "initial full source");
  guides::Sequence first;
  guides::Sequence other;
  first.Observe(Frame(*size, 1));
  other.Observe(Frame(*size, 1));
  first.Observe(Frame(*size, 2));
  other.Observe(Frame(*size, 2));
  Check(first.pair.continuous && other.pair.continuous, "both outputs initially continuous");
  chain.width = 48;
  chain.height = 32;
  size = dxgi::ReadSourceSize(&chain, 96, 64);
  Check(size && size->width == 48 && size->height == 32, "source crop independent of fixed backing");
  first.Observe(Frame(*size, 3));
  Check(!first.pair.continuous && first.pair.current.region.x == 0 && first.pair.current.region.y == 0,
        "crop transition invalidates only affected sequence at top left");
  Check(other.pair.continuous && other.pair.current.region.width == 96, "other output unchanged");
  first.Observe(Frame(*size, 4));
  Check(first.pair.continuous, "unchanged crop resumes history");
  first.Observe(Frame(*dxgi::ReadSourceSize(&chain, 96, 64), 5));
  Check(first.pair.continuous, "no resize or scroll event needed to retain source");
  chain.width = 96;
  chain.height = 64;
  first.Observe(Frame(*dxgi::ReadSourceSize(&chain, 96, 64), 6));
  Check(!first.pair.continuous, "expanding source does not reuse cropped history");
  chain.width = 0;
  Check(!dxgi::ReadSourceSize(&chain, 96, 64), "zero source rejected");
  chain.width = 97;
  Check(!dxgi::ReadSourceSize(&chain, 96, 64), "source wider than backing rejected");
  chain.width = 96;
  chain.height = 65;
  Check(!dxgi::ReadSourceSize(&chain, 96, 64), "source taller than backing rejected");
  chain.height = 64;
  chain.size_result = DXGI_ERROR_DEVICE_REMOVED;
  Check(!dxgi::ReadSourceSize(&chain, 96, 64), "failed source query not full-buffer evidence");
  chain.size_result = S_OK;
  chain.query_result = E_FAIL;
  Check(!dxgi::ReadSourceSize(&chain, 96, 64), "failed interface query not legacy evidence");
  chain.query_result = E_NOINTERFACE;
  const auto before = chain.size_queries;
  size = dxgi::ReadSourceSize(&chain, 96, 64);
  Check(size && size->width == 96 && size->height == 64 && chain.size_queries == before,
        "legacy no-SC2 chain preserves full source without calling a new interface");
  Check(chain.references == 1, "all interface acquisitions released");
  Check(!dxgi::ReadSourceSize(nullptr, 96, 64), "null chain rejected");
  Check(!dxgi::ReadSourceSize(&chain, 0, 64) && !dxgi::ReadSourceSize(&chain, 96, 0), "zero backing rejected");
  std::cout << "MOCK source_domain_checks=" << checks << '\n';
}

void NativeCases() {
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  Check(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                  D3D11_SDK_VERSION, &device, nullptr, &context)), "WARP device");
  ComPtr<IDXGIDevice> dxgi_device;
  ComPtr<IDXGIAdapter> adapter;
  ComPtr<IDXGIFactory2> factory;
  Check(SUCCEEDED(device.As(&dxgi_device)) && SUCCEEDED(dxgi_device->GetAdapter(&adapter))
            && SUCCEEDED(adapter->GetParent(IID_PPV_ARGS(&factory))), "native DXGI factory");
  DXGI_SWAP_CHAIN_DESC1 description{};
  description.Width = 96;
  description.Height = 64;
  description.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  description.SampleDesc.Count = 1;
  description.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
  description.BufferCount = 2;
  description.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
  description.Scaling = DXGI_SCALING_STRETCH;
  description.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
  ComPtr<IDXGISwapChain1> chain;
  Check(SUCCEEDED(factory->CreateSwapChainForComposition(device.Get(), &description, nullptr, &chain)),
        "native composition allocation (not attached or presented)");
  ComPtr<IDXGISwapChain2> source;
  ComPtr<ID3D11Texture2D> buffer;
  Check(SUCCEEDED(chain.As(&source)) && SUCCEEDED(chain->GetBuffer(0, IID_PPV_ARGS(&buffer))), "actual source and backing");
  const auto original = buffer.Get();
  D3D11_TEXTURE2D_DESC backing{};
  buffer->GetDesc(&backing);
  const auto full = dxgi::ReadSourceSize(chain.Get(), backing.Width, backing.Height);
  Check(full && full->width == 96 && full->height == 64, "native initial source");
  Check(SUCCEEDED(source->SetSourceSize(48, 32)), "native crop accepted without ResizeBuffers");
  const auto crop = dxgi::ReadSourceSize(chain.Get(), backing.Width, backing.Height);
  Check(crop && crop->width == 48 && crop->height == 32, "actual accepted native crop");
  ComPtr<ID3D11Texture2D> same_buffer;
  Check(SUCCEEDED(chain->GetBuffer(0, IID_PPV_ARGS(&same_buffer))) && same_buffer.Get() == original,
        "fixed backing identity retained");
  backing.Usage = D3D11_USAGE_STAGING;
  backing.BindFlags = 0;
  backing.MiscFlags = 0;
  backing.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  ComPtr<ID3D11Texture2D> staging;
  Check(SUCCEEDED(device->CreateTexture2D(&backing, nullptr, &staging)), "native readback allocation");
  std::vector<uint32_t> previous(96 * 64), current(96 * 64);
  for (unsigned turn = 0; turn < 2; ++turn) {
    std::vector<uint32_t> input(96 * 64, 0xff404040);
    for (UINT y = 0; y < 64; ++y) {
      for (UINT x = 0; x < 96; ++x) {
        if (x >= crop->width || y >= crop->height) {
          input[y * 96 + x] = (((x / 2 + turn) & 1) != 0 ? 0xffffffff : 0xff000000);
        }
      }
    }
    context->UpdateSubresource(buffer.Get(), 0, nullptr, input.data(), 96 * sizeof(uint32_t), 0);
    context->CopyResource(staging.Get(), buffer.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    Check(SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)), "native pattern readback");
    auto& output = (turn == 0 ? previous : current);
    for (UINT y = 0; y < 64; ++y) {
      const auto* row = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(mapped.pData) + y * mapped.RowPitch);
      std::copy_n(row, 96, output.begin() + y * 96);
    }
    context->Unmap(staging.Get(), 0);
    Check(output == input, "native buffer contains exact inside/outside pattern");
  }
  unsigned changed_inside = 0, changed_outside = 0;
  for (UINT y = 0; y < 64; ++y) {
    for (UINT x = 0; x < 96; ++x) {
      if (previous[y * 96 + x] == current[y * 96 + x]) continue;
      if (x < crop->width && y < crop->height) {
        ++changed_inside;
      } else {
        ++changed_outside;
      }
    }
  }
  Check(changed_inside == 0 && changed_outside == 4608, "only excluded source domain contains strong motion");
  Check(SUCCEEDED(source->SetSourceSize(96, 64)), "native expand accepted on same buffer");
  const auto expanded = dxgi::ReadSourceSize(chain.Get(), 96, 64);
  Check(expanded && expanded->width == 96 && expanded->height == 64, "native visible domain expands independently");
  Check(FAILED(source->SetSourceSize(97, 64)), "native invalid domain rejected");
  const auto after_rejection = dxgi::ReadSourceSize(chain.Get(), 96, 64);
  Check(after_rejection && after_rejection->width == 96 && after_rejection->height == 64,
        "failed mutation preserves last accepted source");
  std::cout << "WARP source_crop=48x32 backing=96x64 changed_inside=" << changed_inside
            << " changed_outside=" << changed_outside << " presents=0 windows=0\n";
}
}  // namespace

int main(int argc, char** argv) {
  try {
    MockCases();
    if (argc == 2 && std::string_view(argv[1]) == "--warp") NativeCases();
    std::cout << "PASS source_domain checks=" << checks << '\n';
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "FAIL source_domain: " << error.what() << '\n';
    return 1;
  }
}
