/*
 * Copyright (C) 2026
 * Portions adapted from MFG Unlocker v1.8.2, live_d3d12.cpp
 * Copyright (c) 2026 Michael Robles
 * SPDX-License-Identifier: MIT
 */
#pragma once

// Included in dlss5::internal. Share the renderer's descriptor copies and the
// exact compute shadow used by injection. Never substitute a game Map result.
namespace embedded_fsr2 {

namespace api = reshade::api;
namespace bind = ::scene_feed::d3d12_bindings;
namespace chain = scene_feed::fsr2_dx12;
using Device = native_renderer::Device;

#if defined(NR_NEXUS_DEV_CONTROL)
// Counts describe CPU recognition and recording only. NR, SR and FG
// publish their own consumption and presentation receipts.
namespace diagnostics {
inline std::atomic_uint64_t layouts, listed, owned, armed, eligible, shadows, rooted, heaps, reflected, input_views;
inline std::atomic_uint64_t dispatches, bindings, pyramids, inputs, accumulations, readable, constants, matches, replacements;
}  // namespace diagnostics
#endif

inline const GUID kShader = ModuleScopedGuid(
    {0x78f87879, 0x5e9d, 0x4f8f, {0x82, 0x93, 0xb9, 0x6d, 0x42, 0x64, 0xb4, 0xae}});

inline std::shared_ptr<Device> Owner(api::device* host) {
  if (!host || host->get_api() != api::device_api::d3d12) return {};
  auto* device = reinterpret_cast<ID3D12Device*>(host->get_native());
  if (auto owner = native_renderer::FindDevice(device)) return owner;
  // InstallDevice publishes the unwrapped entry. Avoid another COM
  // query on the ordinary path or different keys for one host.
  if (!renodx::utils::directx::NativeFromReShadeProxy(&device)) return {};
  return native_renderer::FindDevice(device);
}

// Root signatures, shader declarations and upload allocations routinely
// predate the first swapchain and the first consumer request.
inline void OnLayout(ID3D12Device* device, ID3D12RootSignature* root, const D3D12_ROOT_SIGNATURE_DESC1& source) {
  const auto owner = native_renderer::FindDevice(device);
  if (!owner) return;
  bind::RootLayout layout;
  if (!bind::BuildLayoutOf(source, layout)) return;
  std::unique_lock lock(owner->mutex);
  owner->scene_layouts.insert_or_assign(root, std::move(layout));
#if defined(NR_NEXUS_DEV_CONTROL)
  diagnostics::layouts.fetch_add(1, std::memory_order_relaxed);
#endif
}

inline void DestroyLayout(api::device* host, api::pipeline_layout layout) {
  if (const auto owner = Owner(host)) {
    std::unique_lock lock(owner->mutex);
    owner->scene_layouts.erase(reinterpret_cast<ID3D12RootSignature*>(layout.handle));
  }
}

struct Shader {
  ::scene_feed::shader_threads::Group threads;
  bind::Place final_uav;
  bool reflected = false;
  uint32_t count = 0;
  std::array<bind::ShaderRegisters, 64> ranges;
};

inline void InitPipeline(api::device* host, api::pipeline_layout, uint32_t count,
                         const api::pipeline_subobject* parts, api::pipeline pipeline) {
  if (!host || host->get_api() != api::device_api::d3d12 || !pipeline.handle || !parts) return;
  for (const auto& part : std::span(parts, count)) {
    if (part.type != api::pipeline_subobject_type::compute_shader || !part.count || !part.data) continue;
    const auto& code = *static_cast<const api::shader_desc*>(part.data);
    if (!code.code || !code.code_size) return;
    Shader shader{};
    shader.threads = ::scene_feed::shader_threads::Read(code.code, code.code_size);
    shader.reflected = bind::ReadShader(code.code, code.code_size, shader.ranges.data(),
                                        static_cast<uint32_t>(shader.ranges.size()), shader.count);
    auto* state = reinterpret_cast<ID3D12PipelineState*>(pipeline.handle);
    const auto size = offsetof(Shader, ranges) + shader.count * sizeof(bind::ShaderRegisters);
    state->SetPrivateData(kShader, static_cast<UINT>(size), &shader);
    return;
  }
}

inline void InitResource(api::device* host, const api::resource_desc& desc, const api::subresource_data*,
                         api::resource_usage, api::resource resource) {
  if (desc.type != api::resource_type::buffer || desc.heap != api::memory_heap::cpu_to_gpu || !resource.handle) return;
  GuardHook([&] {
    const auto owner = Owner(host);
    if (!owner) return;
    auto* buffer = reinterpret_cast<ID3D12Resource*>(resource.handle);
    const auto address = buffer->GetGPUVirtualAddress();
    if (!address) return;
    std::unique_lock lock(owner->mutex);
    owner->scene_resources[buffer].upload = address;
    owner->scene_uploads[address] = {buffer, desc.buffer.size};
  });
}

inline void DestroyResource(api::device* host, api::resource resource) {
  if (const auto owner = Owner(host)) {
    auto* released = reinterpret_cast<ID3D12Resource*>(resource.handle);
    std::unique_lock lock(owner->mutex);
    const auto at = owner->scene_resources.find(released);
    if (at == owner->scene_resources.end()) return;
    if (at->second.upload) {
      const auto upload = owner->scene_uploads.find(at->second.upload);
      if (upload != owner->scene_uploads.end() && upload->second.buffer == released) owner->scene_uploads.erase(upload);
    }
    owner->scene_resources.erase(at);
  }
}

// A pointer is meaningful only within the current CPU recording. D3D12
// serializes mutation of one list, including native and public callbacks.
struct Recording {
  struct Transition {
    ID3D12Resource* resource;
    std::optional<D3D12_RESOURCE_STATES> state;
  };
  chain::BuiltUpscaler built;
  ID3D12Resource* final_image = nullptr;
  std::vector<Transition> transitions;
  uint64_t generation = 0, serial = 0;
  bool predicated = false, observing = false;
  // A hint across resets, never a receipt. Only the PSO and UAV bound
  // during this dispatch can identify a returning game writer.
  uint32_t final_x = 0, final_y = 0;

  void Reset() {
    built.Reset();
    final_image = nullptr;
    transitions.clear();
    generation = scene_feed::Generation();
    ++serial;
    predicated = false;
  }

  void Write(ID3D12Resource* resource) noexcept {
    built.Write(resource);
    if (final_image == resource) final_image = nullptr;
  }

  void Resolve(chain::Binding* binding) const {
    const auto last = std::find_if(transitions.rbegin(), transitions.rend(),
        [&](const auto& change) { return change.resource == binding->resource; });
    // With no later barrier, retain the actual compute read/UAV binding.
    // A split or incompatible layout affects only this particular image.
    if (last != transitions.rend()) {
      binding->state = last->state.value_or(static_cast<D3D12_RESOURCE_STATES>(UINT_MAX));
    }
  }
};

// Backed by the existing ReShade/native list lifetime registry.
inline Recording* Find(ID3D12GraphicsCommandList* list) noexcept;

inline void Arm(ID3D12GraphicsCommandList* list) {
  if (!EmbeddedFsr2Requested()) return;
  auto* recording = Find(list);
  if (recording && !recording->observing) {
    recording->observing = InstallCommandListStateHooks(list) && InstallPresentSourceHooks(list);
  }
}

inline void Reset(ID3D12GraphicsCommandList* list) noexcept {
  if (auto* recording = Find(list)) recording->Reset();
}

inline void Write(ID3D12GraphicsCommandList* list, ID3D12Resource* resource) noexcept {
  if (resource && !SuppressCommandStateObservation() && EmbeddedFsr2Requested()) {
    if (auto* recording = Find(list)) recording->Write(resource);
  }
}

inline void ClearDepth(ID3D12GraphicsCommandList* list, D3D12_CPU_DESCRIPTOR_HANDLE descriptor,
                       D3D12_CLEAR_FLAGS flags, float value, UINT count, const D3D12_RECT* rects);

inline void Barriers(ID3D12GraphicsCommandList* list, UINT count, const D3D12_RESOURCE_BARRIER* barriers) {
  if (!barriers || !EmbeddedFsr2Requested()) return;
  auto* recording = Find(list);
  if (!recording) return;
  for (const auto& barrier : std::span(barriers, count)) {
    if (barrier.Type == D3D12_RESOURCE_BARRIER_TYPE_ALIASING) {
      const auto& alias = barrier.Aliasing;
      recording->built.Alias(alias.pResourceBefore, alias.pResourceAfter,
                             native_renderer::PlacementOf, &recording->final_image);
    } else if (barrier.Type == D3D12_RESOURCE_BARRIER_TYPE_TRANSITION) {
      const auto& change = barrier.Transition;
      if (change.Subresource && change.Subresource != D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES) continue;
      if (barrier.Flags == D3D12_RESOURCE_BARRIER_FLAG_BEGIN_ONLY) {
        recording->transitions.push_back({change.pResource, std::nullopt});
      } else {
        recording->transitions.push_back({change.pResource, change.StateAfter});
        recording->built.Transition(change.pResource, change.StateAfter);
      }
    }
  }
}

inline void Layouts(ID3D12GraphicsCommandList* list, UINT count, const D3D12_BARRIER_GROUP* groups) {
  if (!groups || !EmbeddedFsr2Requested()) return;
  auto* recording = Find(list);
  if (!recording) return;
  for (const auto& group : std::span(groups, count)) {
    if (group.Type != D3D12_BARRIER_TYPE_TEXTURE || !group.pTextureBarriers) continue;
    for (const auto& barrier : std::span(group.pTextureBarriers, group.NumBarriers)) {
      const auto layout = ::scene_feed::order::Layout::Read(barrier);
      if (!::scene_feed::order::IncludesBase(layout.range)) continue;
      if (layout.discard) recording->Write(barrier.pResource);
      // The inline SDK importer currently restores legacy state masks.
      // Only the specific image with an enhanced layout is affected.
      recording->transitions.push_back({barrier.pResource, std::nullopt});
    }
  }
}

// A CBV can be a root GPU address or a copied heap entry. Read only the part
// inspected by live_policy::ReadFsr2 (128 floats, including its layout scan).
// UPLOAD buffers are permanently GPU-read-only. Do not map DEFAULT resources,
// copy a game's recorded pointer or wait for a GPU readback.
struct Source {
  const RootArgumentState* constants = nullptr;
  uint64_t address = 0, bytes = 0;

  size_t Read(Device& owner, std::span<float> values) const {
    if (constants) {
      uint32_t first = 0, count = 0;
      if (!constants->NextConstantRun(0, &first, &count) || first != 0) return 0;
      std::memcpy(values.data(), constants->constants, count * sizeof(float));
      return count;
    }
    // Only resolve upload allocations on the few candidate passes. The VA
    // table is borrowed. Keep the selected allocation alive across Map.
    Microsoft::WRL::ComPtr<ID3D12Resource> buffer;
    uint64_t offset = 0, size = (std::min<uint64_t>)(bytes, values.size_bytes());
    {
      std::shared_lock lock(owner.mutex);
      auto at = owner.scene_uploads.upper_bound(address);
      if (at == owner.scene_uploads.begin()) return 0;
      --at;
      offset = address - at->first;
      if (offset >= at->second.size) return 0;
      size = (std::min)(size, at->second.size - offset);
      buffer = at->second.buffer;
    }
    if (!buffer || !size || offset > SIZE_MAX - size) return 0;
    const D3D12_RANGE range{static_cast<SIZE_T>(offset), static_cast<SIZE_T>(offset + size)}, written{};
    auto& reading = temporal_backend::standalone_camera_source::reading_upload;
    const auto previous = std::exchange(reading, reinterpret_cast<uintptr_t>(buffer.Get()));
    void* mapped = nullptr;
    const bool success = SUCCEEDED(buffer->Map(0, &range, &mapped));
    if (success) {
      if (mapped) std::memcpy(values.data(), static_cast<const std::byte*>(mapped) + range.Begin, static_cast<size_t>(size));
      buffer->Unmap(0, &written);
    }
    reading = previous;
    return success && mapped ? static_cast<size_t>(size / sizeof(float)) : 0;
  }
};

// Adapted from TableView, ReadPlace, AddRead/AddWrite and GatherPass. The
// upstream bounds cover the FSR2 passes and keep unbounded tables finite.
struct Gather {
  std::array<chain::Binding, 16> reads;
  std::array<chain::Binding, 8> writes;
  std::array<Source, 4> sources;
  size_t read_count = 0, write_count = 0, source_count = 0;
  bool unknown_writes = false;
  uint64_t heap_gpu = 0, heap_cpu = 0;
  uint32_t heap_size = 0, stride = 0;
  bind::Place target_slot;

  void Read(const Device& owner, const ComputeStateFields& state, const Shader& shader,
            const bind::RootLayout& layout, bool output_only) {
    const auto constant = [&](uint64_t address, uint64_t size) {
      if (!address || source_count == sources.size()) return;
      sources[source_count++] = {.address = address, .bytes = size};
    };
    const auto place = [&](bind::Register kind, bind::Place slot, bool declared) {
      const bool write = kind == bind::Register::eWrite;
      const auto missing = [&] { unknown_writes |= write && declared; };
      if (slot.parameter < 0 || static_cast<size_t>(slot.parameter) >= layout.parameters.size()) return missing();
      const auto& arg = state.root_arguments[slot.parameter];
      if (!slot.table) {
        if (kind == bind::Register::eConstants) {
          if (arg.kind == RootArgumentKind::kConstantBufferView) constant(arg.address, UINT64_MAX);
          if (arg.kind == RootArgumentKind::kConstants && source_count < sources.size()) {
            sources[source_count++] = {.constants = &arg};
          }
        } else if (write && arg.kind == RootArgumentKind::kUnorderedAccessView) {
          unknown_writes = true;  // A buffer side effect cannot be replaced by one output texture.
        }
        return;
      }
      if (arg.kind != RootArgumentKind::kTable || !stride || arg.address < heap_gpu) return missing();
      const auto delta = arg.address - heap_gpu;
      const auto index = delta / stride + slot.offset;
      if (delta % stride || index >= heap_size) return missing();
      const auto at = owner.descriptors.find(static_cast<SIZE_T>(heap_cpu + index * stride));
      if (at == owner.descriptors.end() || at->second.scene.kind != kind) return missing();
      const auto& view = at->second.scene;
      if (!view.address) return;  // A real null descriptor.
      if (kind == bind::Register::eConstants) return constant(view.address, view.detail);
      auto* resource = reinterpret_cast<ID3D12Resource*>(view.address);
      const auto found = owner.scene_resources.find(resource);
      if (found == owner.scene_resources.end() || found->second.generation != view.generation) return missing();
      auto binding = found->second.texture;
      if (!binding.resource) {
        unknown_writes |= write;
        return;
      }
      if (view.detail) binding.format = static_cast<DXGI_FORMAT>(view.detail);
      binding.whole &= view.whole;
      binding.width = (std::max)(1u, binding.width >> view.mip);
      binding.height = (std::max)(1u, binding.height >> view.mip);
      const auto append = [&](auto& items, size_t& count) {
        for (size_t i = 0; i < count; ++i) {
          if (items[i].resource == resource && items[i].width == binding.width && items[i].height == binding.height) return;
        }
        if (count < items.size()) items[count++] = binding;
        else unknown_writes |= write;
      };
      if (write) {
        target_slot = slot;
        binding.state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        append(writes, write_count);
      } else {
        append(reads, read_count);
      }
    };
    if (output_only) {
      place(bind::Register::eWrite, shader.final_uav, true);
      return;
    }
    constexpr uint32_t RANGE_CAP = 16;
    if (shader.reflected) {
      for (const auto& range : std::span(shader.ranges).first(shader.count)) {
        const auto end = (std::min)(uint64_t{range.upper} + 1, uint64_t{range.lower} + RANGE_CAP);
        for (uint64_t reg = range.lower; reg < end; ++reg) {
          place(range.kind, bind::Locate(layout, range.kind, range.space, static_cast<uint32_t>(reg), false),
                range.upper != UINT32_MAX);
        }
      }
      return;
    }
    for (size_t i = 0; i < layout.parameters.size(); ++i) {
      const auto& parameter = layout.parameters[i];
      if (parameter.type != bind::Parameter::eTable) {
        const auto kind = parameter.type == bind::Parameter::eRead ? bind::Register::eRead
            : parameter.type == bind::Parameter::eWrite ? bind::Register::eWrite : bind::Register::eConstants;
        place(kind, {static_cast<int>(i), 0, false}, false);
        continue;
      }
      for (const auto& range : std::span(layout.ranges).subspan(parameter.firstRange, parameter.rangeCount)) {
        for (uint32_t slot = 0; slot < (std::min)(range.count, RANGE_CAP); ++slot) {
          place(range.kind, {static_cast<int>(i), range.offset + slot, true}, false);
        }
      }
    }
  }
};

inline bool Dispatch(api::command_list* commands, uint32_t x, uint32_t y, uint32_t z) {
  if (!commands || !x || !y || !z || commands->get_device()->get_api() != api::device_api::d3d12) return false;
  const bool output_only = !scene_feed::Enabled();
  if ((output_only && z != 1) || !EmbeddedFsr2Requested(output_only)) return false;
  const CallbackScope callback;
  if (!callback) return false;
  bool replaced = false;
  GuardHook([&] {
    auto* list = reinterpret_cast<ID3D12GraphicsCommandList*>(commands->get_native());
    auto* recording = Find(list);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (!output_only) diagnostics::dispatches.fetch_add(1, std::memory_order_relaxed);
#endif
    if (!recording || (output_only && (recording->final_x != x || recording->final_y != y))) return;
#if defined(NR_NEXUS_DEV_CONTROL)
    if (!output_only) diagnostics::listed.fetch_add(1, std::memory_order_relaxed);
#endif
    const auto owner = Owner(commands->get_device());
    if (!owner) return;
#if defined(NR_NEXUS_DEV_CONTROL)
    if (!output_only) diagnostics::owned.fetch_add(1, std::memory_order_relaxed);
#endif
    if (!recording->observing) {
      Arm(list);
      if (!recording->observing) return;
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    if (!output_only) diagnostics::armed.fetch_add(1, std::memory_order_relaxed);
#endif
    // A second window can present in the middle of this recording.
    // Only reset/re-record or a provider change ends this list's chain.
    const auto generation = scene_feed::Generation();
    if (recording->generation != generation) {
      recording->built.Reset();
      recording->final_image = nullptr;
    }
    recording->generation = generation;
    if (recording->predicated || (z != 1 && !recording->built.Active() && !recording->final_image)) return;
#if defined(NR_NEXUS_DEV_CONTROL)
    if (!output_only) diagnostics::eligible.fetch_add(1, std::memory_order_relaxed);
#endif
    const auto observe = [&](const ComputeStateFields& state) {
#if defined(NR_NEXUS_DEV_CONTROL)
      if (!output_only) diagnostics::shadows.fetch_add(1, std::memory_order_relaxed);
#endif
      if (!state.pipeline_state || !state.compute_root_signature) return;
#if defined(NR_NEXUS_DEV_CONTROL)
      if (!output_only) diagnostics::rooted.fetch_add(1, std::memory_order_relaxed);
#endif
      Shader shader{};
      UINT bytes = sizeof(shader);
      if (FAILED(state.pipeline_state->GetPrivateData(kShader, &bytes, &shader))) shader = {};
      if (output_only && !shader.final_uav.table) return;
      Gather pass;
      for (UINT i = 0; i < state.heap_count; ++i) {
        auto* heap = state.heaps[i];
        if (!heap || heap->GetDesc().Type != D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV) continue;
        renodx::utils::directx::NativeFromReShadeProxy(&heap);
        pass.heap_gpu = heap->GetGPUDescriptorHandleForHeapStart().ptr;
        pass.heap_cpu = heap->GetCPUDescriptorHandleForHeapStart().ptr;
        pass.heap_size = heap->GetDesc().NumDescriptors;
        pass.stride = owner->scene_stride;
        break;
      }
      if (!pass.heap_size) return;
#if defined(NR_NEXUS_DEV_CONTROL)
      if (!output_only) diagnostics::heaps.fetch_add(1, std::memory_order_relaxed);
#endif
      {
        std::shared_lock lock(owner->mutex);
        const auto layout = owner->scene_layouts.find(state.compute_root_signature);
        if (layout == owner->scene_layouts.end()) return;
        pass.Read(*owner, state, shader, layout->second, output_only);
      }
      if (output_only) {
        // Scene Feed is off. No input reads, candidate search, constants or
        // takeover. Report the game's known writer to ordinary Present SR.
        if (pass.write_count == 1 && pass.writes[0].whole) {
          ObserveKnownTemporalOutput12(list, pass.writes[0].resource);
        }
        return;
      }
      // An unrelated write loses the old output association. A pass
      // that reads it in place is still processing that same image.
      if (auto* output = recording->final_image) {
        const auto uses = [output](const chain::Binding& image) { return image.resource == output; };
        if (std::ranges::any_of(std::span(pass.writes).first(pass.write_count), uses)
            && std::ranges::none_of(std::span(pass.reads).first(pass.read_count), uses)) {
          recording->final_image = nullptr;
        }
      }
#if defined(NR_NEXUS_DEV_CONTROL)
      diagnostics::bindings.fetch_add(1, std::memory_order_relaxed);
      if (shader.reflected) diagnostics::reflected.fetch_add(1, std::memory_order_relaxed);
      if (pass.read_count && pass.write_count) diagnostics::input_views.fetch_add(1, std::memory_order_relaxed);
      const auto prior = recording->built.Observed();
#endif
      auto match = recording->built.Dispatch(recording->serial,
          {std::span(pass.reads).first(pass.read_count), std::span(pass.writes).first(pass.write_count),
           x, y, z, shader.threads, pass.unknown_writes},
          [&](auto accept) {
            std::array<float, 128> values;
            for (const auto& source : std::span(pass.sources).first(pass.source_count)) {
              const auto count = source.Read(*owner, values);
#if defined(NR_NEXUS_DEV_CONTROL)
              if (count) diagnostics::readable.fetch_add(1, std::memory_order_relaxed);
#endif
              if (count && accept(std::span<const float>(values).first(count))) break;
            }
          });
#if defined(NR_NEXUS_DEV_CONTROL)
      const auto& seen = match ? *match : recording->built.Observed();
      if (seen.color.resource && seen.color.resource != prior.color.resource)
        diagnostics::pyramids.fetch_add(1, std::memory_order_relaxed);
      if (seen.motion.resource && !prior.motion.resource) diagnostics::inputs.fetch_add(1, std::memory_order_relaxed);
      if (seen.accumulated.resource && !prior.accumulated.resource)
        diagnostics::accumulations.fetch_add(1, std::memory_order_relaxed);
      if (seen.numbers.found && !prior.numbers.found) diagnostics::constants.fetch_add(1, std::memory_order_relaxed);
      if (match) diagnostics::matches.fetch_add(1, std::memory_order_relaxed);
#endif
      if (!match) return;
      recording->final_x = x;
      recording->final_y = y;
      if (pass.target_slot.table && (!shader.final_uav.table || shader.final_uav.parameter != pass.target_slot.parameter
                                   || shader.final_uav.offset != pass.target_slot.offset)) {
        shader.final_uav = pass.target_slot;
        const auto size = offsetof(Shader, ranges) + shader.count * sizeof(bind::ShaderRegisters);
        state.pipeline_state->SetPrivateData(kShader, static_cast<UINT>(size), &shader);
      }
      for (auto* image : {&match->color, &match->motion, &match->depth, &match->accumulated, &match->output}) {
        if (image->resource) recording->Resolve(image);
      }
      if (match->depth.resource && !match->reversed) {
        match->reversed = temporal_backend::standalone_camera_source::observer.RecordedDepthDirection(
            reinterpret_cast<uintptr_t>(list), reinterpret_cast<uintptr_t>(match->depth.resource));
      }
      if (match->depth.resource && !match->reversed) {
        std::shared_lock lock(owner->mutex);
        const auto at = owner->scene_resources.find(match->depth.resource);
        if (at != owner->scene_resources.end()) match->reversed = at->second.reversed;
      }
      // DispatchDx12 owns the existing capture/restore envelope. Release
      // descriptor and striped shadow locks before invoking any SDK code.
      replaced = OnEmbeddedFsr2(commands, *match);
#if defined(NR_NEXUS_DEV_CONTROL)
      if (replaced) diagnostics::replacements.fetch_add(1, std::memory_order_relaxed);
#endif
      recording->final_image = match->output.resource;
    };
    if (list_state_mode.load(std::memory_order_relaxed) == kListStateObjectAttached) {
      Microsoft::WRL::ComPtr<ListStateObject> object;
      object.Attach(AcquireListState(list, false));
      if (object) observe(object->shadow);
    } else {
      std::unique_ptr<CapturedComputeState, decltype(&ReleaseCaptureSlot)> snapshot(AcquireCaptureSlot(), &ReleaseCaptureSlot);
      if (!snapshot) return;
      SeedCaptureFromShadow(list, *snapshot);
      observe(*snapshot);
    }
  });
  return replaced;
}

inline void Events(bool install) {
#define NR_EMBEDDED_FSR2_EVENT(event, method) \
  if (install) reshade::register_event<reshade::addon_event::event>(&method); \
  else reshade::unregister_event<reshade::addon_event::event>(&method)
  NR_EMBEDDED_FSR2_EVENT(init_resource, InitResource);
  NR_EMBEDDED_FSR2_EVENT(destroy_resource, DestroyResource);
  NR_EMBEDDED_FSR2_EVENT(destroy_pipeline_layout, DestroyLayout);
  NR_EMBEDDED_FSR2_EVENT(init_pipeline, InitPipeline);
  NR_EMBEDDED_FSR2_EVENT(dispatch, Dispatch);
#undef NR_EMBEDDED_FSR2_EVENT
}

}  // namespace embedded_fsr2
