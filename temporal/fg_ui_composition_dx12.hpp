/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <array>
#include <climits>
#include <cstdint>
#include <limits>
#include <span>
#include <cstddef>
#include <utility>

namespace renodx::addons::dlss5::temporal_backend::fg_ui_composition {
using Microsoft::WRL::ComPtr;

enum class Result : uint8_t { READY,
                              RECORDED,
                              UNCHANGED,
                              BUSY,
                              INVALID_INPUT,
                              UNSUPPORTED,
                              FAILED };
enum class BlendDomain : uint8_t {
  // The producer premultiplied in this same storage/blending domain. This
  // includes linear scRGB and the stock GUI's non-sRGB SDR/PQ output views.
  STORED_VALUES,
  // An sRGB RTV blends in linear light. Its layer must likewise contain
  // linear-premultiplied RGB, or an sRGB encoding of that premultiplied RGB.
  LINEAR_SRGB
};
enum class Rejection : uint8_t {
  NONE,
  ARGUMENTS,
  BINDING_BUSY,
  BLEND_DOMAIN,
  DEVICE_IDENTITY,
  SURFACE_LAYOUT,
  SHADER_LOAD,
  SRV_HEAP,
  RTV_HEAP,
};
struct Status {
  Result result = Result::FAILED;
  HRESULT hresult = E_FAIL;
  Rejection rejection = Rejection::NONE;
};

struct Rect {
  uint32_t x = 0, y = 0, width = 0, height = 0;
};

// The owning presenter selects the layer valid at the generated image's own
// time. No UI is inferred from already-composited colors, and no UI callbacks
// or frame identity are advanced here.
// A diagnostic image is smaller than the physical output. The normal UI
// compositor remains unscaled; the optional presentation-only mapping
// selects its own pixel shader and the already-drawn UI rectangle.
struct PreviewMapping {
  float opacity = 1.f;
  uint32_t encoding = 0;
  std::array<float, 4> preserve{};
};

struct Frame {
  ID3D12GraphicsCommandList* commands = nullptr;
  ID3D12Resource* destination = nullptr;
  D3D12_RESOURCE_STATES destination_state = D3D12_RESOURCE_STATE_PRESENT;
  ID3D12Resource* layer = nullptr;
  D3D12_RESOURCE_STATES layer_state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
  DXGI_FORMAT layer_view_format = DXGI_FORMAT_UNKNOWN;
  Rect destination_rect;
  uint32_t layer_x = 0, layer_y = 0;
  BlendDomain domain = BlendDomain::STORED_VALUES;
  const PreviewMapping* preview = nullptr;
};

// One of these belongs to each real presenter recording/slot, not to a global
// stream. Keep it alive while the recording can execute or its GPU read is
// outstanding. The owner serializes access and proves its completion boundary.
struct Binding {
  ComPtr<ID3D12DescriptorHeap> shader_views, render_targets;
  const ID3D12Device* prepared_owner = nullptr;
  const ID3D12Resource* prepared_layer = nullptr;
  ComPtr<ID3D12Resource> destination, layer;
  ComPtr<ID3D12PipelineState> pipeline;
  ComPtr<ID3D12RootSignature> root;
  ComPtr<ID3D12Fence> completion;
  uint64_t completion_value = 0;
  bool recorded = false, submitted = false;

  Binding() = default;
  Binding(const Binding&) = delete;
  Binding& operator=(const Binding&) = delete;
  Binding(Binding&&) noexcept = default;
  Binding& operator=(Binding&&) noexcept = default;

  bool CommitSubmitted(ID3D12Fence* fence = nullptr, uint64_t value = 0) noexcept {
    if (!recorded || submitted || (fence == nullptr) != (value == 0)) return false;
    completion = fence;
    completion_value = value;
    submitted = true;
    return true;
  }

  // A null fence is only for an SDK owner that has independently completed
  // this exact output slot. It is not permission to retire on CPU return.
  bool RetireCompleted() noexcept {
    if (!recorded || !submitted) return false;
    if (completion != nullptr) {
      const auto done = completion->GetCompletedValue();
      if (done == std::numeric_limits<uint64_t>::max() || done < completion_value) return false;
    }
    destination.Reset();
    layer.Reset();
    pipeline.Reset();
    root.Reset();
    completion.Reset();
    completion_value = 0;
    recorded = submitted = false;
    return true;
  }

  // The caller must first reset/discard the unsubmitted command recording.
  bool DiscardRecording() noexcept {
    if (!recorded || submitted) return false;
    destination.Reset();
    layer.Reset();
    pipeline.Reset();
    root.Reset();
    recorded = false;
    return true;
  }
};

inline DXGI_FORMAT FormatFamily(DXGI_FORMAT format) noexcept {
  switch (format) {
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:   return DXGI_FORMAT_R8G8B8A8_TYPELESS;
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:   return DXGI_FORMAT_B8G8R8A8_TYPELESS;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS:
    case DXGI_FORMAT_R10G10B10A2_UNORM:     return DXGI_FORMAT_R10G10B10A2_TYPELESS;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS:
    case DXGI_FORMAT_R16G16B16A16_FLOAT:    return DXGI_FORMAT_R16G16B16A16_TYPELESS;
    case DXGI_FORMAT_R32G32B32A32_TYPELESS:
    case DXGI_FORMAT_R32G32B32A32_FLOAT:    return DXGI_FORMAT_R32G32B32A32_TYPELESS;
    default:                                return DXGI_FORMAT_UNKNOWN;
  }
}

class Compositor {
  ComPtr<ID3D12Device> device_;
  ComPtr<ID3D12RootSignature> root_;
  ComPtr<ID3D12PipelineState> pipeline_;
  DXGI_FORMAT target_format_ = DXGI_FORMAT_UNKNOWN;
  bool scaled_preview_ = false;

 public:
  // Compile/create once outside application render/queue locks. This object
  // owns no queue and neither submits work nor waits for the GPU.
  Status Initialize(ID3D12Device* device, DXGI_FORMAT target_format,
                    std::span<const std::byte> preview_shader = {}) {
    if (device == nullptr || FormatFamily(target_format) == DXGI_FORMAT_UNKNOWN
        || FormatFamily(target_format) == target_format) {
      return {.result = Result::INVALID_INPUT, .hresult = E_INVALIDARG};
    }
    if (device_ != nullptr) return {.result = Result::BUSY, .hresult = E_UNEXPECTED};
    D3D12_FEATURE_DATA_FORMAT_SUPPORT support{.Format = target_format};
    auto result = device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof(support));
    const auto required = D3D12_FORMAT_SUPPORT1_RENDER_TARGET | D3D12_FORMAT_SUPPORT1_BLENDABLE;
    if (FAILED(result) || (support.Support1 & required) != required) {
      return {.result = Result::UNSUPPORTED, .hresult = (FAILED(result) ? result : DXGI_ERROR_UNSUPPORTED)};
    }
    constexpr char shader[] = R"(
Texture2D<float4> gui_layer : register(t0);
cbuffer Mapping : register(b0) { int2 destination_origin; int2 layer_origin; };
float4 VS(uint index : SV_VertexID) : SV_Position {
  return float4(float2((index << 1) & 2, index & 2) * float2(2, -2) + float2(-1, 1), 0, 1);
}
float4 PS(float4 position : SV_Position) : SV_Target {
  return gui_layer.Load(int3(int2(position.xy) - destination_origin + layer_origin, 0));
}
)";
    ComPtr<ID3DBlob> vertex, pixel, signature;
    result = D3DCompile(shader, sizeof(shader) - 1, nullptr, nullptr, nullptr, "VS", "vs_5_0",
                        D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &vertex, nullptr);
    if (FAILED(result)) return {.hresult = result};
    if (preview_shader.empty()) {
      result = D3DCompile(shader, sizeof(shader) - 1, nullptr, nullptr, nullptr, "PS", "ps_5_0",
                          D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &pixel, nullptr);
      if (FAILED(result)) return {.hresult = result};
    }
    const D3D12_DESCRIPTOR_RANGE range{.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV, .NumDescriptors = 1};
    const std::array parameters{
        D3D12_ROOT_PARAMETER{.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE,
                             .DescriptorTable = {1, &range},
                             .ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL},
        D3D12_ROOT_PARAMETER{.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS,
                             .Constants = {.ShaderRegister = 0, .Num32BitValues = preview_shader.empty() ? 4u : 8u},
                             .ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL}};
    const D3D12_ROOT_SIGNATURE_DESC description{.NumParameters = static_cast<UINT>(parameters.size()),
                                                .pParameters = parameters.data()};
    result = D3D12SerializeRootSignature(&description, D3D_ROOT_SIGNATURE_VERSION_1, &signature, nullptr);
    if (FAILED(result)) return {.hresult = result};
    ComPtr<ID3D12RootSignature> root;
    result = device->CreateRootSignature(0, signature->GetBufferPointer(), signature->GetBufferSize(),
                                         IID_PPV_ARGS(&root));
    if (FAILED(result)) return {.hresult = result};
    D3D12_GRAPHICS_PIPELINE_STATE_DESC pipeline{};
    pipeline.pRootSignature = root.Get();
    pipeline.VS = {vertex->GetBufferPointer(), vertex->GetBufferSize()};
    pipeline.PS = preview_shader.empty() ? D3D12_SHADER_BYTECODE{pixel->GetBufferPointer(), pixel->GetBufferSize()}
                                         : D3D12_SHADER_BYTECODE{preview_shader.data(), preview_shader.size()};
    pipeline.BlendState.RenderTarget[0] = {
        .BlendEnable = TRUE,
        .SrcBlend = D3D12_BLEND_ONE,
        .DestBlend = D3D12_BLEND_INV_SRC_ALPHA,
        .BlendOp = D3D12_BLEND_OP_ADD,
        .SrcBlendAlpha = D3D12_BLEND_ZERO,
        .DestBlendAlpha = D3D12_BLEND_ONE,
        .BlendOpAlpha = D3D12_BLEND_OP_ADD,
        .LogicOp = D3D12_LOGIC_OP_NOOP,
        .RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_RED | D3D12_COLOR_WRITE_ENABLE_GREEN | D3D12_COLOR_WRITE_ENABLE_BLUE};
    pipeline.SampleMask = UINT_MAX;
    pipeline.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    pipeline.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    pipeline.RasterizerState.DepthClipEnable = TRUE;
    pipeline.DepthStencilState.DepthEnable = FALSE;
    pipeline.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
    pipeline.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    pipeline.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pipeline.NumRenderTargets = 1;
    pipeline.RTVFormats[0] = target_format;
    pipeline.SampleDesc = {1, 0};
    ComPtr<ID3D12PipelineState> state;
    result = device->CreateGraphicsPipelineState(&pipeline, IID_PPV_ARGS(&state));
    if (FAILED(result)) return {.hresult = result};
    device_ = device;
    root_ = std::move(root);
    pipeline_ = std::move(state);
    target_format_ = target_format;
    scaled_preview_ = !preview_shader.empty();
    return {.result = Result::READY, .hresult = S_OK};
  }

  // A slot owner can reserve the two fallible heap allocations before it
  // schedules interpolation. This does not certify the eventual SDK output
  // resource, occupy the recording, submit anything, or retire earlier use.
  Status PrepareOwnedFfxDescriptors(Binding* binding, const ID3D12Resource* owned_layer) {
    if (owned_layer == nullptr) {
      return {.result = Result::INVALID_INPUT, .hresult = E_INVALIDARG, .rejection = Rejection::ARGUMENTS};
    }
    if (device_ == nullptr || binding == nullptr) {
      return {.result = Result::INVALID_INPUT, .hresult = E_INVALIDARG, .rejection = Rejection::ARGUMENTS};
    }
    if (binding->recorded) {
      return {.result = Result::BUSY, .hresult = DXGI_ERROR_WAS_STILL_DRAWING, .rejection = Rejection::BINDING_BUSY};
    }
    ComPtr<IUnknown> identity;
    if (const auto hr = device_.As(&identity); FAILED(hr)) {
      return {.hresult = hr, .rejection = Rejection::DEVICE_IDENTITY};
    }
    for (auto* heap : {binding->shader_views.Get(), binding->render_targets.Get()}) {
      if (heap == nullptr) continue;
      ComPtr<IUnknown> owner;
      const auto hr = heap->GetDevice(IID_PPV_ARGS(&owner));
      if (FAILED(hr) || owner.Get() != identity.Get()) {
        return {.result = Result::INVALID_INPUT, .hresult = (FAILED(hr) ? hr : E_INVALIDARG),
                .rejection = Rejection::DEVICE_IDENTITY};
      }
    }
    if (binding->shader_views == nullptr) {
      const D3D12_DESCRIPTOR_HEAP_DESC descriptors{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
                                                   .NumDescriptors = 1,
                                                   .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
      const auto hr = device_->CreateDescriptorHeap(&descriptors, IID_PPV_ARGS(&binding->shader_views));
      if (FAILED(hr)) return {.hresult = hr, .rejection = Rejection::SRV_HEAP};
    }
    if (binding->render_targets == nullptr) {
      const D3D12_DESCRIPTOR_HEAP_DESC targets{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV, .NumDescriptors = 1};
      const auto hr = device_->CreateDescriptorHeap(&targets, IID_PPV_ARGS(&binding->render_targets));
      if (FAILED(hr)) return {.hresult = hr, .rejection = Rejection::RTV_HEAP};
    }
    binding->prepared_owner = device_.Get();
    binding->prepared_layer = owned_layer;
    return {.result = Result::READY, .hresult = S_OK};
  }

  // This is a presenter's private command recording. It must be outside an
  // active render pass, with predication disabled; rebind graphics state for
  // any subsequent work. Destination/layer resource states are restored.
  // FFX supplies its own callback list and destination on the registered
  // window device. The layer and per-slot descriptors were created on that
  // same device by the owner before admitting this source. Do not query
  // resource/heap device identity again under the SDK presentation callback:
  // host GetDevice can hold the ReShade adapter lock while entering D3D12.
  Status RecordGeneratedForOwnedFfx(const Frame& frame, const void* callback_device, Binding* binding) {
    if (frame.layer == nullptr) return {.result = Result::UNCHANGED, .hresult = S_FALSE};
    if (device_ == nullptr || binding == nullptr || frame.commands == nullptr || frame.destination == nullptr
        || frame.destination == frame.layer || frame.commands->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT) {
      return {.result = Result::INVALID_INPUT, .hresult = E_INVALIDARG, .rejection = Rejection::ARGUMENTS};
    }
    if (binding->recorded) {
      return {.result = Result::BUSY, .hresult = DXGI_ERROR_WAS_STILL_DRAWING, .rejection = Rejection::BINDING_BUSY};
    }
    const auto is_srgb = [](DXGI_FORMAT format) {
      return format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    };
    if ((frame.domain == BlendDomain::LINEAR_SRGB) != is_srgb(target_format_)) {
      return {.result = Result::INVALID_INPUT, .hresult = E_INVALIDARG, .rejection = Rejection::BLEND_DOMAIN};
    }
    if (callback_device != device_.Get() || binding->prepared_owner != device_.Get()
        || binding->prepared_layer != frame.layer || binding->shader_views == nullptr || binding->render_targets == nullptr) {
      return {.result = Result::INVALID_INPUT, .hresult = E_INVALIDARG, .rejection = Rejection::DEVICE_IDENTITY};
    }
    ComPtr<IUnknown> target_identity, layer_identity;
    if (FAILED(frame.destination->QueryInterface(IID_PPV_ARGS(&target_identity)))
        || FAILED(frame.layer->QueryInterface(IID_PPV_ARGS(&layer_identity)))
        || target_identity == layer_identity) {
      return {.result = Result::INVALID_INPUT, .hresult = E_INVALIDARG, .rejection = Rejection::DEVICE_IDENTITY};
    }
    const auto target = frame.destination->GetDesc();
    const auto source = frame.layer->GetDesc();
    const auto layer_format = (frame.layer_view_format != DXGI_FORMAT_UNKNOWN ? frame.layer_view_format : source.Format);
    const auto& rect = frame.destination_rect;
    const bool scaled = frame.preview != nullptr;
    if (scaled != scaled_preview_) return {.result = Result::INVALID_INPUT, .hresult = E_INVALIDARG, .rejection = Rejection::ARGUMENTS};
    const auto valid_view = [](DXGI_FORMAT resource, DXGI_FORMAT view) {
      return FormatFamily(view) != DXGI_FORMAT_UNKNOWN && FormatFamily(view) != view
             && (view == resource || resource == FormatFamily(view));
    };
    if (target.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || source.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D
        || target.DepthOrArraySize != 1 || source.DepthOrArraySize != 1 || target.MipLevels != 1 || source.MipLevels != 1
        || target.SampleDesc.Count != 1 || source.SampleDesc.Count != 1
        || (target.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) == 0
        || (source.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) != 0
        || !valid_view(target.Format, target_format_) || !valid_view(source.Format, layer_format)
        || (frame.domain != BlendDomain::LINEAR_SRGB && is_srgb(layer_format))
        || rect.width == 0 || rect.height == 0 || target.Width > LONG_MAX || target.Height > LONG_MAX
        || uint64_t{rect.x} + rect.width > target.Width || uint64_t{rect.y} + rect.height > target.Height
        || (!scaled && (uint64_t{frame.layer_x} + rect.width > source.Width || uint64_t{frame.layer_y} + rect.height > source.Height))
        || frame.layer_x > INT_MAX || frame.layer_y > INT_MAX) {
      return {.result = Result::INVALID_INPUT, .hresult = E_INVALIDARG, .rejection = Rejection::SURFACE_LAYOUT};
    }
    D3D12_FEATURE_DATA_FORMAT_SUPPORT support{.Format = layer_format};
    const auto hr = device_->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof(support));
    if (FAILED(hr) || (support.Support1 & D3D12_FORMAT_SUPPORT1_SHADER_LOAD) == 0) {
      return {.result = Result::UNSUPPORTED, .hresult = (FAILED(hr) ? hr : DXGI_ERROR_UNSUPPORTED),
              .rejection = Rejection::SHADER_LOAD};
    }
    const D3D12_SHADER_RESOURCE_VIEW_DESC view{
        .Format = layer_format, .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D, .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING, .Texture2D = {.MipLevels = 1}};
    const D3D12_RENDER_TARGET_VIEW_DESC rtv{.Format = target_format_, .ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D};
    device_->CreateShaderResourceView(frame.layer, &view, binding->shader_views->GetCPUDescriptorHandleForHeapStart());
    device_->CreateRenderTargetView(frame.destination, &rtv, binding->render_targets->GetCPUDescriptorHandleForHeapStart());
    binding->destination = frame.destination;
    binding->layer = frame.layer;
    binding->pipeline = pipeline_;
    binding->root = root_;

    const auto transition = [&](ID3D12Resource* image, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
      if (before == after) return;
      const D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                                           .Transition = {.pResource = image, .Subresource = 0, .StateBefore = before, .StateAfter = after}};
      frame.commands->ResourceBarrier(1, &barrier);
    };
    transition(frame.layer, frame.layer_state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    transition(frame.destination, frame.destination_state, D3D12_RESOURCE_STATE_RENDER_TARGET);
    auto* heap = binding->shader_views.Get();
    frame.commands->SetDescriptorHeaps(1, &heap);
    frame.commands->SetPipelineState(pipeline_.Get());
    frame.commands->SetGraphicsRootSignature(root_.Get());
    frame.commands->SetGraphicsRootDescriptorTable(0, heap->GetGPUDescriptorHandleForHeapStart());
    const std::array<int32_t, 4> origin{static_cast<int32_t>(rect.x), static_cast<int32_t>(rect.y),
                                        static_cast<int32_t>(frame.layer_x), static_cast<int32_t>(frame.layer_y)};
    if (scaled) {
      struct Mapping {
        float width, height, opacity;
        uint32_t encoding;
        std::array<float, 4> preserve;
      } mapping{static_cast<float>(target.Width), static_cast<float>(target.Height),
                frame.preview->opacity, frame.preview->encoding, frame.preview->preserve};
      static_assert(sizeof(Mapping) == 8 * sizeof(uint32_t));
      frame.commands->SetGraphicsRoot32BitConstants(1, 8, &mapping, 0);
    } else {
      frame.commands->SetGraphicsRoot32BitConstants(1, static_cast<UINT>(origin.size()), origin.data(), 0);
    }
    const D3D12_VIEWPORT viewport{0.f, 0.f, static_cast<float>(target.Width), static_cast<float>(target.Height), 0.f, 1.f};
    const D3D12_RECT clip{static_cast<LONG>(rect.x), static_cast<LONG>(rect.y),
                          static_cast<LONG>(rect.x + rect.width), static_cast<LONG>(rect.y + rect.height)};
    frame.commands->RSSetViewports(1, &viewport);
    frame.commands->RSSetScissorRects(1, &clip);
    frame.commands->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    const auto render_target = binding->render_targets->GetCPUDescriptorHandleForHeapStart();
    frame.commands->OMSetRenderTargets(1, &render_target, FALSE, nullptr);
    frame.commands->DrawInstanced(3, 1, 0, 0);
    frame.commands->OMSetRenderTargets(0, nullptr, FALSE, nullptr);
    transition(frame.destination, D3D12_RESOURCE_STATE_RENDER_TARGET, frame.destination_state);
    transition(frame.layer, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, frame.layer_state);
    binding->recorded = true;
    return {.result = Result::RECORDED, .hresult = S_OK};
  }
};
}  // namespace renodx::addons::dlss5::temporal_backend::fg_ui_composition
