/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <atomic>
#include <cstdint>
#include <optional>

#include <d3d11.h>
#include <d3d11_1.h>
#include <d3d12.h>
#include <include/reshade.hpp>

#include "../scene_feed.hpp"
#include "../third_party/mfg-unlocker/source/native/scene_feed/scene_graph.h"
#include "standalone_camera_source.hpp"
#include "scene_depth_mrt_dx12.hpp"

namespace renodx::addons::dlss5::temporal_backend::standalone_camera_source {

struct Dx11CpuEventCounts {
  uint64_t initial_data = 0;
  uint64_t immediate_updates_seen = 0;
  uint64_t deferred_updates_recorded = 0;
  uint64_t write_maps_seen = 0;
};

inline DeviceQueue SourceIdentity(reshade::api::command_queue* queue) {
  if (queue == nullptr) return {};
  return {.device = queue->get_device()->get_native(), .queue = queue->get_native()};
}

// ReShade reports native Map with a nonempty read range as read_write.
// An observer-owned read must neither dirty nor unmap an application CB.
inline thread_local uintptr_t reading_upload = 0;

inline bool SceneDepthArmed() noexcept {
  return observer.DepthArmed() && scene_feed::Enabled();
}

namespace internal {

namespace api = reshade::api;

inline std::atomic_uint64_t d11_initial_data = 0;
inline std::atomic_uint64_t d11_immediate_updates = 0;
inline std::atomic_uint64_t d11_deferred_updates = 0;
inline std::atomic_uint64_t d11_write_maps = 0;

template <typename Callback>
void Observe(Callback&& callback) noexcept {
  if (!observer.Enabled()) return;
  try {
    callback();
  } catch (...) {
    // An interrupted observation can no longer account for all mutations.
    observer.Clear();
  }
}

inline uint64_t ListKey(api::command_list* list) { return reinterpret_cast<uintptr_t>(list); }

inline std::shared_ptr<void> HoldDepth(uint64_t resource) {
  if (resource == 0) return {};
  auto* native = reinterpret_cast<IUnknown*>(static_cast<uintptr_t>(resource));
  auto reference = std::shared_ptr<DepthReference>(new DepthReference(native), &RetireDepthReference);
  return {std::move(reference), native};
}

inline std::optional<DepthSubresource> ReadDx11DepthSubresource(ID3D11DepthStencilView* view) {
  if (view == nullptr) return {};
  D3D11_DEPTH_STENCIL_VIEW_DESC desc;
  view->GetDesc(&desc);
  if (desc.Format == DXGI_FORMAT_UNKNOWN) return {};
  constexpr UINT read_only_flags = D3D11_DSV_READ_ONLY_DEPTH | D3D11_DSV_READ_ONLY_STENCIL;
  DepthSubresource subresource{.format = static_cast<uint32_t>(desc.Format),
                                   .dimension = static_cast<uint32_t>(desc.ViewDimension),
                                   .flags = desc.Flags & ~read_only_flags};
  switch (desc.ViewDimension) {
    case D3D11_DSV_DIMENSION_TEXTURE1D:
      subresource.mip = desc.Texture1D.MipSlice;
      break;
    case D3D11_DSV_DIMENSION_TEXTURE1DARRAY:
      subresource.mip = desc.Texture1DArray.MipSlice;
      subresource.first_slice = desc.Texture1DArray.FirstArraySlice;
      subresource.slice_count = desc.Texture1DArray.ArraySize;
      break;
    case D3D11_DSV_DIMENSION_TEXTURE2D:
      subresource.mip = desc.Texture2D.MipSlice;
      break;
    case D3D11_DSV_DIMENSION_TEXTURE2DARRAY:
      subresource.mip = desc.Texture2DArray.MipSlice;
      subresource.first_slice = desc.Texture2DArray.FirstArraySlice;
      subresource.slice_count = desc.Texture2DArray.ArraySize;
      break;
    case D3D11_DSV_DIMENSION_TEXTURE2DMS:
      break;
    case D3D11_DSV_DIMENSION_TEXTURE2DMSARRAY:
      subresource.first_slice = desc.Texture2DMSArray.FirstArraySlice;
      subresource.slice_count = desc.Texture2DMSArray.ArraySize;
      break;
    default:
      return {};
  }
  if (subresource.slice_count == 0 || subresource.slice_count == UINT32_MAX) return {};
  return subresource;
}

inline DeviceQueue NativeQueueIdentity(ID3D12CommandQueue* queue) {
  const auto native_queue = reinterpret_cast<uintptr_t>(queue);
  if (const auto observed = observer.NativeQueueSource(native_queue)) return *observed;
  Microsoft::WRL::ComPtr<ID3D12Device> device;
  if (FAILED(queue->GetDevice(IID_PPV_ARGS(&device)))) return {};
  return {.device = reinterpret_cast<uintptr_t>(device.Get()), .queue = native_queue};
}

inline uint64_t ObserveList(api::command_list* list) {
  auto* device = list->get_device();
  const uint64_t native_device = device->get_native();
  if (!observer.WatchesDevice(native_device)) return 0;
  const uint64_t id = ListKey(list);
  if (observer.HasList(id)) return id;
  const uint64_t native = list->get_native();
  if (native == 0) return 0;
  if (device->get_api() == api::device_api::d3d11) {
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    ListKind kind = ListKind::D11_FINISHED;
    if (SUCCEEDED(reinterpret_cast<IUnknown*>(static_cast<uintptr_t>(native))->QueryInterface(IID_PPV_ARGS(&context)))) {
      kind = (context->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE ? ListKind::D11_IMMEDIATE : ListKind::D11_DEFERRED);
    }
    observer.AddList(id, native, native_device, kind);
    return id;
  }
  if (device->get_api() == api::device_api::d3d12) {
    const auto type = reinterpret_cast<ID3D12CommandList*>(static_cast<uintptr_t>(native))->GetType();
    observer.AddList(id, native, native_device,
                     type == D3D12_COMMAND_LIST_TYPE_DIRECT ? ListKind::D12_DIRECT
                     : type == D3D12_COMMAND_LIST_TYPE_COMPUTE ? ListKind::D12_COMPUTE : ListKind::D12_OTHER);
    return id;
  }
  return 0;
}

inline bool IsObservedBuffer(api::device_api backend, const api::resource_desc& desc) {
  if (desc.type != api::resource_type::buffer || desc.buffer.size < sizeof(Matrix) || desc.buffer.size > MAX_BUFFER_BYTES) return false;
  if (backend == api::device_api::d3d11) return (desc.usage & api::resource_usage::constant_buffer) != api::resource_usage::undefined;
  // D3D12 upload mappings and buffers writable by shaders cannot certify
  // the contents. Only explicit CPU data and same-queue execution can do so.
  return backend == api::device_api::d3d12 && desc.heap == api::memory_heap::gpu_only
         && (desc.usage & api::resource_usage::unordered_access) == api::resource_usage::undefined;
}

inline bool RememberBuffer(api::device* device, api::resource resource) {
  if (resource.handle == 0) return false;
  if (observer.HasBuffer(device->get_native(), resource.handle)) return true;
  const auto desc = device->get_resource_desc(resource);
  if (!IsObservedBuffer(device->get_api(), desc)) return false;
  observer.AddBuffer(device->get_native(), resource.handle, desc.buffer.size);
  return true;
}

inline void OnInitResource(api::device* device, const api::resource_desc& desc, const api::subresource_data* initial,
                           api::resource_usage, api::resource resource) noexcept {
  Observe([&] {
    if (device->get_api() != api::device_api::d3d11 || !observer.WatchesDevice(device->get_native())
        || !IsObservedBuffer(device->get_api(), desc)) return;
    observer.AddBuffer(device->get_native(), resource.handle, desc.buffer.size);
    if (initial != nullptr && initial->data != nullptr) {
      d11_initial_data.fetch_add(1, std::memory_order_relaxed);
      observer.Write(device->get_native(), 0, resource.handle, 0, desc.buffer.size, initial->data);
    }
  });
}

inline void OnDestroyResource(api::device* device, api::resource resource) noexcept {
  Observe([&] { observer.RemoveResource(device->get_native(), resource.handle); });
}

inline void OnDestroyView(api::device* device, api::resource_view view) noexcept {
  Observe([&] { observer.RemoveDepthView(device->get_native(), view.handle); });
}

inline void OnDestroyDevice(api::device* device) noexcept {
  Observe([&] { observer.RemoveDevice(device->get_native()); });
}

inline void OnDestroyQueue(api::command_queue* queue) noexcept {
  Observe([&] { observer.Forget(SourceIdentity(queue)); });
}

inline void OnInitList(api::command_list* list) noexcept {
  Observe([&] { static_cast<void>(ObserveList(list)); });
}

inline void OnDestroyList(api::command_list* list) noexcept {
  Observe([&] { observer.RemoveList(ListKey(list)); });
}

inline void OnCloseList(api::command_list* list) noexcept {
  Observe([&] { observer.CloseList(ListKey(list)); });
}

inline void OnResetList(api::command_list* list) noexcept {
  Observe([&] {
    if (const uint64_t id = ObserveList(list); id != 0) {
      observer.ResetList(id);
    }
  });
}

inline bool OnUpdateBuffer(api::device* device, const void* data, api::resource resource, uint64_t offset, uint64_t size) noexcept {
  Observe([&] {
    if (!observer.WatchesDevice(device->get_native())) return;
    if (RememberBuffer(device, resource) && device->get_api() == api::device_api::d3d11 && data != nullptr && size != 0) {
      d11_immediate_updates.fetch_add(1, std::memory_order_relaxed);
    }
    // ReShade reports the written range, but does not expose the D3D11.1
    // COPY_DISCARD flag. Bytes outside a partial update are unproven.
    observer.Write(device->get_native(), 0, resource.handle, offset, size, data,
                   device->get_api() == api::device_api::d3d11 && size != UINT64_MAX);
  });
  return false;
}

inline bool OnUpdateBufferCommand(api::command_list* list, const void* data, api::resource resource,
                                  uint64_t offset, uint64_t size) noexcept {
  Observe([&] {
    const uint64_t id = ObserveList(list);
    if (id == 0) return;
    auto* device = list->get_device();
    if (RememberBuffer(device, resource) && device->get_api() == api::device_api::d3d11 && data != nullptr && size != 0) {
      d11_deferred_updates.fetch_add(1, std::memory_order_relaxed);
    }
    observer.Write(device->get_native(), id, resource.handle, offset, size, data,
                   device->get_api() == api::device_api::d3d11 && size != UINT64_MAX);
  });
  return false;
}

inline void OnMapBuffer(api::device* device, api::resource resource, uint64_t offset,
                        uint64_t size, api::map_access access, void**) noexcept {
  if (reading_upload && reading_upload == resource.handle) return;
  Observe([&] {
    if (access == api::map_access::read_only || !observer.WatchesDevice(device->get_native())) return;
    if (RememberBuffer(device, resource) && device->get_api() == api::device_api::d3d11) {
      d11_write_maps.fetch_add(1, std::memory_order_relaxed);
    }
    observer.MapWrite(device->get_native(), resource.handle, offset, size, access == api::map_access::write_discard);
  });
}

inline void OnUnmapBuffer(api::device* device, api::resource resource) noexcept {
  if (reading_upload && reading_upload == resource.handle) return;
  Observe([&] { observer.Unmap(device->get_native(), resource.handle); });
}

inline bool OnCopyBuffer(api::command_list* list, api::resource, uint64_t, api::resource dest,
                         uint64_t offset, uint64_t size) noexcept {
  Observe([&] {
    const uint64_t id = ObserveList(list);
    if (id != 0) {
      auto* device = list->get_device();
      const bool d11 = device->get_api() == api::device_api::d3d11;
      if (!d11) {
        // This destination can become a tracked CB before submission.
        RememberBuffer(device, dest);
      }
      observer.Write(device->get_native(), id, dest.handle, offset, size, nullptr, d11);
    }
  });
  return false;
}

inline bool OnCopyResource(api::command_list* list, api::resource src, api::resource dest) noexcept {
  if (SceneDepthArmed() || observer.VelocityArmed()) Observe([&] { observer.DepthOverwrite(ListKey(list), dest.handle); });
  return OnCopyBuffer(list, src, 0, dest, 0, UINT64_MAX);
}

inline bool OnCopyTexture(api::command_list* list, api::resource, uint32_t, const api::subresource_box*,
                          api::resource dest, uint32_t, const api::subresource_box*, api::filter_mode) noexcept {
  if (SceneDepthArmed() || observer.VelocityArmed()) Observe([&] { observer.DepthOverwrite(ListKey(list), dest.handle); });
  return false;
}

inline bool OnBufferToTexture(api::command_list* list, api::resource, uint64_t, uint32_t, uint32_t,
                              api::resource dest, uint32_t, const api::subresource_box*) noexcept {
  if (SceneDepthArmed() || observer.VelocityArmed()) Observe([&] { observer.DepthOverwrite(ListKey(list), dest.handle); });
  return false;
}

inline bool OnResolveTexture(api::command_list* list, api::resource, uint32_t, const api::subresource_box*,
                             api::resource dest, uint32_t, uint32_t, uint32_t, uint32_t, api::format) noexcept {
  if (SceneDepthArmed() || observer.VelocityArmed()) Observe([&] { observer.DepthOverwrite(ListKey(list), dest.handle); });
  return false;
}

inline bool OnDepthClear(api::command_list* list, api::resource_view view, const float* depth, const uint8_t*,
                         uint32_t, const api::rect*) noexcept {
  if (depth && (SceneDepthArmed() || observer.WatchDepthTargets())) Observe([&] {
    observer.DepthClearView(ListKey(list), list->get_device()->get_resource_from_view(view).handle, view.handle);
  });
  return false;
}

inline bool OnColorClear(api::command_list* list, api::resource_view view, const float*, uint32_t, const api::rect*) noexcept {
  if (SceneDepthArmed() || observer.VelocityArmed()) Observe([&] {
    observer.DepthOverwrite(ListKey(list), list->get_device()->get_resource_from_view(view).handle);
  });
  return false;
}

inline void OnScissors(api::command_list* list, uint32_t first, uint32_t count, const api::rect* rects) noexcept {
  if (!SceneDepthArmed()) return;
  Observe([&] {
    const bool full = first == 0 && count == 1 && rects && rects->left == 0 && rects->top == 0;
    observer.DepthScissor(ListKey(list), full ? rects->right : 0, full ? rects->bottom : 0);
  });
}

// The tag belongs to the immutable PSO and dies with it. A pointer-keyed
// table could incorrectly transfer a write mask to a recycled PSO address.
inline constexpr GUID DEPTH_PIPELINE_TAG = {0xec29ae2a, 0xd053, 0x46b7, {0xab, 0xdc, 0xe9, 0x6b, 0xc9, 0x23, 0xbe, 0x0f}};

inline std::optional<bool> DepthWriteDirection(std::span<const api::pipeline_subobject> parts,
                                               bool require_color = true, uint8_t* mrt_rgb = nullptr) {
  const api::depth_stencil_desc* state = nullptr;
  const api::blend_desc* blend = nullptr;
  std::span<const api::format> outputs;
  if (mrt_rgb) *mrt_rgb = 0;
  bool has_depth_format = false, color = false, rgb = false, pixel_shader = false;
  for (const auto& part : parts) {
    using Type = api::pipeline_subobject_type;
    if (mrt_rgb && part.type == Type::render_target_formats && part.data && part.count > 1
        && part.count <= D3D12_SIMULTANEOUS_RENDER_TARGET_COUNT) {
      outputs = {static_cast<const api::format*>(part.data), part.count};
    }
    if (!part.data || part.count != 1) continue;
    switch (part.type) {
      case Type::pixel_shader: {
        const auto& shader = *static_cast<const api::shader_desc*>(part.data);
        pixel_shader = shader.code && shader.code_size;
        break;
      }
      case Type::depth_stencil_state: state = static_cast<const api::depth_stencil_desc*>(part.data); break;
      case Type::depth_stencil_format:
        has_depth_format = scene_feed::dx12::SceneDepthView(static_cast<DXGI_FORMAT>(*static_cast<const api::format*>(part.data)));
        break;
      case Type::render_target_formats: color = *static_cast<const api::format*>(part.data) != api::format::unknown; break;
      case Type::blend_state:
        blend = static_cast<const api::blend_desc*>(part.data);
        rgb = (blend->render_target_write_mask[0] & 7) == 7;
        break;
      case Type::sample_mask:
        if ((*static_cast<const uint32_t*>(part.data) & 1) == 0) return {};
        break;
      default: break;
    }
  }
  if (!has_depth_format || !state || !state->depth_enable || !state->depth_write_mask
      || (require_color && (!pixel_shader || !color || !rgb))) return {};
  if (mrt_rgb && pixel_shader && blend) {
    for (size_t slot = 0; slot < outputs.size(); ++slot) {
      if (outputs[slot] != api::format::unknown && (blend->render_target_write_mask[slot] & 7) == 7) {
        *mrt_rgb |= static_cast<uint8_t>(1u << slot);
      }
    }
  }
  switch (state->depth_func) {
    case api::compare_op::greater:
    case api::compare_op::greater_equal: return true;
    case api::compare_op::less:
    case api::compare_op::less_equal: return false;
    default: return {};
  }
}

// D3D12 exposes the immutable depth comparison only at PSO creation.
// Keep this tag even if discovery starts after the game has loaded.
inline void OnInitDepthPipeline(api::device* device, api::pipeline_layout, uint32_t count,
                                const api::pipeline_subobject* parts, api::pipeline pipeline) noexcept {
  if (device->get_api() != api::device_api::d3d12 || !pipeline.handle || !parts) return;
  const auto reversed = DepthWriteDirection({parts, count});
  uint8_t mrt_rgb = 0;
  const auto writer = reversed ? reversed : DepthWriteDirection({parts, count}, false, &mrt_rgb);
  if (!writer) return;
  auto* pso = reinterpret_cast<ID3D12Object*>(static_cast<uintptr_t>(pipeline.handle));
  UINT size = 0;
  if (pso->GetPrivateData(DEPTH_PIPELINE_TAG, &size, nullptr) != DXGI_ERROR_NOT_FOUND) return;
  // 1/2 retain the original color writer contract. 3/4 also cover a
  // depth-only prepass or MRT writer, never evidence for a color copy.
  // High bits describe only the slot matching a borrowed display buffer.
  const uint32_t value = ((*writer ? 2u : 1u) + (reversed ? 0u : 2u)) | (uint32_t{mrt_rgb} << 8);
  pso->SetPrivateData(DEPTH_PIPELINE_TAG, sizeof(value), &value);
}

inline void OnBindDepthPipeline(api::command_list* list, api::pipeline_stage stages, api::pipeline pipeline) noexcept {
  if ((!SceneDepthArmed() && !observer.WatchDepthTargets()) || list->get_device()->get_api() != api::device_api::d3d12) return;
  Observe([&] {
    std::optional<bool> reversed, writer;
    uint8_t mrt_rgb = 0;
    if (pipeline.handle && (stages & api::pipeline_stage::depth_stencil) != api::pipeline_stage{}) {
      uint32_t value = 0;
      UINT size = sizeof(value);
      auto* pso = reinterpret_cast<ID3D12Object*>(static_cast<uintptr_t>(pipeline.handle));
      if (SUCCEEDED(pso->GetPrivateData(DEPTH_PIPELINE_TAG, &size, &value))
          && size == sizeof(value) && (value & 0xffu) >= 1 && (value & 0xffu) <= 4) {
        const auto kind = value & 0xffu;
        writer = kind == 2 || kind == 4;
        if (kind <= 2) reversed = writer;
        else mrt_rgb = static_cast<uint8_t>(value >> 8);
      }
    }
    observer.DepthPipeline(ListKey(list), reversed, writer, mrt_rgb);
  });
}

inline bool WholeDepthTarget(const D3D12_RESOURCE_DESC& depth, const D3D12_RESOURCE_DESC& color) {
  const auto whole = [](const D3D12_RESOURCE_DESC& desc) {
    return desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && desc.DepthOrArraySize == 1
           && desc.MipLevels == 1 && desc.SampleDesc.Count == 1
           && !(desc.Flags & (D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS | D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS
                             | D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER));
  };
  return whole(depth) && whole(color) && depth.Width == color.Width && depth.Height == color.Height
         && scene_feed::dx12::DepthSnapshotFormat(depth.Format) != DXGI_FORMAT_UNKNOWN
         && (depth.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) && (color.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
}

inline void OnViewports(api::command_list* list, uint32_t first, uint32_t count, const api::viewport* viewports) noexcept {
  Observe([&] {
    const uint64_t id = ObserveList(list);
    if (id == 0) return;
    Viewport viewport;
    if (first == 0 && count == 1 && viewports != nullptr) {
      viewport = {viewports->x, viewports->y, viewports->width, viewports->height, viewports->min_depth, viewports->max_depth};
    }
    observer.BindViewport(id, viewport);
  });
}

inline void OnRenderTargets(api::command_list* list, uint32_t count, const api::resource_view* colors, api::resource_view depth) noexcept {
  Observe([&] {
    const uint64_t id = ObserveList(list);
    if (id == 0) return;
    auto* device = list->get_device();
    // ReShade has expanded contiguous RTV ranges and resolved default
    // views. Retain the live resource at bind, never the CPU handle.
    if (observer.WatchMotionTargets() && device->get_api() == api::device_api::d3d12) {
      std::array<VelocityTarget, D3D12_SIMULTANEOUS_RENDER_TARGET_COUNT> targets{};
      uint32_t n = 0;
      uint64_t layout = ::scene_feed::graph::Mix(1469598103934665603ull, count);
      layout = ::scene_feed::graph::Mix(layout, depth.handle != 0);
      for (uint32_t i = 0; colors && i < count && i < targets.size(); ++i) {
        if (!colors[i].handle) continue;
        const auto view = device->get_resource_view_desc(colors[i]);
        const auto format = static_cast<DXGI_FORMAT>(view.format);
        layout = ::scene_feed::graph::Mix(layout, (uint64_t{i} << 32) | uint32_t(format));
        if (!(format >= DXGI_FORMAT_R8G8_TYPELESS && format <= DXGI_FORMAT_R8G8_SINT)
            && !(format >= DXGI_FORMAT_R16G16_TYPELESS && format <= DXGI_FORMAT_R16G16_SINT)
            && !(format >= DXGI_FORMAT_R32G32_TYPELESS && format <= DXGI_FORMAT_R32G32_SINT)
            && !(format >= DXGI_FORMAT_R16G16B16A16_TYPELESS && format <= DXGI_FORMAT_R16G16B16A16_SINT)) continue;
        const auto image = device->get_resource_from_view(colors[i]).handle;
        if (!image) continue;
        auto& target = targets[n++];
        target.owner = HoldDepth(image);
        const auto desc = static_cast<ID3D12Resource*>(target.owner.get())->GetDesc();
        if (view.type != api::resource_view_type::texture_2d || view.texture.first_level
            || view.texture.first_layer || !VelocityView(desc, format, observer.DirectVelocity())) continue;
        target.format = format;
        target.width = static_cast<uint32_t>(desc.Width);
        target.height = desc.Height;
        target.motion_layout = i;
      }
      for (uint32_t i = 0; i < n; ++i) {
        targets[i].motion_layout = ::scene_feed::graph::Mix(layout, targets[i].motion_layout);
      }
      observer.BindVelocity(id, {targets.data(), n});
    }
    const uint64_t resource = (depth.handle == 0 ? 0 : device->get_resource_from_view(depth).handle);
    uint64_t watched = 0;
    bool watch_only = false;
    const auto cached = observer.DepthBinding(id, depth.handle, &watched, &watch_only);
    const bool dx12 = device->get_api() == api::device_api::d3d12;
    // A CPU descriptor slot can be overwritten while keeping the same resource.
    const auto dsv12 = (dx12 && resource ? device->get_resource_view_desc(depth) : api::resource_view_desc{});
    std::optional<DepthSubresource> subresource;
    if (observer.WatchDepthTargets() && dsv12.type == api::resource_view_type::texture_2d_multisample
        && scene_feed::dx12::SceneDepthView(static_cast<DXGI_FORMAT>(dsv12.format))) {
      subresource = DepthSubresource{.format = static_cast<uint32_t>(dsv12.format),
                                     .dimension = static_cast<uint32_t>(dsv12.type), .dx12 = true};
    }
    if (dsv12.type == api::resource_view_type::texture_2d || dsv12.type == api::resource_view_type::texture_2d_array) {
      const auto slices = (dsv12.type == api::resource_view_type::texture_2d_array ? dsv12.texture.layer_count : 1u);
      if (dsv12.texture.level_count == 1 && slices && slices != UINT32_MAX
          && scene_feed::dx12::SceneDepthView(static_cast<DXGI_FORMAT>(dsv12.format))) {
        subresource = DepthSubresource{.format = static_cast<uint32_t>(dsv12.format),
                                       .dimension = static_cast<uint32_t>(dsv12.type),
                                       .mip = dsv12.texture.first_level, .first_slice = dsv12.texture.first_layer,
                                       .slice_count = slices, .dx12 = true};
      }
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    DsvLayout12 layout;
    const auto describe = [](api::format format, const D3D12_RESOURCE_DESC& desc) {
      return DsvLayout12{static_cast<uint32_t>(format), static_cast<uint32_t>(desc.Format),
                         static_cast<uint32_t>(desc.Width), desc.Height};
    };
#endif
    if (watched && SceneDepthArmed()) {
      auto color = (count == 1 && colors && colors->handle ? device->get_resource_from_view(*colors).handle : 0);
      internal::DepthRecording::Attachments attachments;
      if (count > 1 && observer.AllowsDepthMrt(id)) {
        attachments.unresolved = true;
        if (count == 2 && colors && colors[0].handle && colors[1].handle) {
          const auto first = device->get_resource_from_view(colors[0]).handle;
          const auto second = device->get_resource_from_view(colors[1]).handle;
          if (first && second && first != second) {
            const auto a = device->get_resource_view_desc(colors[0]);
            const auto b = device->get_resource_view_desc(colors[1]);
            const auto a_desc = reinterpret_cast<ID3D12Resource*>(static_cast<uintptr_t>(first))->GetDesc();
            const auto b_desc = reinterpret_cast<ID3D12Resource*>(static_cast<uintptr_t>(second))->GetDesc();
            const auto base = [](const api::resource_view_desc& view, const D3D12_RESOURCE_DESC& allocation) {
              return view.type == api::resource_view_type::texture_2d && view.texture.first_level == 0
                  && view.texture.first_layer == 0 && view.format == static_cast<api::format>(allocation.Format)
                  && mrt::Whole(allocation);
            };
            if (base(a, a_desc) && base(b, b_desc) && mrt::Color(a_desc.Format) && mrt::Auxiliary(b_desc.Format)
                && a_desc.Width == b_desc.Width && a_desc.Height == b_desc.Height) {
              color = first;
              attachments = {second, a_desc.Format, b_desc.Format};
            }
          }
        }
      }
#if defined(NR_NEXUS_DEV_CONTROL)
      attachments.rtvs = count;
#endif
      uint32_t width = 0, height = 0;
      uint64_t allocation = 0;
      if (resource == watched && color && resource != color) {
        const auto rtv = device->get_resource_view_desc(*colors);
        const auto desc = reinterpret_cast<ID3D12Resource*>(static_cast<uintptr_t>(resource))->GetDesc();
#if defined(NR_NEXUS_DEV_CONTROL)
        layout = describe(dsv12.format, desc);
#endif
        const auto view = static_cast<DXGI_FORMAT>(dsv12.format);
        if (dsv12.type == api::resource_view_type::texture_2d && scene_feed::dx12::SceneDepthView(view)
            && scene_feed::dx12::DepthSnapshotFormat(view) == scene_feed::dx12::DepthSnapshotFormat(desc.Format)
            && rtv.type == api::resource_view_type::texture_2d
            && WholeDepthTarget(desc, reinterpret_cast<ID3D12Resource*>(static_cast<uintptr_t>(color))->GetDesc())) {
          width = static_cast<uint32_t>(desc.Width);
          height = desc.Height;
          if (auto identify = observer.OffscreenAllocation(id, color)) {
            allocation = identify(reinterpret_cast<ID3D12Resource*>(static_cast<uintptr_t>(color)));
          }
        }
      }
      // Borrowing needs no private-copy attachment contract. Resolve all
      // bound RTVs now, then match the actual displayed buffer at Present.
      std::array<uint64_t, D3D12_SIMULTANEOUS_RENDER_TARGET_COUNT> outputs;
      if (watch_only && resource == watched && colors && count > 1 && count <= outputs.size()) {
        for (uint32_t i = 0; i < count; ++i) {
          outputs[i] = colors[i].handle ? device->get_resource_from_view(colors[i]).handle : 0;
        }
        observer.DepthTargets(id, resource, depth.handle, color, width, height, allocation, attachments,
                              subresource, {outputs.data(), count});
      } else {
        observer.DepthTargets(id, resource, depth.handle, color, width, height, allocation, attachments, subresource);
      }
    }
    if (cached && cached->depth_resource == resource && (!dx12 || cached->depth_subresource == subresource)) return;
    if (device->get_api() == api::device_api::d3d11) {
      subresource = ReadDx11DepthSubresource(reinterpret_cast<ID3D11DepthStencilView*>(static_cast<uintptr_t>(depth.handle)));
    }
    D3D12_RESOURCE_DESC allocation_desc;
    const D3D12_RESOURCE_DESC* candidate = nullptr;
    if (dx12 && resource && subresource && observer.WatchDepthTargets()) {
      allocation_desc = reinterpret_cast<ID3D12Resource*>(static_cast<uintptr_t>(resource))->GetDesc();
      candidate = &allocation_desc;
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    if (resource && !layout.width && dx12 && !candidate) {
      layout = describe(dsv12.format, reinterpret_cast<ID3D12Resource*>(static_cast<uintptr_t>(resource))->GetDesc());
    }
    if (candidate) layout = describe(dsv12.format, *candidate);
    observer.BindDepth(id, depth.handle, resource, HoldDepth(resource), subresource, layout, candidate);
#else
    observer.BindDepth(id, depth.handle, resource, HoldDepth(resource), subresource, candidate);
#endif
  });
}

inline void OnBeginRenderPass(api::command_list* list, uint32_t count, const api::render_pass_render_target_desc* colors,
                              const api::render_pass_depth_stencil_desc* depth) noexcept {
  if (SceneDepthArmed()) Observe([&] { observer.InvalidateDepthRecording(list->get_native()); });
  std::array<api::resource_view, D3D12_SIMULTANEOUS_RENDER_TARGET_COUNT> stored{};
  uint32_t n = 0;
  if (observer.DirectVelocity()) {
    for (; colors && n < count && n < stored.size(); ++n) {
      const auto& target = colors[n];
      if (!target.view.handle || target.load_op == api::render_pass_load_op::no_access) continue;
      if (target.load_op != api::render_pass_load_op::load || target.store_op != api::render_pass_store_op::store) {
        OnColorClear(list, target.view, nullptr, 0, nullptr);
      }
      if (target.store_op == api::render_pass_store_op::store) stored[n] = target.view;
    }
  }
  if (depth && depth->view.handle && observer.WatchDepthTargets()) {
    if (depth->depth_load_op != api::render_pass_load_op::load || depth->depth_store_op != api::render_pass_store_op::store) {
      Observe([&] { observer.DepthOverwrite(ListKey(list), list->get_device()->get_resource_from_view(depth->view).handle); });
    }
    if (depth->depth_store_op != api::render_pass_store_op::store) depth = nullptr;
  }
  OnRenderTargets(list, n, n ? stored.data() : nullptr, depth != nullptr ? depth->view : api::resource_view{});
}

inline void OnEndRenderPass(api::command_list* list) noexcept {
  OnRenderTargets(list, 0, nullptr, {});
}

inline void OnDescriptors(api::command_list* list, api::shader_stage stages, api::pipeline_layout layout,
                          uint32_t parameter, const api::descriptor_table_update& update) noexcept {
  Observe([&] {
    // Geometry transforms can live in any pre-rasterization stage.
    constexpr auto geometry = api::shader_stage::vertex | api::shader_stage::hull
                              | api::shader_stage::domain | api::shader_stage::geometry
                              | api::shader_stage::mesh | api::shader_stage::amplification;
    if ((stages & geometry) == api::shader_stage{} || update.type != api::descriptor_type::constant_buffer
        || update.descriptors == nullptr) return;
    const uint64_t id = ObserveList(list);
    if (id == 0) return;
    auto* device = list->get_device();
    const auto* ranges = static_cast<const api::buffer_range*>(update.descriptors);
    for (uint32_t index = 0; index < update.count; ++index) {
      if (device->get_api() == api::device_api::d3d11 || ranges[index].size != UINT64_MAX) {
        RememberBuffer(device, ranges[index].buffer);
      }
      observer.BindBuffer(id, static_cast<uint32_t>(stages), layout.handle, parameter, update.binding + index,
                          ranges[index].buffer.handle, ranges[index].offset, ranges[index].size);
    }
  });
}

inline void OnTables(api::command_list* list, api::shader_stage stages, api::pipeline_layout layout,
                     uint32_t first, uint32_t count, const api::descriptor_table* tables) noexcept {
  Observe([&] {
    if ((stages & api::shader_stage::all_graphics) == api::shader_stage{}) return;
    if (const uint64_t id = ObserveList(list); id != 0) {
      // SetGraphicsRootDescriptorTable publishes one graphics root at a time.
      observer.BindLayout(id, layout.handle, first, count, false, count == 1 && tables ? tables[0].handle : 0);
    }
  });
}

inline void OnDestroyLayout(api::device* device, api::pipeline_layout layout) noexcept {
  Observe([&] { observer.RemoveLayout(device->get_native(), layout.handle); });
}

inline void OnConstants(api::command_list* list, api::shader_stage stages, api::pipeline_layout layout,
                        uint32_t parameter, uint32_t first, uint32_t count, const void* values) noexcept {
  Observe([&] {
    if ((stages & api::shader_stage::all_graphics) == api::shader_stage{}) return;
    if (const uint64_t id = ObserveList(list); id != 0) {
      observer.PushConstants(id, static_cast<uint32_t>(stages), layout.handle, parameter, first, count, values);
    }
  });
}

inline bool OnDraw(api::command_list* list, uint32_t count, uint32_t instances, uint32_t, uint32_t) noexcept {
  Observe([&] {
    if (count == 0 || instances == 0) return;
    const uint64_t id = ObserveList(list);
    if (id == 0) return;
    const auto expected = observer.ImmediateBindings(id);
    if (!expected) {
      const Observer::ImmediateDrawBindings inactive;
      observer.DrawGeometry(id, nullptr, false, &inactive);
      return;
    }

    auto* native = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(list->get_native()));
    Microsoft::WRL::ComPtr<ID3D11DepthStencilView> dsv;
    native->OMGetRenderTargets(0, nullptr, &dsv);
    if (dsv == nullptr) return;
    UINT viewport_count = 0;
    native->RSGetViewports(&viewport_count, nullptr);
    if (viewport_count != 1) return;
    D3D11_VIEWPORT viewport;
    native->RSGetViewports(&viewport_count, &viewport);
    const auto native_dsv = reinterpret_cast<uintptr_t>(dsv.Get());
    auto surface = observer.DepthBinding(id, native_dsv).value_or(Surface{.depth_view = native_dsv});
    if (!surface.depth_owner) {
      Microsoft::WRL::ComPtr<ID3D11Resource> depth;
      dsv->GetResource(&depth);
      surface.depth_resource = reinterpret_cast<uintptr_t>(depth.Get());
      surface.depth_owner = HoldDepth(surface.depth_resource);
      surface.depth_subresource = ReadDx11DepthSubresource(dsv.Get());
      observer.BindDepth(id, native_dsv, surface.depth_resource, surface.depth_owner, surface.depth_subresource);
    }
    surface.viewport = {viewport.TopLeftX, viewport.TopLeftY, viewport.Width, viewport.Height,
                        viewport.MinDepth, viewport.MaxDepth};
    if (expected->ranges.empty()) {
      observer.DrawGeometry(id, &surface, false, &*expected);
      return;
    }

    Microsoft::WRL::ComPtr<ID3D11DeviceContext1> ranged;
    if (FAILED(native->QueryInterface(IID_PPV_ARGS(&ranged)))) {
      observer.DrawGeometry(id, &surface, true, &*expected);
      return;
    }
    const bool verified = std::ranges::all_of(expected->ranges, [&ranged](const BindingLocation& binding) {
      Microsoft::WRL::ComPtr<ID3D11Buffer> buffer;
      UINT first = 0, count = 0;
      switch (static_cast<api::shader_stage>(binding.stages)) {
        case api::shader_stage::vertex:
          ranged->VSGetConstantBuffers1(binding.slot, 1, &buffer, &first, &count);
          break;
        case api::shader_stage::hull:
          ranged->HSGetConstantBuffers1(binding.slot, 1, &buffer, &first, &count);
          break;
        case api::shader_stage::domain:
          ranged->DSGetConstantBuffers1(binding.slot, 1, &buffer, &first, &count);
          break;
        case api::shader_stage::geometry:
          ranged->GSGetConstantBuffers1(binding.slot, 1, &buffer, &first, &count);
          break;
        default:
          return false;
      }
      if (buffer == nullptr || reinterpret_cast<uintptr_t>(buffer.Get()) != binding.resource
          || static_cast<uint64_t>(first) * 16 != binding.offset) return false;
      D3D11_BUFFER_DESC desc;
      buffer->GetDesc(&desc);
      if (binding.offset >= desc.ByteWidth) return false;
      return std::min(static_cast<uint64_t>(count) * 16, static_cast<uint64_t>(desc.ByteWidth - binding.offset)) == binding.size;
    });
    observer.DrawGeometry(id, &surface, !verified, &*expected);
  });
  return false;
}

inline bool OnDrawIndexed(api::command_list* list, uint32_t count, uint32_t instances, uint32_t, int32_t, uint32_t) noexcept {
  return OnDraw(list, count, instances, 0, 0);
}

inline bool OnIndirect(api::command_list* list, api::indirect_command command, api::resource, uint64_t, uint32_t count, uint32_t) noexcept {
  Observe([&] {
    if (count == 0) return;
    if (const auto id = ObserveList(list); id != 0) {
      observer.IndirectCommands(id, command == api::indirect_command::draw || command == api::indirect_command::draw_indexed);
    }
  });
  return false;
}

inline void OnExecute(api::command_queue* queue, api::command_list* list) noexcept {
  Observe([&] {
    if (queue->get_device()->get_api() != api::device_api::d3d12) return;
    // ReShade reports the list before the native call and cannot order
    // concurrent submissions. Only associate its native recording here.
    static_cast<void>(ObserveList(list));
  });
}

inline void OnExecuteSecondary(api::command_list* parent, api::command_list* child) noexcept {
  Observe([&] {
    const uint64_t parent_id = ObserveList(parent);
    if (parent_id != 0) {
      observer.ExecuteSecondary(parent_id, ObserveList(child));
    }
  });
}

inline bool events_installed = false;

}  // namespace internal

// Process-lifetime totals for watched D3D11 constant buffers. The update
// callbacks observe the native call inputs before execution; they do not
// prove that those bytes were applied or used by a draw.
inline Dx11CpuEventCounts ReadDx11CpuEventCounts() noexcept {
  return {.initial_data = internal::d11_initial_data.load(std::memory_order_relaxed),
          .immediate_updates_seen = internal::d11_immediate_updates.load(std::memory_order_relaxed),
          .deferred_updates_recorded = internal::d11_deferred_updates.load(std::memory_order_relaxed),
          .write_maps_seen = internal::d11_write_maps.load(std::memory_order_relaxed)};
}

inline void InvalidateDepthRecording(ID3D12GraphicsCommandList* list, bool indirect = false) noexcept {
  if (SceneDepthArmed()) internal::Observe([&] {
    observer.InvalidateDepthRecording(reinterpret_cast<uintptr_t>(list), indirect);
  });
}

inline void NativeDepthOverwrite(ID3D12GraphicsCommandList* list, ID3D12Resource* destination,
                                 bool velocity = false) noexcept {
  if (!velocity && !SceneDepthArmed()) return;
  internal::Observe([&] { observer.NativeDepthOverwrite(reinterpret_cast<uintptr_t>(list), reinterpret_cast<uintptr_t>(destination)); });
}

// Only the post-forward native hook publishes a transfer. ReShade's earlier,
// cancellable copy events remain useful for rejecting unrelated overwrites.
inline void NativeDepthCopy(ID3D12GraphicsCommandList* list, ID3D12Resource* source, ID3D12Resource* destination,
                            bool unpredicated, const D3D12_BOX* box = nullptr) noexcept {
  if (!SceneDepthArmed()) return;
  if (!unpredicated || !source || !destination || source == destination) return NativeDepthOverwrite(list, destination);
  internal::Observe([&] {
    const auto query = observer.BeginDepthCopy(reinterpret_cast<uintptr_t>(list), reinterpret_cast<uintptr_t>(source),
                                               reinterpret_cast<uintptr_t>(destination));
    if (!query) return;
    const auto from = source->GetDesc();
    if (!internal::WholeColorCopy(from, destination->GetDesc(), query->width, query->height, box)) return;
    Microsoft::WRL::ComPtr<ID3D12Device> device, output_device;
    D3D12_FEATURE_DATA_FORMAT_INFO format{.Format = from.Format};
    if (FAILED(source->GetDevice(IID_PPV_ARGS(&device))) || reinterpret_cast<uintptr_t>(device.Get()) != query->device
        || FAILED(destination->GetDevice(IID_PPV_ARGS(&output_device))) || output_device.Get() != device.Get()
        || FAILED(device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_INFO, &format, sizeof(format))) || format.PlaneCount != 1) return;
    observer.FinishDepthCopy(*query, query->allocation(source), query->allocation(destination));
  });
}

inline void NativeDepthCopyRegion(ID3D12GraphicsCommandList* list, const D3D12_TEXTURE_COPY_LOCATION* source,
                                  const D3D12_TEXTURE_COPY_LOCATION* destination, UINT x, UINT y, UINT z,
                                  const D3D12_BOX* box, bool unpredicated) noexcept {
  if (!SceneDepthArmed()) return;
  if (!internal::BaseColorRegion(source, destination, x, y, z)) {
    return NativeDepthOverwrite(list, destination ? destination->pResource : nullptr);
  }
  NativeDepthCopy(list, source->pResource, destination->pResource, unpredicated, box);
}

inline void NativeDepthBarriers(ID3D12GraphicsCommandList* list, UINT count,
                                const D3D12_RESOURCE_BARRIER* barriers, bool velocity = false,
                                Observer::PlacementReader placement_of = nullptr) noexcept {
  if ((!velocity && !SceneDepthArmed()) || count == 0) return;
  if (!barriers) return InvalidateDepthRecording(list);
  internal::Observe([&] { observer.DepthBarriers(reinterpret_cast<uintptr_t>(list), {barriers, count}, placement_of); });
}

inline void NativeDepthLayouts(ID3D12GraphicsCommandList* list, UINT count,
                               const D3D12_BARRIER_GROUP* groups, bool velocity = false) noexcept {
  if ((!velocity && !SceneDepthArmed()) || !count) return;
  if (!groups) return InvalidateDepthRecording(list);
  internal::Observe([&] { observer.DepthLayouts(reinterpret_cast<uintptr_t>(list), {groups, count}); });
}

inline void NativeDepthMrtPipeline(ID3D12GraphicsCommandList* list, ID3D12PipelineState* pipeline, bool clear_state = false) noexcept {
  if (!observer.DepthMrtArmed()) return;
  internal::Observe([&] {
    const auto metadata = mrt::Binding(pipeline);
    const auto formats = metadata.value_or(mrt::Pipeline{});
    observer.DepthMrtPipeline(reinterpret_cast<uintptr_t>(list), metadata ? std::optional{formats.reversed} : std::nullopt,
                              formats.color, formats.auxiliary, clear_state);
  });
}

inline void NativeDepthDraw(ID3D12GraphicsCommandList* list, UINT count, UINT instances, bool unpredicated,
                            bool velocity = false) noexcept {
  if ((!velocity && !SceneDepthArmed()) || !count || !instances) return;
  internal::Observe([&] { observer.DepthDraw(reinterpret_cast<uintptr_t>(list), unpredicated); });
}

inline void NativeDepthClear(ID3D12GraphicsCommandList* list, D3D12_CPU_DESCRIPTOR_HANDLE dsv,
                             D3D12_CLEAR_FLAGS flags, float depth, UINT rect_count) noexcept {
  if ((!SceneDepthArmed() && !observer.WatchDepthTargets()) || !(flags & D3D12_CLEAR_FLAG_DEPTH)) return;
  internal::Observe([&] {
    const auto reversed = rect_count ? std::nullopt : scene_depth::FromClear(depth);
    observer.DepthClear(reinterpret_cast<uintptr_t>(list), dsv.ptr, reversed, !rect_count);
  });
}

inline std::optional<DepthSource> CloseDepth(ID3D12GraphicsCommandList* list) noexcept {
  std::optional<DepthSource> result;
  if (SceneDepthArmed()) internal::Observe([&] { result = observer.CloseDepth(reinterpret_cast<uintptr_t>(list)); });
  return result;
}

// Call on the native queue only after the ordered forward actually submits
// every list and before another submit can overtake this publication.
inline void NativeSubmit(ID3D12CommandQueue* queue, UINT count, ID3D12CommandList* const* lists,
#if defined(NR_NEXUS_DEV_CONTROL)
                         bool system_present = false, const SubmitSite& site = {}) noexcept {
#else
                         bool system_present = false) noexcept {
#endif
  if (queue == nullptr || count == 0 || lists == nullptr) return;
  internal::Observe([&] {
    const auto source = internal::NativeQueueIdentity(queue);
    if (source.device == 0) return;
#if defined(NR_NEXUS_DEV_CONTROL)
    observer.NativeSubmit(source, queue->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT, {lists, count}, system_present, site);
#else
    observer.NativeSubmit(source, queue->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT, {lists, count}, system_present);
#endif
  });
}

// The caller reports foreign lists after actual forward. This path only
// invalidates provenance and never adopts foreign draws or payloads.
inline void NativeForeignSubmit(ID3D12CommandQueue* queue, UINT count, ID3D12CommandList* const* lists) noexcept {
  if (queue == nullptr || count == 0 || lists == nullptr) return;
  internal::Observe([&] {
    const auto source = internal::NativeQueueIdentity(queue);
    if (source.device == 0) return;
    observer.NativeForeignSubmit(source, {lists, count});
  });
}

// The producer certifies that this SDK immediate list writes only private
// resources. Registration is scoped to the native list and owning queue.
inline void RegisterPrivateImmediateList(reshade::api::command_queue* queue, reshade::api::command_list* list) noexcept {
  if (queue == nullptr || list == nullptr) return;
  internal::Observe([&] {
    auto* device = queue->get_device();
    if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12 || list->get_device() != device
        || queue->get_immediate_command_list() != list) return;
    observer.RegisterPrivateImmediateList(SourceIdentity(queue), internal::ListKey(list), list->get_native());
  });
}

inline void InvalidateNativeSubmission(ID3D12CommandQueue* queue) noexcept {
  if (queue == nullptr) return;
  internal::Observe([&] { observer.InvalidateNativeSubmission(internal::NativeQueueIdentity(queue)); });
}

// clang-format off
#define NR_NEXUS_STANDALONE_CAMERA_EVENTS(Event) \
  Event(init_resource, OnInitResource)                          \
  Event(destroy_resource, OnDestroyResource)                    \
  Event(destroy_resource_view, OnDestroyView)                   \
  Event(destroy_device, OnDestroyDevice)                        \
  Event(destroy_command_queue, OnDestroyQueue)                  \
  Event(init_command_list, OnInitList)                          \
  Event(destroy_command_list, OnDestroyList)                    \
  Event(close_command_list, OnCloseList)                        \
  Event(reset_command_list, OnResetList)                        \
  Event(update_buffer_region, OnUpdateBuffer)                   \
  Event(update_buffer_region_command, OnUpdateBufferCommand)    \
  Event(map_buffer_region, OnMapBuffer)                         \
  Event(unmap_buffer_region, OnUnmapBuffer)                     \
  Event(copy_buffer_region, OnCopyBuffer)                       \
  Event(copy_resource, OnCopyResource)                          \
  Event(copy_texture_region, OnCopyTexture)                     \
  Event(copy_buffer_to_texture, OnBufferToTexture)              \
  Event(resolve_texture_region, OnResolveTexture)               \
  Event(init_pipeline, OnInitDepthPipeline)                     \
  Event(bind_pipeline, OnBindDepthPipeline)                     \
  Event(bind_scissor_rects, OnScissors)                         \
  Event(clear_depth_stencil_view, OnDepthClear)                 \
  Event(clear_render_target_view, OnColorClear)                 \
  Event(bind_viewports, OnViewports)                            \
  Event(bind_render_targets_and_depth_stencil, OnRenderTargets) \
  Event(begin_render_pass, OnBeginRenderPass)                   \
  Event(end_render_pass, OnEndRenderPass)                       \
  Event(push_descriptors, OnDescriptors)                        \
  Event(bind_descriptor_tables, OnTables)                       \
  Event(destroy_pipeline_layout, OnDestroyLayout)               \
  Event(push_constants, OnConstants)                            \
  Event(draw, OnDraw)                                           \
  Event(draw_indexed, OnDrawIndexed)                            \
  Event(draw_or_dispatch_indirect, OnIndirect)                  \
  Event(execute_command_list, OnExecute)                        \
  Event(execute_secondary_command_list, OnExecuteSecondary)
// clang-format on

inline void Install() {
  if (internal::events_installed) return;
#if defined(NR_NEXUS_DEV_CONTROL)
  // Isolate generic capture from the virtual-camera path in a DEV comparison.
  bool skip_observer = false;
  if (reshade::get_config_value(nullptr, "RenoDX.DLSS5", "NRDevXeFGSkipCameraObserver", skip_observer)
      && skip_observer) return;
#endif
#define NR_NEXUS_CAMERA_REGISTER(event, callback) reshade::register_event<reshade::addon_event::event>(&internal::callback);
  NR_NEXUS_STANDALONE_CAMERA_EVENTS(NR_NEXUS_CAMERA_REGISTER)
#undef NR_NEXUS_CAMERA_REGISTER
  internal::events_installed = true;
}

inline void UnregisterEvents() {
  if (internal::events_installed) {
#define NR_NEXUS_CAMERA_UNREGISTER(event, callback) reshade::unregister_event<reshade::addon_event::event>(&internal::callback);
    NR_NEXUS_STANDALONE_CAMERA_EVENTS(NR_NEXUS_CAMERA_UNREGISTER)
#undef NR_NEXUS_CAMERA_UNREGISTER
    internal::events_installed = false;
  }
}

inline void Stop() {
  UnregisterEvents();
  observer.Clear();
}

#undef NR_NEXUS_STANDALONE_CAMERA_EVENTS

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_camera_source
