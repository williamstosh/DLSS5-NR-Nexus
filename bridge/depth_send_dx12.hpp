/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <memory>
#include <utility>

#include <embed/bridge_depth.h>
#include <embed/bridge_depth_ms.h>
#include <embed/bridge_scene_motion.h>
#include <embed/bridge_sr_depth.h>
#include <embed/bridge_sr_range.h>

#include "depth_format_dx12.hpp"
#include "depth_normalized_exports.hpp"

namespace renodx::addons::dlss5::bridge {

struct DepthArea12 {
  D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  uint32_t x = 0, y = 0, width = 0, height = 0, subresource = 0;
  bool secondary = false, normalized = false;
  DXGI_FORMAT view = DXGI_FORMAT_UNKNOWN;
};

struct PlaneArea12 {
  uint32_t x = 0, y = 0, subresource = 0;
  bool secondary = false;
};

// Native read-only depth stays in place. 9On12 checks resources out in
// COMMON and expects them back there on the same queue as the color.
class DepthSend12 {
  template <typename T>
  using ComPtr = Microsoft::WRL::ComPtr<T>;

  struct Slot {
    ComPtr<ID3D12DescriptorHeap> views, motion_views;
    ComPtr<ID3D12Resource> source, target, scratch;
    ComPtr<ID3D12Resource> velocity, shared_velocity;
    ComPtr<ID3D12Resource> before_ui, shared_ui;
    std::shared_ptr<void> layer_lease;
  };
  std::array<std::array<Slot, 2>, SLOT_COUNT> slots_;
  ComPtr<ID3D12RootSignature> layout_;
  ComPtr<ID3D12PipelineState> reverse_, forward_, ranged_, multisampled_, known_motion_;
  ScenePlaneExports decoded_motion_;

  bool PrepareLayout(ID3D12Device* device) noexcept {
    if (!layout_) {
      const D3D12_DESCRIPTOR_RANGE ranges[]{
          {.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV, .NumDescriptors = 1},
          {.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV, .NumDescriptors = 1, .OffsetInDescriptorsFromTableStart = 1}};
      const D3D12_ROOT_PARAMETER params[]{
          {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE, .DescriptorTable = {2, ranges}},
          {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS, .Constants = {.Num32BitValues = 8}}};
      const D3D12_ROOT_SIGNATURE_DESC signature{.NumParameters = 2, .pParameters = params};
      ComPtr<ID3DBlob> blob;
      if (FAILED(D3D12SerializeRootSignature(&signature, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr))
          || FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                                 IID_PPV_ARGS(&layout_)))) return false;
    }
    return true;
  }

  static bool PrepareViews(ID3D12Device* device, ComPtr<ID3D12DescriptorHeap>& views) noexcept {
    if (views) return true;
    const D3D12_DESCRIPTOR_HEAP_DESC desc{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, .NumDescriptors = 2,
                                           .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
    return SUCCEEDED(device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&views)));
  }

  bool Prepare(ID3D12Device* device, Slot& slot, bool reversed, bool offset, bool msaa) noexcept {
    if (!PrepareLayout(device)) return false;
    auto& pipeline = msaa ? multisampled_ : offset ? ranged_ : reversed ? reverse_ : forward_;
    if (!pipeline) {
      const auto bytes = msaa ? __bridge_depth_ms : offset ? __bridge_sr_range : reversed ? __bridge_depth : __bridge_sr_depth;
      const D3D12_COMPUTE_PIPELINE_STATE_DESC desc{.pRootSignature = layout_.Get(), .CS = {bytes.data(), bytes.size()}};
      if (FAILED(device->CreateComputePipelineState(&desc, IID_PPV_ARGS(&pipeline)))) return false;
    }
    return PrepareViews(device, slot.views);
  }

  static void Transition(ID3D12GraphicsCommandList* list, ID3D12Resource* texture, UINT subresource,
                         D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to) noexcept {
    if (from == to) return;
    const D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                                         .Transition = {texture, subresource, from, to}};
    list->ResourceBarrier(1, &barrier);
  }

  static bool Fits(const D3D12_RESOURCE_DESC& desc, const Route& route, uint32_t x, uint32_t y,
                   uint32_t width, uint32_t height, UINT mip) noexcept {
    return desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && desc.DepthOrArraySize == 1 && mip < desc.MipLevels
        && width && height && width <= route.width && height <= route.height
        && uint64_t(x) + width <= (std::max)(UINT64{1}, desc.Width >> mip)
        && uint64_t(y) + height <= (std::max)(1u, desc.Height >> mip);
  }

  // A typed or DENY_SHADER_RESOURCE depth surface cannot be sampled
  // directly. Copy only plane zero, keeping the full subresource required
  // for DSV and MSAA copies. The shader selects the active viewport.
  static bool Scratch(Slot& slot, ID3D12Device* device, D3D12_RESOURCE_DESC desc, UINT mip,
                      DXGI_FORMAT format) noexcept {
    desc.Width = (std::max)(UINT64{1}, desc.Width >> mip);
    desc.Height = (std::max)(1u, desc.Height >> mip);
    desc.MipLevels = 1;
    desc.Format = format;
    desc.Flags = desc.SampleDesc.Count > 1 ? D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL : D3D12_RESOURCE_FLAG_NONE;
    desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    desc.Alignment = 0;
    if (slot.scratch) {
      const auto current = slot.scratch->GetDesc();
      if (current.Format == desc.Format && current.Width == desc.Width && current.Height == desc.Height
          && current.SampleDesc.Count == desc.SampleDesc.Count && current.SampleDesc.Quality == desc.SampleDesc.Quality)
        return true;
    }
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT, .CreationNodeMask = 1, .VisibleNodeMask = 1};
    return SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr, IID_PPV_ARGS(slot.scratch.ReleaseAndGetAddressOf())));
  }

 public:
  static void Copy(ID3D12GraphicsCommandList* list, ID3D12Resource* source, D3D12_RESOURCE_STATES state,
                   ID3D12Resource* target, D3D12_RESOURCE_STATES restore, UINT mip, const D3D12_BOX* box) noexcept {
    const auto read = (state & D3D12_RESOURCE_STATE_COPY_SOURCE) ? state : D3D12_RESOURCE_STATE_COPY_SOURCE;
    Transition(list, source, mip, state, read);
    Transition(list, target, 0, restore, D3D12_RESOURCE_STATE_COPY_DEST);
    const D3D12_TEXTURE_COPY_LOCATION from{.pResource = source, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
                                           .SubresourceIndex = mip};
    const D3D12_TEXTURE_COPY_LOCATION to{.pResource = target, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    list->CopyTextureRegion(&to, 0, 0, 0, &from, box);
    Transition(list, target, 0, D3D12_RESOURCE_STATE_COPY_DEST, restore);
    Transition(list, source, mip, read, state);
  }

  DepthFrame Record(const Channel& channel, ScenePlaneExports& planes, ID3D12Device* device,
                    ID3D12GraphicsCommandList* list, uint32_t index, DepthDemand demand,
                    ID3D12Resource* source, uint64_t generation, bool reversed, DepthArea12 area = {}) noexcept {
    auto& slot = slots_[index][area.secondary];
    const auto desc = source->GetDesc();
    const auto mip = area.subresource;
    if (mip >= desc.MipLevels) return {};
    if (!area.width) area.width = static_cast<UINT>((std::max)(UINT64{1}, desc.Width >> mip)) - area.x;
    if (!area.height) area.height = (std::max)(1u, desc.Height >> mip) - area.y;
    if (!Fits(desc, channel.session->route, area.x, area.y, area.width, area.height, mip)) return {};

    const bool msaa = desc.SampleDesc.Count > 1;
    const bool offset = area.x || area.y;
    const bool near_one = reversed || area.normalized;
    const auto format = ReadDepth12(desc, area.view);
    if (!format) return {};
    const bool copy = format.copy != DXGI_FORMAT_UNKNOWN;
    if (copy) {
      if (!Scratch(slot, device, desc, mip, format.copy)) return {};
    } else {
      slot.scratch.Reset();
    }
    if (!Prepare(device, slot, near_one, offset, msaa)) return {};
    const auto dst = planes.Get12(channel, device, index, demand == DepthDemand::FLOAT32);
    if (!dst.image) return {};

    // Acquire waited for this color slot, including its previous shared
    // reader. Retain both allocations through Channel::Drain on exit.
    slot.source = source;
    slot.target = dst.image;
    auto handle = slot.views->GetCPUDescriptorHandleForHeapStart();
    D3D12_SHADER_RESOURCE_VIEW_DESC srv{.Format = format.srv,
        .ViewDimension = msaa ? D3D12_SRV_DIMENSION_TEXTURE2DMS : D3D12_SRV_DIMENSION_TEXTURE2D,
        .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING};
    if (!msaa) srv.Texture2D = {.MostDetailedMip = copy ? 0u : mip, .MipLevels = 1};
    device->CreateShaderResourceView(copy ? slot.scratch.Get() : source, &srv, handle);
    handle.ptr += device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    device->CreateUnorderedAccessView(dst.image, nullptr, nullptr, handle);
    const auto read = (area.state & D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)
        ? area.state : D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    if (copy) Copy(list, source, area.state, slot.scratch.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mip, nullptr);
    else Transition(list, source, mip, area.state, read);
    Transition(list, dst.image, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    ID3D12DescriptorHeap* heaps[]{slot.views.Get()};
    list->SetDescriptorHeaps(1, heaps);
    list->SetComputeRootSignature(layout_.Get());
    list->SetPipelineState((msaa ? multisampled_ : offset ? ranged_ : near_one ? reverse_ : forward_).Get());
    list->SetComputeRootDescriptorTable(0, slot.views->GetGPUDescriptorHandleForHeapStart());
    if (offset || msaa) {
      const float x = static_cast<float>(area.x), y = static_cast<float>(area.y);
      const float viewport[8]{near_one ? 0.f : 1.f, near_one ? 1.f : -1.f,
          msaa ? static_cast<float>(desc.SampleDesc.Count) : x, y, x, y};
      list->SetComputeRoot32BitConstants(1, 8, viewport, 0);
    }
    list->Dispatch((area.width + 7) / 8, (area.height + 7) / 8, 1);
    Transition(list, dst.image, 0, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
    if (!copy) Transition(list, source, mip, read, area.state);
    return planes.Frame12(index, generation, reversed);
  }

  // The submitted RTV determines the typed family, including typeless
  // allocations. Copy its active region without rounding RG32 to RG16.
  MotionCandidate RecordMotion(const Channel& channel, ScenePlaneExports& planes, ID3D12Device* device,
                               ID3D12GraphicsCommandList* list, uint32_t index, ID3D12Resource* source,
                               D3D12_RESOURCE_STATES state, DXGI_FORMAT format, uint32_t width,
                               uint32_t height, uint64_t key, uint64_t reference, PlaneArea12 area = {}) noexcept {
    const auto desc = source->GetDesc();
    const auto storage = format == DXGI_FORMAT_R32G32_FLOAT ? DXGI_FORMAT_R32G32_TYPELESS
        : (format == DXGI_FORMAT_R16G16B16A16_SNORM || format == DXGI_FORMAT_R16G16B16A16_UNORM)
        ? DXGI_FORMAT_R16G16B16A16_TYPELESS : DXGI_FORMAT_R16G16_TYPELESS;
    if (desc.SampleDesc.Count != 1 || (desc.Format != format && desc.Format != storage)
        || !Fits(desc, channel.session->route, area.x, area.y, width, height, area.subresource)) return {};
    const auto dst = planes.Get12(channel, device, index, format);
    if (!dst.image) return {};
    auto& slot = slots_[index][area.secondary];
    slot.velocity = source;
    slot.shared_velocity = dst.image;
    const D3D12_BOX box{area.x, area.y, 0, area.x + width, area.y + height, 1};
    Copy(list, source, state, dst.image, D3D12_RESOURCE_STATE_COMMON, area.subresource, &box);
    return planes.Candidate12(index, key, reference, width, height);
  }

  // Known FSR and TAA bindings normalize to the same unjittered UV
  // plane as DX11. The source SRV selects channels before transport.
  uint64_t RecordKnownMotion(const Channel& channel, ID3D12Device* device,
                             ID3D12GraphicsCommandList* list, uint32_t index, ID3D12Resource* source,
                             D3D12_RESOURCE_STATES state, DXGI_FORMAT format, uint32_t width, uint32_t height,
                             const std::array<float, 2>& scale, const std::array<float, 2>& cancellation,
                             uint64_t key, uint64_t reference, PlaneArea12 area = {}, bool yz = false) noexcept {
    // The wire carries normalized RG16F, so a known packed FP16 input
    // need not be a transport format for raw candidates.
    const bool rgba_float = format == DXGI_FORMAT_R16G16B16A16_FLOAT;
    if (!source || index >= SLOT_COUNT || (!rgba_float && !MotionFormat(format))
        || !std::isfinite(scale[0]) || !std::isfinite(scale[1]) || !scale[0] || !scale[1]
        || !std::isfinite(cancellation[0]) || !std::isfinite(cancellation[1])) return 0;
    const auto desc = source->GetDesc();
    const auto storage = format == DXGI_FORMAT_R32G32_FLOAT ? DXGI_FORMAT_R32G32_TYPELESS
        : (rgba_float || format == DXGI_FORMAT_R16G16B16A16_SNORM || format == DXGI_FORMAT_R16G16B16A16_UNORM)
        ? DXGI_FORMAT_R16G16B16A16_TYPELESS : DXGI_FORMAT_R16G16_TYPELESS;
    if (yz && storage != DXGI_FORMAT_R16G16B16A16_TYPELESS) return 0;
    if (desc.SampleDesc.Count != 1 || (desc.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE)
        || (desc.Format != format && desc.Format != storage)
        || !Fits(desc, channel.session->route, area.x, area.y, width, height, area.subresource)) return 0;
    auto& slot = slots_[index][area.secondary];
    // Distinct views are needed even when M and D are recorded together:
    // descriptor writes happen on the CPU before either GPU dispatch runs.
    if (!PrepareLayout(device) || !PrepareViews(device, slot.motion_views)) return 0;
    if (!known_motion_) {
      const D3D12_COMPUTE_PIPELINE_STATE_DESC pso{.pRootSignature = layout_.Get(),
                                                .CS = {__bridge_scene_motion.data(), __bridge_scene_motion.size()}};
      if (FAILED(device->CreateComputePipelineState(&pso, IID_PPV_ARGS(&known_motion_)))) return 0;
    }
    const auto dst = decoded_motion_.Get12(channel, device, index, DXGI_FORMAT_R16G16_FLOAT, true);
    if (!dst.image) return 0;
    slot.velocity = source;
    slot.shared_velocity = dst.image;
    auto handle = slot.motion_views->GetCPUDescriptorHandleForHeapStart();
    constexpr UINT YZ = D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(1, 2, 0, 3);
    const D3D12_SHADER_RESOURCE_VIEW_DESC srv{.Format = format, .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
        .Shader4ComponentMapping = (yz ? YZ : D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING),
        .Texture2D = {.MostDetailedMip = area.subresource, .MipLevels = 1}};
    device->CreateShaderResourceView(source, &srv, handle);
    handle.ptr += device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    device->CreateUnorderedAccessView(dst.image, nullptr, nullptr, handle);
    const auto read = state & D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE ? state : D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    Transition(list, source, area.subresource, state, read);
    Transition(list, dst.image, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    ID3D12DescriptorHeap* heaps[]{slot.motion_views.Get()};
    const uint32_t constants[]{width, height, area.x, area.y, std::bit_cast<uint32_t>(scale[0]),
        std::bit_cast<uint32_t>(scale[1]), std::bit_cast<uint32_t>(cancellation[0]), std::bit_cast<uint32_t>(cancellation[1])};
    list->SetDescriptorHeaps(1, heaps);
    list->SetComputeRootSignature(layout_.Get());
    list->SetPipelineState(known_motion_.Get());
    list->SetComputeRootDescriptorTable(0, slot.motion_views->GetGPUDescriptorHandleForHeapStart());
    list->SetComputeRoot32BitConstants(1, 8, constants, 0);
    list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
    Transition(list, dst.image, 0, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
    Transition(list, source, area.subresource, read, state);
    return decoded_motion_.Candidate12(index, key, reference, width, height).texture;
  }
  uint64_t RecordHudless(const Channel& channel, ScenePlaneExports& planes, ID3D12Device* device,
                         ID3D12GraphicsCommandList* list, uint32_t index, ID3D12Resource* source,
                         D3D12_RESOURCE_STATES state, PlaneArea12 area = {},
                         std::shared_ptr<void> layer_lease = {}) noexcept {
    const auto desc = source->GetDesc();
    const auto& route = channel.session->route;
    const bool typeless = (desc.Format == DXGI_FORMAT_R16G16B16A16_TYPELESS && route.format == DXGI_FORMAT_R16G16B16A16_FLOAT)
        || (desc.Format == DXGI_FORMAT_R10G10B10A2_TYPELESS && route.format == DXGI_FORMAT_R10G10B10A2_UNORM);
    if (desc.SampleDesc.Count != 1 || (!typeless && ShareFormat(desc.Format) != route.format)
        || !Fits(desc, route, area.x, area.y, route.width, route.height, area.subresource)) return 0;
    const auto dst = planes.Get12(channel, device, index, route.format);
    if (!dst.image) return 0;
    auto& slot = slots_[index][0];
    slot.before_ui = source;
    slot.shared_ui = dst.image;
    slot.layer_lease = std::move(layer_lease);
    const D3D12_BOX box{area.x, area.y, 0, area.x + route.width, area.y + route.height, 1};
    Copy(list, source, state, dst.image, D3D12_RESOURCE_STATE_COMMON, area.subresource, &box);
    return planes.Hudless12(index);
  }

  void Release(uint32_t index, bool drop_depth = false) noexcept {
    for (auto& slot : slots_[index]) {
      if (drop_depth) {
        slot.scratch.Reset();
        slot.views.Reset();
      }
      slot.source.Reset();
      slot.target.Reset();
      slot.velocity.Reset();
      slot.shared_velocity.Reset();
      slot.before_ui.Reset();
      slot.shared_ui.Reset();
      slot.layer_lease.reset();
    }
  }
};

}  // namespace renodx::addons::dlss5::bridge
