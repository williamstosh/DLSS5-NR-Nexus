/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <utility>

#if defined(NR_NEXUS_DEV_CONTROL)
#include <nlohmann/json.hpp>
#endif

#include "scene_inputs_dx11.hpp"
#include "scene_graph_dx11.hpp"
#include "scene_motion_evidence_dx11.hpp"
#include "scene_program.hpp"
#include "scene_ue4_layout_dx11.hpp"

namespace renodx::addons::dlss5::scene_feed::dx11 {
namespace internal {

struct ConstantRange {
  uint32_t bytes = 0;
  uint32_t offset = 0;
  uint32_t size = 0;
  bool compute = true;
  bool operator==(const ConstantRange&) const = default;
};

// Use the same byte layout for an UpdateSubresource snapshot and an
// observed write-discard. Leave every gap in a sparse constant pool alone.
template <class F>
inline void VisitConstantFields(const database::program::Bindings& program, F visit) noexcept {
  using enum database::Field;
  for (const auto field : {JITTER, DIMENSIONS, RESET, CAMERA}) {
    const auto& binding = program.Get(field);
    if (!binding.Direct() || binding.method != "shader.cbv" || binding.count < 2 || binding.count > 5) continue;
    const auto add_at = [&](uint32_t slot, uint32_t offset, uint32_t bytes) {
      if (offset % 4 || offset > D3D11_REQ_CONSTANT_BUFFER_ELEMENT_COUNT * 16u - bytes) return;
      const auto capacity = (slot == 0 ? sizeof(Resources::globals) : slot == 1 ? sizeof(Resources::view) : 0u);
      visit(slot, offset, bytes, offset + bytes > capacity);
    };
    const auto add = [&](uint32_t index, uint32_t bytes) { add_at(binding.slot, binding.words[index], bytes); };
    const auto& value = binding.value;
    if (field == DIMENSIONS || field == RESET) {
      add(1, field == DIMENSIONS ? 8u : 4u);
    } else if (field == JITTER && !value.starts_with("inverse-vp")) {
      for (uint32_t i = 1; i < binding.count; ++i) {
        add(i, binding.count == 2 ? 8u : 4u);
      }
    } else if (binding.count == 5 && value == "view-ray-prev-xyw") {
      // The last view row falls outside the b0 mirror. Skip previous Z.
      if (binding.words[1] > 65536 - 48 || binding.words[2] > 65536 - 64) continue;
      add(1, 32);
      add_at(binding.slot, binding.words[1] + 32, 16);
      add(2, 32);
      add_at(binding.slot, binding.words[2] + 48, 16);
      add_at(binding.words[3], binding.words[4], 24);
    } else if (binding.count == 5 && value == "vp-prev-column-jittered") {
      for (uint32_t i = 1; i <= 3; ++i) add(i, 64);
      add(4, 12);
    } else if ((binding.count == 3 && value == "inverse-vp-origin")
               || (binding.count == 4 && value == "inverse-vp-origin-xyw")) {
      add(1, 64);
      add(2, 12);
      if (binding.count == 4) add(3, 48);
    } else if ((binding.count == 2 && (value == "clip-to-prev" || value == "vp" || value == "inverse-vp"))
               || (binding.count == 3 && (value == "vp-prev" || value.starts_with("inverse-vp")))
               || (binding.count == 5 && value == "clip-world-prev")) {
      for (uint32_t i = 1; i < binding.count; ++i) {
        add(i, i <= 2 ? 64u : 12u);
      }
    }
  }
}

// A dynamic CB is not a readable mirror. Borrow a game upload only between
// ReShade Map and Unmap, and only for the exact range used by a known pass.
// Adapted from MFG Unlocker's ViewMapped/ViewUnmapping (Michael Robles, MIT).
template <size_t Bytes, bool Packed>
struct MappedConstants {
  decltype(Resources::phase_spans) spans{};
  uint32_t count = 0, packed_bytes = 0, required = 0;
  uint64_t resource = 0;
  ConstantRange range;
  const std::byte* mapping = nullptr;
  bool written = false;
  std::array<std::byte, Bytes> snapshot;

  void Bind(const database::program::Bindings* program, uint32_t slot, uint64_t identity,
            ConstantRange bound, bool changed) noexcept {
    if (!changed && resource == identity && range == bound) return;
    count = packed_bytes = required = 0;
    resource = identity;
    range = bound;
    mapping = nullptr;
    written = false;
    if (!program || !resource || !range.size) return;
    VisitConstantFields(*program, [&](uint32_t source, uint32_t offset, uint32_t bytes, bool compact) {
      if (source != slot || compact != Packed || offset + bytes > range.size || count == spans.size()) return;
      if constexpr (Packed) {
        if (packed_bytes + bytes > Bytes) return;
      }
      for (uint32_t i = 0; i < count; ++i) {
        if (spans[i].offset == offset && spans[i].bytes >= bytes) return;
      }
      spans[count++] = {offset, bytes};
      packed_bytes += bytes;
      required = std::max(required, offset + bytes);
    });
  }

  void Invalidate(uint64_t identity, bool destroyed) noexcept {
    if (identity == resource) {
      mapping = nullptr;
      written = false;
      if (destroyed) resource = 0;
    }
  }

  void Copy(const std::byte* source, std::byte* destination) const noexcept {
    uint32_t at = 0;
    for (uint32_t i = 0; i < count; ++i) {
      const auto [offset, size] = spans[i];
      std::memcpy(destination + (Packed ? at : offset), source + offset, size);
      at += size;
    }
  }
};

// Learn the stage, allocation sizes and bound offsets from the live pass.
// The ordinary mirror only caches complete writes from observed CPU data.
// Eviction loses evidence, so a miss always leaves the application's pass intact.
template <size_t Bytes, bool Packed = false>
struct ConstantSlot {
  struct Write {
    uint64_t resource = 0;
    std::array<std::byte, Bytes> data;
  };
  ConstantRange range;
  MappedConstants<Bytes, Packed> mapped;
  std::array<Write, 32> writes;
  uint32_t count = 0;
  uint32_t next = 0;

  void Invalidate(uint64_t resource, bool destroyed = false) {
    mapped.Invalidate(resource, destroyed);
    for (uint32_t i = 0; i < count; ++i) {
      if (writes[i].resource == resource) writes[i].resource = 0;
    }
  }

  void Observe(uint64_t resource, uint64_t bytes, uint64_t offset, uint64_t length, const void* data) {
    Invalidate(resource);
    const auto required = Packed ? mapped.required : std::min<size_t>(Bytes, range.size);
    if (data == nullptr || !required || bytes != range.bytes || offset > range.offset || offset > bytes
        || length > bytes - offset || range.offset - offset + required > length) return;
    auto& value = writes[next];
    value.resource = resource;
    const auto* base = static_cast<const std::byte*>(data) + (range.offset - offset);
    if constexpr (Packed) {
      mapped.Copy(base, value.data.data());
    } else {
      std::memcpy(value.data.data(), base, required);
    }
    next = (next + 1) % static_cast<uint32_t>(writes.size());
    if (count < writes.size()) ++count;
  }

  bool Read(uint64_t resource, ConstantRange binding, std::array<std::byte, Bytes>* data) {
    if (range != binding) {
      range = binding;
      count = next = 0;
      return false;
    }
    if (!resource || !binding.size) return false;
    for (uint32_t i = 0; i < count; ++i) {
      if (resource == writes[i].resource) {
        if (data != nullptr) {
          const auto bytes = Packed ? mapped.packed_bytes : std::min<size_t>(Bytes, binding.size);
          std::memcpy(data->data(), writes[i].data.data(), bytes);
        }
        return true;
      }
    }
    return false;
  }
};

enum class ConstantSource : uint8_t { UNKNOWN, INITIAL, UPDATE, MAP, COPY };

#if defined(NR_NEXUS_DEV_CONTROL)
// Process-lifetime totals for taking deltas between DEV snapshots. Keep the
// high-frequency paths independent of the control thread and of each other.
struct alignas(64) CpuStage {
  std::atomic_uint64_t calls{0}, samples{0}, qpc{0}, max_qpc{0};
  std::array<uint64_t, 4> padding{};

  void Record(uint64_t ticks) noexcept {
    qpc.fetch_add(ticks, std::memory_order_relaxed);
    samples.fetch_add(1, std::memory_order_relaxed);
    auto peak = max_qpc.load(std::memory_order_relaxed);
    while (ticks > peak && !max_qpc.compare_exchange_weak(peak, ticks, std::memory_order_relaxed)) {}
  }
};

struct CpuTrace {
  std::atomic_uint64_t windows{0};
  std::array<uint64_t, 7> padding{};
  CpuStage update, update_desc, map, unmap, copy, destroy;
  CpuStage dispatch, draw, bindings, capture_scan, constant_read, observer;
};
inline CpuTrace cpu_trace;

struct CpuSample {
  CpuStage* stage;
  uint64_t start = 0;

  static uint64_t Now() noexcept {
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    return static_cast<uint64_t>(now.QuadPart);
  }

  explicit CpuSample(CpuStage* counter, uint32_t stride = 1) noexcept : stage(counter) {
    if (stage->calls.fetch_add(1, std::memory_order_relaxed) % stride == 0) start = Now();
  }
  void Stop() noexcept {
    if (start == 0) return;
    stage->Record(Now() - start);
    start = 0;
  }
  ~CpuSample() { Stop(); }
};

struct ConstantTrace {
  struct Event {
    uint64_t resource = 0, interval = 0;
    ConstantSource source = ConstantSource::UNKNOWN;
  };
  struct Slot {
    ConstantRange binding;
    bool valid = false;
    ConstantSource source = ConstantSource::UNKNOWN;
    uint64_t valid_reads = 0, initial = 0, updates = 0, maps = 0, copies = 0, unknown = 0;
  };
  // The diagnostic table is independent of the trusted byte cache. Aliases
  // evict observations, never attribute a write to a different allocation.
  std::array<Event, 4096> events;
  std::array<Slot, 2> slots;
  uint64_t interval = 0, reads = 0, learning_reads = 0, both_valid = 0, evictions = 0;

  Event& Entry(uint64_t resource) {
    const auto hash = (resource >> 4) * 0x9e3779b97f4a7c15ull;
    return events[hash >> 52];
  }

  void Record(uint64_t resource, ConstantSource source) {
    auto& item = Entry(resource);
    if (item.interval == interval && item.resource != 0 && item.resource != resource) ++evictions;
    item = {.resource = resource, .interval = interval, .source = source};
  }

  void Read(uint32_t index, uint64_t resource, ConstantRange range, bool valid) {
    const auto& item = Entry(resource);
    auto& slot = slots[index];
    slot.binding = range;
    slot.valid = valid;
    slot.source = (resource && resource == item.resource && item.interval == interval
                       ? item.source : ConstantSource::UNKNOWN);
    if (valid) ++slot.valid_reads;
    switch (slot.source) {
      case ConstantSource::INITIAL: ++slot.initial; break;
      case ConstantSource::UPDATE: ++slot.updates; break;
      case ConstantSource::MAP: ++slot.maps; break;
      case ConstantSource::COPY: ++slot.copies; break;
      default: ++slot.unknown; break;
    }
  }
};
#endif

struct Constants {
  std::shared_mutex mutex;
  std::atomic_uint64_t active_device{0};
  std::atomic_bool mapping{false};
  std::shared_ptr<const database::program::Bindings> program;
  ID3D11DeviceContext* immediate = nullptr;
  ConstantSlot<sizeof(Resources::globals)> globals;
  ConstantSlot<sizeof(Resources::view)> view;
  ConstantSlot<sizeof(Resources::phase_bytes), true> phase;
  ConstantSlot<sizeof(Resources::camera_bytes), true> camera;
#if defined(NR_NEXUS_DEV_CONTROL)
  ConstantTrace trace;
#endif

  void Begin(ID3D11DeviceContext* context, bool continuation) {
    std::unique_lock lock(mutex);
    continuation = continuation && context != nullptr && context == immediate;
    immediate = context;
#if defined(NR_NEXUS_DEV_CONTROL)
    ++trace.interval;
    if (context != nullptr && !continuation) {
      trace.reads = trace.learning_reads = trace.both_valid = trace.evictions = 0;
      trace.slots = {};
    }
#endif
    if (!continuation) {
      active_device.store(0, std::memory_order_release);
      globals.range = {};
      view.range = {};
      phase.range = {};
      camera.range = {};
      program.reset();
    }
    ClearUploads();
  }

  void ClearUploads() noexcept {
    const auto clear = [](auto& slot) {
      slot.count = slot.next = 0;
      slot.mapped.mapping = nullptr;
      slot.mapped.written = false;
    };
    clear(globals);
    clear(view);
    clear(phase);
    clear(camera);
    mapping.store(false, std::memory_order_release);
  }

  void Write(uint64_t device, uint64_t resource, uint64_t bytes, uint64_t offset, uint64_t length, const void* data,
             [[maybe_unused]] ConstantSource source = ConstantSource::UPDATE) {
    if (device == 0 || resource == 0 || active_device.load(std::memory_order_acquire) != device) return;
    std::unique_lock lock(mutex);
    if (active_device.load(std::memory_order_relaxed) != device || !scene_feed::Enabled()) return;
#if defined(NR_NEXUS_DEV_CONTROL)
    trace.Record(resource, source);
#endif
    if (offset >= bytes) data = nullptr;
    if (length == UINT64_MAX && offset < bytes) length = bytes - offset;
    globals.Observe(resource, bytes, offset, length, data);
    view.Observe(resource, bytes, offset, length, data);
    if (phase.range.size) phase.Observe(resource, bytes, offset, length, data);
    if (camera.range.size) camera.Observe(resource, bytes, offset, length, data);
  }

  void Invalidate(uint64_t resource, ConstantSource source = ConstantSource::UNKNOWN,
                  const void* upload = nullptr, uint64_t length = 0) {
    const bool destroyed = source == ConstantSource::UNKNOWN;
    if (resource == 0 || active_device.load(std::memory_order_acquire) == 0
        || (!destroyed && !scene_feed::Enabled())) return;
#if defined(NR_NEXUS_DEV_CONTROL)
    CpuSample sample(source == ConstantSource::MAP ? &cpu_trace.map
                     : source == ConstantSource::COPY ? &cpu_trace.copy : &cpu_trace.destroy, 127);
#endif
    std::unique_lock lock(mutex);
    if (active_device.load(std::memory_order_relaxed) == 0) return;
#if defined(NR_NEXUS_DEV_CONTROL)
    trace.Record(resource, source);
#endif
    globals.Invalidate(resource, destroyed);
    view.Invalidate(resource, destroyed);
    if (phase.range.size) phase.Invalidate(resource, destroyed);
    if (camera.range.size) camera.Invalidate(resource, destroyed);
    if (!program || !upload) return;
    const auto remember = [&](auto& target) {
      if (target.count && resource == target.resource && length >= target.range.bytes) {
        target.mapping = static_cast<const std::byte*>(upload) + target.range.offset;
        mapping.store(true, std::memory_order_release);
      }
    };
    remember(globals.mapped);
    remember(view.mapped);
    remember(phase.mapped);
    remember(camera.mapped);
  }

  void Unmap(uint64_t resource) noexcept {
    if (!mapping.load(std::memory_order_acquire)) return;
#if defined(NR_NEXUS_DEV_CONTROL)
    CpuSample sample(&cpu_trace.unmap);
#endif
    std::unique_lock lock(mutex);
    const auto complete = [&](auto& target) {
      if (resource != target.resource || !target.mapping) return;
      const auto* data = std::exchange(target.mapping, nullptr);
      if (!program || !scene_feed::Enabled()) return;
      target.Copy(data, target.snapshot.data());
      target.written = true;
    };
    complete(globals.mapped);
    complete(view.mapped);
    complete(phase.mapped);
    complete(camera.mapped);
    mapping.store(globals.mapped.mapping || view.mapped.mapping || phase.mapped.mapping || camera.mapped.mapping,
                  std::memory_order_release);
  }

  void Read(ID3D11DeviceContext* context, Resources* resources, bool compute = true, Pass* pass = nullptr,
            std::shared_ptr<const database::program::Bindings> bindings = {}) {
#if defined(NR_NEXUS_DEV_CONTROL)
    CpuSample sample(&cpu_trace.constant_read);
#endif
    if (resources != nullptr) {
      resources->constants_valid = resources->globals_valid = resources->view_valid = false;
      resources->constants_compute = compute;
      resources->globals_valid_bytes = resources->view_valid_bytes = 0;
      resources->phase_size = 0;
      resources->phase_slot = UINT32_MAX;
      resources->camera_size = 0;
      resources->camera_slot = UINT32_MAX;
      resources->constant_program.reset();
      resources->mapped_constants = 0;
      resources->view_bound = false;
      resources->view_bytes = resources->view_offset = resources->view_size = 0;
      resources->view_buffer.Reset();
      resources->globals_bytes = resources->globals_offset = resources->globals_size = 0;
      resources->globals_buffer.Reset();
    }
    ComPtr<ID3D11DeviceContext1> ranged;
    if (context == nullptr || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE
        || FAILED(context->QueryInterface(IID_PPV_ARGS(&ranged)))) return;
    if (!bindings && resources && pass && pass->graph.accepted && pass->graph.temporal) {
      bindings = database::program::Read(pass->shader.program);
    }
    // Keep the ordinary mirrors at their original sizes. A tail of b0
    // or b1 reuses the existing binding and needs no additional query.
    uint32_t extra_slot = UINT32_MAX, camera_slot = UINT32_MAX;
    if (bindings) {
      const auto& pose = bindings->Get(database::Field::CAMERA);
      VisitConstantFields(*bindings, [&](uint32_t slot, uint32_t, uint32_t, bool compact) {
        if (!compact || slot >= pass->shader.buffers.size() || !pass->shader.buffers[slot]) return;
        if (slot >= 2 && pose.Direct() && pose.slot == slot && pose.method == "shader.cbv") {
          camera_slot = slot;
        } else if (extra_slot == UINT32_MAX) {
          extra_slot = slot;
        }
      });
    }
    std::array<ComPtr<ID3D11Buffer>, 4> buffers;
    std::array<ConstantRange, 4> ranges{};
    std::array<uint64_t, 4> identity{};
    const std::array<UINT, 4> slots{0, 1, extra_slot, camera_slot};
    for (UINT slot = 0; slot < slots.size(); ++slot) {
      const UINT binding = slots[slot];
      if (binding == UINT32_MAX || (slot >= 2 && binding < 2)) continue;
      UINT first = 0, count = 0;
      if (compute) {
        ranged->CSGetConstantBuffers1(binding, 1, &buffers[slot], &first, &count);
      } else {
        ranged->PSGetConstantBuffers1(binding, 1, &buffers[slot], &first, &count);
      }
      if (buffers[slot] == nullptr || count == 0 || count > D3D11_REQ_CONSTANT_BUFFER_ELEMENT_COUNT) continue;
      identity[slot] = reinterpret_cast<uintptr_t>(buffers[slot].Get());
      D3D11_BUFFER_DESC desc{};
      buffers[slot]->GetDesc(&desc);
      if (first >= desc.ByteWidth / 16) continue;
      ranges[slot] = {.bytes = desc.ByteWidth, .offset = first * 16,
                      .size = std::min(desc.ByteWidth - first * 16, count * 16), .compute = compute};
    }
    if (camera_slot != UINT32_MAX) resources->camera_slot = camera_slot;
    if (extra_slot != UINT32_MAX) {
      resources->phase_slot = extra_slot;
      if (extra_slot < 2) {
        identity[2] = identity[extra_slot];
        ranges[2] = ranges[extra_slot];
        const auto registers = extra_slot == 0 ? pass->shader.globals_registers : pass->shader.view_registers;
        ranges[2].size = std::min(ranges[2].size, registers * 16);
      }
    }
    // Before the first usable binding there are no byte ranges to capture.
    // Leave all device-wide write callbacks dormant until that pass, including
    // when the requested shader never appears in the application.
    ComPtr<ID3D11Device> device;
    if (active_device.load(std::memory_order_acquire) == 0) context->GetDevice(&device);
    std::unique_lock lock(mutex);
    if (context != immediate) return;
    const bool globals_read = globals.Read(identity[0], ranges[0], resources ? &resources->globals : nullptr);
    const bool view_read = view.Read(identity[1], ranges[1], resources ? &resources->view : nullptr);
    const bool b0 = globals_read && ranges[0].size >= sizeof(Resources::globals);
    const bool view_bound = ranges[1].size >= sizeof(ue4::internal::ViewRegisters);
    const bool b1 = view_bound && view_read;
    if (bindings || program) {
      const bool changed = bindings != program;
      program = bindings;
      globals.mapped.Bind(program.get(), 0, identity[0], ranges[0], changed);
      view.mapped.Bind(program.get(), 1, identity[1], ranges[1], changed);
      const auto read_packed = [&](auto& slot, uint32_t i, auto* bytes, auto* spans, uint32_t* size) {
        if (changed) slot.count = slot.next = 0;
        slot.mapped.Bind(program.get(), slots[i], identity[i], ranges[i], changed);
        const bool packed = slot.Read(identity[i], ranges[i], bytes);
        if (!bytes || !(slot.mapped.written || packed)) return;
        if (slot.mapped.written) {
          std::memcpy(bytes->data(), slot.mapped.snapshot.data(), slot.mapped.packed_bytes);
          resources->mapped_constants |= 1u << i;
        }
        std::copy_n(slot.mapped.spans.begin(), slot.mapped.count, spans->begin());
        *size = slot.mapped.packed_bytes;
      };
      read_packed(phase, 2, resources ? &resources->phase_bytes : nullptr,
                  resources ? &resources->phase_spans : nullptr, resources ? &resources->phase_size : nullptr);
      read_packed(camera, 3, resources ? &resources->camera_bytes : nullptr,
                  resources ? &resources->camera_spans : nullptr, resources ? &resources->camera_size : nullptr);
      if (resources) {
        resources->constant_program = bindings;
        if (globals.mapped.written) {
          globals.mapped.Copy(globals.mapped.snapshot.data(), resources->globals.data());
          resources->mapped_constants |= 1;
        }
        if (view.mapped.written) {
          view.mapped.Copy(view.mapped.snapshot.data(), resources->view.data());
          resources->mapped_constants |= 2;
        }
      }
    }
    if (device && (globals.range.bytes || view.range.bytes || phase.range.bytes || camera.range.bytes)) {
      active_device.store(reinterpret_cast<uintptr_t>(device.Get()), std::memory_order_release);
    }
    if (resources != nullptr) {
      if (globals_read) resources->globals_valid_bytes = std::min<UINT>(ranges[0].size, sizeof(Resources::globals));
      if (view_read) resources->view_valid_bytes = std::min<UINT>(ranges[1].size, sizeof(Resources::view));
      resources->globals_valid = b0;
      resources->globals_bytes = ranges[0].bytes;
      resources->globals_offset = ranges[0].offset;
      resources->globals_size = ranges[0].size;
      resources->globals_buffer = std::move(buffers[0]);
      resources->view_valid = b1;
      resources->constants_valid = b0 && b1;
      resources->view_bound = view_bound;
      resources->view_bytes = ranges[1].bytes;
      resources->view_offset = ranges[1].offset;
      resources->view_size = ranges[1].size;
      resources->view_buffer = std::move(buffers[1]);
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    ++trace.reads;
    if (device) ++trace.learning_reads;
    if (b0 && b1) ++trace.both_valid;
    trace.Read(0, identity[0], ranges[0], b0);
    trace.Read(1, identity[1], ranges[1], b1);
#endif
    lock.unlock();
    if (bindings) {
      const auto& dimensions = bindings->Get(database::Field::DIMENSIONS);
      if (dimensions.Direct()) {
        PassConstants(*pass, *resources).ApplyDimensions(dimensions, pass);
      }
    }
  }
};
inline Constants constants;

// The depth owner also sees the existing constant events. It is active
// only for a missing motion field on a source requesting camera recovery.
template <class F>
inline void VisitCamera(reshade::api::device* device, reshade::api::command_list* list, F visit) noexcept {
  auto& graph = discovery::window;
  const auto id = graph.camera_device.load(std::memory_order_acquire);
  if (!id || !scene_feed::Enabled() || device->get_native() != id) return;
  std::lock_guard lock(graph.mutex);
  if (graph.camera_device.load(std::memory_order_relaxed) != id || (list && !discovery::Current(list))) return;
  visit(*graph.tracker->depth_source.vertex);
}

inline void OnVertexBind(reshade::api::command_list* list, reshade::api::shader_stage stages,
                         reshade::api::pipeline_layout, uint32_t, const reshade::api::descriptor_table_update& update) noexcept {
  if (update.type != reshade::api::descriptor_type::constant_buffer || (stages & reshade::api::shader_stage::vertex) == 0
      || !discovery::window.camera_device.load(std::memory_order_relaxed)) return;
  VisitCamera(list->get_device(), list, [&](auto& vertex) {
    if (const auto* ranges = static_cast<const reshade::api::buffer_range*>(update.descriptors)) {
      for (uint32_t i = 0; i < update.count && update.binding + i < bridge::camera_vs::kSlots; ++i) {
        vertex.buffers.Observe(list->get_device(), ranges[i].buffer);
      }
    }
    vertex.buffers.Bind(update);
  });
}

inline void OnConstantInit(reshade::api::device* device, const reshade::api::resource_desc& desc,
                           const reshade::api::subresource_data* initial, reshade::api::resource_usage,
                           reshade::api::resource resource) noexcept {
  using Usage = reshade::api::resource_usage;
  if (desc.type != reshade::api::resource_type::buffer || (desc.usage & Usage::constant_buffer) == Usage::undefined
      || initial == nullptr || initial->data == nullptr) return;
  VisitCamera(device, nullptr, [&](auto& vertex) { vertex.buffers.Init(resource, desc, initial); });
  if (constants.active_device.load(std::memory_order_relaxed) == 0) return;
  constants.Write(device->get_native(), resource.handle, desc.buffer.size, 0, desc.buffer.size, initial->data, ConstantSource::INITIAL);
}

inline bool OnConstantUpdate(reshade::api::device* device, const void* data, reshade::api::resource resource,
                             uint64_t offset, uint64_t size) noexcept {
  VisitCamera(device, nullptr, [&](auto& vertex) {
    vertex.buffers.Observe(device, resource);
    vertex.buffers.Update(resource, offset, size, data, &vertex.draws);
  });
  const auto watched = constants.active_device.load(std::memory_order_acquire);
  if (watched == 0 || !scene_feed::Enabled() || watched != device->get_native() || resource.handle == 0) return false;
#if defined(NR_NEXUS_DEV_CONTROL)
  CpuSample sample(&cpu_trace.update, 127);
#endif
  const auto desc = device->get_resource_desc(resource);
#if defined(NR_NEXUS_DEV_CONTROL)
  if (sample.start) cpu_trace.update_desc.Record(CpuSample::Now() - sample.start);
#endif
  using Usage = reshade::api::resource_usage;
  if (desc.type == reshade::api::resource_type::buffer && (desc.usage & Usage::constant_buffer) != Usage::undefined) {
    constants.Write(watched, resource.handle, desc.buffer.size, offset, size, data);
  }
  return false;
}

inline void OnConstantDestroy(reshade::api::device* device, reshade::api::resource resource) noexcept {
  VisitCamera(device, nullptr, [&](auto& vertex) { vertex.buffers.Destroy(resource); });
  constants.Invalidate(resource.handle);
}

inline void OnConstantMap(reshade::api::device* device, reshade::api::resource resource, uint64_t offset, uint64_t size,
                          reshade::api::map_access access, void** data) noexcept {
  if (access != reshade::api::map_access::read_only) {
    VisitCamera(device, nullptr, [&](auto& vertex) { vertex.buffers.Invalidate(resource, &vertex.draws, true); });
    const bool whole = offset == 0 && data && access == reshade::api::map_access::write_discard;
    constants.Invalidate(resource.handle, ConstantSource::MAP, whole ? *data : nullptr, size);
  }
}

inline void OnConstantUnmap(reshade::api::device*, reshade::api::resource resource) noexcept {
  constants.Unmap(resource.handle);
}

inline bool OnConstantCopy(reshade::api::command_list* list, reshade::api::resource, reshade::api::resource dest) noexcept {
  if (discovery::window.camera_device.load(std::memory_order_relaxed)) {
    VisitCamera(list->get_device(), list, [&](auto& vertex) { vertex.buffers.Invalidate(dest, &vertex.draws); });
  }
  constants.Invalidate(dest.handle, ConstantSource::COPY);
  return false;
}

inline bool OnConstantRegionCopy(reshade::api::command_list* list, reshade::api::resource source, uint64_t,
                                 reshade::api::resource dest, uint64_t, uint64_t) noexcept {
  return OnConstantCopy(list, source, dest);
}

inline void OnConstantExecute(reshade::api::command_list* primary, reshade::api::command_list*) noexcept {
  if (constants.active_device.load(std::memory_order_acquire) == 0 || !scene_feed::Enabled() || !primary) return;
  const auto context = primary->get_native();
  std::unique_lock lock(constants.mutex);
  if (reinterpret_cast<uintptr_t>(constants.immediate) != context) return;
  // ReShade describes the recording of a deferred update separately. Only
  // execution can overwrite a binding, and we do not replay deferred payloads.
  constants.ClearUploads();
#if defined(NR_NEXUS_DEV_CONTROL)
  ++constants.trace.interval;
#endif
}

}  // namespace internal

#if defined(NR_NEXUS_DEV_CONTROL)
// Counts are per binding observation, classified by its latest event in the
// current application interval, not counts of all device writes.
inline nlohmann::json ConstantStatus() {
  auto& constants = internal::constants;
  std::shared_lock lock(constants.mutex);
  const auto& trace = constants.trace;
  const auto describe = [](const internal::ConstantTrace::Slot& slot) {
    constexpr std::array names{"unknown", "initial", "update", "map", "copy"};
    return nlohmann::json{{"valid", slot.valid}, {"bytes", slot.binding.bytes}, {"offset", slot.binding.offset},
                          {"size", slot.binding.size}, {"source", names[static_cast<size_t>(slot.source)]},
                          {"initial", slot.initial},
                          {"updates", slot.updates}, {"maps", slot.maps}, {"copies", slot.copies},
                          {"unknown", slot.unknown}, {"valid_reads", slot.valid_reads}};
  };
  nlohmann::json result{{"active", constants.immediate != nullptr}, {"tracking", constants.active_device.load() != 0},
                        {"reads", trace.reads}, {"learning_reads", trace.learning_reads}, {"both_valid", trace.both_valid},
                        {"evictions", trace.evictions}, {"b0", describe(trace.slots[0])}, {"b1", describe(trace.slots[1])}};
  lock.unlock();
  LARGE_INTEGER frequency{};
  QueryPerformanceFrequency(&frequency);
  const auto& cpu = internal::cpu_trace;
  const auto stage = [](const internal::CpuStage& timing) {
    return nlohmann::json{{"calls", timing.calls.load(std::memory_order_relaxed)},
                          {"samples", timing.samples.load(std::memory_order_relaxed)},
                          {"qpc", timing.qpc.load(std::memory_order_relaxed)},
                          {"max_qpc", timing.max_qpc.load(std::memory_order_relaxed)}};
  };
  auto& timing = result["cpu"];
  timing = {{"windows", cpu.windows.load(std::memory_order_relaxed)}, {"qpc_frequency", frequency.QuadPart},
            {"update", stage(cpu.update)}, {"update_desc", stage(cpu.update_desc)}, {"map", stage(cpu.map)},
            {"unmap", stage(cpu.unmap)}, {"copy", stage(cpu.copy)}, {"destroy", stage(cpu.destroy)},
            {"dispatch", stage(cpu.dispatch)},
            {"draw", stage(cpu.draw)}, {"bindings", stage(cpu.bindings)}, {"capture_scan", stage(cpu.capture_scan)},
            {"constant_read", stage(cpu.constant_read)}, {"observer", stage(cpu.observer)}};
  // Descriptor lookup is the prefix of the exact same sampled update.
  timing["update_desc"]["calls"] = timing["update"]["calls"];
  return result;
}
#endif

#define NR_NEXUS_SCENE_DX11_CONSTANT_EVENTS(Event) \
  Event(init_resource, OnConstantInit)             \
  Event(destroy_resource, OnConstantDestroy)       \
  Event(update_buffer_region, OnConstantUpdate)    \
  Event(map_buffer_region, OnConstantMap)          \
  Event(unmap_buffer_region, OnConstantUnmap)      \
  Event(copy_resource, OnConstantCopy)             \
  Event(copy_buffer_region, OnConstantRegionCopy)  \
  Event(execute_secondary_command_list, OnConstantExecute)

inline void InstallConstantEvents() {
#define NR_NEXUS_SCENE_REGISTER(event, callback) reshade::register_event<reshade::addon_event::event>(&internal::callback);
  NR_NEXUS_SCENE_DX11_CONSTANT_EVENTS(NR_NEXUS_SCENE_REGISTER)
#undef NR_NEXUS_SCENE_REGISTER
}

inline void UninstallConstantEvents() {
#define NR_NEXUS_SCENE_UNREGISTER(event, callback) reshade::unregister_event<reshade::addon_event::event>(&internal::callback);
  NR_NEXUS_SCENE_DX11_CONSTANT_EVENTS(NR_NEXUS_SCENE_UNREGISTER)
#undef NR_NEXUS_SCENE_UNREGISTER
  internal::constants.Begin(nullptr, false);
}

#undef NR_NEXUS_SCENE_DX11_CONSTANT_EVENTS

}  // namespace renodx::addons::dlss5::scene_feed::dx11
