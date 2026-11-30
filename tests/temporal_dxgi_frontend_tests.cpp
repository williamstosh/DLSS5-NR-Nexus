/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <d3d12sdklayers.h>
#include <windows.h>
#include <iostream>
#include <stdexcept>
#include <vector>
#include "../temporal/fg_dx12.hpp"
#define NR_NEXUS_TEMPORAL_DXGI_TEST_DIRECT 1
#include "../temporal_dxgi.hpp"
#include "d3d12_test_gpu.hpp"

namespace dxgi = renodx::addons::dlss5::temporal_dxgi;
namespace backend = renodx::addons::dlss5::temporal_backend;
using Microsoft::WRL::ComPtr;

using SdkPresent = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain4*, UINT, UINT);
inline SdkPresent sdk_present = nullptr;
inline IDXGISwapChain4* sdk_chain = nullptr;  // Owned by the active test frontend.
inline renodx::addons::dlss5::detour_guard::Record sdk_present_record;
inline std::atomic<HRESULT> inject_result{S_OK};
inline UINT injected_flags = 0;
inline bool sdk_discontinuity = false;
HRESULT STDMETHODCALLTYPE OverridePresent(IDXGISwapChain4* chain, UINT sync, UINT flags) {
  if (const auto result = inject_result.exchange(S_OK); result != S_OK) {
    injected_flags = flags;
    return result;
  }
  return sdk_present(chain, sync, flags);
}
backend::WindowResult CreateSdkWindow(const backend::CreateWindowDx12* info, void** owner, IDXGISwapChain4** output) noexcept {
  const auto result = NexusTemporalCreateWindowDx12(info, owner, output);
  if (result == backend::WindowResult::READY) {
    sdk_chain = *output;
    sdk_present = reinterpret_cast<SdkPresent>((*reinterpret_cast<void***>(*output))[8]);
    const std::array hooks{renodx::addons::dlss5::detour_guard::Hook{"test SDK Present retry", reinterpret_cast<void**>(&sdk_present), reinterpret_cast<void*>(&OverridePresent), &sdk_present_record}};
    size_t failed = 0;
    if (renodx::addons::dlss5::detour_guard::AttachAll(hooks, &failed) != 1) return backend::WindowResult::FAILED;
  }
  return result;
}
void DestroyWindowOwner(void* owner) noexcept {
  renodx::addons::dlss5::detour_guard::Detach({"test SDK Present retry", reinterpret_cast<void**>(&sdk_present), reinterpret_cast<void*>(&OverridePresent), &sdk_present_record});
  sdk_chain = nullptr;
  NexusTemporalDestroyWindowDx12(owner);
}
inline dxgi::FactoryCreateHwnd host_native_create = nullptr;
inline uint32_t host_creations = 0;
HRESULT STDMETHODCALLTYPE HostCreate(IDXGIFactory2* factory, IUnknown* device, HWND window,
                                     const DXGI_SWAP_CHAIN_DESC1* description, const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fullscreen,
                                     IDXGIOutput* restrict_output, IDXGISwapChain1** output) {
  ++host_creations;
  auto modified = *description;
  modified.Width = 256;
  return host_native_create(factory, device, window, &modified, fullscreen, restrict_output, output);
}
struct HostVtableSlot {
  void** slot = nullptr;
  void* original = nullptr;
  explicit HostVtableSlot(IDXGIFactory2* factory) {
    slot = *reinterpret_cast<void***>(factory) + 15;
    original = *slot;
    host_native_create = reinterpret_cast<dxgi::FactoryCreateHwnd>(original);
    DWORD protection = 0;
    d3d12_test::Check(VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &protection) != FALSE, "test host vtable write protection");
    *slot = reinterpret_cast<void*>(&HostCreate);
    DWORD ignored = 0;
    VirtualProtect(slot, sizeof(void*), protection, &ignored);
  }
  ~HostVtableSlot() {
    if (*slot != reinterpret_cast<void*>(&HostCreate)) return;
    DWORD protection = 0;
    if (VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &protection)) {
      *slot = original;
      DWORD ignored = 0;
      VirtualProtect(slot, sizeof(void*), protection, &ignored);
    }
  }
};

struct TestState {
  d3d12_test::Gpu* gpu = nullptr;
  std::wstring library;
  uint32_t factory_calls = 0, preparations = 0, submissions = 0, generated = 0;
  bool intercept = false, fg = false, last_present_identity = false;
  void* frontend_owner = nullptr;
  ComPtr<ID3D12Resource> motion, depth;
  std::vector<uint8_t> last_closed, last_presentation;
  uint64_t last_attempt = 0;
  DXGI_COLOR_SPACE_TYPE last_color_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
};

bool Prepare(const dxgi::Dx12SourceFrame* source, backend::WindowFrameDx12* frame, void* context) noexcept {
  auto* state = static_cast<TestState*>(context);
  try {
    ++state->preparations;
    state->last_attempt = source->application_attempt;
    state->last_color_space = source->color_space;
    ComPtr<ID3D12Resource> placed;
    state->last_present_identity = sdk_chain != nullptr
        && SUCCEEDED(sdk_chain->GetBuffer(sdk_chain->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&placed)))
        && placed.Get() == frame->final_color && frame->color_state == D3D12_RESOURCE_STATE_PRESENT
        && frame->producer_fence == source->producer_fence && frame->producer_value == source->producer_value
        && source->producer_fence != nullptr && source->producer_value != 0;
    auto transfer = state->gpu->CreateTextureTransfer(source->closed_color);
    state->gpu->Transition(source->closed_color, source->color_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    state->gpu->RecordTextureReadback(source->closed_color, transfer);
    state->gpu->Transition(source->closed_color, D3D12_RESOURCE_STATE_COPY_SOURCE, source->color_state);
    auto presentation = state->gpu->CreateTextureTransfer(frame->final_color);
    state->gpu->Transition(frame->final_color, frame->color_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    state->gpu->RecordTextureReadback(frame->final_color, presentation);
    state->gpu->Transition(frame->final_color, D3D12_RESOURCE_STATE_COPY_SOURCE, frame->color_state);
    state->gpu->Submit();
    state->last_closed = state->gpu->ReadTexture(transfer);
    state->last_presentation = state->gpu->ReadTexture(presentation);
    frame->source_epoch = source->buffer_generation;
    frame->source_sequence = source->application_attempt;
    frame->color_version = source->application_attempt;
    frame->motion = state->motion.Get();
    frame->depth = state->depth.Get();
    frame->motion_scale_x = 256.f;
    frame->motion_scale_y = 128.f;
    frame->frame_time_ms = 16.666667f;
    frame->source_time_ns = static_cast<int64_t>(source->application_attempt) * 16666667;
    frame->enabled = state->fg;
    return state->fg;
  } catch (...) {
    return false;
  }
}
void Submitted(const dxgi::Dx12SourceFrame*, const backend::WindowReceiptDx12* receipt, HRESULT, void* context) noexcept {
  auto* state = static_cast<TestState*>(context);
  ++state->submissions;
  if (receipt->generation_scheduled) ++state->generated;
}
HRESULT Create(const dxgi::FactoryRequest* request, IDXGISwapChain4** output, void* context) noexcept {
  auto* state = static_cast<TestState*>(context);
  ++state->factory_calls;
  if (!state->intercept) return S_FALSE;
  ComPtr<ID3D12CommandQueue> queue;
  if (FAILED(request->device_or_queue->QueryInterface(IID_PPV_ARGS(&queue)))) return S_FALSE;
  const dxgi::CreateFrontendDx12 create{
      .window = {.queue = queue.Get(), .factory = request->factory, .window = request->window, .description = request->description, .fullscreen = request->fullscreen, .library_path = state->library.c_str()},
      .functions = {.create = &CreateSdkWindow,
                    .prepare = +[](void* owner, const backend::WindowFrameDx12* frame,
                                   backend::WindowReceiptDx12* receipt) noexcept {
                      sdk_discontinuity = frame->discontinuity;
                      return NexusTemporalPrepareWindowDx12(owner, frame, receipt);
                    }, .disable = &NexusTemporalDisableWindowDx12, .observe_present = &NexusTemporalObserveWindowPresentDx12, .begin_resize = &NexusTemporalBeginWindowResizeDx12, .end_resize = &NexusTemporalEndWindowResizeDx12, .query = &NexusTemporalQueryWindowDx12, .destroy = &DestroyWindowOwner, .present = &NexusTemporalPresentWindowDx12},
      .callbacks = {.prepare = &Prepare, .submitted = &Submitted, .context = state}};
  const auto result = NexusTemporalCreateFrontendDx12(&create, &state->frontend_owner, output);
  return (result == backend::WindowResult::READY ? S_OK : E_FAIL);
}

int wmain(int argc, wchar_t** argv) {
  try {
    if (argc != 2) throw std::runtime_error("pass signed AMD library path");
    ComPtr<ID3D12Debug> debug;
    if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) debug->EnableDebugLayer();
    d3d12_test::Gpu gpu(true, 256, 128);
    ComPtr<ID3D12InfoQueue> info_queue;
    gpu.device.As(&info_queue);
    ComPtr<IDXGIFactory2> factory;
    gpu.factory.As(&factory);
    const auto cached_create = reinterpret_cast<dxgi::FactoryCreateHwnd>((*reinterpret_cast<void***>(factory.Get()))[15]);
    HostVtableSlot host_slot(factory.Get());
    TestState state{.gpu = &gpu, .library = argv[1]};
    state.motion = gpu.Texture(256, 128, DXGI_FORMAT_R16G16_FLOAT);
    state.depth = gpu.Texture(256, 128, DXGI_FORMAT_R32_FLOAT);
    auto motion_transfer = gpu.CreateTextureTransfer(state.motion.Get());
    auto depth_transfer = gpu.CreateTextureTransfer(state.depth.Get());
    std::vector<uint8_t> zeros(256 * 128 * 4, 0), depth_bytes(zeros.size());
    for (size_t i = 0; i < depth_bytes.size(); i += 4) {
      depth_bytes[i + 2] = 128;
      depth_bytes[i + 3] = 63;
    }
    gpu.Transition(state.motion.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    gpu.Transition(state.depth.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    gpu.UploadTexture(state.motion.Get(), motion_transfer, zeros.data(), zeros.size(), 256 * 4);
    gpu.UploadTexture(state.depth.Get(), depth_transfer, depth_bytes.data(), depth_bytes.size(), 256 * 4);
    gpu.Transition(state.motion.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    gpu.Transition(state.depth.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    gpu.Submit();
    d3d12_test::Check(dxgi::InstallFactoryCallbacks({.create = &Create, .context = &state}, factory.Get()), "native factory body hooks");
    const auto window = CreateWindowExW(0, L"STATIC", L"Nexus temporal DXGI contract", WS_OVERLAPPEDWINDOW,
                                        CW_USEDEFAULT, CW_USEDEFAULT, 272, 168, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    d3d12_test::Check(window != nullptr, "window");
    ShowWindow(window, SW_SHOWNOACTIVATE);
    DXGI_SWAP_CHAIN_DESC1 description{.Width = 256, .Height = 128, .Format = DXGI_FORMAT_R8G8B8A8_UNORM, .SampleDesc = {1, 0}, .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = 2, .Scaling = DXGI_SCALING_STRETCH, .SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL, .AlphaMode = DXGI_ALPHA_MODE_IGNORE, .Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT};
    ComPtr<IDXGISwapChain1> chain;
    d3d12_test::Check(SUCCEEDED(cached_create(factory.Get(), gpu.queue.Get(), window, &description, nullptr, nullptr, &chain)), "cached factory passthrough");
    d3d12_test::Check(state.factory_calls == 1, "cached native method entered hook");
    chain.Reset();
    state.intercept = true;
    description.Width = 252;
    d3d12_test::Check(SUCCEEDED(factory->CreateSwapChainForHwnd(gpu.queue.Get(), window, &description, nullptr, nullptr, &chain)), "host-vtable to native body frontend");
    d3d12_test::Check(host_creations >= 1 && state.factory_calls == 2, "host parameters applied before native frontend; no recursive re-ownership");
    description.Width = 256;
    ComPtr<IDXGISwapChain4> frontend;
    chain.As(&frontend);
    chain.Reset();
    d3d12_test::Check(NexusTemporalActiveFrontendsDx12() == 1 && NexusTemporalOwnsFrontendDx12(frontend.Get()), "one exact frontend");
    ComPtr<ID3D12Device> observed_device;
    d3d12_test::Check(SUCCEEDED(frontend->GetDevice(IID_PPV_ARGS(&observed_device))) && observed_device == gpu.device, "true app device");
    ComPtr<IUnknown> unknown;
    d3d12_test::Check(SUCCEEDED(frontend->GetBuffer(0, IID_PPV_ARGS(&unknown))), "GetBuffer generic IID normalized through real resource");
    unknown.Reset();
    d3d12_test::Check(frontend->GetFrameLatencyWaitableObject() != nullptr, "waitable object preserved");
    auto upload = [&](const std::vector<uint8_t>& pixels) {
      ComPtr<ID3D12Resource> texture;
      d3d12_test::Check(SUCCEEDED(frontend->GetBuffer(frontend->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&texture))), "app buffer");
      auto transfer = gpu.CreateTextureTransfer(texture.Get());
      gpu.Transition(texture.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST);
      gpu.UploadTexture(texture.Get(), transfer, pixels.data(), pixels.size(), transfer.row_bytes);
      gpu.Transition(texture.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT);
      gpu.Submit();
    };
    std::vector<uint8_t> base(256 * 128 * 4, 0);
    for (uint32_t y = 0; y < 128; ++y)
      for (uint32_t x = 0; x < 256; ++x) {
        const auto index = (y * 256 + x) * 4;
        base[index] = static_cast<uint8_t>(x);
        base[index + 1] = static_cast<uint8_t>(y);
        base[index + 3] = 255;
      }
    upload(base);
    d3d12_test::Check(SUCCEEDED(frontend->Present(1, 0)), "full app present");
    d3d12_test::Check(state.last_closed == base && state.last_presentation == base && state.preparations == 1,
                      "complete B copied after effects boundary");
    d3d12_test::Check(state.last_present_identity, "complete B already on the actual current SDK buffer and producer fence");
    d3d12_test::Check(SUCCEEDED(frontend->Present(0, DXGI_PRESENT_TEST)) && state.preparations == 1, "TEST leaves source history unchanged");
    upload(std::vector<uint8_t>(base.size(), 0x21));
    inject_result.store(DXGI_STATUS_OCCLUDED);
    d3d12_test::Check(frontend->Present(1, 0) == DXGI_STATUS_OCCLUDED && state.last_attempt == 2,
                      "occluded SDK Present does not accept its base");
    std::vector<uint8_t> partial(base.size(), 0xCD);
    for (uint32_t y = 0; y < 128; ++y)
      for (uint32_t x = 0; x < 4; ++x) {
        const auto index = (y * 256 + x) * 4;
        partial[index] = 7;
        partial[index + 1] = 13;
        partial[index + 2] = 19;
        partial[index + 3] = 255;
      }
    upload(partial);
    RECT dirty{0, 0, 4, 128}, scroll{4, 0, 256, 128};
    POINT offset{4, 0};
    DXGI_PRESENT_PARAMETERS parameters{.DirtyRectsCount = 1, .pDirtyRects = &dirty, .pScrollRect = &scroll, .pScrollOffset = &offset};
    d3d12_test::Check(SUCCEEDED(frontend->Present1(1, 0, &parameters)), "dirty plus scroll accepted");
    for (uint32_t y = 0; y < 128; ++y)
      for (uint32_t x = 0; x < 256; ++x)
        for (uint32_t channel = 0; channel < 4; ++channel) {
          const auto index = (y * 256 + x) * 4 + channel;
          const auto expected = (x < 4 ? partial[index] : base[(y * 256 + x - 4) * 4 + channel]);
          d3d12_test::Check(state.last_closed[index] == expected, "scroll reads prior application B; dirty wins");
        }
    d3d12_test::Check(state.last_attempt == 2 && state.submissions == 3, "occlusion did not replace the previous accepted base or advance the source");
    state.fg = true;
    upload(base);
    inject_result.store(DXGI_ERROR_WAS_STILL_DRAWING);
    const auto before_retry = state.preparations;
    constexpr UINT restart = DXGI_PRESENT_DO_NOT_WAIT | DXGI_PRESENT_RESTART;
    d3d12_test::Check(frontend->Present(0, restart) == DXGI_ERROR_WAS_STILL_DRAWING, "fault-injected SDK nonblocking retry");
    d3d12_test::Check(injected_flags == restart && state.preparations == before_retry + 1, "original flags and one preparation retained");
    d3d12_test::Check(sdk_discontinuity, "restart reaches the presentation backend before its next Present");
    d3d12_test::Check(SUCCEEDED(frontend->Present(1, 0)) && state.preparations == before_retry + 1, "retry reuses same B and receipt without source advance");
    for (uint32_t sequence = 0; sequence < 14; ++sequence) {
      upload(base);
      d3d12_test::Check(SUCCEEDED(frontend->Present(1, 0)), "FG-enabled app frame accepted");
      d3d12_test::Check(!sdk_discontinuity, "normal subsequent frames do not inherit restart");
    }
    d3d12_test::Check(state.generated >= 7, "frontend really prepares independent FG after warmup");
    const auto prepared = state.preparations;
    NexusTemporalClearAllFrontendsDx12(reinterpret_cast<const void*>(uintptr_t{1}));
    upload(base);
    frontend->Present(1, 0);
    d3d12_test::Check(state.preparations == prepared + 1, "different context is not cancelled");
    NexusTemporalClearAllFrontendsDx12(&state);
    const auto cleared_prepared = state.preparations;
    upload(base);
    d3d12_test::Check(SUCCEEDED(frontend->Present(1, 0)) && state.preparations == cleared_prepared, "cleared callback continues normal base");
    d3d12_test::Check(SUCCEEDED(frontend->ResizeBuffers(2, 256, 128, DXGI_FORMAT_R8G8B8A8_UNORM,
                                                        description.Flags)),
                      "frontend resize");
    upload(base);
    d3d12_test::Check(SUCCEEDED(frontend->Present(1, 0)), "base display after resize");
    frontend.Reset();
    d3d12_test::Check(NexusTemporalActiveFrontendsDx12() == 0, "COM release destroys exact owner");
    state.fg = false;
    description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    d3d12_test::Check(SUCCEEDED(cached_create(factory.Get(), gpu.queue.Get(), window, &description, nullptr, nullptr, &chain)), "BGRA true frontend");
    chain.As(&frontend);
    chain.Reset();
    DXGI_SWAP_CHAIN_DESC1 app_description{};
    frontend->GetDesc1(&app_description);
    d3d12_test::Check(app_description.Format == DXGI_FORMAT_B8G8R8A8_UNORM, "BGRA application format preserved");
    upload(base);
    d3d12_test::Check(SUCCEEDED(frontend->Present(1, 0)), "BGRA source to actual RGBA presentation");
    d3d12_test::Check(state.last_closed == base, "BGRA source bytes preserved");
    for (size_t index = 0; index < base.size(); index += 4) {
      d3d12_test::Check(state.last_presentation[index] == base[index + 2]
                            && state.last_presentation[index + 1] == base[index + 1]
                            && state.last_presentation[index + 2] == base[index]
                            && state.last_presentation[index + 3] == base[index + 3],
                        "BGRA to RGBA real GPU swizzle without transfer conversion");
    }
    frontend.Reset();
    description.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    d3d12_test::Check(SUCCEEDED(cached_create(factory.Get(), gpu.queue.Get(), window, &description, nullptr, nullptr, &chain)), "scRGB native frontend");
    chain.As(&frontend);
    chain.Reset();
    d3d12_test::Check(SUCCEEDED(frontend->SetColorSpace1(DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709)), "scRGB actual color space");
    std::vector<uint8_t> hdr(256 * 128 * 8, 0);
    for (size_t i = 0; i < hdr.size(); i += 8) {
      hdr[i + 1] = 0x40;
      hdr[i + 3] = 0x38;
      hdr[i + 5] = 0x34;
      hdr[i + 7] = 0x3C;
    }
    upload(hdr);
    d3d12_test::Check(SUCCEEDED(frontend->Present(1, 0)), "scRGB actual base present");
    d3d12_test::Check(state.last_closed == hdr && state.last_presentation == hdr
                          && state.last_color_space == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709,
                      "HDR float >1 and color space preserved");
    frontend.Reset();
    description.Format = DXGI_FORMAT_R10G10B10A2_UNORM;
    d3d12_test::Check(SUCCEEDED(cached_create(factory.Get(), gpu.queue.Get(), window, &description, nullptr, nullptr, &chain)), "PQ native frontend");
    chain.As(&frontend);
    chain.Reset();
    d3d12_test::Check(SUCCEEDED(frontend->SetColorSpace1(DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020)), "PQ actual color space");
    DXGI_HDR_METADATA_HDR10 metadata{.RedPrimary = {34000, 16000}, .GreenPrimary = {13250, 34500}, .BluePrimary = {7500, 3000}, .WhitePoint = {15635, 16450}, .MaxMasteringLuminance = 10000000, .MinMasteringLuminance = 1, .MaxContentLightLevel = 1000, .MaxFrameAverageLightLevel = 400};
    d3d12_test::Check(SUCCEEDED(frontend->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_HDR10, sizeof(metadata), &metadata)), "HDR metadata passthrough");
    upload(base);
    d3d12_test::Check(SUCCEEDED(frontend->Present(1, 0)), "PQ actual base present");
    d3d12_test::Check(state.last_closed == base && state.last_presentation == base
                          && state.last_color_space == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020,
                      "PQ packed bytes and color space preserved");
    d3d12_test::Check(state.last_present_identity, "recreated HDR10 frontend hands off its own physical reader and fence");
    frontend.Reset();
    d3d12_test::Check(NexusTemporalActiveFrontendsDx12() == 0, "all format owners released");
    dxgi::ClearFactoryCallbacks();
    dxgi::UninstallFactoryCallbacks();
    DestroyWindow(window);
    if (info_queue != nullptr) {
      const auto count = info_queue->GetNumStoredMessagesAllowedByRetrievalFilter();
      for (uint64_t index = 0; index < count; ++index) {
        SIZE_T bytes = 0;
        info_queue->GetMessage(index, nullptr, &bytes);
        std::vector<uint8_t> storage(bytes);
        auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
        info_queue->GetMessage(index, message, &bytes);
        if (message->Severity <= D3D12_MESSAGE_SEVERITY_ERROR) {
          std::cerr << message->pDescription << '\n';
          throw std::runtime_error("D3D12 debug error");
        }
      }
    }
    std::cout << "PASS cached-native factory + host-overwritten vtable before/after; exact app device/GetBuffer QI; Present1 closed pixels; TEST; injected nonblocking retry; FG-on; context clear; resize; BGRA GPU swizzle; scRGB float/PQ10 HDR; teardown; debug=0\n";
    return 0;
  } catch (const std::exception& error) {
    dxgi::ClearFactoryCallbacks();
    dxgi::UninstallFactoryCallbacks();
    std::cerr << "FAIL " << error.what() << '\n';
    return 1;
  }
}
