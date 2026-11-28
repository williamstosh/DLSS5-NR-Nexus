/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d11_4.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <shared_mutex>
#include <utility>
#include <vector>

#include "../temporal_dxgi_native.hpp"
#include "fg_dx12.hpp"

namespace renodx::addons::dlss5::temporal_backend::dx11_frontend {
using Microsoft::WRL::ComPtr;
struct CallbackRegistration {
  std::shared_mutex mutex;
  Dx11Callbacks callbacks;
  uint64_t revision = 0;

  void Replace(const Dx11Callbacks& value, const void* expected_context = nullptr) {
    std::unique_lock lock(mutex);
    if (expected_context != nullptr && callbacks.context != expected_context) return;
    callbacks = value;
    ++revision;
  }
};

struct CallbackLease {
  Dx11Callbacks callbacks;
  HMODULE prepare_module = nullptr, submitted_module = nullptr;

  ~CallbackLease() {
    if (submitted_module != nullptr) FreeLibrary(submitted_module);
    if (prepare_module != nullptr) FreeLibrary(prepare_module);
  }
};

static std::shared_mutex frontends_mutex;
static std::map<const IDXGISwapChain4*, CallbackRegistration*> frontends;

struct ApplicationBuffer {
  ComPtr<ID3D11Texture2D> texture;
};
struct SharedScene {
  ComPtr<ID3D11Texture2D> image11;
  ComPtr<ID3D12Resource> image12;
  ComPtr<ID3D11RenderTargetView> target;
  uint64_t read_completed = 0;
};
struct BufferAllocation {
  ComPtr<IDXGISwapChain1> sdr_storage;
  std::vector<ApplicationBuffer> application_buffers;
  ComPtr<ID3D11Texture2D> raw_color;
  ComPtr<ID3D11ShaderResourceView> raw_view;
  std::array<SharedScene, 2> scenes;
  bool expand_bgra = false;
};
struct CopySlot {
  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> commands;
  uint64_t completed = 0;
};

class Frontend final : public IDXGISwapChain4 {
  std::shared_mutex frame_mutex;
  std::condition_variable_any frame_condition;
  bool frame_active = false, resizing = false;
  CallbackRegistration registration;
  std::atomic_ulong references{1};
  bool registered = false;
  ComPtr<ID3D11Device5> device11;
  ComPtr<ID3D11DeviceContext4> context11;
  ComPtr<ID3D12Device> device12;
  ComPtr<ID3D12CommandQueue> queue12;
  ComPtr<ID3D11Fence> ready11, completed11;
  ComPtr<ID3D12Fence> ready12, completed12;
  ComPtr<ID3DDeviceContextState> own_context;
  ComPtr<ID3D11VertexShader> vertex_shader;
  ComPtr<ID3D11PixelShader> pixel_shader;
  ComPtr<ID3D11SamplerState> sampler;
  ComPtr<ID3D11RasterizerState> rasterizer;
  ComPtr<ID3D11Texture2D> raw_color;
  ComPtr<ID3D11ShaderResourceView> raw_view;
  ComPtr<IDXGISwapChain1> sdr_storage;
  std::vector<ApplicationBuffer> application_buffers;
  std::array<SharedScene, 2> scenes;
  SharedScene pre_effects;
  uint64_t pre_effects_attempt = 0, pre_effects_value = 0;
  DXGI_COLOR_SPACE_TYPE pre_effects_color_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
  std::array<CopySlot, 8> copy_slots;
  uint32_t previous_scene = 0;
  uint64_t generation = 1, application_sequence = 0, ready_value = 0, completed_value = 0;
  bool pending = false, expand_bgra = false;
  Dx11SourceFrame pending_source;
  WindowReceiptDx12 pending_receipt;
  uint64_t pending_callback_revision = 0;
  DXGI_SWAP_CHAIN_DESC1 description{};
  DXGI_SWAP_CHAIN_DESC1 physical_description{};
  DXGI_SWAP_CHAIN_FULLSCREEN_DESC fullscreen{};
  DXGI_COLOR_SPACE_TYPE color_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
  HWND window_handle = nullptr;
  void* window_owner = nullptr;
  ComPtr<IDXGISwapChain4> physical;

 public:
  HRESULT initialization = E_FAIL;
  explicit Frontend(const CreateFrontendDx11& information) {
    registration.Replace(information.callbacks);
    description = *information.window.description;
    fullscreen = (information.window.fullscreen != nullptr ? *information.window.fullscreen : DXGI_SWAP_CHAIN_FULLSCREEN_DESC{.Windowed = TRUE});
    color_space = information.window.color_space;
    window_handle = information.window.window;
    device12 = information.bridge_device;
    queue12 = information.window.queue;
    if (FAILED(initialization = information.application_device->QueryInterface(IID_PPV_ARGS(&device11)))) return;
    ComPtr<ID3D11DeviceContext> immediate;
    if (information.application_context != nullptr) {
      immediate = information.application_context;
    } else {
      information.application_device->GetImmediateContext(&immediate);
    }
    if (immediate == nullptr || immediate->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) {
      initialization = E_INVALIDARG;
      return;
    }
    if (FAILED(initialization = immediate.As(&context11))) return;
    ComPtr<ID3D11Device> context_device;
    immediate->GetDevice(&context_device);
    ComPtr<ID3D12Device> queue_device;
    ComPtr<IUnknown> context_identity, device11_identity, queue_identity, device12_identity;
    if (context_device == nullptr || FAILED(context_device.As(&context_identity)) || FAILED(device11.As(&device11_identity))
        || FAILED(queue12->GetDevice(IID_PPV_ARGS(&queue_device))) || FAILED(queue_device.As(&queue_identity))
        || FAILED(device12.As(&device12_identity)) || context_identity != device11_identity || queue_identity != device12_identity) {
      initialization = E_INVALIDARG;
      return;
    }
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    DXGI_ADAPTER_DESC adapter_description{};
    if (FAILED(initialization = device11.As(&dxgi)) || FAILED(initialization = dxgi->GetAdapter(&adapter))
        || FAILED(initialization = adapter->GetDesc(&adapter_description))) return;
    const auto bridge_adapter = device12->GetAdapterLuid();
    if (adapter_description.AdapterLuid.HighPart != bridge_adapter.HighPart
        || adapter_description.AdapterLuid.LowPart != bridge_adapter.LowPart) {
      initialization = E_INVALIDARG;
      return;
    }
    for (auto [fence12, fence11] : {std::pair{std::addressof(ready12), std::addressof(ready11)}, std::pair{std::addressof(completed12), std::addressof(completed11)}}) {
      if (FAILED(initialization = device12->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(fence12->GetAddressOf())))) return;
      HANDLE handle = nullptr;
      if (FAILED(initialization = device12->CreateSharedHandle(fence12->Get(), nullptr, GENERIC_ALL, nullptr, &handle))) return;
      initialization = device11->OpenSharedFence(handle, IID_PPV_ARGS(fence11->GetAddressOf()));
      CloseHandle(handle);
      if (FAILED(initialization)) return;
    }
    for (auto& slot : copy_slots) {
      if (FAILED(initialization = device12->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&slot.allocator)))
          || FAILED(initialization = device12->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, slot.allocator.Get(), nullptr,
                                                                 IID_PPV_ARGS(&slot.commands)))
          || FAILED(initialization = slot.commands->Close())) return;
    }
    const auto feature_level = device11->GetFeatureLevel();
    D3D_FEATURE_LEVEL selected_level{};
    if (FAILED(initialization = device11->CreateDeviceContextState(0, &feature_level, 1, D3D11_SDK_VERSION,
                                                                   __uuidof(ID3D11Device), &selected_level, &own_context))) return;
    constexpr char shader[] =
        "Texture2D<float4> Color:register(t0);SamplerState ClampSampler:register(s0);"
        "struct Vertex{float4 position:SV_Position;float2 uv:TEXCOORD0;};"
        "Vertex vs_main(uint id:SV_VertexID){Vertex value;value.uv=float2((id<<1)&2,id&2);"
        "value.position=float4(value.uv*float2(2,-2)+float2(-1,1),0,1);return value;}"
        "float4 ps_main(Vertex value):SV_Target{return Color.SampleLevel(ClampSampler,value.uv,0);}";
    ComPtr<ID3DBlob> vertex, pixel, errors;
    if (FAILED(initialization = D3DCompile(shader, sizeof(shader), nullptr, nullptr, nullptr, "vs_main", "vs_5_0",
                                           D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &vertex, &errors))
        || FAILED(initialization = D3DCompile(shader, sizeof(shader), nullptr, nullptr, nullptr, "ps_main", "ps_5_0",
                                              D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &pixel, &errors))
        || FAILED(initialization = device11->CreateVertexShader(vertex->GetBufferPointer(), vertex->GetBufferSize(), nullptr, &vertex_shader))
        || FAILED(initialization = device11->CreatePixelShader(pixel->GetBufferPointer(), pixel->GetBufferSize(), nullptr, &pixel_shader))) return;
    const D3D11_SAMPLER_DESC sampling{.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT,
                                      .AddressU = D3D11_TEXTURE_ADDRESS_CLAMP,
                                      .AddressV = D3D11_TEXTURE_ADDRESS_CLAMP,
                                      .AddressW = D3D11_TEXTURE_ADDRESS_CLAMP,
                                      .MaxLOD = D3D11_FLOAT32_MAX};
    const D3D11_RASTERIZER_DESC rasterization{.FillMode = D3D11_FILL_SOLID, .CullMode = D3D11_CULL_NONE, .DepthClipEnable = TRUE, .ScissorEnable = TRUE};
    if (FAILED(initialization = device11->CreateSamplerState(&sampling, &sampler))
        || FAILED(initialization = device11->CreateRasterizerState(&rasterization, &rasterizer))) return;
    if (!ResolveExtent(&description)) {
      initialization = DXGI_ERROR_INVALID_CALL;
      return;
    }
    physical_description = description;
    // The application writes its own D3D11 textures; the DX12 chain only presents the finished color.
    physical_description.BufferUsage &= ~DXGI_USAGE_UNORDERED_ACCESS;
    physical_description.SampleDesc = {1, 0};
    physical_description.BufferCount = std::max(2u, description.BufferCount);
    physical_description.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    physical_description.Flags &= ~DXGI_SWAP_CHAIN_FLAG_GDI_COMPATIBLE;
    switch (description.Format) {
      case DXGI_FORMAT_B8G8R8A8_UNORM:
      case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
      case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: physical_description.Format = DXGI_FORMAT_R8G8B8A8_UNORM; break;
      default:                              break;
    }
    BufferAllocation initial_buffers;
    initialization = AllocateBuffers(description, physical_description, false, &initial_buffers);
    if (FAILED(initialization)) return;
    AdoptBuffers(std::move(initial_buffers), false);
    auto creation = information.window;
    creation.description = &physical_description;
    if (NexusTemporalCreateWindowDx12(&creation, &window_owner, &physical) != WindowResult::READY) {
      initialization = E_FAIL;
      return;
    }
    initialization = S_OK;
    try {
      std::unique_lock lock(frontends_mutex);
      frontends.emplace(this, &registration);
      registered = true;
    } catch (const std::bad_alloc&) {
      initialization = E_OUTOFMEMORY;
    }
  }

  void ConfigureCallbacks(const Dx11Callbacks& information) {
    registration.Replace(information);
  }

  void WaitForCopies() {
    if (context11 != nullptr) context11->Flush();
    if (completed12 != nullptr && completed12->GetCompletedValue() < completed_value) {
      const auto event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
      if (event != nullptr) {
        if (SUCCEEDED(completed12->SetEventOnCompletion(completed_value, event))) WaitForSingleObject(event, INFINITE);
        CloseHandle(event);
      }
    }
  }

  void AdoptBuffers(BufferAllocation&& next, bool retain_shared_scenes) {
    application_buffers = std::move(next.application_buffers);
    sdr_storage = std::move(next.sdr_storage);
    raw_color = std::move(next.raw_color);
    raw_view = std::move(next.raw_view);
    expand_bgra = next.expand_bgra;
    if (!retain_shared_scenes) {
      scenes = std::move(next.scenes);
      pre_effects = {};
    }
    previous_scene = 0;
    ClearApplicationAttempt();
  }

  void ClearApplicationAttempt() {
    pre_effects_attempt = 0;
    pre_effects_value = 0;
    pending_source = {};
    pending_receipt = {};
    pending_callback_revision = 0;
    pending = false;
  }

  HRESULT InitializeSharedScene(const DXGI_SWAP_CHAIN_DESC1& output, SharedScene* scene) {
    const D3D11_TEXTURE2D_DESC scene_description{
        .Width = output.Width, .Height = output.Height, .MipLevels = 1, .ArraySize = 1, .Format = output.Format, .SampleDesc = {1, 0}, .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, .MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED};
    SharedScene initialized;
    auto result = device11->CreateTexture2D(&scene_description, nullptr, &initialized.image11);
    if (FAILED(result)) return result;
    result = device11->CreateRenderTargetView(initialized.image11.Get(), nullptr, &initialized.target);
    if (FAILED(result)) return result;
    ComPtr<IDXGIResource1> resource;
    result = initialized.image11.As(&resource);
    if (FAILED(result)) return result;
    HANDLE handle = nullptr;
    result = resource->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, &handle);
    if (FAILED(result)) return result;
    result = device12->OpenSharedHandle(handle, IID_PPV_ARGS(&initialized.image12));
    CloseHandle(handle);
    if (SUCCEEDED(result)) {
      *scene = std::move(initialized);
    }
    return result;
  }

  void CopyApplicationColor(ID3D11Texture2D* output, ID3D11Texture2D* application_color) {
    if (description.SampleDesc.Count > 1) {
      context11->ResolveSubresource(output, 0, application_color, 0, description.Format);
    } else {
      context11->CopyResource(output, application_color);
    }
  }

  void CopyResizeColor(ID3D11Texture2D* destination, ID3D11Texture2D* source) {
    // The private resize snapshot and rollback must not be predicated on
    // the application's query. Leave its original setting on the context.
    ComPtr<ID3D11Predicate> predicate;
    BOOL predicate_value = FALSE;
    context11->GetPredication(&predicate, &predicate_value);
    if (predicate != nullptr) context11->SetPredication(nullptr, FALSE);
    context11->CopyResource(destination, source);
    if (predicate != nullptr) context11->SetPredication(predicate.Get(), predicate_value);
  }

  void DrawEncodedColor(const SharedScene& scene, uint32_t count, const RECT* dirty_rects) {
    // The FI surface requires UAV-compatible RGBA. Reading an encoded UNORM
    // view preserves the code values; only channel layout changes.
    ComPtr<ID3DDeviceContextState> application_state;
    context11->SwapDeviceContextState(own_context.Get(), &application_state);
    ID3D11RenderTargetView* target[]{scene.target.Get()};
    ID3D11ShaderResourceView* source[]{raw_view.Get()};
    ID3D11SamplerState* samplers[]{sampler.Get()};
    const D3D11_VIEWPORT viewport{0, 0, static_cast<float>(description.Width), static_cast<float>(description.Height), 0, 1};
    context11->OMSetRenderTargets(1, target, nullptr);
    context11->IASetInputLayout(nullptr);
    context11->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context11->VSSetShader(vertex_shader.Get(), nullptr, 0);
    context11->PSSetShader(pixel_shader.Get(), nullptr, 0);
    context11->PSSetShaderResources(0, 1, source);
    context11->PSSetSamplers(0, 1, samplers);
    context11->RSSetState(rasterizer.Get());
    context11->RSSetViewports(1, &viewport);
    if (count != 0) {
      for (uint32_t index = 0; index < count; ++index) {
        context11->RSSetScissorRects(1, &dirty_rects[index]);
        context11->Draw(3, 0);
      }
    } else {
      const D3D11_RECT rectangle{0, 0, static_cast<LONG>(description.Width), static_cast<LONG>(description.Height)};
      context11->RSSetScissorRects(1, &rectangle);
      context11->Draw(3, 0);
    }
    ID3D11ShaderResourceView* no_source = nullptr;
    context11->PSSetShaderResources(0, 1, &no_source);
    context11->OMSetRenderTargets(0, nullptr, nullptr);
    context11->SwapDeviceContextState(application_state.Get(), nullptr);
  }

  HRESULT CreateSdrBuffer(const D3D11_TEXTURE2D_DESC& buffer_description, BufferAllocation* next, ApplicationBuffer* buffer) {
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> composition_factory;
    HRESULT result = S_OK;
    if (FAILED(result = device11.As(&dxgi)) || FAILED(result = dxgi->GetAdapter(&adapter))
        || FAILED(result = adapter->GetParent(IID_PPV_ARGS(&composition_factory)))) return result;
    // ReShade wraps the live Composition slot as well. Use the system
    // implementation so this private allocation has no host runtime.
    using CreateComposition = HRESULT(STDMETHODCALLTYPE*)(IDXGIFactory2*, IUnknown*, const DXGI_SWAP_CHAIN_DESC1*, IDXGIOutput*, IDXGISwapChain1**);
    const auto create = reinterpret_cast<CreateComposition>(temporal_dxgi::NativeFactoryMethod(composition_factory.Get(), 24, true));
    if (create == nullptr) return E_NOINTERFACE;
    const DXGI_SWAP_CHAIN_DESC1 storage_description{
        .Width = buffer_description.Width,
        .Height = buffer_description.Height,
        .Format = buffer_description.Format,
        .SampleDesc = {1, 0},
        .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT | DXGI_USAGE_SHADER_INPUT
                       | ((buffer_description.BindFlags & D3D11_BIND_UNORDERED_ACCESS) != 0 ? DXGI_USAGE_UNORDERED_ACCESS : 0u),
        .BufferCount = 2,
        .Scaling = DXGI_SCALING_STRETCH,
        .SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL,
        .AlphaMode = DXGI_ALPHA_MODE_IGNORE};
    // A true DXGI backbuffer supports both the app's default UNORM RTV and
    // ReShade's explicit sRGB view. Never attach or present this chain.
    result = create(composition_factory.Get(), device11.Get(), &storage_description, nullptr, &next->sdr_storage);
    if (FAILED(result)) return result;
    result = next->sdr_storage->GetBuffer(0, IID_PPV_ARGS(&buffer->texture));
    if (FAILED(result)) return result;
    D3D11_TEXTURE2D_DESC actual{};
    buffer->texture->GetDesc(&actual);
    return ((actual.BindFlags & buffer_description.BindFlags) == buffer_description.BindFlags ? S_OK : E_FAIL);
  }

  bool ResolveExtent(DXGI_SWAP_CHAIN_DESC1* requested) const {
    if (requested->Width == 0 || requested->Height == 0) {
      RECT area{};
      if (!GetClientRect(window_handle, &area)) return false;
      if (requested->Width == 0) requested->Width = area.right;
      if (requested->Height == 0) requested->Height = area.bottom;
    }
    return requested->Width != 0 && requested->Height != 0;
  }

  HRESULT AllocateBuffers(const DXGI_SWAP_CHAIN_DESC1& requested, const DXGI_SWAP_CHAIN_DESC1& output,
                          bool retain_shared_scenes, BufferAllocation* next) {
    const bool preserve_sequence = requested.SwapEffect == DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL
                                  || requested.SwapEffect == DXGI_SWAP_EFFECT_SEQUENTIAL;
    next->expand_bgra = requested.Format == DXGI_FORMAT_B8G8R8A8_UNORM
                       || requested.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    const D3D11_TEXTURE2D_DESC application_description{
        .Width = requested.Width,
        .Height = requested.Height,
        .MipLevels = 1,
        .ArraySize = 1,
        .Format = requested.Format,
        .SampleDesc = requested.SampleDesc,
        .Usage = D3D11_USAGE_DEFAULT,
        .BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE
                     | ((requested.BufferUsage & DXGI_USAGE_UNORDERED_ACCESS) != 0 ? D3D11_BIND_UNORDERED_ACCESS : 0u),
        .MiscFlags = ((requested.Flags & DXGI_SWAP_CHAIN_FLAG_GDI_COMPATIBLE) != 0 ? D3D11_RESOURCE_MISC_GDI_COMPATIBLE : 0u)};
    try {
      next->application_buffers.resize(preserve_sequence ? std::max(1u, requested.BufferCount) : 1u);
    } catch (const std::bad_alloc&) {
      return E_OUTOFMEMORY;
    }
    for (size_t index = 0; index < next->application_buffers.size(); ++index) {
      auto buffer_description = application_description;
      auto& buffer = next->application_buffers[index];
      if (index != 0) {
        buffer_description.BindFlags &= ~(D3D11_BIND_RENDER_TARGET | D3D11_BIND_UNORDERED_ACCESS);
        buffer_description.MiscFlags = 0;
      }
      const bool native_sdr_buffer = index == 0 && !requested.Stereo && buffer_description.MiscFlags == 0
                                     && buffer_description.SampleDesc.Count == 1 && buffer_description.SampleDesc.Quality == 0
                                     && (buffer_description.Format == DXGI_FORMAT_R8G8B8A8_UNORM
                                         || buffer_description.Format == DXGI_FORMAT_B8G8R8A8_UNORM);
      const auto result = (native_sdr_buffer ? CreateSdrBuffer(buffer_description, next, &buffer)
                                            : device11->CreateTexture2D(&buffer_description, nullptr, &buffer.texture));
      if (FAILED(result)) return result;
    }
    if (next->expand_bgra || next->application_buffers.size() > 1) {
      auto raw_description = application_description;
      raw_description.SampleDesc = {1, 0};
      raw_description.MiscFlags = 0;
      raw_description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      if (next->expand_bgra) {
        raw_description.Format = DXGI_FORMAT_B8G8R8A8_TYPELESS;
      }
      auto result = device11->CreateTexture2D(&raw_description, nullptr, &next->raw_color);
      if (FAILED(result)) return result;
      if (next->expand_bgra) {
        const D3D11_SHADER_RESOURCE_VIEW_DESC view{
            .Format = DXGI_FORMAT_B8G8R8A8_UNORM, .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D, .Texture2D = {.MostDetailedMip = 0, .MipLevels = 1}};
        result = device11->CreateShaderResourceView(next->raw_color.Get(), &view, &next->raw_view);
        if (FAILED(result)) return result;
      }
    }
    if (!retain_shared_scenes) {
      for (auto& scene : next->scenes) {
        const auto result = InitializeSharedScene(output, &scene);
        if (FAILED(result)) return result;
        const float black[]{0.f, 0.f, 0.f, 1.f};
        context11->ClearRenderTargetView(scene.target.Get(), black);
      }
    }
    return S_OK;
  }

  ~Frontend() {
    if (registered) {
      std::unique_lock lock(frontends_mutex);
      frontends.erase(this);
    }
    ConfigureCallbacks({});
    WaitForCopies();
    // The SDK's extra context reference keeps its object/code alive after
    // this primary reference is dropped, until the matching owner is drained.
    physical.Reset();
    if (window_owner != nullptr) NexusTemporalDestroyWindowDx12(window_owner);
    application_buffers.clear();
    sdr_storage.Reset();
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
  HRESULT STDMETHODCALLTYPE GetDevice(REFIID iid, void** value) override { return device11->QueryInterface(iid, value); }
  HRESULT STDMETHODCALLTYPE GetBuffer(UINT index, REFIID iid, void** value) override {
    if (value == nullptr) return E_POINTER;
    *value = nullptr;
    std::shared_lock lock(frame_mutex);
    if (resizing || index >= application_buffers.size() || application_buffers[index].texture == nullptr) return DXGI_ERROR_INVALID_CALL;
    return application_buffers[index].texture->QueryInterface(iid, value);
  }
  UINT STDMETHODCALLTYPE GetCurrentBackBufferIndex() override {
    // D3D11 keeps a persistent logical buffer zero across native flips.
    return 0;
  }
  HRESULT STDMETHODCALLTYPE GetDesc1(DXGI_SWAP_CHAIN_DESC1* value) override {
    if (value == nullptr) return E_POINTER;
    std::shared_lock lock(frame_mutex);
    *value = description;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetDesc(DXGI_SWAP_CHAIN_DESC* value) override {
    if (value == nullptr) return E_POINTER;
    std::shared_lock lock(frame_mutex);
    *value = {.BufferDesc = {.Width = description.Width, .Height = description.Height, .RefreshRate = fullscreen.RefreshRate, .Format = description.Format, .ScanlineOrdering = fullscreen.ScanlineOrdering, .Scaling = fullscreen.Scaling},
              .SampleDesc = description.SampleDesc,
              .BufferUsage = description.BufferUsage,
              .BufferCount = description.BufferCount,
              .OutputWindow = window_handle,
              .Windowed = fullscreen.Windowed,
              .SwapEffect = description.SwapEffect,
              .Flags = description.Flags};
    return S_OK;
  }

  bool CapturePreEffects() {
    // ReShade holds the native immediate-context lock around this event.
    // Do not wait for Present/Resize while holding that host lock.
    std::unique_lock lock(frame_mutex, std::try_to_lock);
    if (!lock.owns_lock() || frame_active || resizing || pending || application_buffers.empty()
        || application_buffers[0].texture == nullptr) return false;
    const auto attempt = application_sequence + 1;
    if (pre_effects_attempt == attempt) return true;
    if (pre_effects.image12 == nullptr && FAILED(InitializeSharedScene(physical_description, &pre_effects))) return false;
    if (pre_effects.read_completed != 0 && FAILED(context11->Wait(completed11.Get(), pre_effects.read_completed))) return false;
    auto* application_color = application_buffers[0].texture.Get();
    if (expand_bgra) {
      CopyApplicationColor(raw_color.Get(), application_color);
      DrawEncodedColor(pre_effects, 0, nullptr);
    } else {
      CopyApplicationColor(pre_effects.image11.Get(), application_color);
    }
    if (FAILED(context11->Signal(ready11.Get(), ++ready_value))) return false;
    pre_effects_attempt = attempt;
    pre_effects_value = ready_value;
    pre_effects_color_space = color_space;
    // The normal post-effect submission flushes both writes in queue order.
    return true;
  }

  HRESULT PresentFrame(UINT sync, UINT flags, const DXGI_PRESENT_PARAMETERS* parameters) {
    std::unique_lock frame_lock(frame_mutex);
    frame_condition.wait(frame_lock, [&] { return !frame_active && !resizing; });
    frame_active = true;
    const auto current_color_space = color_space;
    const auto current_windowed = fullscreen.Windowed;
    frame_lock.unlock();
    bool retain_source = pending || (flags & DXGI_PRESENT_TEST) != 0;
    const auto settle_frame = [&](int*) {
      std::unique_lock lock(frame_mutex);
      if (!retain_source) {
        pre_effects_attempt = 0;
        pre_effects_value = 0;
      }
      frame_active = false;
      lock.unlock();
      frame_condition.notify_all();
    };
    int frame_key = 0;
    const std::unique_ptr<int, decltype(settle_frame)> frame_scope(&frame_key, settle_frame);
    if ((flags & DXGI_PRESENT_ALLOW_TEARING) != 0 && ((description.Flags & DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING) == 0 || !current_windowed || sync != 0)) return DXGI_ERROR_INVALID_CALL;
    if (parameters != nullptr) {
      if (parameters->DirtyRectsCount != 0 && parameters->pDirtyRects == nullptr) return E_INVALIDARG;
      if ((parameters->pScrollRect == nullptr) != (parameters->pScrollOffset == nullptr)) return E_INVALIDARG;
      if ((description.SampleDesc.Count > 1 && (parameters->DirtyRectsCount != 0 || parameters->pScrollRect != nullptr))
          || (parameters->pScrollRect != nullptr && description.SwapEffect != DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL
              && description.SwapEffect != DXGI_SWAP_EFFECT_FLIP_DISCARD)) return DXGI_ERROR_INVALID_CALL;
      for (uint32_t index = 0; index < parameters->DirtyRectsCount; ++index) {
        const auto& rectangle = parameters->pDirtyRects[index];
        if (rectangle.left < 0 || rectangle.top < 0 || rectangle.right <= rectangle.left || rectangle.bottom <= rectangle.top
            || rectangle.right > static_cast<LONG>(description.Width) || rectangle.bottom > static_cast<LONG>(description.Height)) return E_INVALIDARG;
      }
    }
    if ((flags & DXGI_PRESENT_TEST) != 0) return physical->Present(sync, flags);
    if (application_buffers.empty() || application_buffers[0].texture == nullptr || scenes[0].image11 == nullptr
        || scenes[1].image11 == nullptr) return E_FAIL;
    CallbackLease callback_lease;
    uint64_t callback_revision = 0;
    {
      std::shared_lock lock(registration.mutex);
      callback_lease.callbacks = registration.callbacks;
      callback_revision = registration.revision;
    }
    // Do not hold a callback lock when the loader supplies the short module
    // reference. Unregister only publishes a new revision, even at unload.
    auto& callbacks_for_frame = callback_lease.callbacks;
    if (callbacks_for_frame.prepare != nullptr
        && !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                               reinterpret_cast<LPCWSTR>(callbacks_for_frame.prepare), &callback_lease.prepare_module)) {
      callbacks_for_frame.prepare = nullptr;
    }
    if (callbacks_for_frame.submitted != nullptr
        && !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                               reinterpret_cast<LPCWSTR>(callbacks_for_frame.submitted), &callback_lease.submitted_module)) {
      callbacks_for_frame.submitted = nullptr;
    }
    {
      std::shared_lock lock(registration.mutex);
      if (callback_revision != registration.revision) callbacks_for_frame = {};
    }
    if (!pending) {
      auto& copy = copy_slots[application_sequence % copy_slots.size()];
      if (completed12->GetCompletedValue() < copy.completed) {
        if ((flags & DXGI_PRESENT_DO_NOT_WAIT) != 0) {
          retain_source = true;
          return DXGI_ERROR_WAS_STILL_DRAWING;
        }
        const HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (event == nullptr) return E_FAIL;
        const bool completed = SUCCEEDED(completed12->SetEventOnCompletion(copy.completed, event))
                               && WaitForSingleObject(event, INFINITE) == WAIT_OBJECT_0;
        CloseHandle(event);
        if (!completed) return DXGI_ERROR_DEVICE_REMOVED;
      }
      const uint32_t current_scene = 1u - previous_scene;
      auto& scene = scenes[current_scene];
      const auto last_reader = std::max(scene.read_completed, scenes[previous_scene].read_completed);
      if (last_reader != 0 && FAILED(context11->Wait(completed11.Get(), last_reader))) return DXGI_ERROR_DEVICE_REMOVED;
      auto* application_color = application_buffers[0].texture.Get();
      if (raw_color != nullptr) {
        CopyApplicationColor(raw_color.Get(), application_color);
      }
      const bool partial = application_sequence != 0 && parameters != nullptr && parameters->DirtyRectsCount != 0;
      if (partial) {
        context11->CopyResource(scene.image11.Get(), scenes[previous_scene].image11.Get());
      }
      if (partial && parameters->pScrollRect != nullptr) {
        // Scroll reads the previous accepted application base, not an interpolated output.
        const auto& rectangle = *parameters->pScrollRect;
        const auto& offset = *parameters->pScrollOffset;
        const auto left = std::max<int64_t>({0, rectangle.left, offset.x});
        const auto top = std::max<int64_t>({0, rectangle.top, offset.y});
        const auto right = std::min<int64_t>({description.Width, rectangle.right, int64_t(description.Width) + offset.x});
        const auto bottom = std::min<int64_t>({description.Height, rectangle.bottom, int64_t(description.Height) + offset.y});
        if (right > left && bottom > top) {
          const D3D11_BOX box{static_cast<UINT>(left - offset.x), static_cast<UINT>(top - offset.y), 0,
                              static_cast<UINT>(right - offset.x), static_cast<UINT>(bottom - offset.y), 1};
          context11->CopySubresourceRegion(scene.image11.Get(), 0, static_cast<UINT>(left), static_cast<UINT>(top), 0,
                                           scenes[previous_scene].image11.Get(), 0, &box);
        }
      }

      if (expand_bgra) {
        DrawEncodedColor(scene, partial ? parameters->DirtyRectsCount : 0, partial ? parameters->pDirtyRects : nullptr);
      } else if (partial) {
        for (uint32_t index = 0; index < parameters->DirtyRectsCount; ++index) {
          const auto& rectangle = parameters->pDirtyRects[index];
          const D3D11_BOX box{static_cast<UINT>(rectangle.left), static_cast<UINT>(rectangle.top), 0,
                              static_cast<UINT>(rectangle.right), static_cast<UINT>(rectangle.bottom), 1};
          context11->CopySubresourceRegion(scene.image11.Get(), 0, box.left, box.top, 0, application_color, 0, &box);
        }
      } else {
        CopyApplicationColor(scene.image11.Get(), application_color);
      }
      if (FAILED(context11->Signal(ready11.Get(), ++ready_value))) return DXGI_ERROR_DEVICE_REMOVED;
      context11->Flush();
      if (FAILED(queue12->Wait(ready12.Get(), ready_value))) return DXGI_ERROR_DEVICE_REMOVED;
      if (FAILED(copy.allocator->Reset()) || FAILED(copy.commands->Reset(copy.allocator.Get(), nullptr))) return E_FAIL;
      ComPtr<ID3D12Resource> destination;
      if (FAILED(physical->GetBuffer(physical->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&destination)))) return E_FAIL;
      D3D12_RESOURCE_BARRIER barriers[2]{
          {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION, .Transition = {.pResource = scene.image12.Get(), .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, .StateBefore = D3D12_RESOURCE_STATE_COMMON, .StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE}},
          {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION, .Transition = {.pResource = destination.Get(), .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, .StateBefore = D3D12_RESOURCE_STATE_PRESENT, .StateAfter = D3D12_RESOURCE_STATE_COPY_DEST}}};
      copy.commands->ResourceBarrier(2, barriers);
      copy.commands->CopyResource(destination.Get(), scene.image12.Get());
      for (auto& barrier : barriers) std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
      copy.commands->ResourceBarrier(2, barriers);
      if (FAILED(copy.commands->Close())) return E_FAIL;
      ID3D12CommandList* lists[]{copy.commands.Get()};
      queue12->ExecuteCommandLists(1, lists);
      pending_source = {.application = this, .application_color = application_color, .shared_color = scene.image12.Get(), .producer_fence = ready12.Get(), .producer_value = ready_value, .buffer_generation = generation, .application_attempt = application_sequence + 1, .color_space = current_color_space, .presentation_parameters = parameters};
      // A dirty/scrolled Present1 closes B from the last accepted B.
      // The current pre-effects buffer alone cannot prove the unchanged part of S.
      if (pre_effects_attempt == pending_source.application_attempt
          && (parameters == nullptr || parameters->DirtyRectsCount == 0)) {
        pending_source.pre_effects_color = pre_effects.image12.Get();
        pending_source.pre_effects_fence = ready12.Get();
        pending_source.pre_effects_value = pre_effects_value;
        pending_source.pre_effects_color_space = pre_effects_color_space;
      }
      // The real queue already copied the closed base into its SDK buffer.
      // Reading that same buffer avoids writing an unchanged base twice.
      WindowFrameDx12 input{.final_color = destination.Get(), .color_state = D3D12_RESOURCE_STATE_PRESENT, .producer_fence = ready12.Get(), .producer_value = ready_value, .source_epoch = generation, .source_sequence = application_sequence + 1, .color_version = application_sequence + 1, .color_space = current_color_space, .enabled = false};
      pending_receipt = {.result = WindowResult::DISABLED};
      if (callbacks_for_frame.prepare != nullptr && callbacks_for_frame.prepare(&pending_source, &input, callbacks_for_frame.context)) {
        if ((flags & DXGI_PRESENT_RESTART) != 0) input.discontinuity = true;
        NexusTemporalPrepareWindowDx12(window_owner, &input, &pending_receipt);
      } else {
        NexusTemporalDisableWindowDx12(window_owner);
      }
      pending_source.presentation_parameters = nullptr;
      pending_callback_revision = callback_revision;
      copy.completed = ++completed_value;
      scene.read_completed = completed_value;
      if (pending_source.pre_effects_color != nullptr) {
        pre_effects.read_completed = completed_value;
      }
      if (FAILED(queue12->Signal(completed12.Get(), completed_value))) return DXGI_ERROR_DEVICE_REMOVED;
      pending = true;
    }
    pending_source.presentation_parameters = parameters;
    const auto result = NexusTemporalPresentWindowDx12(window_owner, sync, flags, &pending_receipt);
    NexusTemporalObserveWindowPresentDx12(window_owner, result);
    if (callbacks_for_frame.submitted != nullptr && callback_revision == pending_callback_revision) {
      callbacks_for_frame.submitted(&pending_source, &pending_receipt, result, callbacks_for_frame.context);
    }
    pending_source.presentation_parameters = nullptr;
    retain_source = (result == DXGI_ERROR_WAS_STILL_DRAWING);
    if (!retain_source) {
      if (result == S_OK) {
        previous_scene = 1u - previous_scene;
        ++application_sequence;
        if ((flags & DXGI_PRESENT_DO_NOT_SEQUENCE) == 0) {
          const bool flip = description.SwapEffect == DXGI_SWAP_EFFECT_FLIP_DISCARD
                            || description.SwapEffect == DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
          if (flip) {
            ID3D11RenderTargetView* bound[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
            ComPtr<ID3D11DepthStencilView> depth;
            context11->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, bound, &depth);
            bool changed = false;
            uint32_t count = 0;
            for (uint32_t index = 0; index < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++index) {
              if (bound[index] == nullptr) continue;
              ComPtr<ID3D11Resource> resource;
              bound[index]->GetResource(&resource);
              if (resource.Get() == application_buffers[0].texture.Get()) {
                bound[index]->Release();
                bound[index] = nullptr;
                changed = true;
              } else {
                count = index + 1;
              }
            }
            if (changed) {
              context11->OMSetRenderTargetsAndUnorderedAccessViews(count, bound, depth.Get(),
                                                                   0, D3D11_KEEP_UNORDERED_ACCESS_VIEWS, nullptr, nullptr);
            }
            for (auto* view : bound) {
              if (view != nullptr) view->Release();
            }
          }
          if (application_buffers.size() > 1) {
            // The physical ring advances independently. Move preserved content
            // through the D3D11 ring without changing its visible COM identities.
            for (size_t index = 0; index + 1 < application_buffers.size(); ++index) {
              context11->CopyResource(application_buffers[index].texture.Get(), application_buffers[index + 1].texture.Get());
            }
            context11->CopyResource(application_buffers.back().texture.Get(), raw_color.Get());
          }
        }
      } else {
        NexusTemporalDisableWindowDx12(window_owner);
      }
      pending = false;
      pending_source = {};
    }
    return result;
  }

  HRESULT STDMETHODCALLTYPE Present(UINT sync, UINT flags) override {
    return PresentFrame(sync, flags, nullptr);
  }
  HRESULT STDMETHODCALLTYPE Present1(UINT sync, UINT flags, const DXGI_PRESENT_PARAMETERS* parameters) override {
    if (parameters == nullptr) return E_INVALIDARG;
    return PresentFrame(sync, flags, parameters);
  }

  HRESULT STDMETHODCALLTYPE ResizeBuffers(UINT count, UINT width, UINT height, DXGI_FORMAT format, UINT flags) override {
    std::unique_lock lock(frame_mutex);
    frame_condition.wait(lock, [&] { return !frame_active && !resizing; });
    if (((description.Flags ^ flags) & (DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT | DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING)) != 0) {
      return DXGI_ERROR_INVALID_CALL;
    }
    for (size_t index = (sdr_storage != nullptr ? 1 : 0); index < application_buffers.size(); ++index) {
      const auto& texture = application_buffers[index].texture;
      if (texture == nullptr) continue;
      texture->AddRef();
      if (texture->Release() != 1) return DXGI_ERROR_INVALID_CALL;
    }
    auto requested = description;
    if (count != 0) requested.BufferCount = count;
    requested.Width = width;
    requested.Height = height;
    if (format != DXGI_FORMAT_UNKNOWN) requested.Format = format;
    requested.Flags = flags;
    if (!ResolveExtent(&requested)) return DXGI_ERROR_INVALID_CALL;
    auto output = physical_description;
    output.Width = requested.Width;
    output.Height = requested.Height;
    output.BufferCount = std::max(2u, requested.BufferCount);
    output.Flags = requested.Flags & ~DXGI_SWAP_CHAIN_FLAG_GDI_COMPATIBLE;
    output.Format = requested.Format;
    if (output.Format == DXGI_FORMAT_B8G8R8A8_UNORM || output.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB
        || output.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) {
      output.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    }
    const bool retain_shared_scenes = output.Width == physical_description.Width
                                      && output.Height == physical_description.Height && output.Format == physical_description.Format;
    resizing = true;
    lock.unlock();
    const auto finish = [&](int*) {
      {
        std::unique_lock finish_lock(frame_mutex);
        resizing = false;
      }
      frame_condition.notify_all();
    };
    int resize_token = 0;
    const auto resize_scope = std::unique_ptr<int, decltype(finish)>(&resize_token, finish);

    // The physical owner cannot be rolled back reliably after it accepts a
    // resize. First make all app-side allocations for the same final extent.
    BufferAllocation next;
    auto result = AllocateBuffers(requested, output, retain_shared_scenes, &next);
    if (FAILED(result)) return result;

    ComPtr<ID3D11Texture2D> old_color;
    if (sdr_storage != nullptr) {
      // Native DXGI is the authority for indirect view references. If it
      // accepts this probe, the old pixels can outlive the old COM allocation.
      // One temporary snapshot, only during Resize, keeps a real driver's
      // later refusal from replacing the current drawable image with zeros.
      auto& texture = application_buffers[0].texture;
      D3D11_TEXTURE2D_DESC snapshot{};
      texture->GetDesc(&snapshot);
      snapshot.BindFlags = 0;
      snapshot.MiscFlags = 0;
      result = device11->CreateTexture2D(&snapshot, nullptr, &old_color);
      if (FAILED(result)) return result;
      CopyResizeColor(old_color.Get(), texture.Get());
      texture.Reset();
      result = sdr_storage->ResizeBuffers(0, description.Width, description.Height, DXGI_FORMAT_UNKNOWN, 0);
      const auto reacquire = sdr_storage->GetBuffer(0, IID_PPV_ARGS(&texture));
      if (FAILED(result)) return result;
      if (FAILED(reacquire)) return reacquire;
    }

    WaitForCopies();
    NexusTemporalBeginWindowResizeDx12(window_owner);
    result = physical->ResizeBuffers(output.BufferCount, output.Width, output.Height, output.Format, output.Flags);
    lock.lock();
    if (SUCCEEDED(result)) {
      description = requested;
      physical_description = output;
      AdoptBuffers(std::move(next), retain_shared_scenes);
      ++generation;
      application_sequence = 0;
    } else if (old_color != nullptr) {
      // No application references survived the native probe, but its extent
      // and content still belong to the original physical window on failure.
      // Keep the accepted base for dirty/scroll; invalidate only the old read.
      CopyResizeColor(application_buffers[0].texture.Get(), old_color.Get());
      ClearApplicationAttempt();
      ++generation;
    }
    const auto resize_color_space = color_space;
    lock.unlock();
    NexusTemporalEndWindowResizeDx12(window_owner, resize_color_space);
    return result;
  }
  HRESULT STDMETHODCALLTYPE ResizeBuffers1(UINT count, UINT width, UINT height, DXGI_FORMAT format, UINT flags,
                                           const UINT*, IUnknown* const* queues) override {
    if (queues != nullptr) return DXGI_ERROR_INVALID_CALL;
    return ResizeBuffers(count, width, height, format, flags);
  }
  HRESULT STDMETHODCALLTYPE SetColorSpace1(DXGI_COLOR_SPACE_TYPE value) override {
    std::unique_lock lock(frame_mutex);
    frame_condition.wait(lock, [&] { return !frame_active && !resizing; });
    const auto result = physical->SetColorSpace1(value);
    if (SUCCEEDED(result)) color_space = value;
    return result;
  }
  HRESULT STDMETHODCALLTYPE SetFullscreenState(BOOL enabled, IDXGIOutput* output) override {
    const auto result = physical->SetFullscreenState(enabled, output);
    if (SUCCEEDED(result)) {
      std::unique_lock lock(frame_mutex);
      fullscreen.Windowed = !enabled;
    }
    return result;
  }
  HRESULT STDMETHODCALLTYPE ResizeTarget(const DXGI_MODE_DESC* value) override {
    if (value == nullptr) return E_INVALIDARG;
    auto target = *value;
    if (target.Format != DXGI_FORMAT_UNKNOWN) {
      std::shared_lock lock(frame_mutex);
      target.Format = physical_description.Format;
    }
    const auto result = physical->ResizeTarget(&target);
    if (SUCCEEDED(result)) {
      std::unique_lock lock(frame_mutex);
      fullscreen.RefreshRate = value->RefreshRate;
      fullscreen.ScanlineOrdering = value->ScanlineOrdering;
      fullscreen.Scaling = value->Scaling;
    }
    return result;
  }
  HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID name, UINT size, const void* data) override { return physical->SetPrivateData(name, size, data); }
  HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID name, const IUnknown* value) override { return physical->SetPrivateDataInterface(name, value); }
  HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID name, UINT* size, void* data) override { return physical->GetPrivateData(name, size, data); }
  HRESULT STDMETHODCALLTYPE GetParent(REFIID iid, void** value) override { return physical->GetParent(iid, value); }
  HRESULT STDMETHODCALLTYPE GetFullscreenState(BOOL* enabled, IDXGIOutput** output) override { return physical->GetFullscreenState(enabled, output); }
  HRESULT STDMETHODCALLTYPE GetContainingOutput(IDXGIOutput** value) override { return physical->GetContainingOutput(value); }
  HRESULT STDMETHODCALLTYPE GetFrameStatistics(DXGI_FRAME_STATISTICS* value) override { return physical->GetFrameStatistics(value); }
  HRESULT STDMETHODCALLTYPE GetLastPresentCount(UINT* value) override { return physical->GetLastPresentCount(value); }
  HRESULT STDMETHODCALLTYPE GetFullscreenDesc(DXGI_SWAP_CHAIN_FULLSCREEN_DESC* value) override { return physical->GetFullscreenDesc(value); }
  HRESULT STDMETHODCALLTYPE GetHwnd(HWND* value) override { return physical->GetHwnd(value); }
  HRESULT STDMETHODCALLTYPE GetCoreWindow(REFIID iid, void** value) override { return physical->GetCoreWindow(iid, value); }
  BOOL STDMETHODCALLTYPE IsTemporaryMonoSupported() override { return physical->IsTemporaryMonoSupported(); }
  HRESULT STDMETHODCALLTYPE GetRestrictToOutput(IDXGIOutput** value) override { return physical->GetRestrictToOutput(value); }
  HRESULT STDMETHODCALLTYPE SetBackgroundColor(const DXGI_RGBA* value) override { return physical->SetBackgroundColor(value); }
  HRESULT STDMETHODCALLTYPE GetBackgroundColor(DXGI_RGBA* value) override { return physical->GetBackgroundColor(value); }
  HRESULT STDMETHODCALLTYPE SetRotation(DXGI_MODE_ROTATION value) override { return physical->SetRotation(value); }
  HRESULT STDMETHODCALLTYPE GetRotation(DXGI_MODE_ROTATION* value) override { return physical->GetRotation(value); }
  HRESULT STDMETHODCALLTYPE SetSourceSize(UINT width, UINT height) override { return physical->SetSourceSize(width, height); }
  HRESULT STDMETHODCALLTYPE GetSourceSize(UINT* width, UINT* height) override { return physical->GetSourceSize(width, height); }
  HRESULT STDMETHODCALLTYPE SetMaximumFrameLatency(UINT value) override {
    std::shared_lock lock(frame_mutex);
    if ((description.Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT) == 0) return DXGI_ERROR_INVALID_CALL;
    return physical->SetMaximumFrameLatency(value);
  }
  HRESULT STDMETHODCALLTYPE GetMaximumFrameLatency(UINT* value) override {
    std::shared_lock lock(frame_mutex);
    if ((description.Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT) == 0) return DXGI_ERROR_INVALID_CALL;
    return physical->GetMaximumFrameLatency(value);
  }
  HANDLE STDMETHODCALLTYPE GetFrameLatencyWaitableObject() override {
    std::shared_lock lock(frame_mutex);
    if ((description.Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT) == 0) return nullptr;
    return physical->GetFrameLatencyWaitableObject();
  }
  HRESULT STDMETHODCALLTYPE SetMatrixTransform(const DXGI_MATRIX_3X2_F* value) override { return physical->SetMatrixTransform(value); }
  HRESULT STDMETHODCALLTYPE GetMatrixTransform(DXGI_MATRIX_3X2_F* value) override { return physical->GetMatrixTransform(value); }
  HRESULT STDMETHODCALLTYPE CheckColorSpaceSupport(DXGI_COLOR_SPACE_TYPE space, UINT* flags) override { return physical->CheckColorSpaceSupport(space, flags); }
  HRESULT STDMETHODCALLTYPE SetHDRMetaData(DXGI_HDR_METADATA_TYPE type, UINT size, void* value) override { return physical->SetHDRMetaData(type, size, value); }
};

}  // namespace renodx::addons::dlss5::temporal_backend::dx11_frontend

extern "C" __declspec(dllexport) renodx::addons::dlss5::temporal_backend::WindowResult NexusTemporalCreateFrontendDx11(
    const renodx::addons::dlss5::temporal_backend::CreateFrontendDx11* information,
    void** owner, IDXGISwapChain4** output) noexcept {
  using namespace renodx::addons::dlss5::temporal_backend;
  if (information == nullptr || owner == nullptr || output == nullptr || information->abi_version != WINDOW_ABI_VERSION
      || information->application_device == nullptr || information->bridge_device == nullptr
      || information->window.queue == nullptr || information->window.description == nullptr
      || information->window.window == nullptr || information->window.factory == nullptr
      || information->window.library_path == nullptr) return WindowResult::INVALID_INPUT;
  *owner = nullptr;
  *output = nullptr;
  try {
    auto frontend = std::make_unique<dx11_frontend::Frontend>(*information);
    if (FAILED(frontend->initialization)) return WindowResult::FAILED;
    *output = frontend.release();
    *owner = *output;
    return WindowResult::READY;
  } catch (...) {
    return WindowResult::FAILED;
  }
}

extern "C" __declspec(dllexport) void NexusTemporalConfigureFrontendDx11(void* owner,
                                                                         const renodx::addons::dlss5::temporal_backend::Dx11Callbacks* callbacks) noexcept {
  if (owner == nullptr || callbacks == nullptr) return;
  static_cast<renodx::addons::dlss5::temporal_backend::dx11_frontend::Frontend*>(owner)->ConfigureCallbacks(*callbacks);
}

extern "C" __declspec(dllexport) void NexusTemporalClearFrontendDx11Callbacks(void* owner) noexcept {
  if (owner == nullptr) return;
  static_cast<renodx::addons::dlss5::temporal_backend::dx11_frontend::Frontend*>(owner)->ConfigureCallbacks({});
}

extern "C" __declspec(dllexport) void NexusTemporalClearAllFrontendsDx11(const void* expected_context) noexcept {
  using namespace renodx::addons::dlss5::temporal_backend::dx11_frontend;
  std::shared_lock lock(frontends_mutex);
  for (const auto& [frontend, registration] : frontends) {
    registration->Replace({}, expected_context);
  }
}

extern "C" __declspec(dllexport) uint32_t NexusTemporalActiveFrontendsDx11() noexcept {
  using namespace renodx::addons::dlss5::temporal_backend::dx11_frontend;
  std::shared_lock lock(frontends_mutex);
  return static_cast<uint32_t>(frontends.size());
}

extern "C" __declspec(dllexport) bool NexusTemporalOwnsFrontendDx11(const IDXGISwapChain4* frontend) noexcept {
  using namespace renodx::addons::dlss5::temporal_backend::dx11_frontend;
  std::shared_lock lock(frontends_mutex);
  return frontends.contains(frontend);
}

extern "C" __declspec(dllexport) bool NexusTemporalCapturePreEffectsFrontendDx11(IDXGISwapChain4* frontend) noexcept {
  using namespace renodx::addons::dlss5::temporal_backend::dx11_frontend;
  try {
    if (!NexusTemporalOwnsFrontendDx11(frontend)) return false;
    return static_cast<Frontend*>(frontend)->CapturePreEffects();
  } catch (...) {
    return false;
  }
}
