/*
 * Copyright (C) 2026
 * Portions adapted from MFG Unlocker v1.8.2, live_d3d12.cpp
 * Copyright (c) 2026 Michael Robles
 * SPDX-License-Identifier: MIT
 */
#pragma once

// Included in dlss5::internal. Share the renderer's descriptor copies and the
// exact compute shadow used by injection. Never substitute a game Map result.
namespace scene_layers {
inline void Invalidate(reshade::api::command_list* list, ID3D12Resource* before, ID3D12Resource* after);
}

namespace embedded_fsr2 {

namespace api = reshade::api;
namespace bind = ::scene_feed::d3d12_bindings;
namespace chain = scene_feed::fsr2_dx12;
namespace database = scene_feed::database;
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
  Device::SceneLayout layout;
  if (!bind::BuildLayoutOf(source, layout)) return;
  auto& fingerprint = layout.fingerprint;
  fingerprint = database::Layout({layout.parameters.size(), layout.ranges.size()});
  for (const auto& entry : layout.parameters) {
    fingerprint = database::Layout({fingerprint, static_cast<uint32_t>(entry.type), static_cast<uint32_t>(entry.visibility),
        entry.firstRange, entry.rangeCount, entry.space, entry.reg, entry.values});
  }
  for (const auto& range : layout.ranges) {
    fingerprint = database::Layout({fingerprint, static_cast<uint32_t>(range.kind),
        range.space, range.base, range.count, range.offset});
  }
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

using scene_feed::shader_dx12::Shader;

inline void InitPipeline(api::device* host, api::pipeline_layout, uint32_t count,
                         const api::pipeline_subobject* parts, api::pipeline pipeline) {
  if (!host || host->get_api() != api::device_api::d3d12 || !pipeline.handle || !parts) return;
  const api::shader_desc* code = nullptr;
  bool vertex = false, compute = false;
  for (const auto& part : std::span(parts, count)) {
    if (!part.count || !part.data) continue;
    if (part.type == api::pipeline_subobject_type::vertex_shader) vertex = true;
    if (part.type != api::pipeline_subobject_type::compute_shader && part.type != api::pipeline_subobject_type::pixel_shader) continue;
    const auto* stage = static_cast<const api::shader_desc*>(part.data);
    if (!stage->code || !stage->code_size) continue;
    compute = part.type == api::pipeline_subobject_type::compute_shader;
    code = stage;
    break;
  }
  if ((!code && !vertex) || (!compute && !scene_feed::Enabled())) return;
  const auto graphics = compute ? std::span<const api::pipeline_subobject>{} : std::span(parts, count);
  const auto shader = scene_feed::shader_dx12::Read(code ? *code : api::shader_desc{}, graphics);
  if (!code && !database::program::MayMatch(shader.vertex_program)) return;
  auto* state = reinterpret_cast<ID3D12PipelineState*>(pipeline.handle);
  const auto size = offsetof(Shader, ranges) + shader.count * sizeof(bind::ShaderRegisters);
  state->SetPrivateData(kShader, static_cast<UINT>(size), &shader);
}

inline void InitResource(api::device* host, const api::resource_desc& desc, const api::subresource_data*,
                         api::resource_usage, api::resource resource) {
  if (desc.type != api::resource_type::buffer || !resource.handle || desc.heap == api::memory_heap::gpu_only
      || desc.heap == api::memory_heap::gpu_to_cpu) return;
  GuardHook([&] {
    const auto owner = Owner(host);
    if (!owner) return;
    auto* buffer = reinterpret_cast<ID3D12Resource*>(resource.handle);
    // A newer ReShade host can distinguish GPU_UPLOAD even when the
    // headers used for the add-on do not expose that heap name.
    if (desc.heap != api::memory_heap::cpu_to_gpu) {
      D3D12_HEAP_PROPERTIES heap{};
      D3D12_HEAP_FLAGS flags{};
      if (FAILED(buffer->GetHeapProperties(&heap, &flags)) || !chain::CpuUploadHeap(heap.Type)) return;
    }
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
namespace taa = scene_feed::taa_dx12;

// Only the table arguments of the graphics root are invalidated by changing
// descriptor heaps. Keep their actual GPU handles for display tracing and
// replay, alongside the existing complete compute state.
struct Graphics {
  struct Table {
    RootArgumentKind kind = RootArgumentKind::kNone;
    uint64_t address = 0;
    uint64_t offset = 0, bytes = 0;
  };
  std::array<Table, kMaxRootParameters> root_arguments{};
  ID3D12DescriptorHeap* heaps[kMaxDescriptorHeaps]{};
  UINT heap_count = 0;
  ID3D12RootSignature* signature = nullptr;
  std::array<uintptr_t, D3D12_SIMULTANEOUS_RENDER_TARGET_COUNT> targets{};
  std::array<api::resource_view, D3D12_SIMULTANEOUS_RENDER_TARGET_COUNT> views{};
  uintptr_t depth = 0;
  uint64_t window = 0;
  bool directed = false;

  void Restore(ID3D12GraphicsCommandList* list) const noexcept {
    if (!signature) return;
    const InjectedCommandScope inside;
    for (UINT i = 0; i < root_arguments.size(); ++i) {
      const auto& table = root_arguments[i];
      if (table.kind == RootArgumentKind::kTable && table.address) list->SetGraphicsRootDescriptorTable(i, {table.address});
    }
  }
};

struct Recording {
  struct Transition {
    ID3D12Resource* resource;
    std::optional<D3D12_RESOURCE_STATES> state;
  };
  chain::BuiltUpscaler built;
  taa::Batch path;
  Graphics graphics;
  api::command_list* layer_list = nullptr;  // Same lifetime as the media_color_lists entry.
  uint64_t taa_frame = 0;
  ID3D12Resource* final_image = nullptr;
  std::vector<Transition> transitions;
  uint64_t generation = 0, serial = 0;
  bool predicated = false, observing = false;

  void ResetScene() {
    built.Reset();
    final_image = nullptr;
    transitions.clear();
    path.Reset();
    graphics = {};
    taa_frame = 0;
    generation = scene_feed::Generation();
  }

  void Refresh() {
    if (generation != scene_feed::Generation()) ResetScene();
  }

  void Reset() {
    ResetScene();
    ++serial;
    predicated = false;
  }

  void Write(ID3D12Resource* resource) noexcept {
    built.Write(resource);
    path.Overwrite(taa::Identity(resource));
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
      if (recording->layer_list && alias.pResourceBefore != alias.pResourceAfter) {
        scene_layers::Invalidate(recording->layer_list, alias.pResourceBefore, alias.pResourceAfter);
      }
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
      if (layout.discard) {
        recording->Write(barrier.pResource);
        if (recording->layer_list) {
          scene_layers::Invalidate(recording->layer_list, barrier.pResource, nullptr);
        }
      }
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
  uint64_t location = 0;

  size_t Read(Device& owner, std::span<float> values) const {
    if (constants) {
      uint32_t first = 0, count = 0;
      if (!constants->NextConstantRun(0, &first, &count) || first != 0) return 0;
      count = (std::min)(count, static_cast<uint32_t>(values.size()));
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
    return ReadUpload(buffer.Get(), offset, size, values);
  }

  // Also used by the DEV census, which already has the CBV's resource.
  static size_t ReadUpload(ID3D12Resource* buffer, uint64_t offset, uint64_t size, std::span<float> values) {
    return chain::ReadCpuUpload(buffer, offset, size, values, &temporal_backend::standalone_camera_source::reading_upload);
  }
};

// CameraState / NoteCameraCandidates / ReadCamera / IdentifyCameraLocked.
// Use the same graphics heap, descriptor copies and UPLOAD range resolver
// as embedded FSR2. Never call Map while either registry is locked.
struct CameraLocation {
  uint64_t signature = 0;
  uint32_t parameter = 0, slot = 0, offset = 0;
  bool columns = false;
  ::scene_feed::live_policy::CameraForm form = ::scene_feed::live_policy::CameraForm::eProduct;
  uint64_t root_layout = 0, pattern = 0;
};

struct CameraPlace {
  CameraLocation location;
  temporal_backend::standalone_camera_source::internal::CameraEvidence evidence;
  uint32_t ordinal = 0;
};

inline void ReadSceneCamera(api::device* host, scene_feed::dx12::FrameDepth& frame, CameraPlace& site) {
  namespace camera = temporal_backend::standalone_camera_source;
  namespace policy = ::scene_feed::live_policy;
  auto& held = site.location;
  auto bindings = camera::observer.CameraUploads(frame.source);
  if (bindings.empty()) return;
  const auto owner = Owner(host);
  if (!owner) return;
  struct Candidate {
    Source source;
    CameraLocation place;
    uint32_t draws = 0;
  };
  std::array<Candidate, 24> candidates;
  uint32_t count = 0;
  database::Key key{.api = database::Api::DX12, .field = database::Field::CAMERA,
                    .layout = held.pattern, .method = "camera.vs.upload"};
  const auto pattern = [&]() -> uint64_t {
    if (!database::Ready()) return 0;
    auto result = database::Layout({bindings.size()});
    const std::shared_lock lock(owner->mutex);
    for (const auto& binding : bindings) {
      const auto layout = owner->scene_layouts.find(reinterpret_cast<ID3D12RootSignature*>(binding.signature));
      if (layout == owner->scene_layouts.end()) return 0;
      result = database::Layout({result, layout->second.fingerprint, binding.parameter, binding.descriptors != 0});
    }
    return result;
  };
  if (!held.signature) {
    key.layout = pattern();
    if (key.layout && key.layout != held.pattern) {
      held = {.pattern = key.layout};
      const auto hint = database::Lookup(key);
      const auto& words = hint.recipe.words;
      if (hint.Known() && hint.recipe.count == 5 && std::string_view("matrix") == hint.recipe.value
          && words[0] < bindings.size() && words[3] <= 1 && words[4] <= static_cast<uint32_t>(policy::CameraForm::eProjectionView)) {
        const auto form = static_cast<policy::CameraForm>(words[4]);
        const auto& binding = bindings[words[0]];
        if (words[2] <= 1024 - policy::CameraFloats(form)) {
          held = {.signature = binding.signature, .parameter = binding.parameter, .slot = words[1],
                  .offset = words[2], .columns = words[3] != 0, .form = form,
                  .pattern = key.layout};
          site.evidence.proven = hint.Direct();
        }
      }
    }
  }
  const auto collect = [&](bool directed) {
    count = 0;
    const std::shared_lock lock(owner->mutex);
    for (const auto& binding : bindings) {
      if (count == candidates.size()) break;
      if (directed && (binding.signature != held.signature || binding.parameter != held.parameter)) continue;
      const auto layout = owner->scene_layouts.find(reinterpret_cast<ID3D12RootSignature*>(binding.signature));
      const auto root = (layout != owner->scene_layouts.end() ? layout->second.fingerprint : 0);
      if (directed && held.root_layout && held.root_layout != root) continue;
      const auto* parameter = layout != owner->scene_layouts.end() && binding.parameter < layout->second.parameters.size()
          ? &layout->second.parameters[binding.parameter] : nullptr;
      if (parameter && parameter->visibility != D3D12_SHADER_VISIBILITY_ALL
          && parameter->visibility != D3D12_SHADER_VISIBILITY_VERTEX) continue;
      const auto add = [&](uint32_t slot, uint64_t address, uint64_t bytes) {
        if (address && count < candidates.size()) {
          candidates[count++] = {{.address = address, .bytes = bytes},
                                 {.signature = binding.signature, .parameter = binding.parameter, .slot = slot,
                                  .root_layout = root}, binding.draws};
        }
      };
      if (!binding.descriptors) {
        if (directed && held.slot) continue;
        const auto buffer = owner->scene_resources.find(reinterpret_cast<ID3D12Resource*>(binding.buffer));
        if (buffer == owner->scene_resources.end() || !buffer->second.upload) continue;
        const auto upload = owner->scene_uploads.find(buffer->second.upload);
        if (upload == owner->scene_uploads.end() || binding.offset >= upload->second.size) continue;
        add(0, upload->first + binding.offset, upload->second.size - binding.offset);
      } else if (parameter && parameter->type == bind::Parameter::eTable) {
        const auto stride = owner->scene_stride;
        if (!stride || binding.offset % stride) continue;
        for (const auto& range : std::span(layout->second.ranges).subspan(parameter->firstRange, parameter->rangeCount)) {
          if (range.kind != bind::Register::eConstants) continue;
          for (uint32_t i = 0; i < (std::min)(4u, range.count); ++i) {
            if (directed && range.offset + i != held.slot) continue;
            const auto index = binding.offset / stride + range.offset + i;
            if (index >= binding.descriptors) break;
            const auto view = owner->descriptors.find(static_cast<SIZE_T>(binding.buffer + index * stride));
            if (view != owner->descriptors.end() && view->second.scene.kind == bind::Register::eConstants) {
              add(range.offset + i, view->second.scene.address, view->second.scene.detail);
            }
          }
        }
      }
    }
  };
  const auto width = frame.source.width, height = frame.source.height;
  const auto use = [&](const policy::SceneCamera& selected) {
    std::copy_n(selected.viewProjection, frame.world_to_clip.size(), frame.world_to_clip.begin());
    frame.jitter = {selected.jitterX, selected.jitterY};
    frame.optics = {static_cast<float>(selected.focalX), static_cast<float>(selected.focalY), selected.turnOnly};
    if (key.layout && !site.evidence.proven) {
      const auto matches = [&](const auto& binding) {
        return binding.signature == held.signature && binding.parameter == held.parameter;
      };
      if (!site.evidence.previous.found) {
        const auto source = std::ranges::find_if(bindings, matches);
        if (source == bindings.end()) return;
        site.ordinal = static_cast<uint32_t>(source - bindings.begin());
      } else if (site.ordinal >= bindings.size() || !matches(bindings[site.ordinal])) {
        return;
      }
      database::Recipe recipe{.words = {site.ordinal, held.slot, held.offset,
                                        held.columns, static_cast<uint32_t>(held.form)}, .count = 5};
      recipe.Set("matrix");
      site.evidence.Observe(key, recipe, frame.source.frame, selected);
    }
  };
  std::array<float, 1024> values;
  if (held.signature) {
    collect(true);
    for (const auto& candidate : std::span(candidates).first(count)) {
      const auto size = policy::CameraFloats(held.form);
      const auto offset = uint64_t{held.offset} * sizeof(float);
      if (offset + size * sizeof(float) > candidate.source.bytes) break;
      auto source = candidate.source;
      source.address += offset;
      if (source.Read(*owner, std::span(values).first(size)) != size) break;
      const auto selected = policy::SceneCameraAt(values.data(), size, 0, held.columns, width, height, held.form);
      if (selected.found) {
        held.root_layout = candidate.place.root_layout;
        return use(selected);
      }
      break;
    }
    // A missing upload may be a scene cut. A different set of bindings
    // needs a fresh layout before it can contribute another observation.
    key.layout = pattern();
    site.evidence = {};
    held = {.pattern = held.pattern};
  }
  // Only the six most-drawn places are searched. Once identified, the
  // matrix alone is addressed in the current frame's binding above.
  collect(false);
  auto active = std::span(candidates).first(count);
  std::ranges::sort(active, std::ranges::greater{}, &Candidate::draws);
  std::array<policy::SceneCamera, 8> found;
  std::array<Candidate, 8> owners;
  uint32_t n = 0;
  for (const auto& candidate : active.first((std::min)(active.size(), size_t{6}))) {
    const auto size = static_cast<uint32_t>(candidate.source.Read(*owner, values));
    if (!size) continue;
    const auto many = policy::FindSceneCameras(values.data(), size, width, height, found.data() + n,
                                               static_cast<uint32_t>(found.size()) - n);
    std::fill_n(owners.begin() + n, many, candidate);
    n += many;
    if (n == found.size()) break;
  }
  const auto best = policy::ChooseSceneCamera(n, false, [&](uint32_t i) -> const auto& { return found[i]; },
                                               [&](uint32_t i) { return owners[i].draws; }, [](uint32_t) { return false; });
  if (best < 0) return;
  const auto choice = static_cast<size_t>(best);
  const auto& selected = found[choice];
  held = owners[choice].place;
  held.pattern = key.layout;
  held.offset = selected.offset;
  held.columns = selected.columns;
  held.form = selected.form;
  use(selected);
}

// Adapted from TableView, ReadPlace, AddRead/AddWrite and GatherPass. The
// upstream bounds cover the FSR2 passes and keep unbounded tables finite.
struct Gather {
  static constexpr size_t READ_LIMIT = 16;
  std::array<chain::Binding, READ_LIMIT + 1> reads;  // One named SRV beyond the general discovery budget.
  std::array<chain::Binding, 8> writes;
  std::array<Source, 4> sources;
  size_t read_count = 0, write_count = 0, source_count = 0;
  bool unknown_writes = false;
  uint64_t root_layout = 0;
  uint64_t heap_gpu = 0, heap_cpu = 0;
  uint32_t heap_size = 0, stride = 0;
  scene_feed::shader_dx12::Targets targets;
  scene_feed::shader_dx12::Targets vertex;
  Source vertex_source;
  ID3D12Resource* depth_hint = nullptr;

  template <typename State>
  void Read(const Device& owner, const State& state, const Shader& shader,
            const bind::RootLayout& layout, bool read_depth) {
    auto depth = read_depth && shader.reflected
        ? targets.SpacedDepth() : scene_feed::shader_dx12::DepthSrv{};
    if (depth.space && (!depth.direct || targets.program->pass == "scene-read")
        && !temporal_backend::standalone_camera_source::observer.WatchDepthTargets()) depth = {};
    bool vertex_read = false;
    const auto constant = [&](bind::Place slot, uint32_t reg, Source source) {
      if (!source.address && !source.constants) return;
      if (vertex_read) {
        vertex.VertexConstant(reg, 0);
        vertex_source = source;
        return;
      }
      auto index = static_cast<uint32_t>(source_count);
      const auto root = (slot.table ? UINT32_MAX : static_cast<uint32_t>(slot.parameter));
      if (index == sources.size()) {
        if (!targets.program) return;
        const auto free = [&](uint32_t i) {
          return i != targets.dimensions && i != targets.jitter && i != targets.reset
              && i != targets.camera && i != targets.fsr;
        };
        while (index && !free(index - 1)) --index;
        if (!index) return;
        targets.Constant(reg, root, --index);
        if (free(index)) return;
      } else {
        targets.Constant(reg, root, index);
        ++source_count;
      }
      source.location = (static_cast<uint64_t>(slot.parameter) << 32) | slot.offset;
      sources[index] = source;
    };
    const auto place = [&](bind::Register kind, bind::Place slot, bool declared, uint32_t reg,
                           bool named_depth = false, bool extra = false) {
      const bool write = kind == bind::Register::eWrite;
      const auto missing = [&] { unknown_writes |= write && declared; };
      if (slot.parameter < 0 || static_cast<size_t>(slot.parameter) >= layout.parameters.size()) return missing();
      if (static_cast<size_t>(slot.parameter) >= kMaxRootParameters) return missing();
      const auto& arg = state.root_arguments[slot.parameter];
      if (!slot.table) {
        if (kind == bind::Register::eConstants) {
          if (arg.kind == RootArgumentKind::kConstantBufferView) {
            if constexpr (std::is_same_v<State, Graphics>) {
              const auto it = owner.scene_resources.find(reinterpret_cast<ID3D12Resource*>(arg.address));
              if (it != owner.scene_resources.end() && it->second.upload && arg.offset <= UINT64_MAX - it->second.upload) {
                constant(slot, reg, {.address = it->second.upload + arg.offset, .bytes = arg.bytes});
              }
            } else {
              constant(slot, reg, {.address = arg.address, .bytes = UINT64_MAX});
            }
          }
          if constexpr (std::is_same_v<State, ComputeStateFields>) {
            if (arg.kind == RootArgumentKind::kConstants) constant(slot, reg, {.constants = &arg});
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
      if (kind == bind::Register::eConstants) return constant(slot, reg, {.address = view.address, .bytes = view.detail});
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
      const bool matched = named_depth && binding.whole && !view.mip && !binding.simultaneous && depth.Fits(binding.format);
      if (matched && !depth.direct) depth_hint = resource;
      if (extra && !(matched && depth.direct)) return;
      const auto append = [&](auto& items, size_t& count) {
        size_t i = 0;
        for (; i < count; ++i) {
          if (items[i].resource == resource && items[i].width == binding.width && items[i].height == binding.height
              && items[i].format == binding.format) break;
        }
        if (i == items.size()) {
          unknown_writes |= write;
          return;
        }
        if (!write && i == count && count == READ_LIMIT && !(matched && depth.direct)) return;
        if (i == count) items[count++] = binding;
        if (matched && depth.direct) targets.depth = static_cast<uint32_t>(i);
        targets.View(reg, static_cast<uint32_t>(i), binding.format, write);
      };
      if (write) {
        binding.state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        append(writes, write_count);
      } else {
        if constexpr (std::is_same_v<State, Graphics>) binding.state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        append(reads, read_count);
      }
    };
    if constexpr (std::is_same_v<State, Graphics>) {
      if (vertex.vertex_program) {
        const auto reg = vertex.vertex_program->Get(database::Field::CAMERA).slot;
        vertex_read = true;
        for (int i = 0; i < static_cast<int>(layout.parameters.size()); ++i) {
          const auto& parameter = layout.parameters[i];
          if (parameter.visibility != D3D12_SHADER_VISIBILITY_ALL && parameter.visibility != D3D12_SHADER_VISIBILITY_VERTEX) continue;
          if (parameter.type == bind::Parameter::eConstantBuffer && !parameter.space && parameter.reg == reg) {
            place(bind::Register::eConstants, {i, 0, false}, true, reg);
          } else if (parameter.type == bind::Parameter::eTable) {
            for (const auto& range : std::span(layout.ranges).subspan(parameter.firstRange, parameter.rangeCount)) {
              if (range.kind == bind::Register::eConstants && !range.space && reg >= range.base && reg - range.base < range.count) {
                place(range.kind, {i, range.offset + (reg - range.base), true}, true, reg);
              }
            }
          }
          if (vertex.vertex_camera != UINT32_MAX) break;
        }
        vertex_read = false;
        if (!targets.program) return;
      }
    }
    constexpr uint32_t RANGE_CAP = 16;
    if (shader.reflected) {
      bind::Place extra;
      for (const auto& range : std::span(shader.ranges).first(shader.count)) {
        const auto end = (std::min)(uint64_t{range.upper} + 1, uint64_t{range.lower} + RANGE_CAP);
        const bool named = range.kind == bind::Register::eRead && depth.space && range.space == depth.space
            && depth.reg >= range.lower && depth.reg <= range.upper;
        if (named && depth.reg >= end) {
          extra = bind::Locate(layout, range.kind, range.space, depth.reg, std::is_same_v<State, Graphics>);
        }
        for (uint64_t reg = range.lower; reg < end; ++reg) {
          place(range.kind, bind::Locate(layout, range.kind, range.space, static_cast<uint32_t>(reg), std::is_same_v<State, Graphics>),
                range.upper != UINT32_MAX, range.space == 0 ? static_cast<uint32_t>(reg) : UINT32_MAX, named && reg == depth.reg);
        }
      }
      if (extra.table) place(bind::Register::eRead, extra, true, UINT32_MAX, true, true);
      return;
    }
    for (size_t i = 0; i < layout.parameters.size(); ++i) {
      const auto& parameter = layout.parameters[i];
      if constexpr (std::is_same_v<State, Graphics>) {
        if (!bind::Visible(parameter.visibility, true)) continue;
      }
      if (parameter.type != bind::Parameter::eTable) {
        const auto kind = parameter.type == bind::Parameter::eRead ? bind::Register::eRead
            : parameter.type == bind::Parameter::eWrite ? bind::Register::eWrite : bind::Register::eConstants;
        place(kind, {static_cast<int>(i), 0, false}, false, parameter.space == 0 ? parameter.reg : UINT32_MAX);
        continue;
      }
      for (const auto& range : std::span(layout.ranges).subspan(parameter.firstRange, parameter.rangeCount)) {
        for (uint32_t slot = 0; slot < (std::min)(range.count, RANGE_CAP); ++slot) {
          place(range.kind, {static_cast<int>(i), range.offset + slot, true}, false,
                range.space == 0 ? range.base + slot : UINT32_MAX);
        }
      }
    }
  }
};

// A recognized pixel pass can provide guides. Its original draw is never
// suppressed or treated as an unordered-access compute output.
inline Recording* Current(api::command_list* commands) {
  if (!commands || commands->get_device()->get_api() != api::device_api::d3d12 || !EmbeddedFsr2Requested()) return nullptr;
  auto* recording = Find(reinterpret_cast<ID3D12GraphicsCommandList*>(commands->get_native()));
  if (recording) recording->Refresh();
  return recording;
}

inline void Targets(api::command_list* commands, uint32_t count, const api::resource_view* views, api::resource_view depth) {
  auto* recording = Current(commands);
  if (!recording) return;
  auto& graphics = recording->graphics;
  const auto image = [&](api::resource_view view) {
    return view.handle ? static_cast<uintptr_t>(commands->get_device()->get_resource_from_view(view).handle) : uintptr_t{};
  };
  graphics.depth = image(depth);
  for (size_t i = 0; i < graphics.targets.size(); ++i) {
    graphics.views[i] = (views && i < count ? views[i] : api::resource_view{});
    graphics.targets[i] = image(graphics.views[i]);
  }
}

inline void Viewports(api::command_list* commands, uint32_t first, uint32_t count, const api::viewport* views) {
  auto* recording = Current(commands);
  if (!recording) return;
  recording->graphics.window = !first && count == 1 && views
      ? taa::policy::WindowVotes::Pack(views->x, views->y, views->width, views->height) : 0;
}

template <typename... Offsets>
inline void Tables(api::command_list* commands, api::shader_stage stages, api::pipeline_layout layout,
                   uint32_t first, uint32_t count, const api::descriptor_table* tables, Offsets...) {
  if ((stages & api::shader_stage::all_graphics) == api::shader_stage(0)) return;
  auto* recording = Current(commands);
  if (!recording) return;
  auto& graphics = recording->graphics;
  auto* signature = reinterpret_cast<ID3D12RootSignature*>(layout.handle);
  if (signature != graphics.signature || !signature) {
    graphics.signature = signature;
    graphics.root_arguments = {};
  }
  for (uint32_t i = 0; tables && i < count && first + i < graphics.root_arguments.size(); ++i) {
    graphics.root_arguments[first + i] = {RootArgumentKind::kTable, tables[i].handle};
  }
}

inline void GraphicsCbv(api::command_list* commands, api::shader_stage stages, api::pipeline_layout layout,
                        uint32_t parameter, const api::descriptor_table_update& update) {
  if ((stages & (api::shader_stage::pixel | api::shader_stage::vertex)) == api::shader_stage{} || update.type != api::descriptor_type::constant_buffer
      || !update.descriptors || !update.count || parameter >= kMaxRootParameters) return;
  auto* recording = Current(commands);
  if (!recording) return;
  auto& graphics = recording->graphics;
  auto* signature = reinterpret_cast<ID3D12RootSignature*>(layout.handle);
  if (signature != graphics.signature || !signature) {
    graphics.signature = signature;
    graphics.root_arguments = {};
  }
  const auto& range = *static_cast<const api::buffer_range*>(update.descriptors);
  graphics.root_arguments[parameter] = {RootArgumentKind::kConstantBufferView, range.buffer.handle, range.offset, range.size};
}

inline void BindGraphics(api::command_list* commands, api::pipeline_stage stages, api::pipeline pipeline) {
  if (!database::program::geometry_dx12.load(std::memory_order_relaxed)
      || (stages & (api::pipeline_stage::pixel_shader | api::pipeline_stage::vertex_shader)) == api::pipeline_stage{}) return;
  auto* recording = Current(commands);
  if (!recording) return;
  auto* state = reinterpret_cast<ID3D12PipelineState*>(pipeline.handle);
  Shader shader{};
  UINT bytes = sizeof(shader);
  recording->graphics.directed = state && SUCCEEDED(state->GetPrivateData(kShader, &bytes, &shader))
      && (database::program::MayMatch(shader.vertex_program) || database::program::MayMatch(shader.program));
}

inline void Heaps(ID3D12GraphicsCommandList* list, UINT count, ID3D12DescriptorHeap* const* heaps) {
  auto& camera = temporal_backend::standalone_camera_source::observer;
  if (camera.DirectVelocity() && camera.DepthArmed()) {
    uint64_t cpu = 0, gpu = 0;
    UINT descriptors = 0;
    for (UINT i = 0; heaps && i < count; ++i) {
      auto* heap = heaps[i];
      if (!heap || heap->GetDesc().Type != D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV) continue;
      renodx::utils::directx::NativeFromReShadeProxy(&heap);
      cpu = heap->GetCPUDescriptorHandleForHeapStart().ptr;
      gpu = heap->GetGPUDescriptorHandleForHeapStart().ptr;
      descriptors = heap->GetDesc().NumDescriptors;
      break;
    }
    camera.CameraHeap(reinterpret_cast<uintptr_t>(list), cpu, gpu, descriptors);
  }
  if (!EmbeddedFsr2Requested()) return;
  if (auto* recording = Find(list)) {
    auto& graphics = recording->graphics;
    if (count <= kMaxDescriptorHeaps && SameDescriptorHeapSet(graphics.heaps, graphics.heap_count, heaps, count)) return;
    for (auto& argument : graphics.root_arguments) {
      if (argument.kind == RootArgumentKind::kTable) argument = {};
    }
    graphics.heap_count = count <= kMaxDescriptorHeaps ? count : 0;
    if (graphics.heap_count) std::copy_n(heaps, graphics.heap_count, graphics.heaps);
  }
}

template <typename Observe>
inline void WithShadow(ID3D12GraphicsCommandList* list, Observe observe) {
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
}

inline bool GatherBindings(const ComputeStateFields& state, Device& owner, Gather& pass,
                           Shader& shader, const Graphics* graphics = nullptr, bool read_depth = true) {
  auto* root = graphics ? graphics->signature : state.compute_root_signature;
  if (!state.pipeline_state || !root) return false;
  UINT bytes = sizeof(shader);
  if (FAILED(state.pipeline_state->GetPrivateData(kShader, &bytes, &shader))) shader = {};
  pass.targets.program = database::program::Read(shader.program);
  if (graphics && graphics->depth && (!pass.targets.program || !pass.targets.program->Get(database::Field::CAMERA).Direct())) {
    pass.vertex.vertex_program = database::program::Read(shader.vertex_program);
  }
  for (UINT i = 0; i < state.heap_count; ++i) {
    auto* heap = state.heaps[i];
    if (!heap || heap->GetDesc().Type != D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV) continue;
    renodx::utils::directx::NativeFromReShadeProxy(&heap);
    pass.heap_gpu = heap->GetGPUDescriptorHandleForHeapStart().ptr;
    pass.heap_cpu = heap->GetCPUDescriptorHandleForHeapStart().ptr;
    pass.heap_size = heap->GetDesc().NumDescriptors;
    pass.stride = owner.scene_stride;
    break;
  }
  if (!pass.heap_size && !pass.vertex.vertex_program) return false;
  std::shared_lock lock(owner.mutex);
  const auto layout = owner.scene_layouts.find(root);
  if (layout == owner.scene_layouts.end()) return false;
  pass.root_layout = layout->second.fingerprint;
  if (graphics) pass.Read(owner, *graphics, shader, layout->second, read_depth);
  else pass.Read(owner, state, shader, layout->second, read_depth);
  return true;
}

// SetDescriptorHeaps invalidates the graphics and compute descriptor
// tables. Reuse the pass observer's existing snapshots and restore both
// before returning the game to its recording. The original heap never
// changes, so a switch or an exit needs no GPU wait or in-place rewrite.
inline const GUID kSamplerLease = ModuleScopedGuid(
    {0x9ef27c41, 0xc744, 0x4cce, {0x87, 0xa4, 0x71, 0xe2, 0xd1, 0xab, 0x4f, 0x19}});

template <class DrawCall>
inline bool DrawMaterial(api::command_list* commands, const Graphics& graphics, DrawCall draw) {
  if (!graphics.signature || !graphics.heap_count) return false;
  const auto run = scene_feed::render::internal::Current(commands->get_device());
  if (!run || !run->plan.bias) return false;
  const auto owner = Owner(commands->get_device());
  if (!owner || !owner->samplers.available) return false;
  auto* list = reinterpret_cast<ID3D12GraphicsCommandList*>(commands->get_native());
  ID3D12DescriptorHeap* heaps[kMaxDescriptorHeaps]{};
  UINT sampler = graphics.heap_count;
  for (UINT i = 0; i < graphics.heap_count; ++i) {
    heaps[i] = graphics.heaps[i];
    renodx::utils::directx::NativeFromReShadeProxy(&heaps[i]);
    if (heaps[i]->GetDesc().Type == D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER) sampler = i;
  }
  if (sampler == graphics.heap_count) return false;
  Microsoft::WRL::ComPtr<ID3D12Device> device;
  if (FAILED(list->GetDevice(IID_PPV_ARGS(&device)))) return false;
  const InjectedCommandScope inside;
  auto* original = heaps[sampler];
  const auto mirror = owner->samplers.Acquire(device.Get(), original, graphics, run, kSamplerLease);
  if (!mirror) return false;
  bool recorded = false;
  WithShadow(list, [&](const ComputeStateFields& state) {
    if (!state.heaps_known || !state.root_arguments_known) return;
    heaps[sampler] = mirror->views.Get();
    list->SetDescriptorHeaps(graphics.heap_count, heaps);
    for (UINT i = 0; i < graphics.root_arguments.size(); ++i) {
      const auto& table = graphics.root_arguments[i];
      if (table.kind == RootArgumentKind::kTable && table.address) {
        list->SetGraphicsRootDescriptorTable(i, {mirror->Translate(table.address)});
      }
    }
    draw();
    recorded = true;
    heaps[sampler] = original;
    list->SetDescriptorHeaps(graphics.heap_count, heaps);
    graphics.Restore(list);
    for (UINT i = 0; i < kMaxRootParameters; ++i) {
      const auto& argument = state.root_arguments[i];
      if (argument.kind == RootArgumentKind::kTable) list->SetComputeRootDescriptorTable(i, {argument.address});
    }
  });
  return recorded;
}

inline std::optional<taa::Offer> ObserveTaa(Device& owner, Recording* recording, uintptr_t pipeline,
                                           const chain::Pass& observed, const Shader& shader, const Gather& pass) {
  const std::lock_guard lock(owner.taa.mutex);
  owner.taa.path.Begin(recording->generation);
  auto offer = owner.taa.path.Observe(recording->path, pipeline, observed);
  if (!offer) return {};
  if (shader.fingerprint || pass.targets.program) {
    const auto signature = (shader.fingerprint ? shader.fingerprint : pass.targets.program->layout);
    offer->shader_layout = database::Layout({signature, pass.root_layout, offer->shape});
    for (const auto& source : std::span(pass.sources).first(pass.source_count)) {
      offer->shader_layout = database::Layout({offer->shader_layout, source.location});
    }
  }
  auto& stream = owner.taa.Stream(offer->guides_only);
  if (offer->guides_only && (stream.last_frame == offer->frame || owner.taa.last_frame == offer->frame)) return {};
  stream.sampling.Observe(*offer, pass.source_count, [&](size_t i, std::span<float> values) {
    const auto& source = pass.sources[i];
    const auto count = source.Read(owner, values);
    if (!count && source.address) {
      const auto declared = (source.bytes == UINT64_MAX ? 0u : static_cast<uint32_t>(source.bytes));
      offer->unreadable[i] = {source.address, taa::policy::ConstantWindow(source.address, declared,
                                                                        static_cast<uint32_t>(values.size_bytes()))};
    }
    return count;
  }, false, &pass.targets);
  if (offer->guides_only) return offer;
  // The effective viewport can be smaller than the resource and becomes
  // known only after reading this operation's view constants.
  auto& size = recording->path.sizes.back().size;
  size.width = offer->region.width;
  size.height = offer->region.height;
  return offer;
}

inline void ResolveInputs(Device& owner, const Recording& recording, ID3D12GraphicsCommandList* list, auto* inputs) {
  for (auto* image : {&inputs->color, &inputs->motion, &inputs->depth, &inputs->output}) {
    if (image->resource) recording.Resolve(image);
  }
  if (inputs->depth.resource && !inputs->reversed) {
    inputs->reversed = temporal_backend::standalone_camera_source::observer.RecordedDepthDirection(
        reinterpret_cast<uintptr_t>(list), reinterpret_cast<uintptr_t>(inputs->depth.resource));
  }
  if (inputs->depth.resource && !inputs->reversed) {
    const std::shared_lock lock(owner.mutex);
    const auto at = owner.scene_resources.find(inputs->depth.resource);
    if (at != owner.scene_resources.end()) inputs->reversed = at->second.reversed;
  }
}

template <class DrawCall>
inline bool SceneDraw(api::command_list* commands, uint32_t vertices, uint32_t instances, DrawCall draw) {
  auto* recording = Current(commands);
  if (!recording || !vertices || !instances || recording->predicated) return false;
  bool recorded = false;
  GuardHook([&] {
    const auto& graphics = recording->graphics;
    taa::graph::Step edge;
    edge.depth = graphics.depth;
    edge.preserves = true;
    for (const auto image : graphics.targets) {
      if (image) edge.Write(image);
    }
    if (!edge.writes && !edge.depth) return;
    bool traced = false;
    const bool screen = instances == 1 && (vertices == 3 || vertices == 4 || vertices == 6);
    if ((graphics.directed || (screen && edge.writes)) && graphics.signature) {
      auto* list = reinterpret_cast<ID3D12GraphicsCommandList*>(commands->get_native());
      WithShadow(list, [&](const ComputeStateFields& state) {
        const auto owner = Owner(commands->get_device());
        Gather pass;
        Shader shader{};
        if (!owner || !GatherBindings(state, *owner, pass, shader, &graphics)) return;
        if (pass.depth_hint) temporal_backend::standalone_camera_source::observer.HintDepth(
            reinterpret_cast<uintptr_t>(list), taa::Identity(pass.depth_hint));
        if (pass.vertex.vertex_camera != UINT32_MAX) {
          temporal_backend::standalone_camera_source::observer.KnownCamera(reinterpret_cast<uintptr_t>(list), graphics.depth,
              [&](uint32_t width, uint32_t height, auto use) {
                std::array<float, 1024> values;
                const auto count = pass.vertex_source.Read(*owner, values);
                taa::ReadVertex(pass.vertex, width, height, std::span(values).first(count), use);
              });
        }
        if (!screen && !taa::GuideShader(pass.targets)) return;
        edge.kind = taa::graph::Kind::Pixel;
        for (const auto& read : std::span(pass.reads).first(pass.read_count)) {
          edge.Read(taa::Identity(read.resource));
        }
        if (!taa::GuideShader(pass.targets)) return;
        // Retain the real RTV slots even when a lower register is null.
        std::array<chain::Binding, D3D12_SIMULTANEOUS_RENDER_TARGET_COUNT> outputs;
        uint32_t count = 0;
        for (uint32_t i = 0; i < graphics.targets.size(); ++i) {
          auto* resource = reinterpret_cast<ID3D12Resource*>(graphics.targets[i]);
          if (!resource) continue;
          const auto desc = resource->GetDesc();
          if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.Width > UINT32_MAX) return;
          const auto view = commands->get_device()->get_resource_view_desc(graphics.views[i]);
          const auto format = (view.format == api::format::unknown ? desc.Format : static_cast<DXGI_FORMAT>(view.format));
          outputs[count] = {.resource = resource, .width = static_cast<uint32_t>(desc.Width), .height = desc.Height,
                            .format = format, .whole = desc.DepthOrArraySize == 1 && desc.SampleDesc.Count == 1
                                && !view.texture.first_level && !view.texture.first_layer,
                            .state = D3D12_RESOURCE_STATE_RENDER_TARGET};
          const std::shared_lock lock(owner->mutex);
          const auto found = owner->scene_resources.find(resource);
          if (found != owner->scene_resources.end()) outputs[count].allocation = found->second.generation;
          pass.targets.View(i, count++, format, true, true);
        }
        if (!count) return;
        const chain::Pass observed{.reads = std::span(pass.reads).first(pass.read_count),
            .writes = std::span(outputs).first(count), .unknown_writes = shader.graphics_writes,
            .targets = &pass.targets, .pixel = true};
        auto offer = ObserveTaa(*owner, recording, reinterpret_cast<uintptr_t>(state.pipeline_state), observed, shader, pass);
        traced = true;
        if (!offer || list->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT) return;
        ResolveInputs(*owner, *recording, list, &*offer);
        bool unused = false;
        OnSceneTaa12(commands, *offer, 0, 0, unused);
        graphics.Restore(list);
      });
    }
    if (!traced) recording->path.trace.Record(edge);
    if (graphics.depth) recording->path.Write(graphics.depth, graphics.window, true);
    if (!traced) {
      for (uint32_t i = 0; i < edge.writes; ++i) recording->path.Write(edge.write[i], graphics.window);
    }
    if (scene_feed::render::internal::running.load(std::memory_order_relaxed)) {
      recorded = DrawMaterial(commands, graphics, draw);
    }
  });
  return recorded;
}

inline bool Draw(api::command_list* commands, uint32_t vertices, uint32_t instances, uint32_t first, uint32_t start) {
  return SceneDraw(commands, vertices, instances, [&] { commands->draw(vertices, instances, first, start); });
}

inline bool DrawIndexed(api::command_list* commands, uint32_t indices, uint32_t instances, uint32_t first, int32_t base, uint32_t start) {
  return SceneDraw(commands, indices, instances, [&] { commands->draw_indexed(indices, instances, first, base, start); });
}

inline void Submit(api::command_queue*, api::command_list* commands) {
  auto* recording = Current(commands);
  if (!recording || (!recording->path.order && !recording->path.trace.Size())) return;
  GuardHook([&] {
    auto owner = Owner(commands->get_device());
    if (!owner) return;
    const std::lock_guard lock(owner->taa.mutex);
    owner->taa.path.Begin(recording->generation);
    owner->taa.path.Submit(recording->path);
    if (recording->taa_frame) owner->taa.delivered = recording->taa_frame;
  });
}

template <typename Family>
inline void Finish(api::device* host, uintptr_t displayed, Family family, taa::PassSize* size = nullptr) {
  if (!EmbeddedFsr2Requested()) return;
  if (auto owner = Owner(host)) {
    const auto generation = scene_feed::Generation();
    {
      const std::lock_guard lock(owner->taa.mutex);
      owner->taa.path.Begin(generation);
      if (!owner->taa.path.Finish(displayed, size)) return;
    }
    // Reuse the owning output's existing engine cache. No filesystem or
    // adapter work under the command-recording lock.
    const auto observed = family();
    const std::lock_guard lock(owner->taa.mutex);
    if (generation == scene_feed::Generation()) owner->taa.path.SetFamily(observed);
  }
}

inline bool Dispatch(api::command_list* commands, uint32_t x, uint32_t y, uint32_t z) {
  if (!commands || !x || !y || !z || commands->get_device()->get_api() != api::device_api::d3d12) return false;
  if (!EmbeddedFsr2Requested()) return false;
  const CallbackScope callback;
  if (!callback) return false;
  bool replaced = false, original_recorded = false;
  GuardHook([&] {
    auto* list = reinterpret_cast<ID3D12GraphicsCommandList*>(commands->get_native());
    auto* recording = Find(list);
#if defined(NR_NEXUS_DEV_CONTROL)
    diagnostics::dispatches.fetch_add(1, std::memory_order_relaxed);
#endif
    if (!recording) return;
#if defined(NR_NEXUS_DEV_CONTROL)
    diagnostics::listed.fetch_add(1, std::memory_order_relaxed);
#endif
    const auto owner = Owner(commands->get_device());
    if (!owner) return;
#if defined(NR_NEXUS_DEV_CONTROL)
    diagnostics::owned.fetch_add(1, std::memory_order_relaxed);
#endif
    if (!recording->observing) {
      Arm(list);
      if (!recording->observing) return;
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    diagnostics::armed.fetch_add(1, std::memory_order_relaxed);
#endif
    // A second window can present in the middle of this recording.
    // Only reset/re-record or a provider change ends this list's chain.
    recording->Refresh();
    if (recording->predicated || (z != 1 && !recording->built.Active() && !recording->final_image)) return;
#if defined(NR_NEXUS_DEV_CONTROL)
    diagnostics::eligible.fetch_add(1, std::memory_order_relaxed);
#endif
    const auto observe = [&](const ComputeStateFields& state) {
#if defined(NR_NEXUS_DEV_CONTROL)
      diagnostics::shadows.fetch_add(1, std::memory_order_relaxed);
#endif
      if (!state.pipeline_state || !state.compute_root_signature) return;
#if defined(NR_NEXUS_DEV_CONTROL)
      diagnostics::rooted.fetch_add(1, std::memory_order_relaxed);
#endif
      Shader shader{};
      Gather pass;
      if (!GatherBindings(state, *owner, pass, shader)) return;
      if (pass.depth_hint) temporal_backend::standalone_camera_source::observer.HintDepth(
          reinterpret_cast<uintptr_t>(list), taa::Identity(pass.depth_hint));
#if defined(NR_NEXUS_DEV_CONTROL)
      diagnostics::heaps.fetch_add(1, std::memory_order_relaxed);
#endif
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
      dev_census::Compute(list, pass);
      diagnostics::bindings.fetch_add(1, std::memory_order_relaxed);
      if (shader.reflected) diagnostics::reflected.fetch_add(1, std::memory_order_relaxed);
      if (pass.read_count && pass.write_count) diagnostics::input_views.fetch_add(1, std::memory_order_relaxed);
      const auto prior = recording->built.Observed();
#endif
      auto match = recording->built.Dispatch(recording->serial,
          {std::span(pass.reads).first(pass.read_count), std::span(pass.writes).first(pass.write_count),
           x, y, z, shader.threads, pass.unknown_writes, &pass.targets},
          [&](auto accept) {
            std::array<float, 128> values;
            const auto signature = (shader.fingerprint ? database::Layout({shader.fingerprint, pass.root_layout}) : 0);
            owner->scene_constants.Read(signature, pass.source_count,
                [&](size_t i) { return pass.sources[i].location; }, [&](size_t i, auto locate) {
              const auto count = pass.sources[i].Read(*owner, values);
#if defined(NR_NEXUS_DEV_CONTROL)
              if (count) diagnostics::readable.fetch_add(1, std::memory_order_relaxed);
#endif
              return count && accept(std::span<const float>(values).first(count), locate);
            }, pass.targets.fsr);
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
      const chain::Pass observed{std::span(pass.reads).first(pass.read_count),
                                 std::span(pass.writes).first(pass.write_count), x, y, z,
                                 shader.threads, pass.unknown_writes, &pass.targets};
      auto offer = ObserveTaa(*owner, recording, match ? 0 : reinterpret_cast<uintptr_t>(state.pipeline_state),
                              observed, shader, pass);
      if (!match && !offer) return;
      if (offer) {
        ResolveInputs(*owner, *recording, list, &*offer);
        if (list->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT) return;
        struct Restore {
          const Graphics& graphics;
          ID3D12GraphicsCommandList* list;
          ~Restore() { graphics.Restore(list); }
        } restore{recording->graphics, list};
        replaced = OnSceneTaa12(commands, *offer, x, y, original_recorded);
        if (replaced) {
          recording->final_image = offer->output.resource;
          recording->taa_frame = offer->frame;
        }
        return;
      }
      ResolveInputs(*owner, *recording, list, &*match);
      if (match->accumulated.resource) recording->Resolve(&match->accumulated);
      // DispatchDx12 owns the existing capture/restore envelope. Release
      // descriptor and striped shadow locks before invoking any SDK code.
      replaced = OnEmbeddedFsr2(commands, *match);
#if defined(NR_NEXUS_DEV_CONTROL)
      if (replaced) diagnostics::replacements.fetch_add(1, std::memory_order_relaxed);
#endif
      if (replaced) recording->final_image = match->output.resource;
    };
    WithShadow(list, observe);
  });
  return replaced || original_recorded;
}

inline void Events(bool install) {
#define NR_EMBEDDED_FSR2_EVENT(event, method) \
  if (install) reshade::register_event<reshade::addon_event::event>(&method); \
  else reshade::unregister_event<reshade::addon_event::event>(&method)
  NR_EMBEDDED_FSR2_EVENT(init_resource, InitResource);
  NR_EMBEDDED_FSR2_EVENT(destroy_resource, DestroyResource);
  NR_EMBEDDED_FSR2_EVENT(destroy_pipeline_layout, DestroyLayout);
  NR_EMBEDDED_FSR2_EVENT(init_pipeline, InitPipeline);
  NR_EMBEDDED_FSR2_EVENT(bind_pipeline, BindGraphics);
  NR_EMBEDDED_FSR2_EVENT(bind_render_targets_and_depth_stencil, Targets);
  NR_EMBEDDED_FSR2_EVENT(bind_viewports, Viewports);
  NR_EMBEDDED_FSR2_EVENT(bind_descriptor_tables, Tables);
  NR_EMBEDDED_FSR2_EVENT(push_descriptors, GraphicsCbv);
  NR_EMBEDDED_FSR2_EVENT(draw, Draw);
  NR_EMBEDDED_FSR2_EVENT(draw_indexed, DrawIndexed);
  NR_EMBEDDED_FSR2_EVENT(execute_command_list, Submit);
  NR_EMBEDDED_FSR2_EVENT(dispatch, Dispatch);
#undef NR_EMBEDDED_FSR2_EVENT
}

}  // namespace embedded_fsr2
