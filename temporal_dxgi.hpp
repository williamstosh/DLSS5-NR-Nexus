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

#include "temporal_fg_api.hpp"

namespace renodx::addons::dlss5::temporal_dxgi {
using Microsoft::WRL::ComPtr;
namespace backend = temporal_backend;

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
};
using PrepareDx12Frame = bool (*)(const Dx12SourceFrame*, backend::WindowFrameDx12*, void*) noexcept;
using SubmittedDx12Frame = void (*)(const Dx12SourceFrame*, const backend::WindowReceiptDx12*, HRESULT, void*) noexcept;
struct Dx12Callbacks {
  PrepareDx12Frame prepare = nullptr;
  SubmittedDx12Frame submitted = nullptr;
  void* context = nullptr;
};
struct WindowFunctions {
  backend::CreateWindowDx12Fn create = nullptr;
  backend::PrepareWindowDx12Fn prepare = nullptr;
  backend::DisableWindowDx12Fn disable = nullptr;
  backend::ObserveWindowPresentDx12Fn observe_present = nullptr;
  backend::BeginWindowResizeDx12Fn begin_resize = nullptr;
  backend::EndWindowResizeDx12Fn end_resize = nullptr;
  backend::QueryWindowDx12Fn query = nullptr;
  backend::DestroyWindowDx12Fn destroy = nullptr;
  backend::PresentWindowDx12Fn present = nullptr;
};
struct CreateFrontendDx12 {
  uint32_t abi_version = backend::WINDOW_ABI_VERSION;
  backend::CreateWindowDx12 window;
  WindowFunctions functions;
  Dx12Callbacks callbacks;
};
using CreateFrontendDx12Fn = backend::WindowResult (*)(const CreateFrontendDx12*, void**, IDXGISwapChain4**) noexcept;
using ConfigureFrontendDx12Fn = void (*)(void*, const Dx12Callbacks*) noexcept;
using ClearFrontendDx12Fn = void (*)(void*) noexcept;
using ActiveFrontendsDx12Fn = uint32_t (*)() noexcept;
using OwnsFrontendDx12Fn = bool (*)(const IDXGISwapChain4*) noexcept;
using ClearAllFrontendsDx12Fn = void (*)(const void*) noexcept;

// The callback is the native factory call's next owner. S_FALSE leaves the
// untouched call with DXGI; S_OK returns a fully usable frontend in output.
struct FactoryRequest {
  IDXGIFactory* factory = nullptr;
  IUnknown* device_or_queue = nullptr;
  HWND window = nullptr;
  const DXGI_SWAP_CHAIN_DESC1* description = nullptr;
  const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fullscreen = nullptr;
  IDXGIOutput* restrict_output = nullptr;
  const void* call_origin = nullptr;
};
using CreateFactoryFrontend = HRESULT (*)(const FactoryRequest*, IDXGISwapChain4**, void*) noexcept;
struct FactoryCallbacks {
  CreateFactoryFrontend create = nullptr;
  void* context = nullptr;
};

}  // namespace renodx::addons::dlss5::temporal_dxgi

#if !defined(NR_NEXUS_TEMPORAL_DXGI_EXPORTS)
#include "detour_guard.hpp"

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
struct InternalCreationScope {
  bool previous_creation = internal_creation;
  IDXGIOutput* previous_output = internal_restrict_output;
  explicit InternalCreationScope(IDXGIOutput* restrict_output = nullptr) {
    internal_creation = true;
    internal_restrict_output = restrict_output;
  }
  ~InternalCreationScope() {
    internal_restrict_output = previous_output;
    internal_creation = previous_creation;
  }
};

inline HRESULT STDMETHODCALLTYPE FactoryCreateHwndHook(IDXGIFactory2* factory, IUnknown* device, HWND window,
                                                       const DXGI_SWAP_CHAIN_DESC1* description, const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fullscreen,
                                                       IDXGIOutput* restrict_output, IDXGISwapChain1** output) {
  const void* origin = _ReturnAddress();
  if (internal_creation) {
    return factory_state.create_hwnd(factory, device, window, description, fullscreen,
                                     (restrict_output != nullptr ? restrict_output : internal_restrict_output), output);
  }
  std::shared_lock lock(factory_state.mutex);
  InternalCreationScope creation(restrict_output);
  if (device == nullptr || description == nullptr || output == nullptr || factory_state.callbacks.create == nullptr) {
    return factory_state.create_hwnd(factory, device, window, description, fullscreen, restrict_output, output);
  }
  IDXGISwapChain4* frontend = nullptr;
  const FactoryRequest request{.factory = factory, .device_or_queue = device, .window = window, .description = description, .fullscreen = fullscreen, .restrict_output = restrict_output, .call_origin = origin};
  const auto result = factory_state.callbacks.create(&request, &frontend, factory_state.callbacks.context);
  if (result == S_FALSE) return factory_state.create_hwnd(factory, device, window, description, fullscreen, restrict_output, output);
  if (FAILED(result)) return result;
  if (frontend == nullptr) return E_UNEXPECTED;
  *output = frontend;
  return result;
}

inline HRESULT STDMETHODCALLTYPE FactoryCreateHook(IDXGIFactory* factory, IUnknown* device,
                                                   DXGI_SWAP_CHAIN_DESC* description, IDXGISwapChain** output) {
  const void* origin = _ReturnAddress();
  if (internal_creation) return factory_state.create(factory, device, description, output);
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
  const FactoryRequest request{.factory = factory, .device_or_queue = device, .window = description->OutputWindow, .description = &next, .fullscreen = &fullscreen, .call_origin = origin};
  IDXGISwapChain4* frontend = nullptr;
  const auto result = factory_state.callbacks.create(&request, &frontend, factory_state.callbacks.context);
  if (result == S_FALSE) return factory_state.create(factory, device, description, output);
  if (FAILED(result)) return result;
  if (frontend == nullptr) return E_UNEXPECTED;
  *output = frontend;
  return result;
}

// Install/Clear must not be called recursively from a factory callback. The
// callback read lock makes Clear a drain of just this foreign CPU code.
inline bool InstallFactoryCallbacks(const FactoryCallbacks& callbacks, IDXGIFactory2* known_factory = nullptr) {
  std::unique_lock lock(factory_state.mutex);
  factory_state.callbacks = callbacks;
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
  // Read the native vtable slot from its original PE image when another add-on
  // has replaced the live slot. The function body, including a cached method
  // pointer into it, is the hook target; no shared vtable is temporarily undone.
  auto native_method = [](IUnknown* face, size_t index) -> void* {
    void** table = nullptr;
    if (face == nullptr || !detour_guard::ReadCode(face, &table, sizeof(table))) return nullptr;
    void* live = nullptr;
    if (!detour_guard::ReadCode(table + index, &live, sizeof(live))) return nullptr;
    MEMORY_BASIC_INFORMATION memory{};
    if (VirtualQuery(table + index, &memory, sizeof(memory)) == 0 || memory.Type != MEM_IMAGE) return nullptr;
    const auto module = static_cast<HMODULE>(memory.AllocationBase);
    std::array<wchar_t, 32768> path{};
    if (GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size())) == 0) return nullptr;
    const HANDLE file = CreateFileW(path.data(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                    nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return nullptr;
    const HANDLE mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
    CloseHandle(file);
    if (mapping == nullptr) return nullptr;
    const auto bytes = static_cast<const uint8_t*>(MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0));
    CloseHandle(mapping);
    if (bytes == nullptr) return nullptr;
    void* result = nullptr;
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(bytes);
    if (dos->e_magic == IMAGE_DOS_SIGNATURE) {
      const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(bytes + dos->e_lfanew);
      if (nt->Signature == IMAGE_NT_SIGNATURE && nt->OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
        const auto slot_rva = reinterpret_cast<uintptr_t>(table + index) - reinterpret_cast<uintptr_t>(module);
        const auto* sections = IMAGE_FIRST_SECTION(nt);
        for (uint32_t section_index = 0; section_index < nt->FileHeader.NumberOfSections; ++section_index) {
          const auto& section = sections[section_index];
          if (slot_rva < section.VirtualAddress || slot_rva + sizeof(uint64_t) > section.VirtualAddress + section.SizeOfRawData) continue;
          uint64_t original = 0;
          std::memcpy(&original, bytes + section.PointerToRawData + slot_rva - section.VirtualAddress, sizeof(original));
          if (original < nt->OptionalHeader.ImageBase || original - nt->OptionalHeader.ImageBase >= nt->OptionalHeader.SizeOfImage) break;
          const auto target_rva = original - nt->OptionalHeader.ImageBase;
          for (uint32_t target_index = 0; target_index < nt->FileHeader.NumberOfSections; ++target_index) {
            const auto& target = sections[target_index];
            if (target_rva >= target.VirtualAddress && target_rva < target.VirtualAddress + target.Misc.VirtualSize
                && (target.Characteristics & IMAGE_SCN_MEM_EXECUTE) != 0) {
              result = reinterpret_cast<uint8_t*>(module) + target_rva;
              break;
            }
          }
          break;
        }
      }
    }
    UnmapViewOfFile(bytes);
    return result;
  };
  factory_state.create = reinterpret_cast<FactoryCreate>(native_method(factory.Get(), 10));
  factory_state.create_hwnd = reinterpret_cast<FactoryCreateHwnd>(native_method(factory.Get(), 15));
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
  HMODULE prepare_module = nullptr, submitted_module = nullptr;
  CallbackLease() = default;
  CallbackLease(const CallbackLease&) = delete;
  CallbackLease(CallbackLease&& other) noexcept : callbacks(other.callbacks),
                                                  prepare_module(std::exchange(other.prepare_module, nullptr)),
                                                  submitted_module(std::exchange(other.submitted_module, nullptr)) {}
  ~CallbackLease() {
    if (submitted_module != nullptr) FreeLibrary(submitted_module);
    if (prepare_module != nullptr) FreeLibrary(prepare_module);
  }
};

struct FrontendSlot {
  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> commands;
  ComPtr<ID3D12Resource> closed_color, converted_color;
  ComPtr<ID3D12DescriptorHeap> conversion_descriptors;
  ComPtr<ID3D12Fence> reader_fence;
  uint64_t value = 0, reader_value = 0;
};

class FrontendDx12 final : public IDXGISwapChain4 {
  std::atomic_ulong references{1};
  std::shared_mutex callback_mutex;
  Dx12Callbacks callbacks;
  uint64_t callback_generation = 1;
  WindowFunctions functions;
  ComPtr<ID3D12CommandQueue> queue;
  ComPtr<ID3D12Device> device;
  ComPtr<IDXGISwapChain4> swapchain;
  void* window_owner = nullptr;
  ComPtr<ID3D12Fence> fence;
  ComPtr<ID3D12Resource> accepted_color;
  ComPtr<ID3D12RootSignature> conversion_root;
  ComPtr<ID3D12PipelineState> conversion_pipeline;
  std::vector<ComPtr<ID3D12Resource>> application_buffers;
  DXGI_FORMAT application_format = DXGI_FORMAT_UNKNOWN;
  std::vector<FrontendSlot> slots;
  DXGI_SWAP_CHAIN_DESC1 description{};
  DXGI_COLOR_SPACE_TYPE color_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
  uint64_t submitted_value = 0, generation = 1, application_attempt = 1;
  uint32_t next_slot = 0;
  bool counted = false, pending = false;
  Dx12SourceFrame pending_source;
  backend::WindowReceiptDx12 pending_receipt;
  DXGI_PRESENT_PARAMETERS pending_parameters{};
  std::vector<RECT> pending_dirty;
  RECT pending_scroll{};
  POINT pending_scroll_offset{};
  bool parameters_supplied = false;
  ComPtr<ID3D12Resource> pending_application_color;

 public:
  bool initialized = false;

  explicit FrontendDx12(const CreateFrontendDx12& info) noexcept
      : callbacks(info.callbacks), functions(info.functions), queue(info.window.queue), color_space(info.window.color_space) {
    try {
      if (info.window.description == nullptr || queue == nullptr || functions.create == nullptr
          || functions.prepare == nullptr || functions.disable == nullptr || functions.observe_present == nullptr
          || functions.begin_resize == nullptr || functions.end_resize == nullptr || functions.query == nullptr
          || functions.destroy == nullptr || FAILED(queue->GetDevice(IID_PPV_ARGS(&device)))) return;
      application_format = info.window.description->Format;
      auto physical_description = *info.window.description;
      physical_description.Format = PresentationFormat(application_format);
      auto window = info.window;
      window.description = &physical_description;
      if (functions.create(&window, &window_owner, &swapchain) != backend::WindowResult::READY) return;
      if (FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))) || !ResetStorage()) return;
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
    ClearCallbacks();
    Drain();
    pending_application_color.Reset();
    accepted_color.Reset();
    slots.clear();
    application_buffers.clear();
    // The SDK context retains its own COM reference. Release the host's
    // primary reference before destroying that context and its implementation.
    swapchain.Reset();
    if (window_owner != nullptr) functions.destroy(window_owner);
  }

  void Configure(const Dx12Callbacks* value) noexcept {
    std::unique_lock lock(callback_mutex);
    callbacks = (value != nullptr ? *value : Dx12Callbacks{});
    ++callback_generation;
  }

  void ClearCallbacks(const void* expected_context = nullptr) noexcept {
    std::unique_lock lock(callback_mutex);
    if (expected_context == nullptr || callbacks.context == expected_context) {
      callbacks = {};
      ++callback_generation;
    }
  }

  void Drain() noexcept {
    if (window_owner != nullptr && functions.begin_resize != nullptr) functions.begin_resize(window_owner);
    if (fence != nullptr && fence->GetCompletedValue() < submitted_value) {
      const HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
      if (event != nullptr) {
        if (SUCCEEDED(fence->SetEventOnCompletion(submitted_value, event))) WaitForSingleObject(event, INFINITE);
        CloseHandle(event);
      }
    }
  }

  static DXGI_FORMAT PresentationFormat(DXGI_FORMAT format) noexcept {
    if (format == DXGI_FORMAT_B8G8R8A8_UNORM) return DXGI_FORMAT_R8G8B8A8_UNORM;
    return format;
  }

  bool ResetStorage() {
    if (swapchain == nullptr || FAILED(swapchain->GetDesc1(&description))) return false;
    accepted_color.Reset();
    pending_application_color.Reset();
    pending = false;
    slots.clear();
    slots.resize(std::max(3u, description.BufferCount + 1u));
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
    if (convert) {
      application_buffers.resize(description.BufferCount);
      auto application_description = texture;
      application_description.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
      for (auto& buffer : application_buffers) {
        if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &application_description,
                                                   D3D12_RESOURCE_STATE_PRESENT, nullptr, IID_PPV_ARGS(&buffer)))) return false;
      }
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
    }
    for (auto& slot : slots) {
      if (FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&slot.allocator)))
          || FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, slot.allocator.Get(), nullptr, IID_PPV_ARGS(&slot.commands)))
          || FAILED(slot.commands->Close())
          || FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &texture,
                                                    D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&slot.closed_color)))) return false;
      if (convert) {
        auto converted = texture;
        converted.Format = description.Format;
        converted.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        const D3D12_DESCRIPTOR_HEAP_DESC descriptors{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
                                                     .NumDescriptors = 2,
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
      }
    }
    next_slot = 0;
    return true;
  }

  HRESULT PresentFrame(UINT sync, UINT flags, const DXGI_PRESENT_PARAMETERS* parameters) {
    if ((flags & DXGI_PRESENT_TEST) != 0) return swapchain->Present(sync, flags);
    if (!initialized) return DXGI_ERROR_DEVICE_REMOVED;
    auto lease_callbacks = [this]() {
      CallbackLease lease;
      uint64_t registered = 0;
      {
        std::shared_lock lock(callback_mutex);
        lease.callbacks = callbacks;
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
      return lease;
    };
    if (!pending) {
      if (parameters != nullptr && parameters->DirtyRectsCount != 0 && parameters->pDirtyRects == nullptr) return DXGI_ERROR_INVALID_CALL;
      if (parameters != nullptr && ((parameters->pScrollRect == nullptr) != (parameters->pScrollOffset == nullptr))) return DXGI_ERROR_INVALID_CALL;
      auto& slot = slots[next_slot];
      for (const auto& wait : std::array{std::pair{fence.Get(), slot.value}, std::pair{slot.reader_fence.Get(), slot.reader_value}}) {
        if (wait.first == nullptr || wait.first->GetCompletedValue() >= wait.second) continue;
        if ((flags & DXGI_PRESENT_DO_NOT_WAIT) != 0) return DXGI_ERROR_WAS_STILL_DRAWING;
        const HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (event == nullptr) return HRESULT_FROM_WIN32(GetLastError());
        const auto wait_result = wait.first->SetEventOnCompletion(wait.second, event);
        if (SUCCEEDED(wait_result)) WaitForSingleObject(event, INFINITE);
        CloseHandle(event);
        if (FAILED(wait_result)) return wait_result;
      }
      ComPtr<ID3D12Resource> physical_buffer;
      const auto application_index = swapchain->GetCurrentBackBufferIndex();
      if (FAILED(swapchain->GetBuffer(application_index, IID_PPV_ARGS(&physical_buffer)))) return E_FAIL;
      ComPtr<ID3D12Resource> application = (application_buffers.empty() ? physical_buffer : application_buffers[application_index]);
      if (FAILED(slot.allocator->Reset()) || FAILED(slot.commands->Reset(slot.allocator.Get(), nullptr))) return E_FAIL;
      auto transition = [&](ID3D12Resource* image, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
        if (before == after) return;
        const D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                                             .Transition = {.pResource = image, .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, .StateBefore = before, .StateAfter = after}};
        slot.commands->ResourceBarrier(1, &barrier);
      };
      transition(application.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE);
      transition(slot.closed_color.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
      const bool partial = accepted_color != nullptr && parameters != nullptr && parameters->DirtyRectsCount != 0;
      if (partial) {
        transition(accepted_color.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
        slot.commands->CopyResource(slot.closed_color.Get(), accepted_color.Get());
        const D3D12_TEXTURE_COPY_LOCATION destination{.pResource = slot.closed_color.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = 0};
        if (parameters->pScrollRect != nullptr) {
          const auto& area = *parameters->pScrollRect;
          const auto& offset = *parameters->pScrollOffset;
          const LONG left = std::max({0L, area.left, offset.x});
          const LONG top = std::max({0L, area.top, offset.y});
          const LONG right = std::min({static_cast<LONG>(description.Width), area.right, static_cast<LONG>(description.Width) + offset.x});
          const LONG bottom = std::min({static_cast<LONG>(description.Height), area.bottom, static_cast<LONG>(description.Height) + offset.y});
          if (left < right && top < bottom) {
            const D3D12_TEXTURE_COPY_LOCATION source{.pResource = accepted_color.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = 0};
            const D3D12_BOX source_box{static_cast<UINT>(left - offset.x), static_cast<UINT>(top - offset.y), 0,
                                       static_cast<UINT>(right - offset.x), static_cast<UINT>(bottom - offset.y), 1};
            slot.commands->CopyTextureRegion(&destination, left, top, 0, &source, &source_box);
          }
        }
        transition(accepted_color.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
        const D3D12_TEXTURE_COPY_LOCATION source{.pResource = application.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = 0};
        for (UINT index = 0; index < parameters->DirtyRectsCount; ++index) {
          const auto& rectangle = parameters->pDirtyRects[index];
          if (rectangle.left < 0 || rectangle.top < 0 || rectangle.right > static_cast<LONG>(description.Width)
              || rectangle.bottom > static_cast<LONG>(description.Height) || rectangle.left >= rectangle.right || rectangle.top >= rectangle.bottom) {
            slot.commands->Close();
            return DXGI_ERROR_INVALID_CALL;
          }
          const D3D12_BOX box{static_cast<UINT>(rectangle.left), static_cast<UINT>(rectangle.top), 0,
                              static_cast<UINT>(rectangle.right), static_cast<UINT>(rectangle.bottom), 1};
          slot.commands->CopyTextureRegion(&destination, rectangle.left, rectangle.top, 0, &source, &box);
        }
      } else {
        slot.commands->CopyResource(slot.closed_color.Get(), application.Get());
      }
      transition(application.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);
      ID3D12Resource* presentation_color = slot.closed_color.Get();
      if (slot.converted_color != nullptr) {
        transition(slot.closed_color.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        transition(slot.converted_color.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        ID3D12DescriptorHeap* heaps[]{slot.conversion_descriptors.Get()};
        slot.commands->SetDescriptorHeaps(1, heaps);
        slot.commands->SetComputeRootSignature(conversion_root.Get());
        slot.commands->SetPipelineState(conversion_pipeline.Get());
        auto handle = slot.conversion_descriptors->GetGPUDescriptorHandleForHeapStart();
        slot.commands->SetComputeRootDescriptorTable(0, handle);
        handle.ptr += device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        slot.commands->SetComputeRootDescriptorTable(1, handle);
        slot.commands->Dispatch((description.Width + 7u) / 8u, (description.Height + 7u) / 8u, 1);
        transition(slot.closed_color.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
        transition(slot.converted_color.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
        presentation_color = slot.converted_color.Get();
      } else {
        transition(slot.closed_color.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
      }
      transition(physical_buffer.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST);
      slot.commands->CopyResource(physical_buffer.Get(), presentation_color);
      transition(presentation_color, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
      transition(physical_buffer.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT);
      if (FAILED(slot.commands->Close())) return E_FAIL;
      ID3D12CommandList* lists[]{slot.commands.Get()};
      queue->ExecuteCommandLists(1, lists);
      slot.value = ++submitted_value;
      const auto signal_result = queue->Signal(fence.Get(), slot.value);
      if (FAILED(signal_result)) return signal_result;
      parameters_supplied = parameters != nullptr;
      pending_parameters = {};
      pending_dirty.clear();
      if (parameters != nullptr) {
        if (parameters->DirtyRectsCount != 0) pending_dirty.assign(parameters->pDirtyRects, parameters->pDirtyRects + parameters->DirtyRectsCount);
        pending_parameters.DirtyRectsCount = static_cast<UINT>(pending_dirty.size());
        pending_parameters.pDirtyRects = pending_dirty.data();
        if (parameters->pScrollRect != nullptr) {
          pending_scroll = *parameters->pScrollRect;
          pending_scroll_offset = *parameters->pScrollOffset;
          pending_parameters.pScrollRect = &pending_scroll;
          pending_parameters.pScrollOffset = &pending_scroll_offset;
        }
      }
      pending_application_color = application;
      pending_source = {.application = this, .application_color = application.Get(), .closed_color = slot.closed_color.Get(), .producer_fence = fence.Get(), .producer_value = slot.value, .buffer_generation = generation, .application_attempt = application_attempt, .color_space = color_space, .presentation_parameters = (parameters_supplied ? &pending_parameters : nullptr)};
      backend::WindowFrameDx12 frame{.final_color = presentation_color, .color_state = D3D12_RESOURCE_STATE_COMMON, .producer_fence = fence.Get(), .producer_value = slot.value, .color_space = color_space, .enabled = false};
      bool ready = false;
      {
        auto lease = lease_callbacks();
        if (lease.callbacks.prepare != nullptr) ready = lease.callbacks.prepare(&pending_source, &frame, lease.callbacks.context);
      }
      pending_receipt = {};
      if (ready && frame.enabled) {
        functions.prepare(window_owner, &frame, &pending_receipt);
      } else {
        functions.disable(window_owner);
        pending_receipt.result = backend::WindowResult::DISABLED;
      }
      slot.reader_fence = pending_receipt.first_read_fence;
      slot.reader_value = pending_receipt.first_read_value;
      pending = true;
    }
    // SDK Present1 discards regions. Its input has already been closed above;
    // the application's exact flags still reach its one presenting owner.
    HRESULT result = E_FAIL;
    if (functions.present != nullptr) {
      result = functions.present(window_owner, sync, flags, &pending_receipt);
    } else {
      result = swapchain->Present(sync, flags);
    }
    functions.observe_present(window_owner, result);
    {
      auto lease = lease_callbacks();
      if (lease.callbacks.submitted != nullptr) lease.callbacks.submitted(&pending_source, &pending_receipt, result, lease.callbacks.context);
    }
    if (SUCCEEDED(result)) {
      accepted_color = slots[next_slot].closed_color;
      pending_application_color.Reset();
      pending = false;
      next_slot = (next_slot + 1u) % static_cast<uint32_t>(slots.size());
      ++application_attempt;
    }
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
    return PresentFrame(sync, flags, parameters);
  }
  HRESULT STDMETHODCALLTYPE GetBuffer(UINT index, REFIID iid, void** value) override {
    if (value == nullptr) return E_POINTER;
    *value = nullptr;
    if (index >= description.BufferCount) return DXGI_ERROR_INVALID_CALL;
    if (!application_buffers.empty()) return application_buffers[index]->QueryInterface(iid, value);
    ComPtr<ID3D12Resource> texture;
    const auto result = swapchain->GetBuffer(index, IID_PPV_ARGS(&texture));
    if (FAILED(result)) return result;
    return texture->QueryInterface(iid, value);
  }
  HRESULT STDMETHODCALLTYPE GetDevice(REFIID iid, void** value) override { return device->QueryInterface(iid, value); }
  HRESULT STDMETHODCALLTYPE ResizeBuffers(UINT count, UINT width, UINT height, DXGI_FORMAT format, UINT flags) override {
    for (const auto& buffer : application_buffers) {
      const auto external_references = buffer->AddRef();
      buffer->Release();
      if (external_references > 2) return DXGI_ERROR_INVALID_CALL;
    }
    Drain();
    slots.clear();
    application_buffers.clear();
    accepted_color.Reset();
    pending_application_color.Reset();
    pending = false;
    const auto requested_format = (format != DXGI_FORMAT_UNKNOWN ? format : application_format);
    const auto result = swapchain->ResizeBuffers(count, width, height, PresentationFormat(requested_format), flags);
    if (SUCCEEDED(result)) {
      ++generation;
      application_format = requested_format;
    }
    initialized = ResetStorage() && functions.end_resize(window_owner, color_space) == backend::WindowResult::READY;
    return result;
  }
  HRESULT STDMETHODCALLTYPE ResizeBuffers1(UINT count, UINT width, UINT height, DXGI_FORMAT format, UINT flags,
                                           const UINT* nodes, IUnknown* const* queues) override {
    for (const auto& buffer : application_buffers) {
      const auto external_references = buffer->AddRef();
      buffer->Release();
      if (external_references > 2) return DXGI_ERROR_INVALID_CALL;
    }
    Drain();
    slots.clear();
    application_buffers.clear();
    accepted_color.Reset();
    pending_application_color.Reset();
    pending = false;
    const auto requested_format = (format != DXGI_FORMAT_UNKNOWN ? format : application_format);
    const auto result = swapchain->ResizeBuffers1(count, width, height, PresentationFormat(requested_format), flags, nodes, queues);
    if (SUCCEEDED(result)) {
      ++generation;
      application_format = requested_format;
    }
    initialized = ResetStorage() && functions.end_resize(window_owner, color_space) == backend::WindowResult::READY;
    return result;
  }
  HRESULT STDMETHODCALLTYPE SetColorSpace1(DXGI_COLOR_SPACE_TYPE space) override {
    if (space == color_space) return swapchain->SetColorSpace1(space);
    Drain();
    const auto result = swapchain->SetColorSpace1(space);
    if (SUCCEEDED(result)) {
      color_space = space;
      ++generation;
    }
    accepted_color.Reset();
    pending_application_color.Reset();
    pending = false;
    initialized = functions.end_resize(window_owner, color_space) == backend::WindowResult::READY;
    return result;
  }
  HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID name, UINT size, const void* data) override { return swapchain->SetPrivateData(name, size, data); }
  HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID name, const IUnknown* value) override { return swapchain->SetPrivateDataInterface(name, value); }
  HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID name, UINT* size, void* data) override { return swapchain->GetPrivateData(name, size, data); }
  HRESULT STDMETHODCALLTYPE GetParent(REFIID iid, void** value) override { return swapchain->GetParent(iid, value); }
  HRESULT STDMETHODCALLTYPE SetFullscreenState(BOOL enabled, IDXGIOutput* output) override { return swapchain->SetFullscreenState(enabled, output); }
  HRESULT STDMETHODCALLTYPE GetFullscreenState(BOOL* enabled, IDXGIOutput** output) override { return swapchain->GetFullscreenState(enabled, output); }
  HRESULT STDMETHODCALLTYPE GetDesc(DXGI_SWAP_CHAIN_DESC* value) override {
    const auto result = swapchain->GetDesc(value);
    if (SUCCEEDED(result)) value->BufferDesc.Format = application_format;
    return result;
  }
  HRESULT STDMETHODCALLTYPE ResizeTarget(const DXGI_MODE_DESC* value) override { return swapchain->ResizeTarget(value); }
  HRESULT STDMETHODCALLTYPE GetContainingOutput(IDXGIOutput** value) override { return swapchain->GetContainingOutput(value); }
  HRESULT STDMETHODCALLTYPE GetFrameStatistics(DXGI_FRAME_STATISTICS* value) override { return swapchain->GetFrameStatistics(value); }
  HRESULT STDMETHODCALLTYPE GetLastPresentCount(UINT* value) override { return swapchain->GetLastPresentCount(value); }
  HRESULT STDMETHODCALLTYPE GetDesc1(DXGI_SWAP_CHAIN_DESC1* value) override {
    const auto result = swapchain->GetDesc1(value);
    if (SUCCEEDED(result)) value->Format = application_format;
    return result;
  }
  HRESULT STDMETHODCALLTYPE GetFullscreenDesc(DXGI_SWAP_CHAIN_FULLSCREEN_DESC* value) override { return swapchain->GetFullscreenDesc(value); }
  HRESULT STDMETHODCALLTYPE GetHwnd(HWND* value) override { return swapchain->GetHwnd(value); }
  HRESULT STDMETHODCALLTYPE GetCoreWindow(REFIID iid, void** value) override { return swapchain->GetCoreWindow(iid, value); }
  BOOL STDMETHODCALLTYPE IsTemporaryMonoSupported() override { return swapchain->IsTemporaryMonoSupported(); }
  HRESULT STDMETHODCALLTYPE GetRestrictToOutput(IDXGIOutput** value) override { return swapchain->GetRestrictToOutput(value); }
  HRESULT STDMETHODCALLTYPE SetBackgroundColor(const DXGI_RGBA* value) override { return swapchain->SetBackgroundColor(value); }
  HRESULT STDMETHODCALLTYPE GetBackgroundColor(DXGI_RGBA* value) override { return swapchain->GetBackgroundColor(value); }
  HRESULT STDMETHODCALLTYPE SetRotation(DXGI_MODE_ROTATION value) override { return swapchain->SetRotation(value); }
  HRESULT STDMETHODCALLTYPE GetRotation(DXGI_MODE_ROTATION* value) override { return swapchain->GetRotation(value); }
  HRESULT STDMETHODCALLTYPE SetSourceSize(UINT width, UINT height) override { return swapchain->SetSourceSize(width, height); }
  HRESULT STDMETHODCALLTYPE GetSourceSize(UINT* width, UINT* height) override { return swapchain->GetSourceSize(width, height); }
  HRESULT STDMETHODCALLTYPE SetMaximumFrameLatency(UINT value) override { return swapchain->SetMaximumFrameLatency(value); }
  HRESULT STDMETHODCALLTYPE GetMaximumFrameLatency(UINT* value) override { return swapchain->GetMaximumFrameLatency(value); }
  HANDLE STDMETHODCALLTYPE GetFrameLatencyWaitableObject() override { return swapchain->GetFrameLatencyWaitableObject(); }
  HRESULT STDMETHODCALLTYPE SetMatrixTransform(const DXGI_MATRIX_3X2_F* value) override { return swapchain->SetMatrixTransform(value); }
  HRESULT STDMETHODCALLTYPE GetMatrixTransform(DXGI_MATRIX_3X2_F* value) override { return swapchain->GetMatrixTransform(value); }
  UINT STDMETHODCALLTYPE GetCurrentBackBufferIndex() override { return swapchain->GetCurrentBackBufferIndex(); }
  HRESULT STDMETHODCALLTYPE CheckColorSpaceSupport(DXGI_COLOR_SPACE_TYPE space, UINT* flags) override { return swapchain->CheckColorSpaceSupport(space, flags); }
  HRESULT STDMETHODCALLTYPE SetHDRMetaData(DXGI_HDR_METADATA_TYPE type, UINT size, void* value) override { return swapchain->SetHDRMetaData(type, size, value); }
};

}  // namespace renodx::addons::dlss5::temporal_dxgi

extern "C" __declspec(dllexport) renodx::addons::dlss5::temporal_backend::WindowResult NexusTemporalCreateFrontendDx12(
    const renodx::addons::dlss5::temporal_dxgi::CreateFrontendDx12* info, void** owner, IDXGISwapChain4** output) noexcept {
  using namespace renodx::addons::dlss5;
  if (info == nullptr || owner == nullptr || output == nullptr || info->abi_version != temporal_backend::WINDOW_ABI_VERSION) return temporal_backend::WindowResult::INVALID_INPUT;
  *owner = nullptr;
  *output = nullptr;
  try {
    auto frontend = std::make_unique<temporal_dxgi::FrontendDx12>(*info);
    if (!frontend->initialized) return temporal_backend::WindowResult::FAILED;
    *owner = frontend.get();
    *output = frontend.release();
    return temporal_backend::WindowResult::READY;
  } catch (...) {
    return temporal_backend::WindowResult::FAILED;
  }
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
