/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <d3d11_1.h>
#include <detours.h>
#include <intrin.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <utility>

#include "../../utils/directx.hpp"
#include "temporal_client.hpp"

namespace renodx::addons::dlss5::host_gui_dx11 {
using Microsoft::WRL::ComPtr;

struct Objects {
  ComPtr<ID3D11Device> device;
  D3D11_TEXTURE2D_DESC size{};
  ComPtr<ID3DDeviceContextState> context_state;
  ComPtr<ID3D11Texture2D> layer;
  ComPtr<ID3D11RenderTargetView> target;
  ComPtr<ID3D11ShaderResourceView> view;
  ComPtr<ID3D11VertexShader> vertex;
  ComPtr<ID3D11PixelShader> pixel;
  ComPtr<ID3D11BlendState> blend;
  ComPtr<ID3D11RasterizerState> raster;

  bool Initialize(ID3D11Device* native, const D3D11_TEXTURE2D_DESC& description,
                  const temporal_backend::Shader& vs, const temporal_backend::Shader& ps) {
    device = native;
    size = description;
    ComPtr<ID3D11Device1> device1;
    const auto level = native->GetFeatureLevel();
    if (FAILED(device.As(&device1))
        || FAILED(device1->CreateDeviceContextState(0, &level, 1, D3D11_SDK_VERSION,
                                                    __uuidof(ID3D11Device), nullptr, &context_state))) return false;
    auto layer_description = size;
    layer_description.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    layer_description.Usage = D3D11_USAGE_DEFAULT;
    layer_description.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    layer_description.CPUAccessFlags = 0;
    layer_description.MiscFlags = 0;
    const D3D11_BLEND_DESC blend_description{
        .RenderTarget = {{.BlendEnable = TRUE,
                          .SrcBlend = D3D11_BLEND_ONE,
                          .DestBlend = D3D11_BLEND_INV_SRC_ALPHA,
                          .BlendOp = D3D11_BLEND_OP_ADD,
                          .SrcBlendAlpha = D3D11_BLEND_ONE,
                          .DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA,
                          .BlendOpAlpha = D3D11_BLEND_OP_ADD,
                          .RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL}}};
    const D3D11_RASTERIZER_DESC raster_description{
        .FillMode = D3D11_FILL_SOLID, .CullMode = D3D11_CULL_NONE, .DepthClipEnable = TRUE};
    return SUCCEEDED(device->CreateTexture2D(&layer_description, nullptr, &layer))
           && SUCCEEDED(device->CreateRenderTargetView(layer.Get(), nullptr, &target))
           && SUCCEEDED(device->CreateShaderResourceView(layer.Get(), nullptr, &view))
           && SUCCEEDED(device->CreateVertexShader(vs.data, vs.size, nullptr, &vertex))
           && SUCCEEDED(device->CreatePixelShader(ps.data, ps.size, nullptr, &pixel))
           && SUCCEEDED(device->CreateBlendState(&blend_description, &blend))
           && SUCCEEDED(device->CreateRasterizerState(&raster_description, &raster));
  }
};
struct LayerLoan {
  std::shared_ptr<temporal_backend::client::Module> module;
  IDXGISwapChain4* frontend = nullptr;
  uint64_t cookie = 0;
  ComPtr<ID3D11Texture2D> layer;
  ComPtr<ID3D11RenderTargetView> target;
  ComPtr<ID3D11ShaderResourceView> view;

  LayerLoan() = default;
  LayerLoan(const std::shared_ptr<temporal_backend::client::Module>& owner, IDXGISwapChain4* frontend,
            const temporal_backend::HostGuiLayerDx11& loan) noexcept
      : module(owner), frontend(frontend), cookie(loan.cookie) {
    layer.Attach(loan.layer);
    target.Attach(loan.target);
    view.Attach(loan.view);
  }
  LayerLoan(const LayerLoan&) = delete;
  LayerLoan& operator=(const LayerLoan&) = delete;
  LayerLoan(LayerLoan&& other) noexcept { *this = std::move(other); }
  LayerLoan& operator=(LayerLoan&& other) noexcept {
    if (this != &other) {
      Release(false);
      module = std::move(other.module);
      frontend = std::exchange(other.frontend, nullptr);
      cookie = std::exchange(other.cookie, 0);
      layer = std::move(other.layer);
      target = std::move(other.target);
      view = std::move(other.view);
    }
    return *this;
  }
  ~LayerLoan() { Release(false); }

  explicit operator bool() const noexcept {
    return cookie != 0 && layer != nullptr && target != nullptr && view != nullptr;
  }

  bool Release(bool completed) noexcept {
    const auto released_cookie = std::exchange(cookie, 0);
    return released_cookie != 0 && module != nullptr && module->release_host_gui_layer11 != nullptr
        && module->release_host_gui_layer11(frontend, released_cookie, completed);
  }
};

struct Attempt {
  reshade::api::effect_runtime* runtime = nullptr;
  HMODULE host = nullptr;
  reshade::api::color_space color_space = reshade::api::color_space::unknown;
  std::shared_ptr<temporal_backend::client::Module> module;
  IDXGISwapChain4* frontend = nullptr;
  ImDrawList* background = nullptr;
  ComPtr<ID3D11DeviceContext1> context;
  std::shared_ptr<Objects> objects;
  ComPtr<ID3D11Texture2D> scene;
  ComPtr<ID3D11RenderTargetView> destination;
  LayerLoan loan;
  temporal_backend::Shader vertex, pixel;
};

using SetTargets = void(STDMETHODCALLTYPE*)(
    ID3D11DeviceContext*, UINT, ID3D11RenderTargetView* const*, ID3D11DepthStencilView*);
static std::mutex gui_mutex;
static std::map<reshade::api::effect_runtime*, std::shared_ptr<Objects>> objects_by_runtime;
static SetTargets original_set_targets = nullptr;
static void* set_targets_entry = nullptr;
// The host builds, submits and closes this specific GUI recording on one
// immediate-context call stack. A different runtime or thread cannot own it.
static thread_local Attempt attempt;
#if defined(NR_NEXUS_DEV_CONTROL)
inline std::atomic_bool force_private_layer{false};
inline std::atomic<uint64_t> direct_layer_draws{0}, private_layer_draws{0};
inline std::atomic<uint64_t> direct_layer_captures{0}, direct_layer_composites{0};
#endif

inline void Finish(bool host_closed) noexcept {
  auto frame = std::exchange(attempt, {});
  if (frame.destination == nullptr) return;
  const auto& objects = *frame.objects;
  auto* context = frame.context.Get();
  bool captured = false;
  if (host_closed) {
    if (frame.loan) {
      captured = frame.module->capture_borrowed_host_gui11(
          frame.frontend, frame.scene.Get(), frame.loan.layer.Get(),
          +[](IUnknown* device) noexcept -> const void* { return renodx::utils::directx::NativeIdentity(device); },
          frame.loan.cookie);
#if defined(NR_NEXUS_DEV_CONTROL)
      if (captured) direct_layer_captures.fetch_add(1, std::memory_order_relaxed);
#endif
    } else if (frame.module->capture_host_gui_with_device_identity11 != nullptr) {
      frame.module->capture_host_gui_with_device_identity11(
          frame.frontend, frame.scene.Get(), objects.layer.Get(),
          +[](IUnknown* device) noexcept -> const void* { return renodx::utils::directx::NativeIdentity(device); });
    } else {
      frame.module->capture_host_gui11(frame.frontend, frame.scene.Get(), objects.layer.Get());
    }
  }

  if (frame.loan && !host_closed) {
    // If the host bypassed the closing hook, do not restore our loan as
    // an active writer in the saved state. Preserve all other bound targets.
    ID3D11RenderTargetView* targets[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
    ComPtr<ID3D11DepthStencilView> depth;
    context->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, targets, &depth);
    bool changed = false;
    UINT count = 0;
    for (UINT i = 0; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i) {
      if (targets[i] == frame.loan.target.Get()) {
        targets[i]->Release();
        targets[i] = nullptr;
        changed = true;
      }
      if (targets[i] != nullptr) count = i + 1;
    }
    if (changed) {
      context->OMSetRenderTargetsAndUnorderedAccessViews(count, targets, depth.Get(),
          count, D3D11_KEEP_UNORDERED_ACCESS_VIEWS, nullptr, nullptr);
    }
    for (auto* target : targets) {
      if (target != nullptr) target->Release();
    }
  }

  ComPtr<ID3DDeviceContextState> previous;
  context->SwapDeviceContextState(objects.context_state.Get(), &previous);
  auto* view = frame.destination.Get();
  context->OMSetRenderTargets(1, &view, nullptr);
  const D3D11_VIEWPORT viewport{0, 0, static_cast<float>(objects.size.Width), static_cast<float>(objects.size.Height), 0, 1};
  context->RSSetViewports(1, &viewport);
  context->RSSetState(objects.raster.Get());
  context->OMSetBlendState(objects.blend.Get(), nullptr, ~0u);
  context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  context->VSSetShader(objects.vertex.Get(), nullptr, 0);
  context->PSSetShader(objects.pixel.Get(), nullptr, 0);
  auto* layer = (frame.loan ? frame.loan.view.Get() : objects.view.Get());
  context->PSSetShaderResources(0, 1, &layer);
#if defined(NR_NEXUS_DEV_CONTROL)
  const auto mark_composite = host_closed ? frame.module->mark_host_gui_composite11 : nullptr;
  if (mark_composite != nullptr) mark_composite(frame.frontend, context, true);
#endif
  context->Draw(3, 0);
#if defined(NR_NEXUS_DEV_CONTROL)
  if (mark_composite != nullptr) mark_composite(frame.frontend, context, false);
#endif
  ID3D11ShaderResourceView* no_layer = nullptr;
  context->PSSetShaderResources(0, 1, &no_layer);
  context->OMSetRenderTargets(0, nullptr, nullptr);
  context->SwapDeviceContextState(previous.Get(), nullptr);
  // The shared layer is still our input during the composite. Publish its
  // writer only after the final read has been recorded and unbound.
  if (frame.loan) {
    const bool published = frame.loan.Release(host_closed && captured);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (published && host_closed && captured) direct_layer_composites.fetch_add(1, std::memory_order_relaxed);
#else
    (void)published;
#endif
  }
}

static void STDMETHODCALLTYPE CloseTargets(ID3D11DeviceContext* context, UINT count,
                                            ID3D11RenderTargetView* const* targets, ID3D11DepthStencilView* depth) {
  if (count == 0 && targets == nullptr && depth == nullptr && attempt.destination != nullptr
      && static_cast<ID3D11DeviceContext*>(attempt.context.Get()) == context) {
    HMODULE caller = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                          static_cast<LPCWSTR>(_ReturnAddress()), &caller)
        && caller == attempt.host) {
      ComPtr<ID3D11RenderTargetView> current;
      context->OMGetRenderTargets(1, &current, nullptr);
      auto* selected_target = (attempt.loan ? attempt.loan.target.Get() : attempt.objects->target.Get());
      if (current.Get() == selected_target) {
        original_set_targets(context, count, targets, depth);
        Finish(true);
        return;
      }
    }
  }
  original_set_targets(context, count, targets, depth);
}

static void Begin(const ImDrawList* list, const ImDrawCmd* command) noexcept {
  try {
    if (list != attempt.background || command->UserCallbackData != attempt.runtime || attempt.destination != nullptr) return;
    auto color_space = attempt.color_space;
    if (attempt.module->observe_host_gui11 != nullptr) {
      DXGI_COLOR_SPACE_TYPE actual = DXGI_COLOR_SPACE_CUSTOM;
      if (!attempt.module->observe_host_gui11(attempt.frontend, &actual)) return;
      switch (actual) {
        case DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020: color_space = reshade::api::color_space::hdr10_pq; break;
        case DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709:    color_space = reshade::api::color_space::scrgb; break;
        case DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709:    color_space = reshade::api::color_space::srgb; break;
        default: return;
      }
    }
    if (attempt.context == nullptr) return;
    for (const auto& draw : list->CmdBuffer) {
      if (draw.ElemCount == 0 && draw.UserCallback == nullptr) continue;
      if (draw.UserCallback != &Begin) return;
      break;
    }
    auto* context = attempt.context.Get();
    ID3D11RenderTargetView* views[2]{};
    ComPtr<ID3D11DepthStencilView> depth;
    context->OMGetRenderTargets(2, views, &depth);
    ComPtr<ID3D11RenderTargetView> actual, second;
    actual.Attach(views[0]);
    second.Attach(views[1]);
    if (actual == nullptr || second != nullptr || depth != nullptr) return;
    D3D11_RENDER_TARGET_VIEW_DESC target{};
    actual->GetDesc(&target);
    ComPtr<ID3D11Resource> resource;
    actual->GetResource(&resource);
    ComPtr<ID3D11Texture2D> scene;
    if (FAILED(resource.As(&scene)) || target.ViewDimension != D3D11_RTV_DIMENSION_TEXTURE2D
        || target.Texture2D.MipSlice != 0
        || reinterpret_cast<uintptr_t>(scene.Get()) != attempt.runtime->get_current_back_buffer().handle) return;
    D3D11_TEXTURE2D_DESC size{};
    scene->GetDesc(&size);
    // The frontend defaults to SDR; require the host to report it independently
    // before treating a dual-use RGB10 buffer as SDR.
    if (target.Format == DXGI_FORMAT_R10G10B10A2_UNORM
        && color_space == reshade::api::color_space::srgb
        && attempt.color_space != reshade::api::color_space::srgb) return;
    const bool known_domain = (target.Format == DXGI_FORMAT_R16G16B16A16_FLOAT
                               && color_space == reshade::api::color_space::scrgb)
                              || (target.Format == DXGI_FORMAT_R10G10B10A2_UNORM
                                  && color_space == reshade::api::color_space::hdr10_pq)
                              || ((target.Format == DXGI_FORMAT_R8G8B8A8_UNORM
                                   || target.Format == DXGI_FORMAT_B8G8R8A8_UNORM
                                   || target.Format == DXGI_FORMAT_R10G10B10A2_UNORM)
                                  && color_space == reshade::api::color_space::srgb);
    if (!known_domain || size.Format != target.Format || size.ArraySize != 1
        || size.MipLevels != 1 || size.SampleDesc.Count != 1) return;

    ComPtr<ID3D11Device> device, texture_owner;
    context->GetDevice(&device);
    scene->GetDevice(&texture_owner);
    // Creating a texture through the host can make the driver's texture
    // vtable return a ReShade device proxy, unlike the native context.
    if (device == nullptr || texture_owner == nullptr
        || (device.Get() != texture_owner.Get()
            && !renodx::utils::directx::SameNativeObject(device.Get(), texture_owner.Get()))) return;
    auto& selected = attempt.objects;
    {
      std::unique_lock lock(gui_mutex);
      const auto found = objects_by_runtime.find(attempt.runtime);
      if (found != objects_by_runtime.end()) {
        const auto& current = found->second;
        if (current->device.Get() == device.Get() && current->size.Width == size.Width
            && current->size.Height == size.Height && current->size.Format == size.Format) {
          selected = current;
        }
      }
    }
    if (selected == nullptr) {
      auto candidate = std::make_shared<Objects>();
      if (!candidate->Initialize(device.Get(), size, attempt.vertex, attempt.pixel)) return;
      std::unique_lock lock(gui_mutex);
      objects_by_runtime.insert_or_assign(attempt.runtime, candidate);
      selected = std::move(candidate);
    }
    if (attempt.module->observe_host_gui11 != nullptr
        && attempt.module->acquire_host_gui_layer11 != nullptr
        && attempt.module->capture_borrowed_host_gui11 != nullptr
        && attempt.module->release_host_gui_layer11 != nullptr
#if defined(NR_NEXUS_DEV_CONTROL)
        && !force_private_layer.load(std::memory_order_relaxed)
#endif
    ) {
      temporal_backend::HostGuiLayerDx11 loan;
      if (attempt.module->acquire_host_gui_layer11(attempt.frontend, scene.Get(), &loan)) {
        attempt.loan = LayerLoan(attempt.module, attempt.frontend, loan);
        if (!attempt.loan) {
          attempt.loan = {};
        }
      }
    }
    attempt.scene = std::move(scene);
    attempt.destination = std::move(actual);
    const float clear[4]{};
    auto* layer = (attempt.loan ? attempt.loan.target.Get() : selected->target.Get());
    context->ClearRenderTargetView(layer, clear);
    context->OMSetRenderTargets(1, &layer, nullptr);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (attempt.loan) {
      direct_layer_draws.fetch_add(1, std::memory_order_relaxed);
    } else {
      private_layer_draws.fetch_add(1, std::memory_order_relaxed);
    }
#endif
  } catch (...) {
    // No host color is redirected before all objects have been admitted.
    if (attempt.destination == nullptr) {
      attempt.loan = {};
    }
  }
}

inline void Overlay(reshade::api::effect_runtime* runtime, IDXGISwapChain4* frontend,
                    const std::shared_ptr<temporal_backend::client::Module>& module,
                    ID3D11Device* device, HMODULE host, reshade::api::color_space color_space,
                    const temporal_backend::Shader& vs, const temporal_backend::Shader& ps) {
  if (attempt.destination != nullptr || frontend == nullptr || host == nullptr
      || module == nullptr || (module->capture_host_gui11 == nullptr
                               && module->capture_host_gui_with_device_identity11 == nullptr)) return;
  ComPtr<ID3D11DeviceContext1> context;
  if (device != nullptr) {
    ComPtr<ID3D11DeviceContext> immediate;
    device->GetImmediateContext(&immediate);
    if (immediate != nullptr && SUCCEEDED(immediate.As(&context))) {
      auto* entry = (*reinterpret_cast<void***>(immediate.Get()))[33];  // ID3D11DeviceContext::OMSetRenderTargets.
      std::unique_lock lock(gui_mutex);
      if (set_targets_entry == nullptr && DetourTransactionBegin() == NO_ERROR) {
        original_set_targets = reinterpret_cast<SetTargets>(entry);
        if (DetourUpdateThread(GetCurrentThread()) != NO_ERROR
            || DetourAttach(&original_set_targets, &CloseTargets) != NO_ERROR) {
          DetourTransactionAbort();
        } else if (DetourTransactionCommit() == NO_ERROR) {
          set_targets_entry = entry;
        }
      }
      if (set_targets_entry != entry) context.Reset();
    }
  }
  if (context == nullptr && module->observe_host_gui11 == nullptr) return;
  attempt = {.runtime = runtime, .host = host, .color_space = color_space, .module = module, .frontend = frontend,
             .background = ImGui::GetBackgroundDrawList(), .context = std::move(context),
             .vertex = vs, .pixel = ps};
  attempt.background->AddCallback(&Begin, runtime);
  auto& commands = attempt.background->CmdBuffer;
  const auto callback = std::find_if(commands.begin(), commands.end(), [runtime](const ImDrawCmd& command) {
    return command.UserCallback == &Begin && command.UserCallbackData == runtime;
  });
  if (callback != commands.end()) {
    // This public background list is rendered first. Begin also has to precede
    // any peer draws already recorded there. Rotating only our zero-index
    // callback preserves every prior GUI draw's order and vertex/index offsets.
    std::rotate(commands.begin(), callback, callback + 1);
  }
}

inline void AfterPresent(reshade::api::effect_runtime* runtime) noexcept {
  // Preserve the user's B even if an unforeseen renderer sequence bypasses
  // our closing boundary. Late fallback cannot authorize isolated FI input.
  if (attempt.runtime == runtime) Finish(false);
}

inline void Forget(reshade::api::effect_runtime* runtime) noexcept {
  AfterPresent(runtime);
  std::unique_lock lock(gui_mutex);
  objects_by_runtime.erase(runtime);
}
}  // namespace renodx::addons::dlss5::host_gui_dx11
