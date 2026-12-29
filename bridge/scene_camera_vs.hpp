/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#if __has_include(<include/reshade_api.hpp>)
#include <include/reshade_api.hpp>
#else
#include <reshade_api.hpp>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <optional>
#include <span>
#include <type_traits>
#include <unordered_map>
#include <utility>

#include "../temporal/scene_rule_position.hpp"
#include "../third_party/mfg-unlocker/source/native/scene_feed/constant_copies.h"
#include "../third_party/mfg-unlocker/source/native/scene_feed/live_policy.h"
#include "scene_camera.hpp"

namespace renodx::addons::dlss5::bridge::camera_vs {
namespace api = reshade::api;
namespace policy = ::scene_feed::live_policy;
namespace db = renodx::addons::dlss5::scene_feed::database;

// Adapted from MFG Unlocker 1.8.2 ReadSceneCamera/ChooseCamera (Michael
// Robles, MIT). Only CPU uploads are readable here. Count actual VS bindings
// in the chosen depth interval. A CPU mapping is valid only until Unmap.
inline constexpr uint32_t kSlots = 14;  // D3D10/11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT
struct Tally {
  struct Run {
    uint64_t resource = 0, written = 0;
    uint32_t first = 0, count = 0, draws = 0;
    uint32_t relative = 0;  // CPU readable start relative to the original VS binding.
    uint32_t bytes = 0;  // Allocation size, independent of a D3D11.1 binding's range.
    bool mapped = false;
    uint32_t bound = 0;  // Whole VS binding, in floats, including any unreadable prefix.
  };
  struct Slot {
    Run current, longest;
    uint64_t retained = 0;
  };
#if defined(NR_NEXUS_DEV_CONTROL)
  struct Evidence {
    bool armed = false, bound = false, readable = false, selected = false, from_saved = false;
    uint32_t copied = 0, slot = 0, offset = 0;
    uint32_t bound_slots = 0, mapped_slots = 0, readable_slots = 0, max_bytes = 0;
    uint32_t gpu_slots = 0, pending_slots = 0;
  };
  mutable Evidence evidence;
#endif
  std::array<Slot, kSlots> slots{};
  uint32_t width = 0, height = 0;
};

// Per source device. All calls run under the existing depth observer lock.
class Observer {
  struct Mapping {
    const void* data = nullptr;
    uint64_t offset = 0, bytes = 0;
  };
  struct Buffer {
    uint32_t bytes = 0, first = 0, end = 0, drawn_slots = 0;
    uint64_t written = 0, revision = 0;
    Mapping mapping;
    bool mapped_write = false;
  };
  struct Binding {
    uint64_t resource = 0;
    Buffer* buffer = nullptr;
    uint32_t first = 0, end = 0;
  };
  struct Retained {
    Tally::Run run;
    std::unique_ptr<float[]> values;
  };
  struct Store {
    struct Slot {
      db::Position<4> location;
      uint32_t bytes = 0, bound = 0;
      bool retry = false;
    };
    std::array<Retained, kSlots> retained;
    std::array<Slot, kSlots> locations;
    ::scene_feed::ConstantCopies copies;
    std::unordered_map<uint64_t, Buffer> buffers;
    uint64_t invalid_through = 0, revision = 0;
  };
  std::unique_ptr<Store> store_;
  std::array<Binding, kSlots> slots_{};
  bool need_bindings_ = true;
  struct Location {
    uint32_t slot = 0, count = 0, width = 0, height = 0, relative = 0;
    policy::SceneCamera camera;
    uint64_t resource = 0;
  };
  mutable Location known_;
  uint32_t epoch_ = 0;
  policy::CameraOffsets offsets_;
  Location sampled_;

  static const void* Key(uint64_t id) noexcept {
    return reinterpret_cast<const void*>(static_cast<uintptr_t>(id));
  }

  const float* Read(const Tally::Run& run) const noexcept {
    if (!run.draws || run.written <= store_->invalid_through) return nullptr;
    const auto it = store_->buffers.find(run.resource);
    if (it == store_->buffers.end() || it->second.written != run.written) return nullptr;
    const auto* copy = store_->copies.Find(Key(run.resource));
    return copy && copy->written == run.written ? copy->values + run.first : nullptr;
  }

  // Keep only an interval's strongest displaced run per slot. Most uploads
  // never drew on this DSV. A per-object slot with equal runs is copied once.
  void BeforeWrite(Buffer& buffer, Tally* tally) noexcept {
    auto slots = std::exchange(buffer.drawn_slots, 0u);
    if (!tally || !slots || buffer.written <= store_->invalid_through) return;
    for (; slots; slots &= slots - 1) {
      const auto index = static_cast<size_t>(std::countr_zero(slots));
      auto& slot = tally->slots[index];
      // Compare draw counts only between runs of the upload being replaced.
      const bool current = slot.current.written == buffer.written;
      const bool longest = slot.longest.written == buffer.written;
      if (!current && !longest) continue;
      const auto& run = current && (!longest || slot.current.draws > slot.longest.draws) ? slot.current : slot.longest;
      auto& saved = store_->retained[index];
      if (slot.retained && saved.run.draws >= run.draws) continue;
      const auto* src = Read(run);
      if (!src) continue;
      // Bound by ConstantCopies, and reused until demand ends. Delay matrix
      // search until this exact depth interval is actually selected.
      if (!saved.values) saved.values.reset(new (std::nothrow) float[::scene_feed::ConstantCopies::kMostFloats]);
      if (!saved.values) continue;
      std::copy_n(src, run.count, saved.values.get());
      saved.run = run;
      slot.retained = run.written;
#if defined(NR_NEXUS_DEV_CONTROL)
      tally->evidence.copied += run.count;
#endif
    }
  }

  // Visit only distinct recorded runs of this interval, most draws first.
  // A readable range may be unrelated to the camera. Keep live ties first.
  bool VisitSlot(const Tally& tally, uint32_t index, const auto& accept) const noexcept {
    const auto& slot = tally.slots[index];
    if (!slot.current.draws) return false;
    const auto* first = &slot.current;
    const auto* second = &slot.longest;
    if (second->draws > first->draws) std::swap(first, second);
    const auto& saved = store_->retained[index];
    bool pending = slot.retained && slot.retained == saved.run.written;
    for (const auto* run : {first, second}) {
      if (pending && saved.run.draws > run->draws) {
        if (accept(saved.run, saved.values.get())) return true;
        pending = false;
      }
      if (const auto* values = Read(*run); values && accept(*run, values)) return true;
    }
    return pending && accept(saved.run, saved.values.get());
  }

  static SceneProjection Projection(const policy::SceneCamera& camera) noexcept {
    SceneProjection result{};
    std::copy_n(camera.viewProjection, result.world_to_clip.size(), result.world_to_clip.begin());
    return result;
  }

 public:
  uint32_t Epoch() const noexcept { return epoch_; }
  bool NeedBindings() const noexcept { return need_bindings_; }
  void Unbind() noexcept { slots_ = {}; }

  void Unknown() noexcept {
    ++epoch_;
    Unbind();
    need_bindings_ = true;
    known_ = {};
    sampled_ = {};
    offsets_ = {};
    if (store_) {
      store_->invalid_through = store_->copies.Writes();
      for (auto& [key, buffer] : store_->buffers) buffer.mapping = {};
      store_->retained = {};
    }
  }

  void Destroy(api::resource resource) noexcept {
    if (!store_ || !store_->buffers.erase(resource.handle)) return;
    for (auto& slot : slots_) {
      if (slot.resource == resource.handle) slot = {};
    }
    for (auto& saved : store_->retained) {
      if (saved.run.resource == resource.handle) saved.run = {};
    }
  }

  // A demand-driven reader may start after the game created its buffers.
  bool Known(api::resource resource) const noexcept {
    return store_ && store_->buffers.contains(resource.handle);
  }

  void Observe(api::device* device, api::resource resource) noexcept {
    if (resource.handle && !Known(resource)) {
      Init(resource, device->get_resource_desc(resource), nullptr);
    }
  }

  void Init(api::resource resource, const api::resource_desc& desc, const api::subresource_data* initial,
            bool phase = false) noexcept {
    if (!resource.handle || desc.type != api::resource_type::buffer
        || (desc.usage & api::resource_usage::constant_buffer) == api::resource_usage::undefined
        || desc.buffer.size < (phase ? 16u : 64u) || desc.buffer.size > UINT32_MAX) return;
    Destroy(resource);
    try {
      if (!store_) store_ = std::make_unique<Store>();
      store_->buffers.emplace(resource.handle, Buffer{.bytes = static_cast<uint32_t>(desc.buffer.size),
                                                     .revision = ++store_->revision});
    } catch (...) {
      return;
    }
    if (initial) Update(resource, 0, desc.buffer.size, initial->data);
  }

  void Invalidate(api::resource resource, Tally* tally = nullptr, bool mapped_write = false) noexcept {
    if (!store_) return;
    if (const auto it = store_->buffers.find(resource.handle); it != store_->buffers.end()) {
      BeforeWrite(it->second, tally);
      it->second.written = 0;
      it->second.mapping = {};
      it->second.revision = ++store_->revision;
      it->second.mapped_write = mapped_write;
    }
  }

  void Update(api::resource resource, uint64_t offset, uint64_t size, const void* data, Tally* tally = nullptr) noexcept {
    if (!store_) return;
    const auto it = store_->buffers.find(resource.handle);
    if (it == store_->buffers.end()) return;
    auto& b = it->second;
    BeforeWrite(b, tally);
    b.written = 0;
    b.mapping = {};
    b.revision = ++store_->revision;
    b.mapped_write = false;
    if (!data || offset >= b.bytes) return;
    if (size == UINT64_MAX) size = b.bytes - offset;
    if (size < (std::min)(b.bytes, 64u) || size > b.bytes - offset || (offset | size) % 16) return;
    // D3D11.1 may discard the rest. Never search an old or zero-filled
    // prefix. Store the observed interval relative to its own start.
    const auto floats = static_cast<uint32_t>(size / sizeof(float));
    if (!store_->copies.Write(Key(resource.handle), floats, 0, data, floats, true)) return;
    b.first = static_cast<uint32_t>(offset / sizeof(float));
    b.end = b.first + (std::min)(floats, ::scene_feed::ConstantCopies::kMostFloats);
    b.written = store_->copies.Writes();
  }

  // MFG Unlocker live_d3d11.cpp ViewMapped/ViewUnmapping (Michael Robles,
  // MIT). ReShade calls Unmap before releasing the game's CPU mapping.
  void Map(api::resource resource, uint64_t offset, uint64_t bytes, const void* data, Tally* tally) noexcept {
    Invalidate(resource, tally, true);
    if (!store_ || !data) return;
    const auto it = store_->buffers.find(resource.handle);
    if (it != store_->buffers.end()) it->second.mapping = {data, offset, bytes};
  }

  void Unmap(api::resource resource, Tally* tally) noexcept {
    if (!store_) return;
    const auto it = store_->buffers.find(resource.handle);
    if (it == store_->buffers.end()) return;
    const auto mapped = std::exchange(it->second.mapping, Mapping{});
    if (mapped.data) Update(resource, mapped.offset, mapped.bytes, mapped.data, tally);
  }

  void Bind(const api::descriptor_table_update& update) noexcept {
    if (update.type != api::descriptor_type::constant_buffer || update.binding >= slots_.size()) return;
    if (!update.binding && update.count == kSlots) need_bindings_ = false;
    if (!store_) return;
    const auto* ranges = static_cast<const api::buffer_range*>(update.descriptors);
    for (uint32_t i = 0; i < update.count && update.binding + i < slots_.size(); ++i) {
      auto& slot = slots_[update.binding + i];
      slot = {};
      if (!ranges) continue;
      const auto& r = ranges[i];
      const auto it = store_->buffers.find(r.buffer.handle);
      if (it == store_->buffers.end() || r.offset >= it->second.bytes || r.offset % 16) continue;
      const uint64_t size = (std::min)(r.size, it->second.bytes - r.offset);
      if (size < 64 || size % 16) continue;
      slot = {r.buffer.handle, &it->second, static_cast<uint32_t>(r.offset / 4),
              static_cast<uint32_t>((r.offset + size) / 4)};
    }
  }

  api::resource BoundResource(uint32_t slot) const noexcept {
    return {slot < kSlots ? slots_[slot].resource : 0};
  }

  uint64_t BoundRevision(uint32_t slot) const noexcept {
    const auto* buffer = slot < kSlots ? slots_[slot].buffer : nullptr;
    return buffer && buffer->written > store_->invalid_through ? buffer->written : 0;
  }

  // Starts at the actual binding, even on a ranged UBO. The returned span
  // borrows ConstantCopies and must be consumed before the next upload.
  std::span<const float> Bound(uint32_t slot) const noexcept {
    if (!BoundRevision(slot)) return {};
    const auto& s = slots_[slot];
    const auto& b = *s.buffer;
    if (s.first < b.first || s.first >= b.end) return {};
    const uint32_t count = (std::min)(s.end, b.end) - s.first;
    const auto* data = Read({s.resource, b.written, s.first - b.first, count, 1});
    return data ? std::span<const float>(data, count) : std::span<const float>{};
  }

  // Pixel shader constants and VS constants share the upload store, not
  // their register namespace. Sample the PS range without rebinding a VS.
  std::span<const float> BoundRange(const api::buffer_range& range) const noexcept {
    if (!store_ || !range.buffer.handle || range.offset % sizeof(float)) return {};
    const auto it = store_->buffers.find(range.buffer.handle);
    if (it == store_->buffers.end()) return {};
    const auto& b = it->second;
    const auto first = range.offset / sizeof(float);
    if (first < b.first || first >= b.end) return {};
    const auto count = static_cast<uint32_t>((std::min)(b.end - first, range.size / 4));
    const auto* data = Read({range.buffer.handle, b.written, static_cast<uint32_t>(first - b.first), count, 1});
    return data ? std::span<const float>(data, count) : std::span<const float>{};
  }

  template <typename Missing = std::nullptr_t>
  void Draw(Tally& tally, uint32_t width, uint32_t height, [[maybe_unused]] Missing missing = nullptr) const noexcept {
    if (!store_) return;
    tally.width = width;
    tally.height = height;
    for (std::size_t i = 0; i < slots_.size(); ++i) {
      const auto& s = slots_[i];
#if defined(NR_NEXUS_DEV_CONTROL)
      if (s.buffer) {
        tally.evidence.bound = true;
        tally.evidence.bound_slots |= 1u << i;
        if (s.buffer->mapped_write) tally.evidence.mapped_slots |= 1u << i;
        tally.evidence.max_bytes = (std::max)(tally.evidence.max_bytes, (s.end - s.first) * 4);
      }
#endif
      if (!s.buffer) continue;
      const auto& b = *s.buffer;
      if (b.written <= store_->invalid_through || b.first >= s.end || b.end <= s.first) {
        if constexpr (!std::is_same_v<Missing, std::nullptr_t>) {
          missing(static_cast<uint32_t>(i), Tally::Run{s.resource, b.revision, s.first, s.end - s.first, 1, 0,
                                                       b.bytes, b.mapped_write, s.end - s.first});
        }
        continue;
      }
      const auto first = (std::max)(s.first, b.first);
      const auto end = (std::min)(s.end, b.end);
      if (end < first + 16) continue;
#if defined(NR_NEXUS_DEV_CONTROL)
      tally.evidence.readable = true;
      tally.evidence.readable_slots |= 1u << i;
#endif
      auto& slot = tally.slots[i];
      auto& run = slot.current;
      if (run.written != b.written || run.first != first - b.first || run.count != end - first
          || run.relative != first - s.first) {
        if (run.draws > slot.longest.draws) slot.longest = run;
        run = {s.resource, b.written, first - b.first, end - first, 0, first - s.first,
               b.bytes, b.mapped_write, s.end - s.first};
        s.buffer->drawn_slots |= 1u << i;
      }
      ++run.draws;
    }
  }

  // Search only at the same point at which the depth image is sealed.
  SceneProjection Pick(const Tally& tally) const noexcept {
    return Pick(tally, [&](uint32_t slot, const auto& accept) { return VisitSlot(tally, slot, accept); });
  }

  struct Layout {
    uint32_t slot = kSlots, offset = 0;
    policy::CameraForm form = policy::CameraForm::eProduct;
    bool columns = false;
    // Only a catalog hint is scoped to the original binding shape.
    uint32_t bytes = 0, bound = 0;
  };

  struct Source {
    uintptr_t buffer = 0;
    uint32_t bytes = 0;
  };

  // Binding-relative offsets survive a new allocation or a rotating ring
  // buffer. The allocation address is only used by the live owner policy.
  Store::Slot* Position(uint32_t slot, const Tally::Run& run) const noexcept {
    if (!store_ || !db::Ready() || !run.bytes || !run.bound || slot >= kSlots) return nullptr;
    auto& item = store_->locations[slot];
    if (item.bytes != run.bytes || item.bound != run.bound) {
      item.bytes = run.bytes;
      item.bound = run.bound;
      item.retry = false;
      item.location.Select({.field = db::Field::CAMERA, .layout = db::Layout({slot, run.bytes, run.bound}),
                            .method = "camera.vs"});
    }
    return &item;
  }

  Layout Preferred(uint32_t slot, const Tally::Run& run, bool direct) const noexcept {
    const auto* item = Position(slot, run);
    if (!item || item->retry || !item->location.Known() || (direct && !item->location.Direct())) return {};
    const auto& [index, offset, form, columns] = item->location.words;
    if (index != slot || offset % 4 || form > static_cast<uint32_t>(policy::CameraForm::eProjectionView) || columns > 1
        || offset < run.relative || offset - run.relative > run.count) return {};
    const auto kind = static_cast<policy::CameraForm>(form);
    if (policy::CameraFloats(kind) > run.count - (offset - run.relative)) return {};
    return {slot, offset - run.relative, kind, columns != 0, run.bytes, run.bound};
  }

  void Located(const Layout& view, const Tally::Run& run, bool verified) const noexcept {
    if (auto* item = Position(view.slot, run)) {
      item->retry = false;
      item->location.Observe({view.slot, view.offset, static_cast<uint32_t>(view.form), view.columns}, verified);
    }
  }

  Source Selected() const noexcept {
    if (!store_ || !known_.resource) return {};
    const auto it = store_->buffers.find(known_.resource);
    if (it == store_->buffers.end()) return {};
    return {static_cast<uintptr_t>(known_.resource), it->second.bytes};
  }

  Layout Learned() const noexcept {
    const auto& view = known_.camera;
    return view.found ? Layout{known_.slot, known_.relative + view.offset, view.form, view.columns} : Layout{};
  }

  // SceneCameraAt has already removed the two pixel offsets from the
  // projection. Follow the same location over time to distinguish a lens
  // shift from moving samples, including a genuine zero phase.
  bool Jitter(std::array<float, 2>& uv) noexcept {
    const auto& view = known_.camera;
    if (!view.found || !known_.width || !known_.height) return false;
    if (sampled_.slot != known_.slot || sampled_.width != known_.width || sampled_.height != known_.height
        || sampled_.relative + sampled_.camera.offset != known_.relative + view.offset
        || sampled_.camera.columns != view.columns || sampled_.camera.form != view.form) offsets_ = {};
    sampled_ = known_;
    offsets_.Add(view.jitterX, view.jitterY);
    if (!offsets_.Known()) return false;
    uv = {view.jitterX / known_.width, view.jitterY / known_.height};
    return true;
  }

  template <typename Visit>
  SceneProjection Pick(const Tally& tally, Visit visit) const noexcept {
    if (!store_ || !tally.width || !tally.height) return {};
    const auto& held = known_.camera;
    if (held.found && known_.width == tally.width && known_.height == tally.height) {
      const bool matched = visit(known_.slot, [&](const Tally::Run& run, const float* values) {
        if (known_.count != run.count) return false;
        const auto next = policy::SceneCameraAt(values, run.count, held.offset, held.columns,
                                                tally.width, tally.height, held.form);
        if (!next.found || next.turnOnly || (policy::SquarePixels(held) && !policy::SquarePixels(next))) return false;
        known_.camera = next;
        known_.resource = run.resource;
        known_.relative = run.relative;
        Located(Learned(), run, true);
#if defined(NR_NEXUS_DEV_CONTROL)
        tally.evidence.from_saved = &run == &store_->retained[known_.slot].run;
        tally.evidence.slot = known_.slot;
        tally.evidence.offset = next.offset;
#endif
        return true;
      });
      if (matched) return Projection(known_.camera);
    }
    struct Seen {
      policy::SceneCamera camera;
      uint32_t slot;
      Tally::Run run;
      bool preferred;
    };
    std::array<Seen, kSlots * 4> seen;
#if defined(NR_NEXUS_DEV_CONTROL)
    uint32_t from_saved = 0;
#endif
    uint32_t n = 0;
    for (uint32_t slot = 0; slot < kSlots; ++slot) {
      visit(slot, [&](const Tally::Run& run, const float* values) {
        const auto before = n;
        policy::SceneCamera cameras[4];
        uint32_t found = 0;
        const auto preferred = Preferred(slot, run, false);
        if (preferred.slot == slot && store_->locations[slot].location.Direct()) {
          cameras[0] = policy::SceneCameraAt(values, run.count, preferred.offset, preferred.columns,
                                             tally.width, tally.height, preferred.form);
          if (cameras[0].found && !cameras[0].turnOnly && policy::SquarePixels(cameras[0])) {
            found = 1;
          }
        }
        if (!found) {
          found = policy::FindSceneCameras(values, run.count, tally.width, tally.height, cameras, 4);
        }
        for (uint32_t i = 0; i < found; ++i) {
          if (cameras[i].turnOnly) continue;
          const bool match = preferred.slot == slot && preferred.offset == cameras[i].offset
                             && preferred.columns == cameras[i].columns && preferred.form == cameras[i].form;
          seen[n++] = {cameras[i], slot, run, match};
        }
        if (n == before) return false;
#if defined(NR_NEXUS_DEV_CONTROL)
        if (&run == &store_->retained[slot].run) from_saved |= 1u << slot;
#endif
        return true;
      });
    }
    const int choice = policy::ChooseSceneCamera(n, policy::SquarePixels(held),
        [&](uint32_t i) -> const auto& { return seen[i].camera; },
        [&](uint32_t i) { return seen[i].run.draws; },
        [&](uint32_t i) {
          return held.found ? known_.slot == seen[i].slot && held.offset == seen[i].camera.offset
                                  && held.columns == seen[i].camera.columns && held.form == seen[i].camera.form
                            : seen[i].preferred;
        });
    if (choice < 0) return {};
    const auto& pick = seen[static_cast<uint32_t>(choice)];
    known_ = {pick.slot, pick.run.count, tally.width, tally.height, pick.run.relative, pick.camera, pick.run.resource};
    Located(Learned(), pick.run, false);
#if defined(NR_NEXUS_DEV_CONTROL)
    tally.evidence.from_saved = (from_saved & (1u << pick.slot)) != 0;
    tally.evidence.slot = pick.slot;
    tally.evidence.offset = pick.camera.offset;
#endif
    return Projection(pick.camera);
  }
};

// live_d3d11.cpp PickSceneCamera / ViewFloats (slowspells.1). On
// D3D11 a Map invalidates the CPU shadow. The cost here is recording
// that buffer for asynchronous GPU inspection, not reading the mapping.
struct CameraOwners11 {
  static constexpr uint32_t kSearchFrames = 600;
  policy::CameraOwners owners;
  uint32_t bytes = 0, misses = 0;
  uint64_t turn = 0;

  bool Wants(const Tally::Run& run) const noexcept {
    if (!run.mapped) return true;
    if (bytes && bytes != run.bytes) return false;
    const auto id = static_cast<uintptr_t>(run.resource);
    if (owners.Alone()) return owners.Has(id);
    return !turn || policy::CameraTurn(id, turn);
  }

  void Frame(Observer::Source camera) noexcept {
    if (camera.buffer) {
      if (bytes != camera.bytes) owners = {};
      bytes = camera.bytes;
      misses = 0;
      turn = 0;
      owners.Frame(camera.buffer);
      return;
    }
    owners.Frame(0);
    if (turn) ++turn;
    if (++misses < kSearchFrames) return;
    owners = {};
    bytes = misses = 0;
    if (!turn) turn = 1;
  }
};

// Sample11 can outlive its depth observer. Only its matching completed
// Map may identify an owner. A pending or superseded sample is neutral.
struct CameraReply11 {
  std::shared_ptr<std::atomic_uint64_t> result;
  uint64_t ticket = 0;

  void Issue() noexcept {
    if (!result) {
      try {
        result = std::make_shared<std::atomic_uint64_t>();
      } catch (const std::bad_alloc&) {
        return;
      }
    }
    ticket += 4;
    result->store(ticket, std::memory_order_relaxed);
  }

  void Report(bool found) const noexcept {
    if (!result) return;
    auto expected = ticket;
    result->compare_exchange_strong(expected, ticket + (found ? 1 : 2), std::memory_order_relaxed);
  }

  std::optional<bool> Apply(CameraOwners11& schedule, Observer::Source source) const noexcept {
    if (!result) return {};
    const auto answer = result->load(std::memory_order_relaxed);
    if (answer != ticket + 1 && answer != ticket + 2) return {};
    const bool found = answer == ticket + 1;
    schedule.Frame(found ? source : Observer::Source{});
    return found;
  }
};

}  // namespace renodx::addons::dlss5::bridge::camera_vs
