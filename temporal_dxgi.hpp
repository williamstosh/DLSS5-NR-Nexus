/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <windows.h>
#include <wrl/client.h>

#include <intrin.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <utility>
#include <vector>

#include "bridge/carrier_latency.hpp"
#include "temporal_fg_api.hpp"
#include "temporal/dev_xefg_stage_timing.hpp"
#include "temporal/native_sl_hdr_transport.hpp"
#include "temporal/host_gui_hdr_layer.hpp"
#include "temporal/standalone_xefg_output_factory.hpp"

#if defined(NR_NEXUS_TEMPORAL_DXGI_EXPORTS) || defined(NR_NEXUS_TEMPORAL_DXGI_TEST_DIRECT)
#include "temporal/display_cadence_dxgi.hpp"
#endif
#ifdef NR_NEXUS_TEMPORAL_DXGI_EXPORTS
#include "temporal/fg_dx12.hpp"
#endif

namespace renodx::addons::dlss5::temporal_backend {
struct HostGuiDrawDx12 {
  IDXGISwapChain4* frontend = nullptr;
  ID3D12CommandQueue* queue = nullptr;
  ID3D12Resource* complete_base = nullptr;  // The actual application draw target.
  uint32_t buffer_index = 0;
};

struct HostGuiFrameDx12 {
  HostGuiDrawDx12 draw;
  ID3D12Resource* clean_fx = nullptr;
  ID3D12Resource* layer = nullptr;
  ID3D12Fence* producer_fence = nullptr;
  ID3D12Fence* reader_fence = nullptr;
  uint64_t value = 0;
};
}  // namespace renodx::addons::dlss5::temporal_backend

namespace renodx::addons::dlss5::temporal_dxgi {
using Microsoft::WRL::ComPtr;
namespace backend = temporal_backend;
// A Nexus-owned inner surface, not a vendor/ReShade unwrapping interface.
inline constexpr GUID NATIVE_SL_HDR_TRANSPORT{0xec7bea21, 0x8180, 0x4139, {0xa4, 0x25, 0xf3, 0x08, 0x3c, 0x04, 0x6d, 0x71}};
inline constexpr uint32_t NATIVE_SL_HDR_TRANSPORT_VERSION = 1;
inline constexpr char SUPPORTS_NATIVE_SL_HDR_TRANSPORT[] = "NexusTemporalSupportsNativeSlHdrTransport";

#if defined(NR_NEXUS_DEV_CONTROL)
// A DEV companion reports the failed check on the same submitted callback.
// The normal observation, lease and public frame ABI stay unchanged.
inline constexpr GUID DEV_HOST_GUI_FAILURE{0xccb212db, 0xd2a1, 0x469d, {0x8e, 0xf5, 0x62, 0xc9, 0xc4, 0x24, 0x1a, 0xff}};
struct DevHostGuiFailure {
  char stage[32]{};
};
#endif

inline constexpr DXGI_FORMAT PresentationFormat(DXGI_FORMAT format) noexcept {
  return format == DXGI_FORMAT_B8G8R8A8_UNORM ? DXGI_FORMAT_R8G8B8A8_UNORM : format;
}

struct Dx12SourceFrame {
  IDXGISwapChain4* application = nullptr;
  ID3D12Resource* application_color = nullptr;
  ID3D12Resource* closed_color = nullptr;
  D3D12_RESOURCE_STATES color_state = D3D12_RESOURCE_STATE_COMMON;
  ID3D12Fence* producer_fence = nullptr;
  uint64_t producer_value = 0;
  uint64_t buffer_generation = 0, application_attempt = 0;
  DXGI_COLOR_SPACE_TYPE color_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
  const DXGI_PRESENT_PARAMETERS* presentation_parameters = nullptr;
  backend::VideoEdit video_edit;  // Only supplied by VIDEO_FRONTEND_ABI_VERSION.
};
using PrepareDx12Frame = bool (*)(const Dx12SourceFrame*, backend::WindowFrameDx12*, void*) noexcept;
using SubmittedDx12Frame = void (*)(const Dx12SourceFrame*, const backend::WindowReceiptDx12*, HRESULT, void*) noexcept;
struct Dx12Callbacks {
  PrepareDx12Frame prepare = nullptr;
  SubmittedDx12Frame submitted = nullptr;
  void* context = nullptr;
};
using WindowFunctions = backend::WindowFunctionsDx12;
struct CreateFrontendDx12 {
  uint32_t abi_version = backend::WINDOW_ABI_VERSION;
  backend::CreateWindowDx12 window;
  WindowFunctions functions;
  Dx12Callbacks callbacks;
  backend::VideoOutputDx12* video = nullptr;
  backend::HdrOutputDx12* hdr = nullptr;
  backend::RecordHdrHostGuiDx12Fn record_hdr_host_gui = nullptr;  // v8 and later.
  backend::ResolveFsrHudlessDx12Fn resolve_fsr_hudless = nullptr;  // v9.
  bool transport_only = false;
};
using CreateFrontendDx12Fn = backend::WindowResult (*)(const CreateFrontendDx12*, void**, IDXGISwapChain4**) noexcept;
using ConfigureFrontendDx12Fn = void (*)(void*, const Dx12Callbacks*) noexcept;
using ClearFrontendDx12Fn = void (*)(void*) noexcept;
using ActiveFrontendsDx12Fn = uint32_t (*)() noexcept;
using OwnsFrontendDx12Fn = bool (*)(const IDXGISwapChain4*) noexcept;
using ClearAllFrontendsDx12Fn = void (*)(const void*) noexcept;
using BindXeFGApplicationLatencyFn = HRESULT (*)(IDXGISwapChain4* proxy, IDXGISwapChain2* physical) noexcept;
inline constexpr char BIND_XEFG_APPLICATION_LATENCY[] = "NexusTemporalBindXeFGApplicationLatency";
inline constexpr char SUPPORTS_XEFG_HANDOFF[] = "NexusTemporalSupportsXeFGHandoffDx12";
inline constexpr char CREATE_NVIDIA_VFG_FRONTEND_DX12[] = "NexusTemporalCreateNvidiaVfgFrontendDx12";
// The publisher keeps the frontend alive through both calls. A nonzero
// observation admits this draw. On Publish acceptance the frontend owns
// completing the reader value, and both capture textures arrive in COMMON.
using ObserveHostGuiDx12Fn = uint64_t (*)(const backend::HostGuiDrawDx12*) noexcept;
using PublishHostGuiDx12Fn = bool (*)(uint64_t, const backend::HostGuiFrameDx12*) noexcept;

// The callback is the native factory call's next owner. S_FALSE leaves the
// untouched call with DXGI; S_OK returns a fully usable frontend in output.
inline constexpr GUID INDEPENDENT_STARTUP_INFO{0x34daa81d, 0xf5bb, 0x4a53, {0x90, 0x7b, 0x42, 0x25, 0x6e, 0x60, 0x13, 0x73}};
enum class StartupOutcome : uint8_t {
  UNKNOWN, NOT_REQUESTED, MISSING_COMPONENTS, UNSUPPORTED, FAILED, EXTERNAL_PENDING, GAME_DLSS_MFG
};
struct StartupReceipt {
  StartupOutcome outcome = StartupOutcome::UNKNOWN;
  uint32_t engine = 0;
};

struct FactoryRequest {
  IDXGIFactory* factory = nullptr;
  IUnknown* device_or_queue = nullptr;
  HWND window = nullptr;
  const DXGI_SWAP_CHAIN_DESC1* description = nullptr;
  const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fullscreen = nullptr;
  IDXGIOutput* restrict_output = nullptr;
  const void* call_origin = nullptr;
  StartupReceipt* startup = nullptr;
  bool hwnd_factory = false;
};
using CreateFactoryFrontend = HRESULT (*)(const FactoryRequest*, IDXGISwapChain4**, void*) noexcept;
struct FactoryCallbacks {
  CreateFactoryFrontend create = nullptr;
  void* context = nullptr;
};

}  // namespace renodx::addons::dlss5::temporal_dxgi

#if !defined(NR_NEXUS_TEMPORAL_DXGI_EXPORTS)
#include "detour_guard.hpp"
#include "temporal_dxgi_native.hpp"

namespace renodx::addons::dlss5::temporal_dxgi {
using FactoryCreate = HRESULT(STDMETHODCALLTYPE*)(IDXGIFactory*, IUnknown*, DXGI_SWAP_CHAIN_DESC*, IDXGISwapChain**);
using FactoryCreateHwnd = HRESULT(STDMETHODCALLTYPE*)(IDXGIFactory2*, IUnknown*, HWND, const DXGI_SWAP_CHAIN_DESC1*, const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*, IDXGIOutput*, IDXGISwapChain1**);
struct FactoryState {
  std::shared_mutex mutex;
  FactoryCallbacks callbacks;
  FactoryCreate create = nullptr;
  FactoryCreateHwnd create_hwnd = nullptr;
  detour_guard::Record create_record, hwnd_record;
  ComPtr<IDXGIFactory2> factory;
};
inline FactoryState factory_state;
inline thread_local bool internal_creation = false;
inline thread_local IDXGIOutput* internal_restrict_output = nullptr;
using PhysicalQueue = IUnknown* (*)(IUnknown*) noexcept;
inline thread_local PhysicalQueue internal_queue = nullptr;
using PhysicalCreated = void (*)(void*, IDXGISwapChain*, IUnknown*) noexcept;
inline thread_local PhysicalCreated internal_created = nullptr;
inline thread_local void* internal_created_context = nullptr;
struct InternalCreationScope {
  bool previous_creation = internal_creation;
  IDXGIOutput* previous_output = internal_restrict_output;
  PhysicalQueue previous_queue = internal_queue;
  PhysicalCreated previous_created = internal_created;
  void* previous_created_context = internal_created_context;
  explicit InternalCreationScope(IDXGIOutput* restrict_output = nullptr, PhysicalQueue physical_queue = nullptr,
                                 PhysicalCreated created = nullptr, void* created_context = nullptr) {
    internal_queue = physical_queue;
    internal_created = created;
    internal_created_context = created_context;
    internal_creation = true;
    internal_restrict_output = restrict_output;
  }
  ~InternalCreationScope() {
    internal_queue = previous_queue;
    internal_created = previous_created;
    internal_created_context = previous_created_context;
    internal_restrict_output = previous_output;
    internal_creation = previous_creation;
  }
};

inline bool RecordUnwrappedStartup(IDXGISwapChain* chain, const StartupReceipt& startup) {
  return chain != nullptr && startup.outcome != StartupOutcome::UNKNOWN
      && SUCCEEDED(chain->SetPrivateData(INDEPENDENT_STARTUP_INFO, sizeof(startup), &startup));
}

inline HRESULT STDMETHODCALLTYPE FactoryCreateHwndHook(IDXGIFactory2* factory, IUnknown* device, HWND window,
                                                       const DXGI_SWAP_CHAIN_DESC1* description, const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fullscreen,
                                                       IDXGIOutput* restrict_output, IDXGISwapChain1** output) {
  const void* origin = _ReturnAddress();
  if (internal_creation) {
    if (internal_queue) device = internal_queue(device);
    const auto result = factory_state.create_hwnd(factory, device, window, description, fullscreen,
                                     (restrict_output != nullptr ? restrict_output : internal_restrict_output), output);
    if (SUCCEEDED(result) && internal_created && output && *output) {
      internal_created(internal_created_context, *output, device);
    }
    return result;
  }
  std::shared_lock lock(factory_state.mutex);
  InternalCreationScope creation(restrict_output);
  if (device == nullptr || description == nullptr || output == nullptr || factory_state.callbacks.create == nullptr) {
    return factory_state.create_hwnd(factory, device, window, description, fullscreen, restrict_output, output);
  }
  IDXGISwapChain4* frontend = nullptr;
  StartupReceipt startup;
  const FactoryRequest request{.factory = factory, .device_or_queue = device, .window = window,
      .description = description, .fullscreen = fullscreen, .restrict_output = restrict_output,
      .call_origin = origin, .startup = &startup, .hwnd_factory = true};
  const auto result = factory_state.callbacks.create(&request, &frontend, factory_state.callbacks.context);
  if (result == S_FALSE) {
    const auto original = factory_state.create_hwnd(factory, device, window, description, fullscreen, restrict_output, output);
    if (SUCCEEDED(original)) RecordUnwrappedStartup(*output, startup);
    return original;
  }
  if (FAILED(result)) return result;
  if (frontend == nullptr) return E_UNEXPECTED;
  *output = frontend;
  return result;
}

inline HRESULT STDMETHODCALLTYPE FactoryCreateHook(IDXGIFactory* factory, IUnknown* device,
                                                   DXGI_SWAP_CHAIN_DESC* description, IDXGISwapChain** output) {
  const void* origin = _ReturnAddress();
  if (internal_creation) {
    if (internal_queue) device = internal_queue(device);
    const auto result = factory_state.create(factory, device, description, output);
    if (SUCCEEDED(result) && internal_created && output && *output) {
      internal_created(internal_created_context, *output, device);
    }
    return result;
  }
  std::shared_lock lock(factory_state.mutex);
  InternalCreationScope creation;
  if (device == nullptr || description == nullptr || output == nullptr || factory_state.callbacks.create == nullptr) {
    return factory_state.create(factory, device, description, output);
  }
  const DXGI_SWAP_CHAIN_DESC1 next{.Width = description->BufferDesc.Width, .Height = description->BufferDesc.Height, .Format = description->BufferDesc.Format, .Stereo = FALSE, .SampleDesc = description->SampleDesc, .BufferUsage = description->BufferUsage, .BufferCount = description->BufferCount, .Scaling = DXGI_SCALING_STRETCH, .SwapEffect = description->SwapEffect, .AlphaMode = DXGI_ALPHA_MODE_UNSPECIFIED, .Flags = description->Flags};
  const DXGI_SWAP_CHAIN_FULLSCREEN_DESC fullscreen{.RefreshRate = description->BufferDesc.RefreshRate,
                                                   .ScanlineOrdering = description->BufferDesc.ScanlineOrdering,
                                                   .Scaling = description->BufferDesc.Scaling,
                                                   .Windowed = description->Windowed};
  StartupReceipt startup;
  const FactoryRequest request{.factory = factory, .device_or_queue = device, .window = description->OutputWindow,
      .description = &next, .fullscreen = &fullscreen, .call_origin = origin, .startup = &startup};
  IDXGISwapChain4* frontend = nullptr;
  const auto result = factory_state.callbacks.create(&request, &frontend, factory_state.callbacks.context);
  if (result == S_FALSE) {
    const auto original = factory_state.create(factory, device, description, output);
    if (SUCCEEDED(original)) RecordUnwrappedStartup(*output, startup);
    return original;
  }
  if (FAILED(result)) return result;
  if (frontend == nullptr) return E_UNEXPECTED;
  *output = frontend;
  return result;
}

// Install/Clear must not be called recursively from a factory callback. The
// callback read lock makes Clear a drain of just this foreign CPU code.
inline bool InstallFactoryHooksLocked(IDXGIFactory2* known_factory) {
  if (factory_state.create != nullptr && factory_state.create_hwnd != nullptr) return true;
  ComPtr<IDXGIFactory2> factory = known_factory;
  if (factory == nullptr) {
    std::array<wchar_t, MAX_PATH> system{};
    const auto size = GetSystemDirectoryW(system.data(), static_cast<UINT>(system.size()));
    if (size == 0 || size + 10 >= system.size()) return false;
    std::wstring path(system.data(), size);
    path += L"\\dxgi.dll";
    const HMODULE dxgi = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (dxgi == nullptr) return false;
    const auto create = reinterpret_cast<HRESULT(WINAPI*)(UINT, REFIID, void**)>(GetProcAddress(dxgi, "CreateDXGIFactory2"));
    const auto result = (create != nullptr ? create(0, IID_PPV_ARGS(&factory)) : E_NOINTERFACE);
    FreeLibrary(dxgi);
    if (FAILED(result)) return false;
  }
  constexpr GUID unwrapped{0x7f2c9a11, 0x3b4e, 0x4d6a, {0x81, 0x2f, 0x5e, 0x9c, 0xd3, 0x7a, 0x1b, 0x42}};
  ComPtr<IDXGIFactory2> native;
  if (SUCCEEDED(factory->QueryInterface(unwrapped, reinterpret_cast<void**>(native.GetAddressOf())))) factory = native;
  factory_state.create = reinterpret_cast<FactoryCreate>(NativeFactoryMethod(factory.Get(), 10));
  factory_state.create_hwnd = reinterpret_cast<FactoryCreateHwnd>(NativeFactoryMethod(factory.Get(), 15));
  const std::array hooks{
      detour_guard::Hook{"temporal DXGI CreateSwapChain", reinterpret_cast<void**>(&factory_state.create), reinterpret_cast<void*>(&FactoryCreateHook), &factory_state.create_record},
      detour_guard::Hook{"temporal DXGI CreateSwapChainForHwnd", reinterpret_cast<void**>(&factory_state.create_hwnd), reinterpret_cast<void*>(&FactoryCreateHwndHook), &factory_state.hwnd_record}};
  size_t failed = 0;
  if (detour_guard::AttachAll(hooks, &failed) != hooks.size()) {
    for (const auto& hook : hooks) detour_guard::Detach(hook);
    return false;
  }
  factory_state.factory = std::move(factory);
  return true;
}

// Vulkan creates a private DXGI presenter without an external DXGI game
// callback. Observe its actual internal creation without registering or
// changing the independent frontend policy for other DXGI windows.
inline bool EnsureFactoryObservation(IDXGIFactory2* known_factory = nullptr) {
  std::unique_lock lock(factory_state.mutex);
  return InstallFactoryHooksLocked(known_factory);
}

inline bool InstallFactoryCallbacks(const FactoryCallbacks& callbacks, IDXGIFactory2* known_factory = nullptr) {
  std::unique_lock lock(factory_state.mutex);
  factory_state.callbacks = callbacks;
  return InstallFactoryHooksLocked(known_factory);
}

inline void ClearFactoryCallbacks() {
  std::unique_lock lock(factory_state.mutex);
  factory_state.callbacks = {};
}

inline void UninstallFactoryCallbacks() {
  std::unique_lock lock(factory_state.mutex);
  factory_state.callbacks = {};
  detour_guard::Detach({"temporal DXGI CreateSwapChain", reinterpret_cast<void**>(&factory_state.create), reinterpret_cast<void*>(&FactoryCreateHook), &factory_state.create_record});
  detour_guard::Detach({"temporal DXGI CreateSwapChainForHwnd", reinterpret_cast<void**>(&factory_state.create_hwnd), reinterpret_cast<void*>(&FactoryCreateHwndHook), &factory_state.hwnd_record});
  factory_state.factory.Reset();
}
}  // namespace renodx::addons::dlss5::temporal_dxgi
#endif

#if defined(NR_NEXUS_TEMPORAL_DXGI_EXPORTS) || defined(NR_NEXUS_TEMPORAL_DXGI_TEST_DIRECT)
namespace renodx::addons::dlss5::temporal_dxgi {
struct FrontendRegistry {
  std::shared_mutex mutex;
  std::vector<const IDXGISwapChain4*> objects;
};
inline FrontendRegistry frontend_registry;
struct CallbackLease {
  Dx12Callbacks callbacks;
  backend::ResolveFsrHudlessDx12Fn resolve_fsr_hudless = nullptr;
  HMODULE prepare_module = nullptr, submitted_module = nullptr;
  CallbackLease() = default;
  CallbackLease(const CallbackLease&) = delete;
  CallbackLease(CallbackLease&& other) noexcept : callbacks(other.callbacks),
                                                  resolve_fsr_hudless(other.resolve_fsr_hudless),
                                                  prepare_module(std::exchange(other.prepare_module, nullptr)),
                                                  submitted_module(std::exchange(other.submitted_module, nullptr)) {}
  ~CallbackLease() {
    if (submitted_module != nullptr) FreeLibrary(submitted_module);
    if (prepare_module != nullptr) FreeLibrary(prepare_module);
  }
};

struct HostGuiObservationDx12 {
  backend::ApplicationFrameIdentityDxgi source;
  uintptr_t queue = 0, application_color = 0;
  uint32_t buffer_index = 0;
  uint64_t ticket = 0;
};

struct HostGuiLeaseDx12 {
  ComPtr<ID3D12Resource> clean_fx, layer;
  ComPtr<ID3D12Fence> producer, reader;
  uint64_t value = 0;
  uint64_t ticket = 0;
  bool completion_queued = false;
};

inline std::atomic_uint64_t next_host_gui_ticket{0};

struct FrontendSlot {
  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> commands;
  ComPtr<ID3D12Resource> closed_color, converted_color, video_color, hdr_color;
  ComPtr<ID3D12Resource> hdr_clean_color, hdr_linear_gui;
  ComPtr<ID3D12DescriptorHeap> conversion_descriptors;
  ComPtr<ID3D12Fence> reader_fence;
  uint64_t value = 0, reader_value = 0;
  HostGuiLeaseDx12 host_gui;

  void Transition(ID3D12Resource* image, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) const noexcept {
    if (before == after) return;
    const D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                                         .Transition = {image, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after}};
    commands->ResourceBarrier(1, &barrier);
  }
};

class FrontendDx12 final : public IDXGISwapChain4 {
  std::atomic_ulong references{1};
  std::shared_mutex present_mutex;
  std::shared_mutex identity_mutex;
  std::shared_mutex callback_mutex;
  Dx12Callbacks callbacks;
  uint64_t callback_generation = 1, pending_callback_generation = 0;
  WindowFunctions functions;
  ComPtr<ID3D12CommandQueue> queue;
  ComPtr<ID3D12Device> device;
  ComPtr<backend::VideoOutputDx12> video;
  ComPtr<backend::HdrOutputDx12> hdr;
  ComPtr<backend::HdrOutputDx12> hdr_transport;
  backend::RecordHdrHostGuiDx12Fn record_hdr_host_gui = nullptr;
  backend::ResolveFsrHudlessDx12Fn resolve_fsr_hudless = nullptr;
  backend::HdrTargetDx12 hdr_target;
  bool track_source_signal = false;
  bool hdr_signal_pending = false;
  DXGI_USAGE application_usage = 0;
  backend::VideoHostRecording host_video;
  HWND video_window = nullptr;
  backend::VideoExtent video_input, video_output;
  ComPtr<IDXGISwapChain4> swapchain;
  ComPtr<IDXGISwapChain2> application_latency_chain;
  bridge::ResolveCarrierLatency carrier_latency = nullptr;
  backend::XeFGHandoffDx12 xefg_handoff;
  backend::XeFGSelectBaseWithFlagsDx12 xefg_select_base_with_flags = nullptr;
  backend::standalone_xefg_output::ResizeBuffersRouteDx12 xefg_resize_buffers;
  backend::standalone_xefg_output::OutputChangeRouteDx12 xefg_output_change;
  UINT xefg_application_buffers = 0;
  UINT application_waitable_flag = 0;
  backend::VisibleDisplayCadence display_cadence;
  void* window_owner = nullptr;
  ComPtr<ID3D12Fence> fence;
  ComPtr<ID3D12Resource> accepted_color;
  ComPtr<ID3D12RootSignature> conversion_root;
  ComPtr<ID3D12PipelineState> conversion_pipeline;
  ComPtr<ID3D12PipelineState> video_bgra_pipeline;
  ComPtr<ID3D12DescriptorHeap> video_bgra_target;
  std::vector<ComPtr<ID3D12Resource>> application_buffers;
  DXGI_FORMAT application_format = DXGI_FORMAT_UNKNOWN;
  std::vector<FrontendSlot> slots;
  uint32_t fg_slot_count = 0;
  std::atomic_uint32_t application_index_{0};
  DXGI_SWAP_CHAIN_DESC1 description{};
  DXGI_COLOR_SPACE_TYPE color_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
  bool default_video_color_space = false;
  DXGI_HDR_METADATA_TYPE hdr_metadata_type = DXGI_HDR_METADATA_TYPE_NONE;
  std::atomic_uint64_t hdr_metadata_accepted{0};
  uint64_t submitted_value = 0, application_attempt = 1;
  std::atomic_uint64_t generation{1};
  uint32_t next_slot = 0;
  uint32_t pending_buffer_index = 0;
  UINT pending_sync = 0, pending_flags = 0;
  bool counted = false, pending = false;
  bool nvidia_vfg_output = false;
  std::atomic_bool nvidia_vfg_retry{false};
#if defined(NR_NEXUS_DEV_CONTROL)
  // Resize can precede the trace window. Keep the last explicit DXGI request.
  std::atomic_uint32_t explicit_count{0}, explicit_node{UINT_MAX};
  std::atomic_uintptr_t explicit_queue{0}, explicit_base{0};
  std::atomic_int32_t explicit_result{S_FALSE};
#endif
  bool begin_resize_failed = false, end_resize_pending = false;
  backend::standalone_xefg_output::PhysicalFullscreen fullscreen;
  bool preserve_native_output_pending = false;
  bool native_sl_hdr_transport = false;
#if defined(NR_NEXUS_DEV_CONTROL)
  uintptr_t native_sl_pending_physical = 0;
#endif
  Dx12SourceFrame pending_source;
  backend::WindowReceiptDx12 pending_receipt;
  DXGI_PRESENT_PARAMETERS pending_parameters{};
  std::vector<RECT> pending_dirty;
  RECT pending_scroll{};
  POINT pending_scroll_offset{};
  bool parameters_supplied = false;
  ComPtr<ID3D12Resource> pending_application_color;
  FrontendSlot* unfenced_slot = nullptr;
  ComPtr<ID3D12Resource> unfenced_application, unfenced_physical;
  bool host_gui_baked_color = false;
  bool host_gui_separate_fp16 = false;
  HostGuiObservationDx12 host_gui_observation;
  HostGuiLeaseDx12 host_gui_capture;
#if defined(NR_NEXUS_DEV_CONTROL)
  const char* gui_check = "unobserved";
  std::atomic<const char*> gui_failure{nullptr};
#endif

 public:
  bool initialized = false;
  backend::WindowResult creation_failure = backend::WindowResult::FAILED;

  bool UsesHdrOutput(DXGI_FORMAT format) const noexcept {
    return hdr_transport ? backend::NeedsHdrTransport(format) : hdr != nullptr;
  }

  DXGI_COLOR_SPACE_TYPE OutputColorSpace() const noexcept {
    return (hdr ? hdr_target.color_space : color_space);
  }

  HRESULT SetPhysicalColorSpace(DXGI_COLOR_SPACE_TYPE source, bool* format_rejected = nullptr) noexcept {
    if (format_rejected) *format_rejected = false;
    if (hdr) {
      if (const auto result = backend::CheckHdrOutput(swapchain.Get(), hdr_target, format_rejected); FAILED(result)) return result;
    }
    if (track_source_signal && hdr_metadata_type != DXGI_HDR_METADATA_TYPE_NONE
        && source != DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020) {
      const auto result = OutputControl()->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_NONE, 0, nullptr);
      if (FAILED(result)) return result;
      hdr_metadata_type = DXGI_HDR_METADATA_TYPE_NONE;
    }
    const auto space = (hdr ? hdr_target.color_space : source);
    const auto result = (xefg_output_change.set_color_space != nullptr
        ? xefg_output_change.set_color_space(window_owner, space) : swapchain->SetColorSpace1(space));
    if (SUCCEEDED(result)) {
      if (const auto observer = backend::native_physical_diagnostic_observer.load(std::memory_order_acquire)) {
        observer->color(video_window, space);
      }
    }
    if (xefg_output_change.set_color_space != nullptr) return result;
#if defined(NR_NEXUS_DEV_CONTROL)
    if (native_sl_hdr_transport && backend::xefg_stage_timing::Enabled()) {
      TraceLoggingWrite(backend::xefg_stage_timing::Provider(), "NativeStreamlineInnerColorSpace", TraceLoggingLevel(5),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(this), "Frontend"),
          TraceLoggingUInt32(source, "RequestedSpace"), TraceLoggingUInt32(space, "PhysicalSpace"),
          TraceLoggingInt32(result, "Result"));
    }
#endif
    if (hdr && format_rejected && result == DXGI_ERROR_UNSUPPORTED) *format_rejected = true;
    return result;
  }

  bool ResolveVideoSizes(backend::VideoExtent* input, backend::VideoExtent* output, bool windowed) const noexcept {
    // DXGI's zero refers to the client area, before applying the output scale.
    if (input->width == 0 || input->height == 0) {
      RECT client{};
      if (!GetClientRect(video_window, &client)) return false;
      if (input->width == 0) input->width = static_cast<UINT>((std::max)(1L, client.right - client.left));
      if (input->height == 0) input->height = static_cast<UINT>((std::max)(1L, client.bottom - client.top));
    }
    *output = video->Destination(video_window, *input, windowed);
    return output->width != 0 && output->height != 0;
  }

  explicit FrontendDx12(const CreateFrontendDx12& info, bool require_nvidia_vfg = false) noexcept
      : callbacks(info.callbacks), functions(info.functions), queue(info.window.queue), color_space(info.window.color_space) {
    try {
      if (info.window.description == nullptr || queue == nullptr || functions.create == nullptr
          || functions.prepare == nullptr || functions.disable == nullptr || functions.observe_present == nullptr
          || functions.begin_resize == nullptr || functions.end_resize == nullptr || functions.query == nullptr
          || functions.destroy == nullptr || FAILED(queue->GetDevice(IID_PPV_ARGS(&device)))) return;
      application_format = info.window.description->Format;
      auto physical_description = *info.window.description;
      track_source_signal = backend::IsHdrFrontendAbi(info.abi_version);
      if (track_source_signal) {
        if (info.abi_version == backend::HDR_TRANSPORT_FRONTEND_ABI_VERSION) {
          resolve_fsr_hudless = info.resolve_fsr_hudless;
          if (info.transport_only) {
            hdr_transport = info.hdr;
          }
        }
        if (!hdr_transport || backend::NeedsHdrTransport(application_format)) {
          hdr = info.hdr;
        }
        if (hdr && !backend::SupportsHdrSource(color_space)) {
          creation_failure = backend::WindowResult::INVALID_INPUT;
          return;
        }
        if (info.abi_version != backend::HDR_FRONTEND_ABI_VERSION) {
          record_hdr_host_gui = info.record_hdr_host_gui;
        }
        if (hdr) {
          hdr_target = hdr->Target();
        }
        video = info.video;
      } else if (info.abi_version == backend::VIDEO_FRONTEND_ABI_VERSION) {
        if (!info.video) return;
        video = info.video;
      }
      if (video) {
        video_window = info.window.window;
        video_input = {physical_description.Width, physical_description.Height};
        if (!ResolveVideoSizes(&video_input, &video_output, !info.window.fullscreen || info.window.fullscreen->Windowed)) return;
        physical_description.Width = video_output.width;
        physical_description.Height = video_output.height;
      }
      if (hdr || hdr_transport) {
        // BufferUsage cannot be changed by a later ResizeBuffers.
        application_usage = physical_description.BufferUsage;
        physical_description.BufferUsage |= DXGI_USAGE_RENDER_TARGET_OUTPUT;
      }
      if (hdr) {
        physical_description.Format = hdr_target.format;
      } else if (!require_nvidia_vfg || video != nullptr) {
        physical_description.Format = PresentationFormat(application_format);
      }
      auto window = info.window;
      window.description = &physical_description;
#ifdef NR_NEXUS_TEMPORAL_DXGI_EXPORTS
      // The built-in FSR window also accepts native FP16 from older callers.
      track_source_signal = track_source_signal || functions.prepare == &NexusTemporalPrepareWindowDx12;
#endif
      default_video_color_space = video != nullptr && color_space == DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
      if ((require_nvidia_vfg || video || track_source_signal) && color_space == DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709) {
        color_space = backend::FrontendColorSpace(application_format, color_space);
      }
      window.color_space = OutputColorSpace();
      const auto created = functions.create(&window, &window_owner, &swapchain);
      if (created != backend::WindowResult::READY) {
        if (require_nvidia_vfg || hdr) creation_failure = created;
        return;
      }
      if (swapchain == nullptr) return;
      uint32_t native_transport_version = 0;
      UINT native_transport_size = sizeof(native_transport_version);
      native_sl_hdr_transport = hdr && !info.window.observer_context && !callbacks.prepare && !callbacks.submitted
          && SUCCEEDED(swapchain->GetPrivateData(NATIVE_SL_HDR_TRANSPORT, &native_transport_size, &native_transport_version))
          && native_transport_size == sizeof(native_transport_version)
          && native_transport_version == NATIVE_SL_HDR_TRANSPORT_VERSION;
      if (native_sl_hdr_transport && (video || hdr_target.format != DXGI_FORMAT_R10G10B10A2_UNORM
          || hdr_target.color_space != DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020)) return;
      uint32_t vfg_version = 0;
      UINT vfg_size = sizeof(vfg_version);
      nvidia_vfg_output = SUCCEEDED(swapchain->GetPrivateData(backend::NVIDIA_VFG_PHYSICAL_OUTPUT, &vfg_size, &vfg_version))
          && vfg_size == sizeof(vfg_version) && vfg_version == backend::NVIDIA_VFG_PHYSICAL_OUTPUT_VERSION;
      uint32_t baked_version = 0;
      UINT baked_size = sizeof(baked_version);
      host_gui_baked_color = SUCCEEDED(swapchain->GetPrivateData(backend::HOST_GUI_BAKED_COLOR_DXGI, &baked_size, &baked_version))
          && baked_size == sizeof(baked_version) && baked_version == backend::HOST_GUI_BAKED_COLOR_DXGI_VERSION;
      baked_size = sizeof(baked_version);
      host_gui_separate_fp16 = SUCCEEDED(swapchain->GetPrivateData(backend::HOST_GUI_SEPARATE_FP16_DXGI, &baked_size, &baked_version))
          && baked_size == sizeof(baked_version) && baked_version == backend::HOST_GUI_SEPARATE_FP16_DXGI_VERSION;
      if (require_nvidia_vfg && !nvidia_vfg_output) return;
      if (nvidia_vfg_output && functions.present == nullptr) return;
      application_latency_chain = backend::TakeXeFGApplicationLatencyChain(swapchain.Get());
      UINT carrier_latency_size = sizeof(carrier_latency);
      if (FAILED(swapchain->GetPrivateData(bridge::XEFG_CARRIER_LATENCY_RESOLVER_DXGI,
                                          &carrier_latency_size, &carrier_latency))
          || carrier_latency_size != sizeof(carrier_latency)) {
        carrier_latency = nullptr;
      } else {
        // The stable frontend owns this callback. A later owner must not
        // rediscover a resolver attached to its retained physical chain.
        if (FAILED(swapchain->SetPrivateData(bridge::XEFG_CARRIER_LATENCY_RESOLVER_DXGI, 0, nullptr))) return;
      }
      UINT route_size = sizeof(xefg_handoff);
      if (FAILED(swapchain->GetPrivateData(backend::XEFG_SELECT_BASE_DXGI, &route_size, &xefg_handoff))
          || route_size != sizeof(xefg_handoff)) {
        xefg_handoff = {};
      }
      if (xefg_handoff.select_base != nullptr) {
        UINT resize_size = sizeof(xefg_resize_buffers);
        if (FAILED(swapchain->GetPrivateData(backend::standalone_xefg_output::RESIZE_BUFFERS_ROUTE_DXGI,
                                            &resize_size, &xefg_resize_buffers))
            || resize_size != sizeof(xefg_resize_buffers) || xefg_resize_buffers.begin == nullptr
            || xefg_resize_buffers.resize == nullptr) {
          xefg_resize_buffers = {};
        }
        UINT output_change_size = sizeof(xefg_output_change);
        if (xefg_resize_buffers.begin != nullptr
            && (FAILED(swapchain->GetPrivateData(backend::standalone_xefg_output::OUTPUT_CHANGE_ROUTE_DXGI,
                                                &output_change_size, &xefg_output_change))
                || output_change_size != sizeof(xefg_output_change))) {
          xefg_output_change = {};
        }
        UINT select_size = sizeof(xefg_select_base_with_flags);
        if (FAILED(swapchain->GetPrivateData(backend::XEFG_SELECT_BASE_WITH_FLAGS_DXGI, &select_size,
                                            &xefg_select_base_with_flags))
            || select_size != sizeof(xefg_select_base_with_flags)) {
          xefg_select_base_with_flags = nullptr;
        }
      }
      if (native_sl_hdr_transport && (nvidia_vfg_output || xefg_handoff.select_base || application_latency_chain)) return;
      RefreshFullscreenMode();
      application_waitable_flag = info.window.description->Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
      if (hdr) {
        bool format_rejected = false;
        if (const auto result = SetPhysicalColorSpace(color_space, &format_rejected); FAILED(result)) {
          if (backend::IsUnsupportedHdrOutput(result) && SUCCEEDED(device->GetDeviceRemovedReason())) {
            creation_failure = format_rejected ? backend::WindowResult::HDR_FORMAT_UNSUPPORTED : backend::WindowResult::INVALID_INPUT;
          }
          return;
        }
      }
      if (FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))
          || !ResetStorage(info.window.description->BufferCount)) return;
      initialized = true;
      counted = true;
      std::unique_lock lock(frontend_registry.mutex);
      frontend_registry.objects.push_back(this);
    } catch (...) {
      initialized = false;
    }
  }

  ~FrontendDx12() {
    if (counted) {
      std::unique_lock lock(frontend_registry.mutex);
      std::erase(frontend_registry.objects, this);
    }
    display_cadence.Stop();
    ClearCallbacks();
    const auto drained = (window_owner != nullptr ? BeginWindowChange() : Drain());
    if (FAILED(drained) && device != nullptr && SUCCEEDED(device->GetDeviceRemovedReason())) {
      // Keep live GPU operands owned if even teardown cannot establish a queue tail.
      for (auto& slot : slots) {
        slot.allocator.Detach();
        slot.commands.Detach();
        slot.closed_color.Detach();
        slot.converted_color.Detach();
        slot.video_color.Detach();
        slot.hdr_color.Detach();
        slot.hdr_clean_color.Detach();
        slot.hdr_linear_gui.Detach();
        slot.conversion_descriptors.Detach();
        slot.host_gui.clean_fx.Detach();
        slot.host_gui.layer.Detach();
        slot.host_gui.producer.Detach();
        slot.host_gui.reader.Detach();
      }
      host_gui_capture.clean_fx.Detach();
      host_gui_capture.layer.Detach();
      host_gui_capture.producer.Detach();
      host_gui_capture.reader.Detach();
      if (video || hdr) {
        for (auto& buffer : application_buffers) buffer.Detach();
      }
      unfenced_application.Detach();
      unfenced_physical.Detach();
      conversion_root.Detach();
      conversion_pipeline.Detach();
      video_bgra_pipeline.Detach();
      video.Detach();
      hdr.Detach();
    }
    pending_application_color.Reset();
    accepted_color.Reset();
    slots.clear();
    application_buffers.clear();
    // The SDK context retains its own COM reference. Release the host's
    // primary reference before destroying that context and its implementation.
    swapchain.Reset();
    application_latency_chain.Reset();
    if (window_owner != nullptr) functions.destroy(window_owner);
  }

#ifdef NR_NEXUS_TEMPORAL_DXGI_EXPORTS
  bool AcceptedOutput(HWND window, uint64_t application_generation, bool attached, double* fps) {
    if (swapchain == nullptr || application_generation == 0
        || application_generation != generation.load(std::memory_order_relaxed)) return false;
    if (fps == nullptr) {
      backend::VfgStatusDxgi vfg;
      UINT size = sizeof(vfg);
      if (nvidia_vfg_output && (FAILED(swapchain->GetPrivateData(backend::NVIDIA_VFG_STATUS_DXGI, &size, &vfg))
          || size != sizeof(vfg))) vfg = {};
      display_cadence.BindAccepted(swapchain.Get(), window, application_generation, attached, vfg.generation);
      return true;
    }
    const auto rate = display_cadence.ReadAccepted(window, application_generation);
    if (!rate) return false;
    *fps = *rate;
    return true;
  }

  double ReadDisplayedRate(HWND window, uint64_t application_generation, int64_t* sample_age_ns = nullptr) {
    if (swapchain == nullptr || application_generation != generation.load(std::memory_order_relaxed)) return 0.;
    return display_cadence.Renew(swapchain.Get(), window, application_generation, sample_age_ns);
  }

  output_framerate::DisplayIntervals ReadDisplayIntervals(HWND window, uint64_t application_generation) {
    return display_cadence.RenewIntervals(window, application_generation).value_or(output_framerate::DisplayIntervals{});
  }

  backend::ffx_pacing::Result ApplyFfxPacing(uint64_t application_generation,
                                             const backend::ffx_pacing::Settings& settings,
                                             backend::ffx_pacing::Receipt* receipt) {
    if (application_generation != generation.load(std::memory_order_relaxed)) return backend::ffx_pacing::Result::UNAVAILABLE;
    return backend::fg_dx12::ApplyOwnedPacing(functions, window_owner, application_generation, settings, receipt);
  }
#endif

  void Configure(const Dx12Callbacks* value) noexcept {
    // The game/SL remains the only FG owner; never add an independent frontend callback.
    if (native_sl_hdr_transport) return;
    std::unique_lock lock(callback_mutex);
    if (!value || callbacks.prepare != value->prepare || callbacks.context != value->context) {
      resolve_fsr_hudless = nullptr;
    }
    callbacks = (value != nullptr ? *value : Dx12Callbacks{});
    ++callback_generation;
  }

  void ClearCallbacks(const void* expected_context = nullptr) noexcept {
    std::unique_lock lock(callback_mutex);
    if (expected_context == nullptr || callbacks.context == expected_context) {
      display_cadence.ClearAccepted();
      callbacks = {};
      resolve_fsr_hudless = nullptr;
      ++callback_generation;
    }
  }

  HRESULT SealCopy(bool include_present = false) noexcept {
    if (!unfenced_slot && !include_present) return S_OK;
    const auto next_value = submitted_value + 1;
    const auto result = queue->Signal(fence.Get(), next_value);
    if (FAILED(result)) return result;
    if (unfenced_slot) unfenced_slot->value = next_value;
    submitted_value = next_value;
    unfenced_slot = nullptr;
    return S_OK;
  }

  HRESULT Drain() noexcept {
    if (fence == nullptr || fence->GetCompletedValue() == UINT64_MAX) return S_OK;
    // The HDR producer fence precedes the physical flip. On a window change
    // or the last swap-chain release, also cover queued Present work.
    const auto result = SealCopy(hdr && submitted_value != 0);
    if (FAILED(result)) return result;
    if (fence->GetCompletedValue() >= submitted_value) return S_OK;
    return fence->SetEventOnCompletion(submitted_value, nullptr);
  }

  HRESULT CompleteHostGui(HostGuiLeaseDx12* capture, bool gpu_read) noexcept {
    if (capture->reader == nullptr) return S_OK;
    if (!capture->completion_queued) {
      const auto result = gpu_read ? queue->Signal(capture->reader.Get(), capture->value)
                                   : capture->reader->Signal(capture->value);
      if (FAILED(result)) return result;
      capture->completion_queued = true;
    }
    if (capture->reader->GetCompletedValue() >= capture->value) {
      *capture = {};
    }
    return S_OK;
  }

  bool ConvertsFfxGui() const noexcept {
#ifdef NR_NEXUS_TEMPORAL_DXGI_EXPORTS
    return functions.prepare == &NexusTemporalPrepareWindowDx12 && !video && !hdr
        && application_format == DXGI_FORMAT_B8G8R8A8_UNORM && description.Format == DXGI_FORMAT_R8G8B8A8_UNORM;
#else
    return false;
#endif
  }

  uint64_t ObserveHostGui(const backend::HostGuiDrawDx12& draw) noexcept {
    if (native_sl_hdr_transport) return 0;
    std::unique_lock lock(present_mutex);
    if (draw.frontend != this || !initialized || !AllowsPreparation() || begin_resize_failed || end_resize_pending
        || draw.buffer_index != GetCurrentBackBufferIndex()) return 0;
    if (pending) {
      if ((nvidia_vfg_output || hdr || host_video.source.application_attempt) && draw.buffer_index == pending_buffer_index) {
        // ReShade can draw again before a blocking retry or after an intervening
        // TEST. The owner already has the closed B for this attempt.
        return 0;
      }
      // A new actual draw changes B even if this retry reuses the same index.
      functions.disable(window_owner);
      ClearPending();
    } else {
      CompleteHostGui(&host_gui_capture, false);
    }
    host_gui_observation = {
        .source = {.buffer_generation = generation.load(std::memory_order_relaxed), .application_attempt = application_attempt},
        .queue = reinterpret_cast<uintptr_t>(draw.queue), .application_color = reinterpret_cast<uintptr_t>(draw.complete_base),
        .buffer_index = draw.buffer_index};
    // Preserve the host's existing color-aware GUI composition even for a
    // baked-color model. PublishHostGui rejects its unneeded auxiliary input.
    const bool potential_hdr_gui = hdr && host_gui_separate_fp16
        && (record_hdr_host_gui != nullptr || (color_space == hdr_target.color_space && description.Format == application_format));
    if (video || (hdr && !potential_hdr_gui)) return 0;
#if defined(NR_NEXUS_DEV_CONTROL)
    gui_check = !draw.complete_base ? "draw_buffer" : !draw.queue ? "draw_queue"
        : host_gui_capture.reader ? "previous_reader" : "draw_format";
#endif
    if (draw.complete_base == nullptr || draw.queue == nullptr || host_gui_capture.reader != nullptr
        || (!potential_hdr_gui && description.Format != (nvidia_vfg_output ? application_format : PresentationFormat(application_format)))) return 0;
#ifdef NR_NEXUS_TEMPORAL_DXGI_EXPORTS
    if (functions.prepare == &NexusTemporalPrepareWindowDx12 && description.Format != application_format
        && !ConvertsFfxGui()) return 0;
#endif
    if (draw.queue != queue.Get()) {
#if defined(NR_NEXUS_DEV_CONTROL)
      gui_check = "queue_identity";
#endif
      ComPtr<IUnknown> observed_queue, presentation_queue;
      if (FAILED(draw.queue->QueryInterface(IID_PPV_ARGS(&observed_queue))) || FAILED(queue.As(&presentation_queue))
          || observed_queue != presentation_queue) return 0;
    }
    ComPtr<ID3D12Resource> buffer;
#if defined(NR_NEXUS_DEV_CONTROL)
    gui_check = "buffer_identity";
#endif
    if (FAILED(GetBuffer(draw.buffer_index, IID_PPV_ARGS(&buffer))) || draw.complete_base != buffer.Get()) return 0;
#if defined(NR_NEXUS_DEV_CONTROL)
    gui_check = "capture_missing";
#endif
    host_gui_observation.ticket = ++next_host_gui_ticket;
    return host_gui_observation.ticket;
  }

  bool PublishHostGui(uint64_t ticket, const backend::HostGuiFrameDx12& frame) noexcept {
    std::unique_lock lock(present_mutex);
    // The host has already submitted its GUI composite into B. False leaves
    // its layer owned only by the host's actual producer fence; there is no
    // second read to publish or retire on the frame-generation consumer.
    if (host_gui_baked_color) return false;
#if defined(NR_NEXUS_DEV_CONTROL)
    gui_check = "publish_identity_or_fence";
#endif
    const auto& observed = host_gui_observation;
    if (frame.draw.frontend != this || !initialized || !AllowsPreparation()
        || pending || begin_resize_failed || end_resize_pending
        || ticket == 0 || ticket != observed.ticket || host_gui_capture.reader != nullptr
        || observed.source.buffer_generation != generation.load(std::memory_order_relaxed)
        || observed.source.application_attempt != application_attempt
        || reinterpret_cast<uintptr_t>(frame.draw.queue) != observed.queue
        || reinterpret_cast<uintptr_t>(frame.draw.complete_base) != observed.application_color
        || frame.draw.buffer_index != observed.buffer_index
        || frame.draw.buffer_index != GetCurrentBackBufferIndex()
        || frame.clean_fx == nullptr || frame.layer == nullptr || frame.clean_fx == frame.layer
        || frame.clean_fx == frame.draw.complete_base || frame.layer == frame.draw.complete_base
        || frame.producer_fence == nullptr || frame.reader_fence == nullptr
        || frame.producer_fence == frame.reader_fence || frame.value == 0
        || frame.reader_fence->GetCompletedValue() >= frame.value) return false;
    const auto matches = [this](ID3D12Resource* image, DXGI_FORMAT format) {
      const auto texture = image->GetDesc();
      return texture.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && texture.Width == description.Width
          && texture.Height == description.Height && texture.Format == format
          && texture.SampleDesc.Count == 1 && texture.DepthOrArraySize == 1 && texture.MipLevels == 1;
    };
    auto layer_format = host_gui_separate_fp16 ? DXGI_FORMAT_R16G16B16A16_FLOAT : description.Format;
#ifdef NR_NEXUS_TEMPORAL_DXGI_EXPORTS
    if (functions.prepare == &NexusTemporalPrepareWindowDx12) layer_format = DXGI_FORMAT_R16G16B16A16_FLOAT;
#endif
#if defined(NR_NEXUS_DEV_CONTROL)
    gui_check = "publish_extent_or_format";
#endif
    if (!matches(frame.clean_fx, application_format) || !matches(frame.layer, layer_format)
        || (ConvertsFfxGui() && (frame.clean_fx->GetDesc().Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE))) return false;
    host_gui_capture = {.clean_fx = frame.clean_fx, .layer = frame.layer,
        .producer = frame.producer_fence, .reader = frame.reader_fence, .value = frame.value, .ticket = ticket};
    return true;
  }

  void ClearPending() noexcept {
    nvidia_vfg_retry.store(false, std::memory_order_release);
    host_video = {};
    if (pending) {
      CompleteHostGui(&slots[next_slot].host_gui, true);
      std::unique_lock lock(identity_mutex);
      ++application_attempt;
    }
    CompleteHostGui(&host_gui_capture, false);
    host_gui_observation = {};
    pending = false;
    pending_application_color.Reset();
    pending_source = {};
    pending_receipt = {};
  }

  HRESULT BeginWindowChange(bool preserve_native_output = false) noexcept {
    const auto result = Drain();
    if (FAILED(result)) return result;
    if (const auto removed = device->GetDeviceRemovedReason(); FAILED(removed)) return removed;
    if (video != nullptr) video->RetireBuffers();
    unfenced_application.Reset();
    unfenced_physical.Reset();
    HRESULT backend_begin = S_OK;
    if (preserve_native_output && xefg_resize_buffers.begin != nullptr) {
      backend_begin = xefg_resize_buffers.begin(window_owner);
      // The XeFG route can decline before changing the source or its storage.
      // Present must continue on that layout even if the application never retries the change.
      if (backend_begin == DXGI_ERROR_WAS_STILL_DRAWING) return backend_begin;
    } else {
      functions.begin_resize(window_owner);
    }
    preserve_native_output_pending = preserve_native_output;
    backend::WindowStatusDx12 status{};
    functions.query(window_owner, &status);
    ClearPending();
    const bool backend_failed = FAILED(backend_begin) || FAILED(static_cast<HRESULT>(status.sdk_return_code));
    auto slot_drain = CompleteHostGui(&host_gui_capture, false);
    for (auto& slot : slots) {
      if (FAILED(slot_drain)) break;
      slot_drain = CompleteHostGui(&slot.host_gui, true);
      if (SUCCEEDED(slot_drain) && slot.host_gui.reader != nullptr) {
        slot_drain = slot.host_gui.reader->SetEventOnCompletion(slot.host_gui.value, nullptr);
        if (SUCCEEDED(slot_drain)) {
          slot.host_gui = {};
        }
      }
      // The producer tail need not cover a downstream read of the resolved B.
      if ((video || hdr) && !backend_failed && SUCCEEDED(slot_drain) && slot.reader_fence != nullptr
          && slot.reader_fence->GetCompletedValue() < slot.reader_value) {
        slot_drain = slot.reader_fence->SetEventOnCompletion(slot.reader_value, nullptr);
      }
    }
    begin_resize_failed = backend_failed || FAILED(slot_drain);
    if (hdr && !begin_resize_failed) {
      hdr->RetireBuffers();
    }
    end_resize_pending = true;
    if (FAILED(backend_begin)) return backend_begin;
    return (FAILED(slot_drain) ? slot_drain : begin_resize_failed ? E_FAIL : S_OK);
  }

  HRESULT RecoverWindow() noexcept {
    if (begin_resize_failed) {
      const auto result = BeginWindowChange(preserve_native_output_pending);
      if (FAILED(result)) return result;
    }
    if (end_resize_pending) {
      if (hdr_signal_pending) {
        if (const auto result = SetPhysicalColorSpace(color_space); FAILED(result)) return result;
        hdr_signal_pending = false;
      }
      const auto result = functions.end_resize(window_owner, OutputColorSpace());
      if (result == backend::WindowResult::WARMING) return S_OK;
      if (result != backend::WindowResult::READY) {
        const auto removed = device->GetDeviceRemovedReason();
        return FAILED(removed) ? removed : E_FAIL;
      }
      end_resize_pending = false;
    }
    return S_OK;
  }

  bool ResetStorage(UINT initial_count = 0) try {
    if (swapchain == nullptr || FAILED(swapchain->GetDesc1(&description))) return false;
    if (native_sl_hdr_transport) {
      ComPtr<ID3D12Resource> actual;
      if (description.Format != hdr_target.format || FAILED(swapchain->GetBuffer(0, IID_PPV_ARGS(&actual)))
          || actual->GetDesc().Format != hdr_target.format) return false;
#if defined(NR_NEXUS_DEV_CONTROL)
      namespace trace = backend::xefg_stage_timing;
      if (trace::Enabled()) TraceLoggingWrite(trace::Provider(), "NativeStreamlineInnerStorage", TraceLoggingLevel(5),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(this), "Frontend"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(swapchain.Get()), "PhysicalSwapChain"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(queue.Get()), "Queue"),
          TraceLoggingUInt64(generation.load(), "Generation"),
          TraceLoggingUInt32(application_format, "ApplicationFormat"),
          TraceLoggingUInt32(description.Format, "PhysicalDescFormat"),
          TraceLoggingUInt32(actual->GetDesc().Format, "PhysicalBufferFormat"),
          TraceLoggingUInt32(description.BufferCount, "BufferCount"),
          TraceLoggingUInt32(description.Flags, "Flags"),
          TraceLoggingUInt32(hdr_target.color_space, "PhysicalColorSpace"),
          TraceLoggingUInt32(description.Width, "Width"), TraceLoggingUInt32(description.Height, "Height"));
#endif
    }
    const backend::VideoExtent physical_size{description.Width, description.Height};
    if (hdr) {
      // Only the display target changes format. The closed image, dirty-rect
      // history and optional video pass all retain the application's encoding.
      description.Format = (video ? PresentationFormat(application_format) : application_format);
    }
    if (video != nullptr) {
      if (description.Format != PresentationFormat(application_format)
          || description.Width != video_output.width || description.Height != video_output.height) return false;
      description.Width = video_input.width;
      description.Height = video_input.height;
    } else if (nvidia_vfg_output && application_format != description.Format) {
      return false;
    }
    // A managed XeFG receiver can own fewer physical buffers than the game.
    // Its host and SDK writers share that receiver but never index it with the game's index.
    if (initial_count != 0 && xefg_resize_buffers.resize != nullptr && initial_count != description.BufferCount) {
      if (initial_count < 2 || initial_count > DXGI_MAX_SWAP_CHAIN_BUFFERS) return false;
      xefg_application_buffers = initial_count;
    }
    if (xefg_application_buffers != 0) description.BufferCount = xefg_application_buffers;
    accepted_color.Reset();
    slots.clear();
    fg_slot_count = std::max(3u, description.BufferCount + 1u);
    const bool has_independent_base = xefg_handoff.select_base != nullptr;
    slots.resize(has_independent_base ? 2 * fg_slot_count : fg_slot_count);
    application_index_ = 0;
    application_buffers.clear();
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
    const D3D12_RESOURCE_DESC texture{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
                                      .Width = description.Width,
                                      .Height = description.Height,
                                      .DepthOrArraySize = 1,
                                      .MipLevels = 1,
                                      .Format = application_format,
                                      .SampleDesc = {1, 0}};
    const bool convert = application_format != description.Format;
    bool stage_hdr = false;
    if (convert || has_independent_base || nvidia_vfg_output || video || hdr) {
      application_buffers.resize(description.BufferCount);
      auto application_description = texture;
      application_description.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
      if (nvidia_vfg_output || video || hdr) {
        ComPtr<ID3D12Resource> physical_buffer;
        if (FAILED(swapchain->GetBuffer(0, IID_PPV_ARGS(&physical_buffer)))) return false;
        application_description.Flags = physical_buffer->GetDesc().Flags;
        if (hdr && !(application_description.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET)) {
          stage_hdr = true;
          if (application_usage & DXGI_USAGE_RENDER_TARGET_OUTPUT) {
            application_description.Flags |= D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
          }
        }
      }
      for (auto& buffer : application_buffers) {
        if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &application_description,
                                                   D3D12_RESOURCE_STATE_PRESENT, nullptr, IID_PPV_ARGS(&buffer)))) return false;
      }
    }
    constexpr auto bgra_access = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE;
    const bool write_bgra = convert && video && video_input == video_output
                            && (application_buffers.front()->GetDesc().Flags & bgra_access) == D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    if (convert) {
      if (conversion_pipeline == nullptr) {
        const char source[] =
            "Texture2D<float4> input_color:register(t0); RWTexture2D<float4> output_color:register(u0);"
            "[numthreads(8,8,1)]void main(uint3 p:SV_DispatchThreadID){uint w,h;output_color.GetDimensions(w,h);"
            "if(p.x<w&&p.y<h)output_color[p.xy]=input_color.Load(int3(p.xy,0));}";
        ComPtr<ID3DBlob> code, errors, root_blob;
        if (FAILED(D3DCompile(source, sizeof(source) - 1, nullptr, nullptr, nullptr, "main", "cs_5_0",
                              D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors))) return false;
        const std::array ranges{D3D12_DESCRIPTOR_RANGE{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, 0},
                                D3D12_DESCRIPTOR_RANGE{D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0, 0}};
        const std::array parameters{D3D12_ROOT_PARAMETER{.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE,
                                                         .DescriptorTable = {1, &ranges[0]},
                                                         .ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL},
                                    D3D12_ROOT_PARAMETER{.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE,
                                                         .DescriptorTable = {1, &ranges[1]},
                                                         .ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL}};
        const D3D12_ROOT_SIGNATURE_DESC root_description{.NumParameters = static_cast<UINT>(parameters.size()), .pParameters = parameters.data()};
        if (FAILED(D3D12SerializeRootSignature(&root_description, D3D_ROOT_SIGNATURE_VERSION_1, &root_blob, &errors))
            || FAILED(device->CreateRootSignature(0, root_blob->GetBufferPointer(), root_blob->GetBufferSize(), IID_PPV_ARGS(&conversion_root)))) return false;
        const D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline{.pRootSignature = conversion_root.Get(),
                                                         .CS = {code->GetBufferPointer(), code->GetBufferSize()}};
        if (FAILED(device->CreateComputePipelineState(&pipeline, IID_PPV_ARGS(&conversion_pipeline)))) return false;
      }
      // BGRA UAV stores are optional. Reuse the conversion root and write
      // through the application's native RTV without blending or gamma conversion.
      if (write_bgra && !video_bgra_pipeline) {
        constexpr char source[] = R"(
Texture2D<float4> input_color : register(t0);
float4 VS(uint index : SV_VertexID) : SV_Position {
  return float4(float2((index << 1) & 2, index & 2) * float2(2, -2) + float2(-1, 1), 0, 1);
}
float4 PS(float4 pos : SV_Position) : SV_Target {
  return input_color.Load(int3(int2(pos.xy), 0));
}
)";
        ComPtr<ID3DBlob> vertex, pixel;
        const D3D12_DESCRIPTOR_HEAP_DESC target{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV, .NumDescriptors = 1};
        if (SUCCEEDED(D3DCompile(source, sizeof(source) - 1, nullptr, nullptr, nullptr, "VS", "vs_5_0",
                                 D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &vertex, nullptr))
            && SUCCEEDED(D3DCompile(source, sizeof(source) - 1, nullptr, nullptr, nullptr, "PS", "ps_5_0",
                                    D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &pixel, nullptr))
            && SUCCEEDED(device->CreateDescriptorHeap(&target, IID_PPV_ARGS(&video_bgra_target)))) {
          D3D12_GRAPHICS_PIPELINE_STATE_DESC pipeline{.pRootSignature = conversion_root.Get(),
              .VS = {vertex->GetBufferPointer(), vertex->GetBufferSize()},
              .PS = {pixel->GetBufferPointer(), pixel->GetBufferSize()},
              .SampleMask = UINT_MAX,
              .RasterizerState = {.FillMode = D3D12_FILL_MODE_SOLID, .CullMode = D3D12_CULL_MODE_NONE, .DepthClipEnable = TRUE},
              .PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE,
              .NumRenderTargets = 1, .RTVFormats = {application_format}, .SampleDesc = {1, 0}};
          pipeline.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
          if (FAILED(device->CreateGraphicsPipelineState(&pipeline, IID_PPV_ARGS(&video_bgra_pipeline)))) video_bgra_target.Reset();
        }
      }
    }
    for (size_t index = 0; index < slots.size(); ++index) {
      auto& slot = slots[index];
      if (FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&slot.allocator)))
          || FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, slot.allocator.Get(), nullptr,
                                              IID_PPV_ARGS(&slot.commands)))) return false;
      backend::MarkFrontendTransferDx12(slot.commands.Get());
      if (FAILED(slot.commands->Close())
          || FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &texture,
                                                    D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&slot.closed_color)))) return false;
      if (video != nullptr && FAILED(backend::AllocateVideoColor(device.Get(), video_output, description.Format,
                                                                 &slot.video_color))) return false;
      // A paced presenter reads this stable image after physical flips. The
      // fixed and host-base lanes can instead draw straight into their RTV.
      if (hdr && (stage_hdr || nvidia_vfg_output || (has_independent_base && index < fg_slot_count))
          && FAILED(backend::AllocateVideoColor(device.Get(), physical_size, hdr_target.format,
                                                &slot.hdr_color, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET))) return false;
      if (convert) {
        auto converted = texture;
        converted.Format = description.Format;
        converted.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        const D3D12_DESCRIPTOR_HEAP_DESC descriptors{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
                                                     .NumDescriptors = write_bgra ? 3u + description.BufferCount
                                                                                  : ConvertsFfxGui() ? 3u : 2u,
                                                     .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
        if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &converted,
                                                   D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&slot.converted_color)))
            || FAILED(device->CreateDescriptorHeap(&descriptors, IID_PPV_ARGS(&slot.conversion_descriptors)))) return false;
        const D3D12_SHADER_RESOURCE_VIEW_DESC source_view{.Format = DXGI_FORMAT_B8G8R8A8_UNORM,
                                                          .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
                                                          .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
                                                          .Texture2D = {.MostDetailedMip = 0, .MipLevels = 1}};
        const D3D12_UNORDERED_ACCESS_VIEW_DESC target_view{.Format = description.Format, .ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D};
        auto cpu = slot.conversion_descriptors->GetCPUDescriptorHandleForHeapStart();
        device->CreateShaderResourceView(slot.closed_color.Get(), &source_view, cpu);
        cpu.ptr += device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        device->CreateUnorderedAccessView(slot.converted_color.Get(), nullptr, &target_view, cpu);
        if (write_bgra) {
          cpu.ptr += device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
          device->CreateShaderResourceView(slot.video_color.Get(), nullptr, cpu);
          for (const auto& buffer : application_buffers) {
            cpu.ptr += device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
            device->CreateShaderResourceView(buffer.Get(), &source_view, cpu);
          }
        }
      }
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    if (native_sl_hdr_transport && !application_buffers.empty() && backend::xefg_stage_timing::Enabled()) {
      TraceLoggingWrite(backend::xefg_stage_timing::Provider(), "NativeStreamlineInnerApplicationStorage", TraceLoggingLevel(5),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(this), "Frontend"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(application_buffers[0].Get()), "ApplicationResource"),
          TraceLoggingUInt64(generation.load(), "Generation"),
          TraceLoggingUInt32(application_buffers[0]->GetDesc().Format, "ActualFormat"),
          TraceLoggingUInt32(static_cast<UINT>(application_buffers.size()), "ActualCount"));
    }
#endif
    next_slot = 0;
    return true;
  } catch (const std::bad_alloc&) {
    return false;
  }

  ID3D12Resource* PresentationColor(const FrontendSlot& slot, D3D12_RESOURCE_STATES input_state,
                                    UINT host_index = UINT_MAX, ID3D12Resource* clean_fx = nullptr) const noexcept {
    const bool from_host = host_index != UINT_MAX;
    auto* source = from_host ? application_buffers[host_index].Get() : slot.closed_color.Get();
    if (!slot.converted_color) {
      if (!from_host) slot.Transition(source, D3D12_RESOURCE_STATE_COPY_DEST, input_state);
      return source;
    }
    const auto stride = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    UINT index = from_host ? 3u + host_index : 0u;
    auto before = from_host ? D3D12_RESOURCE_STATE_PRESENT : D3D12_RESOURCE_STATE_COPY_DEST;
    if (clean_fx) {
      // The closed B still references SRV 0 in this same command list.
      // SRV 2 is private to this retired FFX slot until its next fence.
      index = 2;
      source = clean_fx;
      before = D3D12_RESOURCE_STATE_COMMON;
      auto handle = slot.conversion_descriptors->GetCPUDescriptorHandleForHeapStart();
      handle.ptr += index * stride;
      device->CreateShaderResourceView(source, nullptr, handle);
    }
    slot.Transition(source, before, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    slot.Transition(slot.converted_color.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    ID3D12DescriptorHeap* heaps[]{slot.conversion_descriptors.Get()};
    slot.commands->SetDescriptorHeaps(1, heaps);
    slot.commands->SetComputeRootSignature(conversion_root.Get());
    slot.commands->SetPipelineState(conversion_pipeline.Get());
    auto handle = slot.conversion_descriptors->GetGPUDescriptorHandleForHeapStart();
    slot.commands->SetComputeRootDescriptorTable(0, {handle.ptr + index * stride});
    slot.commands->SetComputeRootDescriptorTable(1, {handle.ptr + stride});
    slot.commands->Dispatch((description.Width + 7u) / 8u, (description.Height + 7u) / 8u, 1);
    slot.Transition(source, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
    slot.Transition(slot.converted_color.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, input_state);
    return slot.converted_color.Get();
  }

  bool ConvertFfxGui(const FrontendSlot& slot, const HostGuiLeaseDx12& capture) const noexcept {
    if (!slot.converted_color || FAILED(queue->Wait(capture.producer.Get(), capture.value))) return false;
    PresentationColor(slot, D3D12_RESOURCE_STATE_COMMON, UINT_MAX, capture.clean_fx.Get());
    return true;
  }

  HRESULT RunHostVideo(backend::ApplicationFrameIdentityDxgi source, IUnknown* application) noexcept {
    std::unique_lock lock(present_mutex, std::try_to_lock);
    if (!lock.owns_lock() || !initialized || pending || begin_resize_failed || end_resize_pending
        || !video || video_input != video_output
        || source != backend::ApplicationFrameIdentityDxgi{generation.load(std::memory_order_relaxed), application_attempt}
        || source == host_video.source || source == host_gui_observation.source) return S_FALSE;
    const auto index = GetCurrentBackBufferIndex();
    if (index >= application_buffers.size() || application_buffers[index].Get() != application) return S_FALSE;
    auto* color = application_buffers[index].Get();
    if (application_format != description.Format
        && (!video_bgra_pipeline || !(color->GetDesc().Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET)
            || (color->GetDesc().Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE))) return S_FALSE;
    // A busy same-size turn must not run after the remaining effects.
    host_video.source = source;
    if (const auto result = SealCopy(); FAILED(result)) return result;
    const auto completed = fence->GetCompletedValue();
    if (completed == UINT64_MAX) return DXGI_ERROR_DEVICE_REMOVED;
    // The host does not select FG vs base. Borrow only a free slot and
    // leave that decision and the last accepted dirty-update base intact.
    const auto available = [&](const FrontendSlot& slot) {
      return slot.closed_color != accepted_color && slot.value <= completed
          && (!slot.reader_fence || slot.reader_fence->GetCompletedValue() >= slot.reader_value);
    };
    auto selected = next_slot;
    if (!available(slots[selected])) {
      const auto found = std::find_if(slots.begin(), slots.end(), available);
      if (found == slots.end()) return DXGI_ERROR_WAS_STILL_DRAWING;
      selected = static_cast<uint32_t>(found - slots.begin());
    }
    auto& slot = slots[selected];
    if (const auto result = slot.allocator->Reset(); FAILED(result)) return result;
    if (slot.commands) {
      if (const auto result = slot.commands->Reset(slot.allocator.Get(), nullptr); FAILED(result)) return result;
    } else {
      const auto result = device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, slot.allocator.Get(), nullptr,
                                                     IID_PPV_ARGS(&slot.commands));
      if (FAILED(result)) return result;
      backend::MarkFrontendTransferDx12(slot.commands.Get());
    }
    slot.Transition(color, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE);
    slot.Transition(slot.closed_color.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    slot.commands->CopyResource(slot.closed_color.Get(), color);
    slot.Transition(color, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);
    auto* input = PresentationColor(slot, D3D12_RESOURCE_STATE_COMMON);
    backend::VideoPrefixDx12 prefix{.allocator = slot.allocator.Get()};
    bool executed = false;
    const auto result = host_video.Execute(video.Get(), {
        .application = this, .application_color = application, .queue = queue.Get(), .commands = slot.commands.Get(),
        .input = input, .output = slot.video_color.Get(), .color_space = color_space,
        .buffer_generation = source.buffer_generation, .application_attempt = source.application_attempt,
        .slot = selected, .prefix = &prefix}, &executed, [&](const backend::VideoFrameDx12& frame) {
      if (!slot.converted_color) {
        backend::CopyVideoColor(frame.commands, frame.output, color);
        return;
      }
      slot.Transition(frame.output, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
      slot.Transition(color, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
      ID3D12DescriptorHeap* heaps[]{slot.conversion_descriptors.Get()};
      frame.commands->SetDescriptorHeaps(1, heaps);
      frame.commands->SetGraphicsRootSignature(conversion_root.Get());
      frame.commands->SetPipelineState(video_bgra_pipeline.Get());
      auto srv = slot.conversion_descriptors->GetGPUDescriptorHandleForHeapStart();
      srv.ptr += 2u * device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
      frame.commands->SetGraphicsRootDescriptorTable(0, srv);
      const D3D12_VIEWPORT viewport{0, 0, static_cast<float>(description.Width), static_cast<float>(description.Height), 0, 1};
      const D3D12_RECT area{0, 0, static_cast<LONG>(description.Width), static_cast<LONG>(description.Height)};
      frame.commands->RSSetViewports(1, &viewport);
      frame.commands->RSSetScissorRects(1, &area);
      frame.commands->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
      const auto rtv = video_bgra_target->GetCPUDescriptorHandleForHeapStart();
      device->CreateRenderTargetView(color, nullptr, rtv);
      frame.commands->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
      frame.commands->DrawInstanced(3, 1, 0, 0);
      slot.Transition(color, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
      slot.Transition(frame.output, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
    });
    if (executed) unfenced_slot = &slot;
    if (FAILED(result)) {
      slot.commands.Reset();
      return result;
    }
    if (const auto sealed = SealCopy(); FAILED(sealed)) {
      unfenced_application = application_buffers[index];
      video->Submitted(nullptr, UINT64_MAX);
      return sealed;
    }
    host_video.signal = slot.value;
    video->Submitted(fence.Get(), slot.value);
    return S_OK;
  }

  HRESULT PresentFrame(UINT sync, UINT flags, const DXGI_PRESENT_PARAMETERS* parameters, bool called_present1 = false) {
#if defined(NR_NEXUS_DEV_CONTROL)
    namespace trace = backend::xefg_stage_timing;
    const auto trace_entry = (trace::Enabled() ? trace::Qpc() : 0);
    uint64_t trace_slot_begin = 0, trace_slot_end = 0, trace_closed = 0, trace_resolved = 0;
#endif
    std::unique_lock present_lock(present_mutex, std::defer_lock);
    if ((flags & DXGI_PRESENT_DO_NOT_WAIT) != 0) {
      if (!present_lock.try_lock()) return DXGI_ERROR_WAS_STILL_DRAWING;
    } else {
      present_lock.lock();
    }
    if (fullscreen.recheck && (flags & DXGI_PRESENT_TEST) == 0) {
      RefreshFullscreenMode();
      fullscreen.recheck = false;
    }
    if (nvidia_vfg_output && (flags & DXGI_PRESENT_ALLOW_TEARING) != 0) {
      if ((description.Flags & DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING) == 0 || sync != 0) {
        return DXGI_ERROR_INVALID_CALL;
      }
      const auto mode = fullscreen.Read(swapchain.Get(), false);
      if (mode.query != S_OK) return mode.query;
      if (mode.exclusive) return DXGI_ERROR_INVALID_CALL;
    }
    if ((flags & DXGI_PRESENT_TEST) != 0) {
      if (native_sl_hdr_transport) return called_present1 ? swapchain->Present1(sync, flags, parameters) : swapchain->Present(sync, flags);
      if (functions.present != nullptr) return functions.present(window_owner, sync, flags, nullptr);
      return swapchain->Present(sync, flags);
    }
    bool consume_attempt = !pending;
    const auto settle_attempt = [&](int*) {
      if (consume_attempt) {
        ClearPending();
        std::unique_lock identity_lock(identity_mutex);
        ++application_attempt;
      }
    };
    int attempt_scope_key = 0;
    const std::unique_ptr<int, decltype(settle_attempt)> attempt_scope(&attempt_scope_key, settle_attempt);
    if (const auto removed = device->GetDeviceRemovedReason(); FAILED(removed)) return removed;
    if ((flags & DXGI_PRESENT_DO_NOT_WAIT) != 0 && begin_resize_failed) {
      consume_attempt = false;
      return DXGI_ERROR_WAS_STILL_DRAWING;
    }
    if (const auto result = RecoverWindow(); FAILED(result)) return result;
    if (!initialized && !ResetStorage()) return E_FAIL;
    initialized = true;
    if (parameters != nullptr) {
      if (parameters->DirtyRectsCount != 0 && parameters->pDirtyRects == nullptr) return DXGI_ERROR_INVALID_CALL;
      if ((parameters->pScrollRect == nullptr) != (parameters->pScrollOffset == nullptr)) return DXGI_ERROR_INVALID_CALL;
      for (UINT index = 0; index < parameters->DirtyRectsCount; ++index) {
        const auto& rectangle = parameters->pDirtyRects[index];
        if (rectangle.left < 0 || rectangle.top < 0 || rectangle.right > static_cast<LONG>(description.Width)
            || rectangle.bottom > static_cast<LONG>(description.Height) || rectangle.left >= rectangle.right
            || rectangle.top >= rectangle.bottom) return DXGI_ERROR_INVALID_CALL;
      }
    }
    const auto application_index = GetCurrentBackBufferIndex();
    if (pending) {
      bool same_callbacks = false;
      {
        std::shared_lock lock(callback_mutex);
        same_callbacks = callback_generation == pending_callback_generation;
      }
      const bool same_regions = parameters == nullptr ? !parameters_supplied
          : parameters_supplied && parameters->DirtyRectsCount == pending_parameters.DirtyRectsCount
            && std::equal(pending_dirty.begin(), pending_dirty.end(), parameters->pDirtyRects,
                          [](const RECT& left, const RECT& right) { return EqualRect(&left, &right) != FALSE; })
            && ((parameters->pScrollRect == nullptr && pending_parameters.pScrollRect == nullptr)
                || (parameters->pScrollRect != nullptr && pending_parameters.pScrollRect != nullptr
                    && EqualRect(parameters->pScrollRect, &pending_scroll)
                    && parameters->pScrollOffset->x == pending_scroll_offset.x
                    && parameters->pScrollOffset->y == pending_scroll_offset.y));
      const auto changed_flags = flags ^ pending_flags;
      // A VFG retry can change its wait and sync options while reusing the
      // same closed B, even if the host's callback registration has changed.
      const bool closed_retry = nvidia_vfg_output || hdr || host_video.source.application_attempt != 0;
      const bool same_present = closed_retry
          ? (changed_flags & ~backend::NVIDIA_VFG_RETRY_PACING_FLAGS) == 0
          : changed_flags == 0 && same_callbacks;
      const bool same_source = same_present && same_regions && (closed_retry || sync == pending_sync);
      if (!same_source || application_index != pending_buffer_index) {
        functions.disable(window_owner);
        ClearPending();
        consume_attempt = true;
      } else if (closed_retry) {
        pending_sync = sync;
        pending_flags = flags;
      }
    }
    auto lease_callbacks = [this](uint64_t* revision) {
      CallbackLease lease;
      uint64_t registered = 0;
      {
        std::shared_lock lock(callback_mutex);
        lease.callbacks = callbacks;
        lease.resolve_fsr_hudless = resolve_fsr_hudless;
        registered = callback_generation;
      }
      // Never acquire a loader reference while holding callback_mutex: an
      // add-on's DllMain may be publishing Clear at the same time. The module
      // lease keeps its static callback context alive through the actual call.
      if (lease.callbacks.prepare != nullptr && !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(lease.callbacks.prepare), &lease.prepare_module)) lease.callbacks.prepare = nullptr;
      if (lease.callbacks.submitted != nullptr && !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(lease.callbacks.submitted), &lease.submitted_module)) lease.callbacks.submitted = nullptr;
      {
        std::shared_lock lock(callback_mutex);
        if (registered != callback_generation) lease.callbacks = {};
      }
      *revision = registered;
      return lease;
    };
    if (!pending) {
      if (const auto result = SealCopy(); FAILED(result)) return result;
      // On a live FG replacement, base frames use an independent set of
      // colors and allocators. Old FG read fences stay with the old slots.
      const bool host_base = (xefg_select_base_with_flags != nullptr ? xefg_select_base_with_flags(window_owner, flags)
                              : xefg_handoff.select_base != nullptr && xefg_handoff.select_base(window_owner));
      const UINT first_slot = host_base ? fg_slot_count : 0;
      if (next_slot < first_slot || next_slot >= first_slot + fg_slot_count) {
        next_slot = first_slot;
      }
      // A failed frame in the other range can return us to the last
      // accepted base. Preserve it until the next Present is accepted.
      if (accepted_color && slots[next_slot].closed_color == accepted_color) {
        next_slot = first_slot + (next_slot - first_slot + 1u) % fg_slot_count;
      }
      // The game-owned presenter can run at a multiple of application cadence.
      // Reuse an already completed slot first; only the existing lifetime wait
      // may block a genuinely blocking caller if all slots remain GPU-owned.
      const auto completed = native_sl_hdr_transport ? fence->GetCompletedValue() : 0u;
      if (native_sl_hdr_transport && completed == UINT64_MAX) return DXGI_ERROR_DEVICE_REMOVED;
      if (native_sl_hdr_transport && slots[next_slot].value > completed) {
        for (UINT offset = 1; offset < fg_slot_count; ++offset) {
          const auto candidate = first_slot + (next_slot - first_slot + offset) % fg_slot_count;
          if (slots[candidate].value <= completed && slots[candidate].closed_color != accepted_color) {
            next_slot = candidate;
            break;
          }
        }
      }
      auto& slot = slots[next_slot];
      const bool host_recorded = host_video.source == backend::ApplicationFrameIdentityDxgi{
          generation.load(std::memory_order_relaxed), application_attempt};
      const bool reopen = host_recorded && host_video.slot == next_slot && host_video.signal != 0
          && host_video.signal == slot.value;
#if defined(NR_NEXUS_DEV_CONTROL)
      if (trace_entry != 0) {
        trace_slot_begin = trace::Qpc();
      }
#endif
      CompleteHostGui(&slot.host_gui, true);
      for (const auto& wait : std::array{std::pair{fence.Get(), reopen ? uint64_t{0} : slot.value},
                                         std::pair{slot.reader_fence.Get(), slot.reader_value}}) {
        if (wait.first == nullptr || (native_sl_hdr_transport && wait.first == fence.Get()
            ? completed : wait.first->GetCompletedValue()) >= wait.second) continue;
        if ((flags & DXGI_PRESENT_DO_NOT_WAIT) != 0) {
          consume_attempt = false;
          return DXGI_ERROR_WAS_STILL_DRAWING;
        }
#if defined(NR_NEXUS_DEV_CONTROL)
        if (native_sl_hdr_transport && trace_entry != 0) TraceLoggingWrite(trace::Provider(), "NativeStreamlineInnerLifetimeWait", TraceLoggingLevel(5),
            TraceLoggingUInt64(reinterpret_cast<uintptr_t>(this), "Frontend"),
            TraceLoggingUInt64(wait.second, "RequiredFence"), TraceLoggingUInt32(flags, "Flags"));
#endif
        const auto wait_result = wait.first->SetEventOnCompletion(wait.second, nullptr);
        if (FAILED(wait_result)) return wait_result;
      }
#if defined(NR_NEXUS_DEV_CONTROL)
      if (trace_entry != 0) {
        trace_slot_end = trace::Qpc();
      }
#endif
      unfenced_application.Reset();
      unfenced_physical.Reset();
      parameters_supplied = parameters != nullptr;
      pending_parameters = {};
      pending_dirty.clear();
      if (parameters != nullptr) {
        try {
          if (parameters->DirtyRectsCount != 0) {
            pending_dirty.assign(parameters->pDirtyRects, parameters->pDirtyRects + parameters->DirtyRectsCount);
          }
        } catch (const std::bad_alloc&) {
          return E_OUTOFMEMORY;
        }
        pending_parameters.DirtyRectsCount = static_cast<UINT>(pending_dirty.size());
        pending_parameters.pDirtyRects = pending_dirty.data();
        if (parameters->pScrollRect != nullptr) {
          pending_scroll = *parameters->pScrollRect;
          pending_scroll_offset = *parameters->pScrollOffset;
          pending_parameters.pScrollRect = &pending_scroll;
          pending_parameters.pScrollOffset = &pending_scroll_offset;
        }
        parameters = &pending_parameters;
      }
      ComPtr<ID3D12Resource> physical_buffer;
      if (!nvidia_vfg_output && (xefg_handoff.select_base == nullptr || host_base)) {
        const auto output_index = (host_base ? swapchain->GetCurrentBackBufferIndex() : application_index);
        const auto buffer_result = swapchain->GetBuffer(output_index, IID_PPV_ARGS(&physical_buffer));
        if (FAILED(buffer_result)) return buffer_result;
      }
      ComPtr<ID3D12Resource> application = (application_buffers.empty() ? physical_buffer : application_buffers[application_index]);
      if (!reopen) {
        if (const auto result = slot.allocator->Reset(); FAILED(result)) return result;
      }
      const bool create_list = slot.commands == nullptr;
      const auto open = (create_list
                             ? device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, slot.allocator.Get(), nullptr,
                                                         IID_PPV_ARGS(&slot.commands))
                             : slot.commands->Reset(slot.allocator.Get(), nullptr));
      if (FAILED(open)) return open;
      if (create_list) {
        backend::MarkFrontendTransferDx12(slot.commands.Get());
      }
      // The early pass already closed the unedited application base. Keep it
      // for future dirty/scroll reconstruction and read the later FX directly.
      const bool host_returned = host_recorded && host_video.signal;
      if (!host_returned) {
        slot.Transition(application.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE);
        slot.Transition(slot.closed_color.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
      }
      const bool partial = accepted_color != nullptr && parameters != nullptr
                           && (parameters->DirtyRectsCount != 0 || parameters->pScrollRect != nullptr);
      if (!host_returned && partial) {
        slot.Transition(accepted_color.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
        slot.commands->CopyResource(slot.closed_color.Get(), accepted_color.Get());
        const D3D12_TEXTURE_COPY_LOCATION destination{.pResource = slot.closed_color.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = 0};
        if (parameters->pScrollRect != nullptr) {
          const auto& area = *parameters->pScrollRect;
          const auto& offset = *parameters->pScrollOffset;
          const auto left = std::max<int64_t>({0, area.left, offset.x});
          const auto top = std::max<int64_t>({0, area.top, offset.y});
          const auto right = std::min<int64_t>({description.Width, area.right, int64_t(description.Width) + offset.x});
          const auto bottom = std::min<int64_t>({description.Height, area.bottom, int64_t(description.Height) + offset.y});
          if (left < right && top < bottom) {
            const D3D12_TEXTURE_COPY_LOCATION source{.pResource = accepted_color.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = 0};
            const D3D12_BOX source_box{static_cast<UINT>(left - offset.x), static_cast<UINT>(top - offset.y), 0,
                                       static_cast<UINT>(right - offset.x), static_cast<UINT>(bottom - offset.y), 1};
            slot.commands->CopyTextureRegion(&destination, static_cast<UINT>(left), static_cast<UINT>(top), 0, &source, &source_box);
          }
        }
        slot.Transition(accepted_color.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
        const D3D12_TEXTURE_COPY_LOCATION source{.pResource = application.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = 0};
        for (UINT index = 0; index < parameters->DirtyRectsCount; ++index) {
          const auto& rectangle = parameters->pDirtyRects[index];
          const D3D12_BOX box{static_cast<UINT>(rectangle.left), static_cast<UINT>(rectangle.top), 0,
                              static_cast<UINT>(rectangle.right), static_cast<UINT>(rectangle.bottom), 1};
          slot.commands->CopyTextureRegion(&destination, rectangle.left, rectangle.top, 0, &source, &box);
        }
      } else if (!host_returned) {
        slot.commands->CopyResource(slot.closed_color.Get(), application.Get());
      }
      if (!host_returned) slot.Transition(application.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);
      const auto input_state = (!video && !hdr && physical_buffer ? D3D12_RESOURCE_STATE_COPY_SOURCE
                                                                  : D3D12_RESOURCE_STATE_COMMON);
      auto* presentation_color = PresentationColor(slot, input_state, host_returned ? application_index : UINT_MAX);
      backend::VideoEdit video_edit;
      if (host_recorded) {
        if (host_video.signal != 0) video_edit = host_video.edit;
        // The host returned a fully filtered application image before later
        // effects. HDR can sample it directly when the source allows SRVs.
        if (!hdr || (presentation_color->GetDesc().Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE)) {
          backend::CopyVideoColor(slot.commands.Get(), presentation_color, slot.video_color.Get());
          presentation_color = slot.video_color.Get();
        }
      } else if (video != nullptr) {
        backend::VideoPrefixDx12 prefix{.allocator = slot.allocator.Get()};
        const auto recorded = video->Record({
            .application = this, .application_color = application.Get(),
            .queue = queue.Get(), .commands = slot.commands.Get(),
            .input = presentation_color, .output = slot.video_color.Get(), .color_space = color_space,
            .buffer_generation = generation.load(std::memory_order_relaxed),
            .application_attempt = application_attempt, .slot = next_slot, .edit = &video_edit, .prefix = &prefix});
        // The tail can still fail to close. SealCopy must then retire the
        // prefix before this application buffer or allocator is reused.
        if (prefix.submitted) unfenced_slot = &slot;
        if (FAILED(recorded)) {
          if (FAILED(prefix.result) || FAILED(slot.commands->Close())) slot.commands.Reset();
          return recorded;
        }
        presentation_color = slot.video_color.Get();
      }
      const auto& gui = host_gui_observation;
      const bool full_source = parameters == nullptr
          || (parameters->pScrollRect == nullptr && (parameters->DirtyRectsCount == 0
              || (parameters->DirtyRectsCount == 1 && parameters->pDirtyRects[0].left == 0
                  && parameters->pDirtyRects[0].top == 0
                  && parameters->pDirtyRects[0].right == static_cast<LONG>(description.Width)
                  && parameters->pDirtyRects[0].bottom == static_cast<LONG>(description.Height))));
      const bool gui_drawn = gui.source.buffer_generation == generation.load(std::memory_order_relaxed)
          && gui.source.application_attempt == application_attempt && gui.buffer_index == application_index;
      backend::HdrEdit hdr_edit;
      bool separate_hdr_gui = false;
      if (hdr) {
        auto* target = (slot.hdr_color ? slot.hdr_color.Get() : physical_buffer.Get());
        const backend::VideoFrameDx12 hdr_frame{
            .application = this, .application_color = application.Get(),
            .queue = queue.Get(), .commands = slot.commands.Get(),
            .input = presentation_color, .output = target, .color_space = color_space,
            .buffer_generation = generation.load(std::memory_order_relaxed),
            .application_attempt = application_attempt, .slot = next_slot};
        HRESULT recorded = S_FALSE;
        bool attempted_separate = false;
        if (record_hdr_host_gui && host_gui_separate_fp16 && !video && full_source && gui_drawn
            && gui.ticket != 0 && host_gui_capture.ticket == gui.ticket && slot.host_gui.reader == nullptr
            && gui.application_color == reinterpret_cast<uintptr_t>(application.Get())
            && host_gui_capture.clean_fx && host_gui_capture.layer && host_gui_capture.producer) {
          const backend::VideoExtent extent{description.Width, description.Height};
          const auto allocate = [&](auto& image, DXGI_FORMAT format, bool gui_layer = false) {
            if (image != nullptr) return true;
            if (FAILED(backend::AllocateVideoColor(device.Get(), extent, format,
                &image, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET))) return false;
            if (gui_layer && !backend::MarkLinearHdrHostGui(image.Get())) { image.Reset(); return false; }
            return true;
          };
          backend::HdrHostGuiFrameDx12 layer{.full = hdr_frame,
              .clean_input = host_gui_capture.clean_fx.Get(), .source_gui = host_gui_capture.layer.Get(), .gui_space = color_space};
          backend::HdrHostGuiResultDx12 result;
          auto need = backend::HDR_HOST_GUI_NEED_TARGETS;
          // Only an equal-format input can become the existing mode-7 copy.
          // Query before allocating a slot in that case; no additional query
          // on a normal converted slot or different-format SDR source.
          if (layer.clean_input->GetDesc().Format == hdr_target.format
              && (!slot.hdr_clean_color || !slot.hdr_linear_gui)) {
            need = record_hdr_host_gui(hdr.Get(), &layer, &result);
          }
          if (need == backend::HDR_HOST_GUI_NEED_TARGETS && allocate(slot.hdr_clean_color, hdr_target.format)
              && allocate(slot.hdr_linear_gui, DXGI_FORMAT_R16G16B16A16_FLOAT, true)
              && SUCCEEDED(queue->Wait(host_gui_capture.producer.Get(), host_gui_capture.value))) {
            layer.clean_hdr = slot.hdr_clean_color.Get();
            layer.linear_gui = slot.hdr_linear_gui.Get();
            attempted_separate = true;
            recorded = record_hdr_host_gui(hdr.Get(), &layer, &result);
            if (recorded == S_OK) {
              hdr_edit = result.edit;
              separate_hdr_gui = result.linear_gui_recorded;
              if (!separate_hdr_gui) recorded = E_UNEXPECTED;
            } else if (recorded != S_FALSE && SUCCEEDED(recorded)) {
              recorded = E_UNEXPECTED;
            }
          } else if (need != S_FALSE && need != backend::HDR_HOST_GUI_NEED_TARGETS) {
            recorded = FAILED(need) ? need : E_UNEXPECTED;
          }
        }
        if (recorded == S_FALSE) {
          attempted_separate = false;
          recorded = hdr->Record(hdr_frame, &hdr_edit);
        }
        if (FAILED(recorded)) {
          if (attempted_separate) hdr->Submitted(nullptr, 0);
          if (video && !host_recorded) {
            video->Submitted(nullptr, 0);
          }
          if (FAILED(slot.commands->Close())) {
            slot.commands.Reset();
          }
          return recorded;
        }
        presentation_color = target;
      }
      if (physical_buffer && physical_buffer.Get() != presentation_color) {
        if (video || hdr) {
          slot.Transition(presentation_color, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
        }
        slot.Transition(physical_buffer.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST);
        slot.commands->CopyResource(physical_buffer.Get(), presentation_color);
        slot.Transition(physical_buffer.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT);
        slot.Transition(presentation_color, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
      }
      bool current_gui = gui_drawn && gui.ticket != 0 && host_gui_capture.ticket == gui.ticket
          && slot.host_gui.reader == nullptr && gui.application_color == reinterpret_cast<uintptr_t>(application.Get())
          && full_source;
      bool converted_gui = false;
      if (current_gui && ConvertsFfxGui()) {
        // The complete B is already in the physical buffer. Reuse only its
        // conversion scratch, retaining closed_color for dirty/scroll history.
        converted_gui = physical_buffer && ConvertFfxGui(slot, host_gui_capture);
        current_gui = converted_gui;
      }
      const auto resolve_filters = [&](ID3D12Fence* producer, uint64_t value) {
        if (video && !host_recorded) {
          video->Submitted(producer, value);
        }
        if (hdr) {
          hdr->Submitted(producer, value);
        }
      };
      if (const auto result = slot.commands->Close(); FAILED(result)) {
        resolve_filters(nullptr, 0);
        slot.commands.Reset();
        return result;
      }
      ID3D12CommandList* lists[]{slot.commands.Get()};
      queue->ExecuteCommandLists(1, lists);
      if (separate_hdr_gui || converted_gui) slot.host_gui = std::exchange(host_gui_capture, {});
      unfenced_slot = &slot;
      const auto signal_result = SealCopy();
      if (FAILED(signal_result)) {
        resolve_filters(nullptr, UINT64_MAX);
        unfenced_application = application;
        unfenced_physical = physical_buffer;
        return signal_result;
      }
      resolve_filters(fence.Get(), slot.value);
      if (separate_hdr_gui) {
        // Only the renderer reads the original host capture. Downstream
        // imports the slot-owned converted layers under the producer fence.
        if (const auto released = CompleteHostGui(&slot.host_gui, true); FAILED(released)) return released;
      }
      if (const auto removed = device->GetDeviceRemovedReason(); FAILED(removed)) return removed;
#if defined(NR_NEXUS_DEV_CONTROL)
      if (native_sl_hdr_transport) native_sl_pending_physical = reinterpret_cast<uintptr_t>(physical_buffer.Get());
#endif
      pending_application_color = application;
      auto* closed_color = host_returned ? slots[host_video.slot].closed_color.Get() : slot.closed_color.Get();
      pending_source = {.application = this, .application_color = application.Get(), .closed_color = closed_color, .producer_fence = fence.Get(), .producer_value = slot.value, .buffer_generation = generation.load(std::memory_order_relaxed), .application_attempt = application_attempt, .color_space = color_space, .presentation_parameters = (parameters_supplied ? &pending_parameters : nullptr)};
      pending_source.video_edit = video_edit;
      // An independently paced owner borrows a stable B across physical flips.
      // SDK paths that received a physical copy keep their existing input.
      auto* complete_base = (physical_buffer != nullptr ? physical_buffer.Get() : presentation_color);
      backend::WindowFrameDx12 frame{.final_color = complete_base,
          .color_state = (physical_buffer != nullptr ? D3D12_RESOURCE_STATE_PRESENT : D3D12_RESOURCE_STATE_COMMON), .producer_fence = fence.Get(),
          .producer_value = slot.value, .color_space = OutputColorSpace(), .enabled = false,
          .do_not_wait = (flags & DXGI_PRESENT_DO_NOT_WAIT) != 0, .complete_base = complete_base};
#if defined(NR_NEXUS_DEV_CONTROL)
      if (trace_entry != 0) {
        trace_closed = trace::Qpc();
      }
#endif
      bool ready = false;
      // The owner supplies both callbacks. Hold its existing module lease
      // through the built-in FSR prepare that can consume the second one.
      const auto lease = lease_callbacks(&pending_callback_generation);
      if (AllowsPreparation() && lease.callbacks.prepare != nullptr) {
        ready = lease.callbacks.prepare(&pending_source, &frame, lease.callbacks.context);
      }
#if defined(NR_NEXUS_DEV_CONTROL)
      if (trace_entry != 0) {
        trace_resolved = trace::Qpc();
      }
#endif

      // Video already filtered the composited GUI. A separate layer still
      // refers to the application grid, as does a partial GUI redraw.
      if (hdr) {
        // The conversion already includes these pixels. The separate SDR
        // layers cannot be reapplied to a PQ or scRGB image.
        frame.ui = nullptr;
        frame.media.interpolation_ui = nullptr;
        frame.media.interpolation_ui_known = false;
        frame.minimum_luminance = 0.f;
        frame.maximum_luminance = hdr_edit.peak_nits;
        frame.discontinuity |= hdr_edit.reset;
      } else if (video && ((!full_source && gui_drawn) || frame.ui != nullptr || frame.media.interpolation_ui != nullptr)) {
        frame.ui = nullptr;
        frame.media = {};
        frame.enabled = false;
        ready = false;
      }
      if (nvidia_vfg_output || video || hdr || host_gui_baked_color) {
        // Source callbacks can supply motion and timing but cannot replace
        // the resolved color or its producer with the original scene.
        frame.complete_base = complete_base;
        frame.final_color = complete_base;
        frame.color_state = physical_buffer != nullptr ? D3D12_RESOURCE_STATE_PRESENT : D3D12_RESOURCE_STATE_COMMON;
        frame.producer_fence = fence.Get();
        frame.producer_value = slot.value;
        frame.color_space = OutputColorSpace();
        if (host_gui_baked_color) { frame.ui = nullptr; }
      }
      if (nvidia_vfg_output) {
        const bool supported_metadata = hdr_metadata_type == DXGI_HDR_METADATA_TYPE_NONE
            || hdr_metadata_type == DXGI_HDR_METADATA_TYPE_HDR10;
        frame.enabled = ready && frame.enabled && supported_metadata;
      }
      pending_receipt = {};
      if ((nvidia_vfg_output || xefg_handoff.select_base != nullptr) && (host_base || !ready || !frame.enabled)) {
        frame.enabled = false;
        if (nvidia_vfg_output) {
          frame.ui = nullptr;
        }
        functions.prepare(window_owner, &frame, &pending_receipt);
      } else if (ready && frame.enabled) {
        const auto prepare_window = [&] {
#ifdef NR_NEXUS_TEMPORAL_DXGI_EXPORTS
          if (lease.resolve_fsr_hudless && functions.prepare == &NexusTemporalPrepareWindowDx12) {
            PrepareWindowWithHostGuiDx12(window_owner, &frame, &pending_receipt, nullptr, nullptr,
                                         lease.resolve_fsr_hudless, pending_source.application);
            return;
          }
#endif
          functions.prepare(window_owner, &frame, &pending_receipt);
        };
        // Restart discards queued presentations; never interpolate across it.
        if ((flags & DXGI_PRESENT_RESTART) != 0) frame.discontinuity = true;
        const bool vfg_media = nvidia_vfg_output && frame.media.identified;
        // The host GUI observation describes this B. The source callback owns media timing and midpoint layers.
        const bool hdr_gui = hdr && host_gui_separate_fp16 && hdr_edit.gui_identity;
        if (separate_hdr_gui && !frame.media.identified && frame.enabled) {
          frame.final_color = slot.hdr_clean_color.Get();
          frame.color_state = D3D12_RESOURCE_STATE_COMMON;
          frame.ui = slot.hdr_linear_gui.Get();
          frame.premultiplied_ui = true;
          prepare_window();
        } else if (video || (hdr && !hdr_gui) || !gui_drawn || vfg_media || host_gui_baked_color) {
          prepare_window();
        } else if (current_gui && frame.ui == nullptr && !frame.media.identified
                   && (converted_gui || SUCCEEDED(queue->Wait(host_gui_capture.producer.Get(), host_gui_capture.value)))) {
          if (!converted_gui) slot.host_gui = std::exchange(host_gui_capture, {});
          auto& capture = slot.host_gui;
          frame.complete_base = complete_base;
#ifdef NR_NEXUS_TEMPORAL_DXGI_EXPORTS
          if (functions.prepare == &NexusTemporalPrepareWindowDx12) {
            auto* clean = converted_gui ? slot.converted_color.Get() : capture.clean_fx.Get();
            PrepareWindowWithHostGuiDx12(window_owner, &frame, &pending_receipt, clean, capture.layer.Get(),
                                         lease.resolve_fsr_hudless, pending_source.application);
          } else
#endif
          {
            frame.final_color = capture.clean_fx.Get();
            frame.color_state = D3D12_RESOURCE_STATE_COMMON;
            frame.ui = capture.layer.Get();
            frame.premultiplied_ui = true;
            if (nvidia_vfg_output) {
              // The slot's original producer value predates the GUI wait.
              // Publish a single value that covers both sets of inputs.
              unfenced_slot = &slot;
              if (SUCCEEDED(SealCopy())) {
                frame.producer_value = slot.value;
              } else {
                frame.final_color = complete_base;
                frame.ui = nullptr;
              }
            }
            functions.prepare(window_owner, &frame, &pending_receipt);
            if (nvidia_vfg_output) {
              // The VFG owner queues every GUI read during Prepare on this
              // queue. The capture can retire while a physical B is busy.
              CompleteHostGui(&capture, true);
            }
          }
        } else if (nvidia_vfg_output || host_gui_separate_fp16) {
          // The closed B is still the same final NR/FX color with GUI baked in.
          frame.final_color = frame.complete_base;
          frame.color_state = physical_buffer != nullptr ? D3D12_RESOURCE_STATE_PRESENT : D3D12_RESOURCE_STATE_COMMON;
          frame.ui = nullptr;
          prepare_window();
        } else {
#if defined(NR_NEXUS_DEV_CONTROL)
          // All earlier predicates passed if the original queue wait failed.
          const char* failed = gui_check;
          if (gui.ticket != 0 && host_gui_capture.ticket == gui.ticket) {
            if (slot.host_gui.reader) failed = "slot_reader";
            else if (gui.application_color != reinterpret_cast<uintptr_t>(application.Get())) failed = "application_color";
            else if (!full_source) failed = "partial_present";
            else if (frame.ui != nullptr) failed = "source_ui";
            else if (frame.media.identified) failed = "source_media";
            else failed = "producer_wait";
          }
          gui_failure.store(failed, std::memory_order_relaxed);
#endif
          if (xefg_handoff.select_base != nullptr) {
            frame.enabled = false;
            functions.prepare(window_owner, &frame, &pending_receipt);
          } else {
            functions.disable(window_owner);
          }
          pending_receipt.result = backend::WindowResult::HOST_GUI_FAILED;
        }
      } else {
        functions.disable(window_owner);
        pending_receipt.result = backend::WindowResult::DISABLED;
      }
      CompleteHostGui(&host_gui_capture, false);
      slot.reader_fence = pending_receipt.first_read_fence;
      slot.reader_value = pending_receipt.first_read_value;
      pending_sync = sync;
      pending_flags = flags;
      pending_buffer_index = application_index;
      pending = true;
      consume_attempt = false;
    }
    // Present1 regions are already applied to the complete input above;
    // the application's exact flags still reach its one presenting owner.
    const bool host_gui_failed = pending_receipt.result == backend::WindowResult::HOST_GUI_FAILED;
    HRESULT result = E_FAIL;
#if defined(NR_NEXUS_DEV_CONTROL)
    const auto trace_owner_enter = (trace_entry != 0 ? trace::Qpc() : 0);
#endif
    if (native_sl_hdr_transport) {
      // One original native flip, with its actual method, sync and flags.
      // Present1 regions have already reconstructed the complete virtual image.
      // The HDR pass can change the whole physical image; submit it in full.
      // Preserve a genuine invalid null Present1 request for the real API.
      const DXGI_PRESENT_PARAMETERS full_physical_update{};
      result = called_present1 ? swapchain->Present1(pending_sync, pending_flags, parameters ? &full_physical_update : nullptr)
                               : swapchain->Present(pending_sync, pending_flags);
#if defined(NR_NEXUS_DEV_CONTROL)
      if (trace_entry != 0) TraceLoggingWrite(trace::Provider(), "NativeStreamlineInnerPresent", TraceLoggingLevel(5),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(this), "Frontend"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(swapchain.Get()), "PhysicalSwapChain"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(queue.Get()), "Queue"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(pending_source.application_color), "SdrResource"),
          TraceLoggingUInt64(native_sl_pending_physical, "PhysicalResource"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(pending_source.producer_fence), "Fence"),
          TraceLoggingUInt64(pending_source.producer_value, "FenceValue"),
          TraceLoggingUInt64(pending_source.buffer_generation, "Generation"),
          TraceLoggingUInt64(pending_source.application_attempt, "Attempt"),
          TraceLoggingUInt32(pending_buffer_index, "Index"), TraceLoggingUInt32(pending_flags, "Flags"),
          TraceLoggingUInt32(pending_sync, "Sync"), TraceLoggingBool(called_present1, "Present1"),
          TraceLoggingUInt32(application_format, "InputFormat"), TraceLoggingUInt32(hdr_target.format, "OutputFormat"),
          TraceLoggingUInt32(color_space, "InputSpace"), TraceLoggingUInt32(hdr_target.color_space, "OutputSpace"),
          TraceLoggingUInt64(trace::Qpc(), "ReturnQpc"), TraceLoggingInt32(result, "Result"));
#endif
    } else if (functions.present != nullptr) {
      result = functions.present(window_owner, pending_sync, pending_flags, &pending_receipt);
    } else {
      result = swapchain->Present(pending_sync, pending_flags);
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    const auto trace_owner_return = (trace_entry != 0 ? trace::Qpc() : 0);
    const auto trace_source_epoch = pending_receipt.source_epoch;
    const auto trace_source_sequence = pending_receipt.source_sequence;
    const auto trace_generation = pending_source.buffer_generation;
    const auto trace_attempt = pending_source.application_attempt;
#endif
    if (pending_receipt.first_read_fence != nullptr && pending_receipt.first_read_value != 0) {
      auto& slot = slots[next_slot];
      slot.reader_fence = pending_receipt.first_read_fence;
      slot.reader_value = pending_receipt.first_read_value;
    }
    if (host_gui_failed) {
      pending_receipt.result = backend::WindowResult::HOST_GUI_FAILED;
    }
    functions.observe_present(window_owner, result);
    if (video != nullptr && (host_video.source.application_attempt == 0 || host_video.signal != 0)) video->Presented(result);
    if (hdr) {
      hdr->Presented(result);
    }
    {
      uint64_t revision = 0;
      auto lease = lease_callbacks(&revision);
      if (revision == pending_callback_generation && lease.callbacks.submitted != nullptr) {
        lease.callbacks.submitted(&pending_source, &pending_receipt, result, lease.callbacks.context);
      }
    }
    if (result != DXGI_ERROR_WAS_STILL_DRAWING) {
      // An occluded or rejected Present did not accept this B. Keep the
      // earlier base for reconstruction of the next dirty/scrolled frame.
      if (result == S_OK) {
        accepted_color = pending_source.closed_color;
      }
      ClearPending();
      if (result == S_OK) {
        const auto range_start = (next_slot >= fg_slot_count ? fg_slot_count : 0);
        next_slot = range_start + (next_slot - range_start + 1u) % fg_slot_count;
        if ((nvidia_vfg_output && (pending_flags & DXGI_PRESENT_DO_NOT_SEQUENCE) == 0)
            || xefg_handoff.select_base != nullptr) {
          application_index_ = (application_index + 1u) % description.BufferCount;
        }
      }
    } else if (nvidia_vfg_output) {
      nvidia_vfg_retry.store(true, std::memory_order_release);
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    if (explicit_count.load() != 0 && trace::Enabled()) {
      TraceLoggingWrite(trace::Provider(), "NativeFgExplicitQueues", TraceLoggingLevel(5),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(this), "Frontend"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(queue.Get()), "Producer"),
          TraceLoggingUInt32(explicit_count.load(), "Count"), TraceLoggingUInt32(explicit_node.load(), "Node"),
          TraceLoggingUInt64(explicit_queue.load(), "Queue"), TraceLoggingUInt64(explicit_base.load(), "NativeQueue"),
          TraceLoggingInt32(explicit_result.load(), "Result"));
    }
    if (trace_entry != 0) {
      TraceLoggingWrite(
          trace::Provider(), "Dx12ApplicationPresent", TraceLoggingLevel(5),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(this), "Frontend"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(swapchain.Get()), "PhysicalSwapChain"),
          TraceLoggingUInt64(trace_generation, "Generation"),
          TraceLoggingUInt64(trace_attempt, "Attempt"),
          TraceLoggingUInt64(trace_source_epoch, "SourceEpoch"),
          TraceLoggingUInt64(trace_source_sequence, "SourceSequence"),
          TraceLoggingUInt64(trace_entry, "EntryQpc"),
          TraceLoggingUInt64(trace_slot_begin, "SlotBeginQpc"),
          TraceLoggingUInt64(trace_slot_end, "SlotReadyQpc"),
          TraceLoggingUInt64(trace_closed, "ClosedColorQpc"),
          TraceLoggingUInt64(trace_resolved, "GuideResolvedQpc"),
          TraceLoggingUInt64(trace_owner_enter, "OwnerEnterQpc"),
          TraceLoggingUInt64(trace_owner_return, "OwnerReturnQpc"),
          TraceLoggingUInt64(trace::Qpc(), "ReturnQpc"),
          TraceLoggingInt32(result, "Result"));
    }
#endif
    return result;
  }

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** value) override {
    if (value == nullptr) return E_POINTER;
    *value = nullptr;
    if (iid == __uuidof(IUnknown) || iid == __uuidof(IDXGIObject) || iid == __uuidof(IDXGIDeviceSubObject)
        || iid == __uuidof(IDXGISwapChain) || iid == __uuidof(IDXGISwapChain1) || iid == __uuidof(IDXGISwapChain2)
        || iid == __uuidof(IDXGISwapChain3) || iid == __uuidof(IDXGISwapChain4)) {
      *value = static_cast<IDXGISwapChain4*>(this);
      AddRef();
      return S_OK;
    }
    return E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++references; }
  ULONG STDMETHODCALLTYPE Release() override {
    const auto remaining = --references;
    if (remaining == 0) delete this;
    return remaining;
  }
  HRESULT STDMETHODCALLTYPE Present(UINT sync, UINT flags) override { return PresentFrame(sync, flags, nullptr); }
  HRESULT STDMETHODCALLTYPE Present1(UINT sync, UINT flags, const DXGI_PRESENT_PARAMETERS* parameters) override {
    return PresentFrame(sync, flags, parameters, true);
  }
  HRESULT STDMETHODCALLTYPE GetBuffer(UINT index, REFIID iid, void** value) override {
    if (value == nullptr) return E_POINTER;
    *value = nullptr;
    if (!initialized || index >= description.BufferCount) return DXGI_ERROR_INVALID_CALL;
    if (!application_buffers.empty()) return application_buffers[index]->QueryInterface(iid, value);
    ComPtr<ID3D12Resource> texture;
    const auto result = swapchain->GetBuffer(index, IID_PPV_ARGS(&texture));
    if (FAILED(result)) return result;
    return texture->QueryInterface(iid, value);
  }
  HRESULT STDMETHODCALLTYPE GetDevice(REFIID iid, void** value) override { return device->QueryInterface(iid, value); }
  HRESULT STDMETHODCALLTYPE ResizeBuffers(UINT count, UINT width, UINT height, DXGI_FORMAT format, UINT flags) override {
    std::unique_lock lock(present_mutex);
    if (application_latency_chain != nullptr
        && (flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT) != application_waitable_flag) {
      return DXGI_ERROR_INVALID_CALL;
    }
    if (xefg_application_buffers != 0) {
      if (count != 0 && count != xefg_application_buffers) return DXGI_ERROR_INVALID_CALL;
      // DXGI zero preserves each receiver's own count, including during a host handoff.
      count = 0;
    }
    if (!backend::SupportsResizeBufferCount(swapchain.Get(), count)) return DXGI_ERROR_INVALID_CALL;
    for (const auto& buffer : application_buffers) {
      if (buffer == nullptr) continue;
      const auto external_references = buffer->AddRef();
      buffer->Release();
      const auto owned_references = 2u + (buffer == pending_application_color ? 1u : 0u)
                                    + (buffer == unfenced_application ? 1u : 0u);
      if (external_references > owned_references) return DXGI_ERROR_INVALID_CALL;
    }
    backend::VideoExtent input{width, height}, output = input;
    if (video != nullptr) {
      RefreshFullscreenMode();
      if (!ResolveVideoSizes(&input, &output, !fullscreen.mode.exclusive)) return DXGI_ERROR_INVALID_CALL;
    }
    const auto requested_format = (format != DXGI_FORMAT_UNKNOWN ? format : application_format);
    const bool next_hdr = UsesHdrOutput(requested_format);
    const auto next_hdr_target = native_sl_hdr_transport ? native_sl_hdr::PhysicalTarget(requested_format) : hdr_target;
    // Refuse an unknown incompatible source before mutating the physical chain.
    if (native_sl_hdr_transport && next_hdr_target.format == DXGI_FORMAT_UNKNOWN) {
      return DXGI_ERROR_UNSUPPORTED;
    }
    if (const auto result = BeginWindowChange(true); FAILED(result)) return result;
    const auto physical_format = (next_hdr ? next_hdr_target.format
                                      : nvidia_vfg_output && !video ? requested_format : PresentationFormat(requested_format));
    if (const auto observer = backend::native_physical_diagnostic_observer.load(std::memory_order_acquire)) {
      observer->resize(video_window);
    }
    const auto result = (xefg_resize_buffers.resize != nullptr
        ? xefg_resize_buffers.resize(window_owner, count, output.width, output.height, physical_format, flags)
        : swapchain->ResizeBuffers(count, output.width, output.height, physical_format, flags));
    if (SUCCEEDED(result)) {
      const auto previous_space = color_space;
      if (requested_format != application_format && (track_source_signal
          || (video ? default_video_color_space : nvidia_vfg_output))) {
        color_space = backend::FrontendColorSpace(requested_format, color_space);
      }
      // Leaving the transport must also restore the direct signal, even if
      // the old and new physical formats are both ten-bit.
      hdr_signal_pending = hdr || next_hdr || (track_source_signal && previous_space != color_space);
      {
        std::unique_lock identity_lock(identity_mutex);
        if (video != nullptr) {
          video_input = input;
          video_output = output;
        }
        application_format = requested_format;
        if (hdr_transport) {
          hdr = next_hdr ? hdr_transport.Get() : nullptr;
          if (hdr) {
            hdr_target = hdr->Target();
          }
        } else if (native_sl_hdr_transport) {
          hdr_target = next_hdr_target;
        }
        ++generation;
      }
      RefreshFullscreenMode(result);
      initialized = ResetStorage();
    }
    const auto recovery = RecoverWindow();
    if (FAILED(result)) return result;
    if (FAILED(recovery)) return recovery;
    return initialized ? result : E_FAIL;
  }
  HRESULT STDMETHODCALLTYPE ResizeBuffers1(UINT count, UINT width, UINT height, DXGI_FORMAT format, UINT flags,
                                           const UINT* nodes, IUnknown* const* queues) override {
    if (nodes == nullptr && queues == nullptr) return ResizeBuffers(count, width, height, format, flags);
#if defined(NR_NEXUS_DEV_CONTROL)
    explicit_count = count;
    explicit_queue = explicit_base = 0;
    explicit_node = UINT_MAX;
    explicit_result = DXGI_ERROR_UNSUPPORTED;
#endif
    // The explicit arrays are sized by count, so zero supplies no entries to validate.
    if (nodes == nullptr || queues == nullptr || count == 0) return DXGI_ERROR_UNSUPPORTED;
    if (count < 2 || count > DXGI_MAX_SWAP_CHAIN_BUFFERS) return DXGI_ERROR_INVALID_CALL;
#ifdef NR_NEXUS_TEMPORAL_DXGI_EXPORTS
    // The FidelityFX proxy indexes a fixed six-entry replacement buffer ring.
    constexpr UINT FFX_MAX_BUFFERS = 6;
    if (count > FFX_MAX_BUFFERS && functions.create == &NexusTemporalCreateWindowDx12) return DXGI_ERROR_UNSUPPORTED;
#endif

    // Explicit node masks make DXGI buffers visible to every node. The ordinary
    // ResizeBuffers path preserves that visibility on a single-node device.
    if (device->GetNodeCount() != 1 || queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT) {
      return DXGI_ERROR_UNSUPPORTED;
    }
    ComPtr<IUnknown> creation_queue;
    if (FAILED(queue.As(&creation_queue))) return DXGI_ERROR_UNSUPPORTED;
    for (UINT index = 0; index < count; ++index) {
#if defined(NR_NEXUS_DEV_CONTROL)
      explicit_node = nodes[index];
      explicit_queue = reinterpret_cast<uintptr_t>(queues[index]);
      constexpr GUID native_id{0x7f2c9a11, 0x3b4e, 0x4d6a, {0x81, 0x2f, 0x5e, 0x9c, 0xd3, 0x7a, 0x1b, 0x42}};
      ComPtr<IUnknown> base;
      if (queues[index] && SUCCEEDED(queues[index]->QueryInterface(native_id, reinterpret_cast<void**>(base.GetAddressOf())))) {
        explicit_base = reinterpret_cast<uintptr_t>(base.Get());
      }
#endif
      // On a single-node device both the default mask (0) and explicit
      // bit 0 (1) target the same node. The queue must still be identical.
      if (nodes[index] > 1) return DXGI_ERROR_UNSUPPORTED;
      if (queues[index] == nullptr) return DXGI_ERROR_INVALID_CALL;
      ComPtr<IUnknown> present_queue;
      if (FAILED(queues[index]->QueryInterface(IID_PPV_ARGS(&present_queue))) || present_queue != creation_queue) {
        return DXGI_ERROR_UNSUPPORTED;
      }
    }
    // The frontend copies on this same queue. XeFG chooses its own physical
    // present queue, and both FG backends support ordinary ResizeBuffers.
    const auto result = ResizeBuffers(count, width, height, format, flags);
#if defined(NR_NEXUS_DEV_CONTROL)
    explicit_result = result;
#endif
    return result;
  }
  HRESULT STDMETHODCALLTYPE SetColorSpace1(DXGI_COLOR_SPACE_TYPE space) override {
    std::unique_lock lock(present_mutex);
    if (hdr && !backend::SupportsHdrSource(space)) return DXGI_ERROR_UNSUPPORTED;
    if (native_sl_hdr_transport && space != DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709
        && space != hdr_target.color_space) {
      // A native format transition must establish the real matching physical
      // surface first. Never acknowledge an unimplemented color-space change.
      return DXGI_ERROR_UNSUPPORTED;
    }
    const auto apply_color_space = [&] {
      const auto result = SetPhysicalColorSpace(space);
      if (SUCCEEDED(result)) default_video_color_space = false;
      return result;
    };
    if (space == color_space) {
      if (const auto recovery = RecoverWindow(); FAILED(recovery)) return recovery;
      if (hdr && !native_sl_hdr_transport) return S_OK;
      return apply_color_space();
    }
    if (const auto result = BeginWindowChange(xefg_output_change.set_color_space != nullptr); FAILED(result)) return result;
    const auto result = apply_color_space();
    if (SUCCEEDED(result)) {
      color_space = space;
      {
        std::unique_lock identity_lock(identity_mutex);
        ++generation;
      }
      accepted_color.Reset();
    }
    const auto recovery = RecoverWindow();
    return FAILED(result) ? result : FAILED(recovery) ? recovery : result;
  }
  HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID name, UINT size, const void* data) override { return swapchain->SetPrivateData(name, size, data); }
  HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID name, const IUnknown* value) override { return swapchain->SetPrivateDataInterface(name, value); }
  HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID name, UINT* size, void* data) override {
#if defined(NR_NEXUS_DEV_CONTROL)
    if (name == DEV_HOST_GUI_FAILURE) {
      const auto* failed = gui_failure.load(std::memory_order_relaxed);
      if (!failed) return DXGI_ERROR_NOT_FOUND;
      DevHostGuiFailure status{};
      strcpy_s(status.stage, failed);
      return backend::ReadVideoProperty(size, data, status);
    }
#endif
    if (name == bridge::CARRIER_LATENCY_OWNER_DXGI && carrier_latency != nullptr) {
      return backend::ReadVideoProperty(size, data, carrier_latency(window_owner, nullptr));
    }
    if (name == backend::HDR_METADATA_OUTPUT_DXGI) {
      std::shared_lock lock(present_mutex, std::try_to_lock);
      if (!lock || hdr_signal_pending) return DXGI_ERROR_WAS_STILL_DRAWING;
      DXGI_SWAP_CHAIN_DESC1 desc{};
      auto* output = OutputControl();
      if (!output) return DXGI_ERROR_NOT_CURRENTLY_AVAILABLE;
      if (const auto result = output->GetDesc1(&desc); FAILED(result)) return result;
      return backend::ReadVideoProperty(size, data, backend::HdrMetadataOutputDxgi{
          .generation = generation.load(std::memory_order_relaxed),
          .accepted = hdr_metadata_accepted.load(std::memory_order_acquire),
          .format = desc.Format, .color_space = OutputColorSpace()});
    }
    if (name == backend::HDR_OUTPUT_DXGI) {
      std::shared_lock lock(identity_mutex, std::defer_lock);
      if (native_sl_hdr_transport || hdr_transport) {
        lock.lock();
      }
      if (hdr) return backend::ReadVideoProperty(size, data, hdr_target);
      if (hdr_transport) return DXGI_ERROR_NOT_FOUND;
    }
    if (name == backend::VIDEO_OUTPUT_DXGI && video != nullptr) return backend::ReadVideoProperty(size, data, 1u);
    if (name == backend::VIDEO_HOST_COLOR_DXGI && video != nullptr) {
      return backend::ReadVideoProperty(size, data, backend::VideoHostColorDxgi{.queue = queue.Get(),
          .run = +[](IDXGISwapChain4* owner, backend::ApplicationFrameIdentityDxgi frame, IUnknown* color) noexcept {
            return static_cast<FrontendDx12*>(owner)->RunHostVideo(frame, color);
          }});
    }
    if (name == backend::NVIDIA_VFG_RETRY_DXGI) {
      if (!nvidia_vfg_retry.load(std::memory_order_acquire)) return DXGI_ERROR_NOT_FOUND;
    } else if (name != backend::APPLICATION_FRAME_IDENTITY_DXGI) {
      return swapchain->GetPrivateData(name, size, data);
    }
    if (size == nullptr) return E_INVALIDARG;
    const auto capacity = *size;
    *size = sizeof(backend::ApplicationFrameIdentityDxgi);
    if (data == nullptr) return S_OK;
    if (capacity < *size) return DXGI_ERROR_MORE_DATA;
    std::shared_lock lock(identity_mutex);
    const backend::ApplicationFrameIdentityDxgi identity{
        .buffer_generation = generation.load(std::memory_order_relaxed), .application_attempt = application_attempt};
    std::memcpy(data, &identity, sizeof(identity));
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetParent(REFIID iid, void** value) override { return swapchain->GetParent(iid, value); }
  backend::standalone_xefg_output::FullscreenMode XeFGOutputMode() noexcept {
    namespace staged = backend::standalone_xefg_output;
    staged::FullscreenMode mode;
    UINT size = sizeof(mode);
    if (swapchain->GetPrivateData(staged::FULLSCREEN_MODE_DXGI, &size, &mode) == S_OK && size == sizeof(mode)) return mode;
    // Older receivers expose only the DXGI query.
    return fullscreen.Read(swapchain.Get());
  }
  bool AllowsPreparation() const noexcept {
    return nvidia_vfg_output || (xefg_handoff.select_base ? fullscreen.mode.Windowed() : fullscreen.LastConfirmedWindowed());
  }
  void RefreshFullscreenMode(HRESULT transition = S_OK) noexcept {
    fullscreen.Observe(xefg_handoff.select_base ? XeFGOutputMode() : fullscreen.Read(swapchain.Get()), transition);
  }
  void UpdateFullscreenMode(bool requested, HRESULT set_result = S_OK) noexcept {
    if (SUCCEEDED(set_result)) RefreshFullscreenMode(set_result);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (xefg_handoff.select_base) {
      namespace staged = backend::standalone_xefg_output;
      staged::ObserveFullscreenDx12 observe = nullptr;
      UINT size = sizeof(observe);
      if (swapchain->GetPrivateData(staged::OBSERVE_FULLSCREEN_DXGI, &size, &observe) == S_OK
          && size == sizeof(observe) && observe != nullptr) {
        observe(requested, set_result, SUCCEEDED(set_result) ? fullscreen.mode.query : E_PENDING, fullscreen.mode.exclusive);
      }
    }
#else
    (void)requested;
#endif
  }
  HRESULT STDMETHODCALLTYPE SetFullscreenState(BOOL enabled, IDXGIOutput* output) override {
    std::unique_lock lock(present_mutex);
    if (const auto result = BeginWindowChange(); FAILED(result)) return result;
    const auto result = swapchain->SetFullscreenState(enabled, output);
    UpdateFullscreenMode(enabled != FALSE, result);
    if (SUCCEEDED(result)) {
      hdr_signal_pending = hdr != nullptr;
      if (nvidia_vfg_output || video || hdr) {
        accepted_color.Reset();
      }
      std::unique_lock identity_lock(identity_mutex);
      ++generation;
    }
    const auto recovery = RecoverWindow();
    return FAILED(result) ? result : FAILED(recovery) ? recovery : result;
  }
  HRESULT STDMETHODCALLTYPE GetFullscreenState(BOOL* enabled, IDXGIOutput** output) override { return swapchain->GetFullscreenState(enabled, output); }
  HRESULT STDMETHODCALLTYPE GetDesc(DXGI_SWAP_CHAIN_DESC* value) override {
    const auto result = swapchain->GetDesc(value);
    if (SUCCEEDED(result)) {
      std::shared_lock lock(identity_mutex, std::defer_lock);
      if (video || hdr_transport || hdr) {
        lock.lock();
      }
      if (hdr_transport || hdr) {
        value->BufferUsage = application_usage;
      }
      if (video) {
        value->BufferDesc.Width = video_input.width;
        value->BufferDesc.Height = video_input.height;
      }
      value->BufferDesc.Format = application_format;
      if (xefg_application_buffers != 0) value->BufferCount = xefg_application_buffers;
      if (application_latency_chain != nullptr) {
        value->Flags = (value->Flags & ~DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT) | application_waitable_flag;
      }
    }
    return result;
  }
  IDXGISwapChain4* OutputControl() noexcept {
    auto* control = (xefg_handoff.output_control != nullptr ? xefg_handoff.output_control(window_owner) : nullptr);
    return (control != nullptr ? control : swapchain.Get());
  }
  HRESULT STDMETHODCALLTYPE ResizeTarget(const DXGI_MODE_DESC* value) override {
    if (xefg_handoff.output_control == nullptr && !video && !hdr_transport && !hdr) return swapchain->ResizeTarget(value);
    std::unique_lock lock(present_mutex);
    DXGI_MODE_DESC target{};
    if (fullscreen.mode.exclusive && value != nullptr && (video || hdr || hdr_transport)) {
      target = *value;
      if (video && value->Width != 0 && value->Height != 0) {
        const auto output = video->Destination(video_window, {value->Width, value->Height}, false);
        if (output.width == 0 || output.height == 0) return DXGI_ERROR_INVALID_CALL;
        target.Width = output.width;
        target.Height = output.height;
        target.Format = PresentationFormat(value->Format);
      }
      if (value->Format != DXGI_FORMAT_UNKNOWN && UsesHdrOutput(value->Format)) {
        target.Format = hdr_target.format;
      }
      value = &target;
    }
    // A direct ResizeTarget may synchronously trigger WM_SIZE and ResizeBuffers.
    // Only a borrowed XeFG control needs the lock through the call.
    if (xefg_handoff.output_control == nullptr) lock.unlock();
    return OutputControl()->ResizeTarget(value);
  }
  HRESULT STDMETHODCALLTYPE GetContainingOutput(IDXGIOutput** value) override { return swapchain->GetContainingOutput(value); }
  HRESULT STDMETHODCALLTYPE GetFrameStatistics(DXGI_FRAME_STATISTICS* value) override { return swapchain->GetFrameStatistics(value); }
  HRESULT STDMETHODCALLTYPE GetLastPresentCount(UINT* value) override { return swapchain->GetLastPresentCount(value); }
  HRESULT STDMETHODCALLTYPE GetDesc1(DXGI_SWAP_CHAIN_DESC1* value) override {
    const auto result = swapchain->GetDesc1(value);
    if (SUCCEEDED(result)) {
      std::shared_lock lock(identity_mutex, std::defer_lock);
      if (video || hdr_transport || hdr) {
        lock.lock();
      }
      if (hdr_transport || hdr) {
        value->BufferUsage = application_usage;
      }
      if (video) {
        value->Width = video_input.width;
        value->Height = video_input.height;
      }
      value->Format = application_format;
      if (xefg_application_buffers != 0) value->BufferCount = xefg_application_buffers;
      if (application_latency_chain != nullptr) {
        value->Flags = (value->Flags & ~DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT) | application_waitable_flag;
      }
    }
    return result;
  }
  HRESULT STDMETHODCALLTYPE GetFullscreenDesc(DXGI_SWAP_CHAIN_FULLSCREEN_DESC* value) override { return swapchain->GetFullscreenDesc(value); }
  HRESULT STDMETHODCALLTYPE GetHwnd(HWND* value) override { return swapchain->GetHwnd(value); }
  HRESULT STDMETHODCALLTYPE GetCoreWindow(REFIID iid, void** value) override { return swapchain->GetCoreWindow(iid, value); }
  BOOL STDMETHODCALLTYPE IsTemporaryMonoSupported() override { return swapchain->IsTemporaryMonoSupported(); }
  HRESULT STDMETHODCALLTYPE GetRestrictToOutput(IDXGIOutput** value) override { return swapchain->GetRestrictToOutput(value); }
  HRESULT STDMETHODCALLTYPE SetBackgroundColor(const DXGI_RGBA* value) override {
    if (xefg_handoff.output_control == nullptr) return swapchain->SetBackgroundColor(value);
    std::unique_lock lock(present_mutex);
    return OutputControl()->SetBackgroundColor(value);
  }
  HRESULT STDMETHODCALLTYPE GetBackgroundColor(DXGI_RGBA* value) override { return swapchain->GetBackgroundColor(value); }
  HRESULT STDMETHODCALLTYPE SetRotation(DXGI_MODE_ROTATION value) override {
    if (xefg_handoff.output_control == nullptr) return swapchain->SetRotation(value);
    std::unique_lock lock(present_mutex);
    return OutputControl()->SetRotation(value);
  }
  HRESULT STDMETHODCALLTYPE GetRotation(DXGI_MODE_ROTATION* value) override { return swapchain->GetRotation(value); }
  HRESULT STDMETHODCALLTYPE SetSourceSize(UINT width, UINT height) override {
    std::unique_lock lock(present_mutex);
    if (video != nullptr) {
      if (width == 0 || height == 0 || width > video_input.width || height > video_input.height) {
        return DXGI_ERROR_INVALID_CALL;
      }
      width = backend::VideoSourceDimension(width, video_input.width, video_output.width);
      height = backend::VideoSourceDimension(height, video_input.height, video_output.height);
    }
    UINT old_width = 0, old_height = 0;
    swapchain->GetSourceSize(&old_width, &old_height);
    const bool changed = width != old_width || height != old_height;
    const auto result = OutputControl()->SetSourceSize(width, height);
    if (SUCCEEDED(result) && changed) {
      functions.disable(window_owner);
      ClearPending();
      if (nvidia_vfg_output || video || hdr) {
        accepted_color.Reset();
        std::unique_lock identity_lock(identity_mutex);
        ++generation;
      }
    }
    return result;
  }
  HRESULT STDMETHODCALLTYPE GetSourceSize(UINT* width, UINT* height) override {
    const auto result = swapchain->GetSourceSize(width, height);
    if (video != nullptr && SUCCEEDED(result)) {
      std::shared_lock lock(identity_mutex);
      if (width != nullptr) *width = backend::VideoSourceDimension(*width, video_output.width, video_input.width);
      if (height != nullptr) *height = backend::VideoSourceDimension(*height, video_output.height, video_input.height);
    }
    return result;
  }
  uint64_t ResolveCarrierLatency(ComPtr<IDXGISwapChain2>* target) const noexcept {
    return (carrier_latency != nullptr ? carrier_latency(window_owner, target->GetAddressOf())
                                       : bridge::CARRIER_PHYSICAL_LATENCY);
  }
  HRESULT STDMETHODCALLTYPE SetMaximumFrameLatency(UINT value) override {
    ComPtr<IDXGISwapChain2> current;
    if (ResolveCarrierLatency(&current) != bridge::CARRIER_PHYSICAL_LATENCY) {
      return (current != nullptr ? current->SetMaximumFrameLatency(value) : DXGI_ERROR_NOT_CURRENTLY_AVAILABLE);
    }
    if (application_latency_chain == nullptr) return swapchain->SetMaximumFrameLatency(value);
    if (application_waitable_flag == 0) return DXGI_ERROR_INVALID_CALL;
    return application_latency_chain->SetMaximumFrameLatency(value);
  }
  HRESULT STDMETHODCALLTYPE GetMaximumFrameLatency(UINT* value) override {
    ComPtr<IDXGISwapChain2> current;
    if (ResolveCarrierLatency(&current) != bridge::CARRIER_PHYSICAL_LATENCY) {
      return (current != nullptr ? current->GetMaximumFrameLatency(value) : DXGI_ERROR_NOT_CURRENTLY_AVAILABLE);
    }
    if (application_latency_chain == nullptr) return swapchain->GetMaximumFrameLatency(value);
    if (application_waitable_flag == 0) return DXGI_ERROR_INVALID_CALL;
    return application_latency_chain->GetMaximumFrameLatency(value);
  }
  HANDLE STDMETHODCALLTYPE GetFrameLatencyWaitableObject() override {
    ComPtr<IDXGISwapChain2> current;
    if (ResolveCarrierLatency(&current) != bridge::CARRIER_PHYSICAL_LATENCY) {
      return (current != nullptr ? current->GetFrameLatencyWaitableObject() : nullptr);
    }
    if (application_latency_chain == nullptr) return swapchain->GetFrameLatencyWaitableObject();
    if (application_waitable_flag == 0) return nullptr;
    return application_latency_chain->GetFrameLatencyWaitableObject();
  }
  HRESULT STDMETHODCALLTYPE SetMatrixTransform(const DXGI_MATRIX_3X2_F* value) override {
    if (xefg_handoff.output_control == nullptr) return swapchain->SetMatrixTransform(value);
    std::unique_lock lock(present_mutex);
    return OutputControl()->SetMatrixTransform(value);
  }
  HRESULT STDMETHODCALLTYPE GetMatrixTransform(DXGI_MATRIX_3X2_F* value) override { return swapchain->GetMatrixTransform(value); }
  UINT STDMETHODCALLTYPE GetCurrentBackBufferIndex() override {
    return (nvidia_vfg_output || xefg_handoff.select_base != nullptr
                ? application_index_.load(std::memory_order_relaxed) : swapchain->GetCurrentBackBufferIndex());
  }
  HRESULT STDMETHODCALLTYPE CheckColorSpaceSupport(DXGI_COLOR_SPACE_TYPE space, UINT* flags) override {
    if (native_sl_hdr_transport) {
      std::shared_lock lock(present_mutex);
      if (space == DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709) return backend::CheckHdrSourceSupport(swapchain.Get(), hdr_target, space, flags);
      if (!flags) return E_INVALIDARG;
      // The actual carrier can signal its current native target before a
      // matching logical ResizeBuffers. Never advertise a hypothetical other
      // physical layout; that requires a real resize first.
      if (space != hdr_target.color_space) {
        *flags = 0;
        return S_OK;
      }
      return swapchain->CheckColorSpaceSupport(space, flags);
    }
    std::shared_lock lock(identity_mutex, std::defer_lock);
    if (hdr_transport) {
      lock.lock();
    }
    if (hdr) return backend::CheckHdrSourceSupport(swapchain.Get(), hdr_target, space, flags);
    return swapchain->CheckColorSpaceSupport(space, flags);
  }
  HRESULT STDMETHODCALLTYPE SetHDRMetaData(DXGI_HDR_METADATA_TYPE type, UINT size, void* value) override {
    if (!track_source_signal && !nvidia_vfg_output && xefg_handoff.output_control == nullptr) {
      const auto result = swapchain->SetHDRMetaData(type, size, value);
      if (result == S_OK) hdr_metadata_accepted.fetch_add(1, std::memory_order_release);
      return result;
    }
    std::unique_lock lock(present_mutex);
    if (hdr) {
      if (const auto valid = backend::ValidateHdrMetadata(type, size, value); FAILED(valid)) return valid;
      if (native_sl_hdr_transport) {
        if (type != DXGI_HDR_METADATA_TYPE_NONE && !native_sl_hdr::NativeSignal(application_format, color_space)) return DXGI_ERROR_UNSUPPORTED;
      } else if (hdr_target.color_space != DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
          || color_space != DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020) return S_OK;
    }
    const auto result = OutputControl()->SetHDRMetaData(type, size, value);
    if (result == S_OK) hdr_metadata_accepted.fetch_add(1, std::memory_order_release);
    if (SUCCEEDED(result)) {
      hdr_metadata_type = type;
    }
    return result;
  }
};

inline ComPtr<FrontendDx12> FindHostGuiFrontend(IDXGISwapChain4* chain) noexcept {
  if (chain == nullptr) return {};
  std::shared_lock lock(frontend_registry.mutex);
  if (std::find(frontend_registry.objects.begin(), frontend_registry.objects.end(), chain) == frontend_registry.objects.end()) {
    return {};
  }
  return ComPtr<FrontendDx12>{static_cast<FrontendDx12*>(chain)};
}

inline uint64_t ObserveHostGuiDx12(const backend::HostGuiDrawDx12* draw) noexcept {
  if (draw == nullptr) return 0;
  const auto frontend = FindHostGuiFrontend(draw->frontend);
  return frontend != nullptr ? frontend->ObserveHostGui(*draw) : 0;
}

inline bool PublishHostGuiDx12(uint64_t observation, const backend::HostGuiFrameDx12* frame) noexcept {
  if (frame == nullptr || observation == 0) return false;
  const auto frontend = FindHostGuiFrontend(frame->draw.frontend);
  return frontend != nullptr && frontend->PublishHostGui(observation, *frame);
}

}  // namespace renodx::addons::dlss5::temporal_dxgi

extern "C" __declspec(dllexport) HRESULT NexusTemporalBindXeFGApplicationLatency(
    IDXGISwapChain4* proxy, IDXGISwapChain2* physical) noexcept {
  if (proxy == nullptr || physical == nullptr) return E_INVALIDARG;
  return proxy->SetPrivateData(
      renodx::addons::dlss5::temporal_backend::XEFG_APPLICATION_LATENCY_CHAIN_DXGI, sizeof(physical), &physical);
}

extern "C" __declspec(dllexport) void NexusTemporalSupportsXeFGHandoffDx12() noexcept {}
extern "C" __declspec(dllexport) void NexusTemporalSupportsNativeSlHdrTransport() noexcept {}
extern "C" __declspec(dllexport) void NexusTemporalSupportsHdrHostGuiFrontend() noexcept {}
extern "C" __declspec(dllexport) void NexusTemporalSupportsHdrTransportFrontend() noexcept {}

namespace renodx::addons::dlss5::temporal_dxgi::internal {
inline backend::WindowResult CreateFrontend(const CreateFrontendDx12* info, void** owner, IDXGISwapChain4** output,
                                            bool require_nvidia_vfg) noexcept {
  if (info == nullptr || owner == nullptr || output == nullptr) return backend::WindowResult::INVALID_INPUT;
  if (!backend::ValidFrontendAbi(*info)) return backend::WindowResult::INVALID_INPUT;
  *owner = nullptr;
  *output = nullptr;
  try {
    auto frontend = std::make_unique<FrontendDx12>(*info, require_nvidia_vfg);
    if (!frontend->initialized) return frontend->creation_failure;
    *owner = frontend.get();
    *output = frontend.release();
    return backend::WindowResult::READY;
  } catch (...) {
    return backend::WindowResult::FAILED;
  }
}
}  // namespace renodx::addons::dlss5::temporal_dxgi::internal

extern "C" __declspec(dllexport) renodx::addons::dlss5::temporal_backend::WindowResult NexusTemporalCreateFrontendDx12(
    const renodx::addons::dlss5::temporal_dxgi::CreateFrontendDx12* info, void** owner, IDXGISwapChain4** output) noexcept {
  return renodx::addons::dlss5::temporal_dxgi::internal::CreateFrontend(info, owner, output, false);
}

extern "C" __declspec(dllexport) renodx::addons::dlss5::temporal_backend::WindowResult NexusTemporalCreateNvidiaVfgFrontendDx12(
    const renodx::addons::dlss5::temporal_dxgi::CreateFrontendDx12* info, void** owner, IDXGISwapChain4** output) noexcept {
  return renodx::addons::dlss5::temporal_dxgi::internal::CreateFrontend(info, owner, output, true);
}
extern "C" __declspec(dllexport) void NexusTemporalConfigureFrontendDx12(void* owner,
                                                                         const renodx::addons::dlss5::temporal_dxgi::Dx12Callbacks* callbacks) noexcept {
  if (owner != nullptr) static_cast<renodx::addons::dlss5::temporal_dxgi::FrontendDx12*>(owner)->Configure(callbacks);
}
extern "C" __declspec(dllexport) void NexusTemporalClearFrontendDx12(void* owner) noexcept {
  if (owner != nullptr) static_cast<renodx::addons::dlss5::temporal_dxgi::FrontendDx12*>(owner)->ClearCallbacks();
}
extern "C" __declspec(dllexport) uint32_t NexusTemporalActiveFrontendsDx12() noexcept {
  auto& registry = renodx::addons::dlss5::temporal_dxgi::frontend_registry;
  std::shared_lock lock(registry.mutex);
  return static_cast<uint32_t>(registry.objects.size());
}
#endif

#if defined(NR_NEXUS_TEMPORAL_DXGI_EXPORTS) || defined(NR_NEXUS_TEMPORAL_DXGI_TEST_DIRECT)
extern "C" __declspec(dllexport) bool NexusTemporalOwnsFrontendDx12(const IDXGISwapChain4* object) noexcept {
  auto& registry = renodx::addons::dlss5::temporal_dxgi::frontend_registry;
  std::shared_lock lock(registry.mutex);
  return std::find(registry.objects.begin(), registry.objects.end(), object) != registry.objects.end();
}
#endif

#if defined(NR_NEXUS_TEMPORAL_DXGI_EXPORTS) || defined(NR_NEXUS_TEMPORAL_DXGI_TEST_DIRECT)
extern "C" __declspec(dllexport) void NexusTemporalClearAllFrontendsDx12(const void* expected_context) noexcept {
  auto& registry = renodx::addons::dlss5::temporal_dxgi::frontend_registry;
  std::shared_lock lock(registry.mutex);
  for (const auto* object : registry.objects) {
    static_cast<renodx::addons::dlss5::temporal_dxgi::FrontendDx12*>(const_cast<IDXGISwapChain4*>(object))->ClearCallbacks(expected_context);
  }
}
#endif
