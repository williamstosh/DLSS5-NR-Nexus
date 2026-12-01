/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <iterator>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <span>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

#include "standalone_camera_geometry.hpp"

#include <d3d12.h>
#include <unknwn.h>

namespace renodx::addons::dlss5::temporal_backend::standalone_camera_source {

struct DeviceQueue {
  uint64_t device = 0;
  uint64_t queue = 0;
  bool operator==(const DeviceQueue&) const = default;
};

struct Viewport {
  float x = 0.f, y = 0.f, width = 0.f, height = 0.f;
  float min_depth = 0.f, max_depth = 1.f;
  bool operator==(const Viewport&) const = default;
};

struct Surface {
  uint64_t depth_view = 0;
  uint64_t depth_resource = 0;
  Viewport viewport;
  std::shared_ptr<void> depth_owner;

  bool operator==(const Surface& other) const {
    return depth_view == other.depth_view && depth_resource == other.depth_resource && viewport == other.viewport;
  }
};

struct FrameView {
  DeviceQueue source;
  FrameId frame;
  Surface surface;
  // The producer supplies the projection's actual NDC jitter (zero if known
  // to be absent). A principal-point offset alone cannot identify jitter.
  std::optional<std::array<float, 2>> jitter_ndc;
  bool operator==(const FrameView&) const = default;
};

struct FrameTarget {
  DeviceQueue source;
  FrameId frame;
  Viewport viewport;
  uint64_t depth_resource = 0;
  uint64_t depth_view = 0;
  std::optional<std::array<float, 2>> jitter_ndc;
};

enum class CaptureStatus { NO_FRAME,
                           NO_DEPTH_DRAW,
                           AMBIGUOUS_DEPTH,
                           INCOMPLETE,
                           UNKNOWN_JITTER,
                           NEEDS_VALIDATION,
                           READY };

struct FrameDiagnostics {
  FrameId frame;
  CaptureStatus status = CaptureStatus::NO_FRAME;
  uint64_t legal_updates = 0, mapped_invalidations = 0;
  uint32_t matching_views = 0, draw_states = 0, bound_draw_states = 0, candidates_tested = 0, validated = 0;
  uint32_t draw_state_high_water = 0, draw_budget_hits = 0;
  uint32_t d11_unproven_secondary_executes = 0, replayed_list_budget_hits = 0;
};

enum class BindingType { CONSTANT_BUFFER,
                         ROOT_CONSTANTS };

struct BindingLocation {
  BindingType type = BindingType::CONSTANT_BUFFER;
  uint64_t resource = 0, resource_generation = 0;
  uint64_t layout = 0, layout_generation = 0;
  uint32_t stages = 0, parameter = 0, slot = 0;
  uint32_t offset = 0, size = 0;
  bool operator==(const BindingLocation&) const = default;
};

struct BindingVersion {
  BindingLocation location;
  uint32_t matrix_offset = 0;
  uint64_t version = 0;
  uint64_t command_list = 0, recording = 0, submission = 0;
};

struct Snapshot {
  FrameView frame;
  Matrix view{};
  Matrix projection{};
  DepthDirection depth_direction = DepthDirection::FORWARD;
  float near_plane = 0.f, far_plane = 0.f, forward_sign = 0.f;
  BindingVersion view_binding, projection_binding;
};

struct CompletedPair {
  FrameView previous;
  FrameView current;
  // A completed gather of corresponding points from these exact depth
  // attachments. Use UV in the unjittered viewport and either native `[0, 1]`
  // depth or native depth normalized to near-one. Relative/estimated depth
  // cannot validate a projection against the depth attachment.
  std::span<const Sample> samples;
  bool raw_native_depth = false;
};

namespace internal {

enum class ListKind { D11_IMMEDIATE,
                      D11_DEFERRED,
                      D11_FINISHED,
                      D12_DIRECT,
                      D12_OTHER };

inline constexpr uint32_t MAX_BUFFER_BYTES = 64 * 1024;
inline constexpr uint32_t ROOT_CONSTANT_BYTES = 64 * sizeof(uint32_t);
inline constexpr size_t MAX_DRAW_STATES = 384;
inline constexpr size_t MAX_LIST_OPERATIONS = 2048;
inline constexpr size_t HISTORY_LENGTH = 8;

struct DepthReference {
  explicit DepthReference(IUnknown* native) : native(native) { native->AddRef(); }
  ~DepthReference() { native->Release(); }

  IUnknown* native;
  DepthReference* next = nullptr;
};

inline thread_local DepthReference** pending_depth_releases = nullptr;

inline void RetireDepthReference(DepthReference* reference) noexcept {
  if (pending_depth_releases != nullptr) {
    reference->next = std::exchange(*pending_depth_releases, reference);
  } else {
    delete reference;
  }
}

struct ObservationLock {
  explicit ObservationLock(std::shared_mutex& mutex) : lock(mutex) {
    previous = std::exchange(pending_depth_releases, &retired);
  }

  ~ObservationLock() {
    // A final Release can synchronously emit a ReShade destruction event.
    lock.unlock();
    pending_depth_releases = previous;
    while (retired != nullptr) {
      const auto reference = std::exchange(retired, retired->next);
      RetireDepthReference(reference);
    }
  }

  std::unique_lock<std::shared_mutex> lock;
  DepthReference* retired = nullptr;
  DepthReference** previous = nullptr;
};

struct Bytes {
  std::vector<std::byte> data;
  std::vector<uint8_t> known;
  uint64_t version = 0;

  std::optional<Matrix> ReadMatrix(size_t offset, bool transpose) const {
    if (offset > data.size() || sizeof(Matrix) > data.size() - offset) return {};
    const auto first = known.begin() + offset;
    if (std::find(first, first + sizeof(Matrix), 0) != first + sizeof(Matrix)) return {};
    Matrix matrix;
    std::memcpy(matrix.data(), data.data() + offset, sizeof(matrix));
    if (!std::ranges::all_of(matrix, [](float v) { return std::isfinite(v); })) return {};
    return (transpose ? Transpose(matrix) : matrix);
  }
};

struct BoundBytes {
  BindingLocation location;
  std::shared_ptr<Bytes> bytes;
  bool operator==(const BoundBytes&) const = default;
};

struct BufferWrite {
  uint64_t resource = 0, generation = 0;
  uint32_t offset = 0, size = 0;
  bool discard_unwritten = false;
  std::vector<std::byte> data;
};

struct Draw {
  Surface surface;
  std::vector<BoundBytes> bindings;
  uint64_t command_list = 0, recording = 0, submission = 0;
  bool bindings_unproven = false;
  bool indirect = false;
  bool operator==(const Draw&) const = default;
};

struct MatrixLocation {
  BindingLocation binding;
  uint32_t offset = 0;
  bool transposed = false;
  bool operator==(const MatrixLocation&) const = default;
};

struct CameraLocation {
  MatrixLocation view;
  MatrixLocation projection;
  bool operator==(const CameraLocation&) const = default;
};

struct CapturedFrame {
  FrameView identity;
  std::vector<Draw> draws;
  bool depth_claim_retired = false;
  bool foreign_submission_unproven = false;

  // Once a binding has been identified, each draw that uses both of its
  // locations must agree. A subsequent unknown or per-object value cannot
  // leave an earlier plausible value eligible for this frame.
  std::optional<Snapshot> Resolve(const CameraLocation& location) const {
    if (foreign_submission_unproven) return {};
    std::optional<Snapshot> snapshot;
    for (const auto& draw : draws) {
      if (draw.bindings_unproven) return {};
      const auto locate = [&draw](const MatrixLocation& matrix) {
        return std::ranges::find(draw.bindings, matrix.binding, &BoundBytes::location);
      };
      const auto v = locate(location.view);
      const auto p = locate(location.projection);
      if (v == draw.bindings.end() || p == draw.bindings.end()) continue;
      if (v->bytes == nullptr || p->bytes == nullptr) return {};
      const auto view = v->bytes->ReadMatrix(location.view.offset, location.view.transposed);
      const auto proj = p->bytes->ReadMatrix(location.projection.offset, location.projection.transposed);
      if (!view || !proj || !IsRigidView(*view)) return {};
      const auto projection = ReadDeviceProjection(*proj, *identity.jitter_ndc);
      if (!projection) return {};
      if (snapshot && (snapshot->view != *view || snapshot->projection != projection->matrix)) return {};
      const auto binding = [&draw](const MatrixLocation& m, uint64_t version) {
        return BindingVersion{.location = m.binding, .matrix_offset = m.offset, .version = version, .command_list = draw.command_list, .recording = draw.recording, .submission = draw.submission};
      };
      snapshot = Snapshot{.frame = identity, .view = *view, .projection = projection->matrix, .depth_direction = projection->direction, .near_plane = projection->near_plane, .far_plane = projection->far_plane, .forward_sign = projection->forward_sign, .view_binding = binding(location.view, v->bytes->version), .projection_binding = binding(location.projection, p->bytes->version)};
    }
    return snapshot;
  }
};

struct Resource {
  uint64_t generation = 0;
  uint32_t size = 0;
  bool mapped_for_write = false;
  bool ever_write_mapped = false;
  uint64_t writer_queue = 0;
  std::shared_ptr<Bytes> bytes;
};

struct List {
  DeviceQueue source;
  ListKind kind;
  uint64_t native = 0, generation = 0, layout = 0, layout_generation = 0;
  Surface surface;
  std::vector<BoundBytes> bindings;
  std::vector<std::variant<BufferWrite, Draw>> operations;
  bool closed = false, incomplete = false;
  bool operation_budget_exhausted = false;
};

struct Queue {
  DeviceQueue source;
  uint64_t token = 0;
  bool incomplete = false;
  bool foreign_submission_unproven = false;
  std::vector<Draw> draws;
  std::deque<CapturedFrame> history;
  std::optional<CameraLocation> lock;
  FrameId validated;
  uint64_t start_updates = 0, start_invalidations = 0;
  uint32_t draw_state_high_water = 0, draw_budget_hits = 0;
  uint32_t d11_unproven_secondary_executes = 0, replayed_list_budget_hits = 0;
  FrameDiagnostics diagnostics;
};

struct Device {
  struct PrivateImmediateList {
    uint64_t queue = 0, native = 0;
  };
  std::unordered_map<uint64_t, Resource> resources;
  std::unordered_map<uint64_t, uint64_t> layouts;
  std::unordered_map<uint64_t, PrivateImmediateList> private_immediate_lists;
  uint64_t legal_updates = 0, mapped_invalidations = 0;
};

inline void WriteBytes(std::shared_ptr<Bytes>* bytes, uint32_t capacity, uint32_t offset, uint32_t size,
                       const std::vector<std::byte>& data, uint64_t version) {
  if (data.empty() && (*bytes == nullptr || (offset == 0 && size == capacity))) {
    bytes->reset();
    return;
  }
  if (*bytes == nullptr) {
    *bytes = std::make_shared<Bytes>(Bytes{.data = std::vector<std::byte>(capacity),
                                           .known = std::vector<uint8_t>(capacity)});
  } else if (bytes->use_count() != 1) {
    *bytes = std::make_shared<Bytes>(**bytes);
  }
  auto& dest = **bytes;
  dest.version = version;
  std::fill_n(dest.known.begin() + offset, size, data.empty() ? uint8_t{0} : uint8_t{1});
  if (!data.empty()) {
    std::memcpy(dest.data.data() + offset, data.data(), size);
  }
}

}  // namespace internal

class Observer {
 public:
  // The owner opens one interval before the first app draw/execute for a base
  // frame. An interval cannot be relabeled, merged, or sealed a second time.
  uint64_t Activate(DeviceQueue source) {
    if (source.device == 0 || source.queue == 0) return 0;
    const internal::ObservationLock lock(mutex_);
    auto& queue = queues_[source.queue];
    if (queue.source != source || queue.token != 0) {
      queue = {.source = source};
    }
    queue.draws.clear();
    queue.incomplete = false;
    queue.foreign_submission_unproven = false;
    queue.draw_state_high_water = 0;
    queue.draw_budget_hits = 0;
    queue.d11_unproven_secondary_executes = 0;
    queue.replayed_list_budget_hits = 0;
    auto& device = devices_[source.device];
    queue.start_updates = device.legal_updates;
    queue.start_invalidations = device.mapped_invalidations;
    queue.token = ++serial_;
    enabled_.store(true, std::memory_order_release);
    return queue.token;
  }

  bool Enabled() const noexcept { return enabled_.load(std::memory_order_acquire); }

  bool WatchesDevice(uint64_t device) const {
    if (!Enabled()) return false;
    const std::shared_lock lock(mutex_);
    return devices_.contains(device);
  }

  bool HasList(uint64_t list) const {
    const std::shared_lock lock(mutex_);
    return lists_.contains(list);
  }

  bool HasBuffer(uint64_t device, uint64_t buffer) const {
    const std::shared_lock lock(mutex_);
    const auto owner = devices_.find(device);
    return owner != devices_.end() && owner->second.resources.contains(buffer);
  }

  std::vector<Surface> ObservedViews(DeviceQueue source, uint64_t token) const {
    const std::shared_lock lock(mutex_);
    const auto queue = queues_.find(source.queue);
    std::vector<Surface> views;
    if (queue == queues_.end() || queue->second.source != source || token == 0 || queue->second.token != token
        || queue->second.incomplete) return views;
    for (const auto& draw : queue->second.draws) {
      if (draw.indirect) continue;
      if (std::ranges::find(views, draw.surface) == views.end()) {
        views.push_back(draw.surface);
      }
    }
    return views;
  }

  void Forget(DeviceQueue source) {
    const internal::ObservationLock lock(mutex_);
    if (const auto queue = queues_.find(source.queue); queue != queues_.end() && queue->second.source == source) {
      queues_.erase(queue);
      if (std::ranges::none_of(queues_, [source](const auto& item) { return item.second.source.device == source.device; })) {
        devices_.erase(source.device);
        std::erase_if(lists_, [source](const auto& item) { return item.second.source.device == source.device; });
        std::erase_if(native_lists_, [this](const auto& item) { return !lists_.contains(item.second); });
      }
    }
    enabled_.store(!queues_.empty(), std::memory_order_release);
  }

  std::optional<FrameView> SealFrame(uint64_t token, const FrameTarget& target) {
    const internal::ObservationLock lock(mutex_);
    const auto entry = queues_.find(target.source.queue);
    if (entry == queues_.end() || entry->second.source != target.source || token == 0 || entry->second.token != token) return {};
    auto& queue = entry->second;
    queue.token = 0;
    const auto& device = devices_.at(target.source.device);
    queue.diagnostics = {.frame = target.frame,
                         .legal_updates = device.legal_updates - queue.start_updates,
                         .mapped_invalidations = device.mapped_invalidations - queue.start_invalidations,
                         .draw_state_high_water = queue.draw_state_high_water,
                         .draw_budget_hits = queue.draw_budget_hits,
                         .d11_unproven_secondary_executes = queue.d11_unproven_secondary_executes,
                         .replayed_list_budget_hits = queue.replayed_list_budget_hits};
    const auto reject = [&queue](CaptureStatus status) -> std::optional<FrameView> {
      queue.diagnostics.status = status;
      queue.history.clear();
      queue.lock.reset();
      queue.validated = {};
      queue.draws.clear();
      return {};
    };
    if (queue.incomplete || target.frame.epoch == 0 || target.frame.sequence == 0) return reject(CaptureStatus::INCOMPLETE);
    std::optional<Surface> selected;
    for (const auto& draw : queue.draws) {
      if (draw.indirect || draw.surface.viewport != target.viewport
          || (target.depth_resource != 0 && draw.surface.depth_resource != target.depth_resource)
          || (target.depth_view != 0 && draw.surface.depth_view != target.depth_view)) continue;
      if (selected && *selected != draw.surface) {
        queue.diagnostics.matching_views = 2;
        return reject(CaptureStatus::AMBIGUOUS_DEPTH);
      }
      selected = draw.surface;
    }
    if (!selected) return reject(CaptureStatus::NO_DEPTH_DRAW);
    queue.diagnostics.matching_views = 1;
    FrameView frame{.source = target.source, .frame = target.frame, .surface = *selected, .jitter_ndc = target.jitter_ndc};
    if (frame.jitter_ndc && !std::ranges::all_of(*frame.jitter_ndc, [](float v) { return std::isfinite(v); })) {
      frame.jitter_ndc.reset();
    }
    if (!queue.history.empty()) {
      const auto& last = queue.history.back().identity;
      if (last.frame.epoch == frame.frame.epoch && last.frame.sequence >= frame.frame.sequence) return reject(CaptureStatus::INCOMPLETE);
      if (last.frame.epoch != frame.frame.epoch || frame.frame.sequence - last.frame.sequence != 1
          || last.surface.viewport != frame.surface.viewport) {
        queue.history.clear();
        queue.lock.reset();
        queue.validated = {};
      }
    }
    std::erase_if(queue.draws, [&frame](const internal::Draw& draw) {
      if (!draw.indirect) return draw.surface != frame.surface;
      if (draw.surface.depth_resource != 0 && draw.surface.depth_resource != frame.surface.depth_resource) return true;
      const auto& indirect = draw.surface.viewport;
      const auto& viewport = frame.surface.viewport;
      if (!(indirect.width > 0.f && indirect.height > 0.f)) return false;
      return indirect.x >= viewport.x + viewport.width || indirect.y >= viewport.y + viewport.height
             || indirect.x + indirect.width <= viewport.x || indirect.y + indirect.height <= viewport.y;
    });
    queue.diagnostics.draw_states = static_cast<uint32_t>(queue.draws.size());
    queue.diagnostics.bound_draw_states = static_cast<uint32_t>(std::ranges::count_if(queue.draws, [](const internal::Draw& draw) {
      return !draw.bindings_unproven
             && std::ranges::any_of(draw.bindings, [](const internal::BoundBytes& binding) { return binding.bytes != nullptr; });
    }));
    const bool has_indirect = std::ranges::any_of(queue.draws, &internal::Draw::indirect);
    queue.diagnostics.status = (has_indirect || queue.foreign_submission_unproven ? CaptureStatus::INCOMPLETE
                                : frame.jitter_ndc                                ? CaptureStatus::NEEDS_VALIDATION
                                                                                  : CaptureStatus::UNKNOWN_JITTER);
    queue.history.push_back({.identity = frame, .draws = std::move(queue.draws), .foreign_submission_unproven = queue.foreign_submission_unproven});
    if (queue.history.size() > internal::HISTORY_LENGTH) {
      queue.history.pop_front();
    }
    return frame;
  }

  FrameDiagnostics Diagnostics(DeviceQueue source) const {
    const std::shared_lock lock(mutex_);
    const auto entry = queues_.find(source.queue);
    if (entry == queues_.end() || entry->second.source != source) return {};
    const auto& queue = entry->second;
    auto result = queue.diagnostics;
    if (result.status == CaptureStatus::NEEDS_VALIDATION && queue.lock && !queue.history.empty()
        && !queue.history.back().depth_claim_retired && queue.draws.empty()
        && result.frame.epoch == queue.validated.epoch && result.frame.sequence >= queue.validated.sequence
        && result.frame.sequence - queue.validated.sequence < internal::HISTORY_LENGTH
        && queue.history.back().Resolve(*queue.lock)) {
      result.status = CaptureStatus::READY;
    }
    return result;
  }

  bool ValidateCompleted(const CompletedPair& pair) {
    const auto& current = pair.current;
    const auto& previous = pair.previous;
    if (pair.samples.size() > standalone_xefg_camera::MAX_SAMPLES || !current.jitter_ndc || !previous.jitter_ndc
        || current.source != previous.source || current.surface.viewport != previous.surface.viewport
        || current.frame.epoch != previous.frame.epoch || current.frame.sequence <= previous.frame.sequence
        || current.frame.sequence - previous.frame.sequence != 1) return false;
    const internal::ObservationLock lock(mutex_);
    const auto entry = queues_.find(current.source.queue);
    if (entry == queues_.end() || entry->second.source != current.source) return false;
    auto& queue = entry->second;
    const auto curr = std::ranges::find(queue.history, current, &internal::CapturedFrame::identity);
    if (curr == queue.history.end() || curr == queue.history.begin() || std::prev(curr)->identity != previous) return false;
    if (queue.validated.epoch == current.frame.epoch && queue.validated.sequence >= current.frame.sequence) return false;
    const auto prev = std::prev(curr);
    const auto score = [&pair](const Snapshot& now, const Snapshot& before) {
      const auto camera = [](const Snapshot& snapshot) {
        return internal::CameraMatrices{.view = snapshot.view, .projection = {.matrix = snapshot.projection, .direction = snapshot.depth_direction, .near_plane = snapshot.near_plane, .far_plane = snapshot.far_plane, .forward_sign = snapshot.forward_sign}};
      };
      return internal::Reproject(camera(now), camera(before), pair.current.surface.viewport.width,
                                 pair.current.surface.viewport.height, pair.samples, pair.raw_native_depth);
    };
    if (queue.lock) {
      const auto now = curr->Resolve(*queue.lock);
      const auto before = prev->Resolve(*queue.lock);
      if (now && before) {
        const auto result = score(*now, *before);
        if (result.Fits()) {
          queue.validated = current.frame;
          ++queue.diagnostics.validated;
          return true;
        }
        if (result.points < 24) return false;
      }
      queue.lock.reset();
      queue.validated = {};
    }
    if (prev == queue.history.begin()) return false;
    const auto older = std::prev(prev);
    if (!older->identity.jitter_ndc) return false;

    // The search is restricted to ranges actually exposed to geometry shaders
    // in the chosen viewport/DSV. Each byte version is decoded once per search.
    struct ScannedBinding {
      internal::BoundBytes bound;
      std::vector<internal::MatrixLocation> views, projections;
    };
    std::deque<ScannedBinding> scanned;
    std::vector<internal::CameraLocation> tested;
    std::optional<internal::CameraLocation> selected;
    size_t scanned_bytes = 0;
    for (const auto& draw : curr->draws) {
      std::vector<const ScannedBinding*> bindings;
      for (const auto& bound : draw.bindings) {
        if (bound.bytes == nullptr) continue;
        const auto existing = std::ranges::find(scanned, bound, &ScannedBinding::bound);
        if (existing != scanned.end()) {
          bindings.push_back(&*existing);
          continue;
        }
        // An over-budget or ambiguous search cannot prove a unique binding.
        scanned_bytes += bound.location.size;
        if (scanned_bytes > 4 * 1024 * 1024) return false;
        auto& found = scanned.emplace_back(ScannedBinding{.bound = bound});
        const uint32_t step = (bound.location.type == BindingType::ROOT_CONSTANTS ? 4u : 16u);
        const uint32_t end = bound.location.offset + bound.location.size;
        for (uint32_t offset = bound.location.offset; offset + sizeof(Matrix) <= end; offset += step) {
          const auto raw = bound.bytes->ReadMatrix(offset, false);
          if (!raw) continue;
          for (const bool transposed : {false, true}) {
            const auto matrix = (transposed ? internal::Transpose(*raw) : *raw);
            if (transposed && matrix == *raw) continue;
            const internal::MatrixLocation location{.binding = bound.location, .offset = offset, .transposed = transposed};
            if (internal::IsRigidView(matrix)) {
              found.views.push_back(location);
            }
            if (internal::ReadDeviceProjection(matrix, *current.jitter_ndc)) {
              found.projections.push_back(location);
            }
          }
        }
        bindings.push_back(&found);
      }
      for (const auto* view_binding : bindings) {
        for (const auto& v : view_binding->views) {
          for (const auto* projection_binding : bindings) {
            for (const auto& p : projection_binding->projections) {
              const internal::CameraLocation candidate{.view = v, .projection = p};
              if (std::ranges::find(tested, candidate) != tested.end()) continue;
              if (tested.size() == 192) return false;
              tested.push_back(candidate);
              ++queue.diagnostics.candidates_tested;
              const auto now = curr->Resolve(candidate);
              const auto before = prev->Resolve(candidate);
              const auto delayed = older->Resolve(candidate);
              if (!now || !before || !delayed || !score(*now, *before).Fits()) continue;
              // A static fit or a fit shifted to N-2→N-1 cannot identify the
              // temporal phase. Require evidence that separates both from N.
              const auto static_fit = score(*now, *now);
              const auto late_fit = score(*before, *delayed);
              if (static_fit.matches * 5 >= static_fit.points * 3 || late_fit.matches * 5 >= late_fit.points * 3) continue;
              if (selected) return false;
              selected = candidate;
            }
          }
        }
      }
    }
    if (!selected) return false;
    queue.lock = selected;
    queue.validated = current.frame;
    ++queue.diagnostics.validated;
    return true;
  }

  std::optional<Snapshot> FreezeSnapshot(const FrameView& frame) const {
    const std::shared_lock lock(mutex_);
    const auto entry = queues_.find(frame.source.queue);
    if (entry == queues_.end()) return {};
    const auto& queue = entry->second;
    if (queue.source != frame.source || !queue.draws.empty() || queue.history.empty() || queue.history.back().identity != frame
        || queue.history.back().depth_claim_retired
        || !frame.jitter_ndc || !queue.lock
        || queue.validated.epoch != frame.frame.epoch || queue.validated.sequence > frame.frame.sequence
        || frame.frame.sequence - queue.validated.sequence >= internal::HISTORY_LENGTH) return {};
    return queue.history.back().Resolve(*queue.lock);
  }

  void AddList(uint64_t list, uint64_t native, uint64_t device, internal::ListKind kind) {
    const internal::ObservationLock lock(mutex_);
    if (!devices_.contains(device)) return;
    lists_.try_emplace(list, internal::List{.source = {.device = device}, .kind = kind, .native = native, .generation = ++serial_});
    if (kind == internal::ListKind::D12_DIRECT || kind == internal::ListKind::D12_OTHER) {
      native_lists_.insert_or_assign(native, list);
    }
  }

  void RemoveList(uint64_t list) {
    const internal::ObservationLock lock(mutex_);
    for (auto& [device, state] : devices_) {
      state.private_immediate_lists.erase(list);
    }
    const auto entry = lists_.find(list);
    if (entry == lists_.end()) return;
    const auto native = native_lists_.find(entry->second.native);
    if (native != native_lists_.end() && native->second == list) {
      native_lists_.erase(native);
    }
    lists_.erase(entry);
  }

  void ResetList(uint64_t list) {
    const internal::ObservationLock lock(mutex_);
    const auto entry = lists_.find(list);
    if (entry == lists_.end()) return;
    auto& state = entry->second;
    state = {.source = state.source, .kind = state.kind, .native = state.native, .generation = ++serial_};
  }

  void CloseList(uint64_t list) {
    const internal::ObservationLock lock(mutex_);
    if (const auto entry = lists_.find(list); entry != lists_.end()) {
      entry->second.closed = true;
    }
  }

  void IndirectCommands(uint64_t list) {
    const internal::ObservationLock lock(mutex_);
    if (const auto entry = lists_.find(list); entry != lists_.end() && entry->second.kind == internal::ListKind::D12_DIRECT) {
      auto& state = entry->second;
      // The native D3D12 event cannot distinguish an indirect dispatch from
      // a draw that changes root parameters and writes this view.
      if (state.operations.size() < internal::MAX_LIST_OPERATIONS) {
        state.operations.emplace_back(internal::Draw{.surface = state.surface, .bindings_unproven = true, .indirect = true});
      } else {
        state.incomplete = true;
        state.operation_budget_exhausted = true;
      }
      state.bindings.clear();
    }
  }

  void AddBuffer(uint64_t device, uint64_t resource, uint64_t size) {
    if (size < sizeof(Matrix) || size > internal::MAX_BUFFER_BYTES) return;
    const internal::ObservationLock lock(mutex_);
    if (const auto owner = devices_.find(device); owner != devices_.end()) {
      owner->second.resources.try_emplace(resource, internal::Resource{.generation = ++serial_, .size = static_cast<uint32_t>(size)});
    }
  }

  void RemoveResource(uint64_t device, uint64_t resource) {
    const internal::ObservationLock lock(mutex_);
    const auto entry = devices_.find(device);
    if (entry == devices_.end()) return;
    entry->second.resources.erase(resource);
    InvalidateSurface(device, resource, &Surface::depth_resource);
  }

  void RemoveDepthView(uint64_t device, uint64_t view) {
    const internal::ObservationLock lock(mutex_);
    if (!devices_.contains(device)) return;
    InvalidateSurface(device, view, &Surface::depth_view);
  }

  void RemoveDevice(uint64_t device) {
    const internal::ObservationLock lock(mutex_);
    devices_.erase(device);
    std::erase_if(lists_, [device](const auto& entry) { return entry.second.source.device == device; });
    std::erase_if(native_lists_, [this](const auto& item) { return !lists_.contains(item.second); });
    std::erase_if(queues_, [device](const auto& entry) { return entry.second.source.device == device; });
    enabled_.store(!queues_.empty(), std::memory_order_release);
  }

  void Clear() {
    enabled_.store(false, std::memory_order_release);
    const internal::ObservationLock lock(mutex_);
    devices_.clear();
    lists_.clear();
    native_lists_.clear();
    queues_.clear();
  }

  void Write(uint64_t device, uint64_t list, uint64_t resource, uint64_t offset, uint64_t size, const void* data,
             bool discard_unwritten = false) {
    const internal::ObservationLock lock(mutex_);
    const auto owner = devices_.find(device);
    if (owner == devices_.end()) return;
    const auto entry = owner->second.resources.find(resource);
    if (entry == owner->second.resources.end()) return;
    if (offset >= entry->second.size || size == 0) return;
    if (size == UINT64_MAX) {
      size = entry->second.size - offset;
    }
    if (size > entry->second.size - offset) {
      entry->second.bytes.reset();
      return;
    }
    internal::BufferWrite write{.resource = resource, .generation = entry->second.generation, .offset = static_cast<uint32_t>(offset), .size = static_cast<uint32_t>(size), .discard_unwritten = discard_unwritten};
    if (data != nullptr) {
      write.data.resize(static_cast<size_t>(size));
      std::memcpy(write.data.data(), data, static_cast<size_t>(size));
    }
    if (list == 0) {
      ApplyWrite({.device = device}, write, false);
      return;
    }
    const auto recording = lists_.find(list);
    if (recording == lists_.end() || recording->second.source.device != device) {
      entry->second.bytes.reset();
      return;
    }
    auto& state = recording->second;
    if (state.kind == internal::ListKind::D11_IMMEDIATE) {
      ApplyWrite({.device = device, .queue = state.native}, write, false);
    } else if (state.operations.size() < internal::MAX_LIST_OPERATIONS) {
      state.operations.emplace_back(std::move(write));
    } else {
      state.incomplete = true;
      state.operation_budget_exhausted = true;
      entry->second.bytes.reset();
    }
  }
  void MapWrite(uint64_t device, uint64_t resource, uint64_t offset, uint64_t size, bool discard) {
    const internal::ObservationLock lock(mutex_);
    const auto owner = devices_.find(device);
    if (owner == devices_.end()) return;
    const auto entry = owner->second.resources.find(resource);
    if (entry == owner->second.resources.end()) return;
    auto& buffer = entry->second;
    ++owner->second.mapped_invalidations;
    buffer.mapped_for_write = true;
    buffer.ever_write_mapped = true;
    if (discard || offset >= buffer.size || size == UINT64_MAX || size > buffer.size - offset) {
      buffer.bytes.reset();
      return;
    }
    internal::WriteBytes(&buffer.bytes, buffer.size, static_cast<uint32_t>(offset), static_cast<uint32_t>(size), {}, ++serial_);
  }
  void Unmap(uint64_t device, uint64_t resource) {
    const internal::ObservationLock lock(mutex_);
    const auto owner = devices_.find(device);
    if (owner == devices_.end()) return;
    if (const auto entry = owner->second.resources.find(resource); entry != owner->second.resources.end()) {
      entry->second.mapped_for_write = false;
    }
  }
  std::optional<Surface> DepthBinding(uint64_t list, uint64_t depth_view) const {
    const std::shared_lock lock(mutex_);
    const auto entry = lists_.find(list);
    if (entry == lists_.end() || entry->second.surface.depth_view != depth_view
        || !entry->second.surface.depth_owner) return {};
    return entry->second.surface;
  }

  void BindDepth(uint64_t list, uint64_t depth_view, uint64_t depth_resource, std::shared_ptr<void> depth_owner = {}) {
    const internal::ObservationLock lock(mutex_);
    if (const auto entry = lists_.find(list); entry != lists_.end()) {
      entry->second.surface.depth_view = depth_view;
      entry->second.surface.depth_resource = depth_resource;
      entry->second.surface.depth_owner = std::move(depth_owner);
    }
  }
  void BindViewport(uint64_t list, const Viewport& viewport) {
    const internal::ObservationLock lock(mutex_);
    if (const auto entry = lists_.find(list); entry != lists_.end()) {
      entry->second.surface.viewport = viewport;
    }
  }
  void BindLayout(uint64_t list, uint64_t layout, uint32_t first, uint32_t count) {
    const internal::ObservationLock lock(mutex_);
    const auto entry = lists_.find(list);
    if (entry == lists_.end()) return;
    auto& state = entry->second;
    if (state.kind != internal::ListKind::D12_DIRECT && state.kind != internal::ListKind::D12_OTHER) return;
    if (state.layout != layout) {
      state.layout = layout;
      state.layout_generation = (layout == 0 ? 0 : devices_[state.source.device].layouts.try_emplace(layout, ++serial_).first->second);
      state.bindings.clear();
    }
    std::erase_if(state.bindings, [first, count](const internal::BoundBytes& binding) {
      return binding.location.parameter >= first && binding.location.parameter - first < count;
    });
  }
  void RemoveLayout(uint64_t device, uint64_t layout) {
    const internal::ObservationLock lock(mutex_);
    const auto entry = devices_.find(device);
    if (entry == devices_.end()) return;
    entry->second.layouts.erase(layout);
    for (auto& [key, list] : lists_) {
      if (list.source.device == device && list.layout == layout) {
        list.layout = 0;
        list.layout_generation = 0;
        list.bindings.clear();
      }
    }
  }
  void BindBuffer(uint64_t list, uint32_t stages, uint64_t layout, uint32_t parameter, uint32_t slot,
                  uint64_t resource, uint64_t offset, uint64_t size) {
    const internal::ObservationLock lock(mutex_);
    const auto entry = lists_.find(list);
    if (entry == lists_.end()) return;
    auto& state = entry->second;
    const bool d12 = state.kind == internal::ListKind::D12_DIRECT || state.kind == internal::ListKind::D12_OTHER;
    std::erase_if(state.bindings, [d12, stages, parameter, slot](const internal::BoundBytes& binding) {
      return (binding.location.stages & stages) != 0 && binding.location.parameter == parameter
             && (d12 || binding.location.slot == slot);
    });
    if (resource == 0 || (d12 && (size == UINT64_MAX || layout == 0 || layout != state.layout))) return;
    const auto owner = devices_.find(state.source.device);
    if (owner == devices_.end()) return;
    const auto buffer = owner->second.resources.find(resource);
    if (buffer == owner->second.resources.end() || offset >= buffer->second.size) return;
    const uint64_t remaining = buffer->second.size - offset;
    const uint64_t bound_size = (size == UINT64_MAX ? remaining : size);
    if (bound_size < sizeof(Matrix) || bound_size > remaining) return;
    state.bindings.push_back({.location = {.resource = resource, .resource_generation = buffer->second.generation, .layout = layout, .layout_generation = state.layout_generation, .stages = stages, .parameter = parameter, .slot = slot, .offset = static_cast<uint32_t>(offset), .size = static_cast<uint32_t>(bound_size)}});
  }
  void PushConstants(uint64_t list, uint32_t stages, uint64_t layout, uint32_t parameter,
                     uint32_t first, uint32_t count, const void* values) {
    if (count == 0 || first >= 64 || count > 64 - first || values == nullptr) return;
    const internal::ObservationLock lock(mutex_);
    const auto entry = lists_.find(list);
    if (entry == lists_.end()) return;
    auto& state = entry->second;
    if (state.kind != internal::ListKind::D12_DIRECT || layout == 0 || layout != state.layout) return;
    const BindingLocation location{.type = BindingType::ROOT_CONSTANTS, .layout = layout, .layout_generation = state.layout_generation, .stages = stages, .parameter = parameter, .size = internal::ROOT_CONSTANT_BYTES};
    auto bound = std::ranges::find(state.bindings, location, &internal::BoundBytes::location);
    if (bound == state.bindings.end()) {
      state.bindings.push_back({.location = location});
      bound = std::prev(state.bindings.end());
    }
    const auto* source = static_cast<const std::byte*>(values);
    const uint32_t size = count * sizeof(uint32_t);
    internal::WriteBytes(&bound->bytes, location.size, first * sizeof(uint32_t), size, {source, source + size}, ++serial_);
  }
  // The D3D11 immediate context can swap pipeline state without a ReShade
  // binding event. Its draw callback verifies the nominated ranges natively.
  std::optional<std::vector<BindingLocation>> ImmediateBindings(uint64_t list) const {
    const std::shared_lock lock(mutex_);
    const auto entry = lists_.find(list);
    if (entry == lists_.end() || entry->second.kind != internal::ListKind::D11_IMMEDIATE) return {};
    const auto& state = entry->second;
    const auto queue = queues_.find(state.native);
    std::vector<BindingLocation> bindings;
    if (queue == queues_.end() || queue->second.source.device != state.source.device || queue->second.token == 0) return {};
    for (const auto& bound : state.bindings) {
      if (!queue->second.lock || bound.location == queue->second.lock->view.binding
          || bound.location == queue->second.lock->projection.binding) {
        bindings.push_back(bound.location);
      }
    }
    return bindings;
  }

  void DrawGeometry(uint64_t list, const Surface* verified_surface = nullptr, bool bindings_unproven = false) {
    const internal::ObservationLock lock(mutex_);
    const auto entry = lists_.find(list);
    if (entry == lists_.end()) return;
    auto& state = entry->second;
    if (state.kind == internal::ListKind::D11_IMMEDIATE && verified_surface == nullptr) {
      const auto queue = queues_.find(state.native);
      if (queue == queues_.end() || queue->second.token == 0) return;
    }
    const auto& surface = (verified_surface != nullptr ? *verified_surface : state.surface);
    const auto& viewport = surface.viewport;
    if (surface.depth_view == 0 || surface.depth_resource == 0 || !std::isfinite(viewport.x) || !std::isfinite(viewport.y)
        || !std::isfinite(viewport.width) || !std::isfinite(viewport.height) || viewport.width <= 0.f || viewport.height <= 0.f
        || viewport.min_depth != 0.f || viewport.max_depth != 1.f) return;
    internal::Draw draw{.surface = surface, .bindings = state.bindings, .command_list = state.native, .recording = state.generation, .bindings_unproven = bindings_unproven};
    if (state.kind == internal::ListKind::D11_IMMEDIATE) {
      CollectDraw({.device = state.source.device, .queue = state.native}, std::move(draw));
      return;
    }
    if (state.kind != internal::ListKind::D11_DEFERRED && state.kind != internal::ListKind::D12_DIRECT) return;
    if (!state.operations.empty()) {
      const auto* last = std::get_if<internal::Draw>(&state.operations.back());
      if (last != nullptr && *last == draw) return;
    }
    if (state.operations.size() < internal::MAX_LIST_OPERATIONS) {
      state.operations.emplace_back(std::move(draw));
    } else {
      state.incomplete = true;
      state.operation_budget_exhausted = true;
    }
  }
  std::optional<DeviceQueue> NativeQueueSource(uint64_t queue) const {
    const std::shared_lock lock(mutex_);
    if (const auto entry = queues_.find(queue); entry != queues_.end()) return entry->second.source;
    return {};
  }

  void RegisterPrivateImmediateList(DeviceQueue source, uint64_t list, uint64_t native) {
    if (source.queue == 0 || list == 0 || native == 0) return;
    const internal::ObservationLock lock(mutex_);
    if (const auto device = devices_.find(source.device); device != devices_.end()) {
      device->second.private_immediate_lists.insert_or_assign(list, internal::Device::PrivateImmediateList{source.queue, native});
    }
  }

  // The native caller must keep forwarding and this publication in the same
  // queue order. Unordered submissions go through InvalidateNativeSubmission.
  void NativeSubmit(DeviceQueue source, bool graphics, std::span<ID3D12CommandList* const> lists) {
    const internal::ObservationLock lock(mutex_);
    const auto watched = queues_.find(source.queue);
    const bool foreign = watched == queues_.end() || watched->second.source != source;
    ObserveNativeSubmission(source, graphics, lists, foreign);
  }

  void NativeForeignSubmit(DeviceQueue source, std::span<ID3D12CommandList* const> lists) {
    const internal::ObservationLock lock(mutex_);
    ObserveNativeSubmission(source, false, lists, true);
  }

  void InvalidateNativeSubmission(DeviceQueue source) {
    const internal::ObservationLock lock(mutex_);
    const auto watched = queues_.find(source.queue);
    if (watched != queues_.end() && watched->second.source == source) {
      InvalidateSubmission(source);
    } else {
      InvalidateForeignSubmission(source.device);
    }
  }
  void ExecuteSecondary(uint64_t parent, uint64_t child) {
    const internal::ObservationLock lock(mutex_);
    const auto target = lists_.find(parent);
    if (target == lists_.end()) return;
    auto& state = target->second;
    const auto source = lists_.find(child);
    if (state.kind == internal::ListKind::D11_FINISHED && source != lists_.end()
        && source->second.kind == internal::ListKind::D11_DEFERRED && source->second.closed) {
      state.operations = std::move(source->second.operations);
      state.incomplete = std::exchange(source->second.incomplete, false);
      state.operation_budget_exhausted = std::exchange(source->second.operation_budget_exhausted, false);
      state.closed = true;
      source->second.generation = ++serial_;
      source->second.closed = false;
      source->second.bindings.clear();
      source->second.surface = {};
    } else if (state.kind == internal::ListKind::D11_IMMEDIATE && source != lists_.end()
               && source->second.kind == internal::ListKind::D11_FINISHED && source->second.closed) {
      Replay({.device = state.source.device, .queue = state.native}, &source->second, true);
    } else if (state.kind == internal::ListKind::D11_IMMEDIATE) {
      if (const auto queue = queues_.find(state.native);
          queue != queues_.end() && queue->second.source.device == state.source.device && queue->second.token != 0) {
        ++queue->second.d11_unproven_secondary_executes;
      }
      InvalidateSubmission({.device = state.source.device, .queue = state.native});
    } else {
      // A D3D12 bundle or a nested D3D11 list can inherit and mutate binding
      // state. A standalone recording is insufficient to replay its draws.
      state.incomplete = true;
    }
  }

 private:
  void RecordIncompleteReplay(DeviceQueue source, const internal::List& list) {
    const auto entry = queues_.find(source.queue);
    if (entry == queues_.end() || entry->second.source != source || entry->second.token == 0) return;
    if (list.operation_budget_exhausted) {
      ++entry->second.replayed_list_budget_hits;
    } else if (list.kind == internal::ListKind::D11_FINISHED) {
      ++entry->second.d11_unproven_secondary_executes;
    }
  }

  void InvalidateForeignSubmission(uint64_t device) {
    const auto owner = devices_.find(device);
    if (owner == devices_.end()) return;
    for (auto& [handle, resource] : owner->second.resources) {
      resource.bytes.reset();
    }
    for (auto& [queue_id, queue] : queues_) {
      if (queue.source.device != device) continue;
      queue.foreign_submission_unproven = true;
      if (!queue.history.empty()) {
        queue.history.back().foreign_submission_unproven = true;
      }
    }
  }

  void ObserveNativeSubmission(DeviceQueue source, bool graphics, std::span<ID3D12CommandList* const> lists, bool foreign) {
    const auto device = devices_.find(source.device);
    if (device == devices_.end()) return;
    for (auto* native : lists) {
      const auto identity = reinterpret_cast<uintptr_t>(native);
      if (std::ranges::any_of(device->second.private_immediate_lists, [source, identity](const auto& item) {
            return item.second.queue == source.queue && item.second.native == identity;
          })) continue;
      const auto id = native_lists_.find(identity);
      const auto entry = (id == native_lists_.end() ? lists_.end() : lists_.find(id->second));
      const bool known = entry != lists_.end() && entry->second.closed && !entry->second.incomplete
                         && entry->second.source.device == source.device;
      if (!foreign) {
        if (known) {
          Replay(source, &entry->second, graphics);
        } else {
          if (entry != lists_.end() && entry->second.closed && entry->second.source.device == source.device) {
            RecordIncompleteReplay(source, entry->second);
          }
          InvalidateSubmission(source);
        }
        continue;
      }
      if (!known) {
        InvalidateForeignSubmission(source.device);
        continue;
      }
      for (const auto& operation : entry->second.operations) {
        const auto* write = std::get_if<internal::BufferWrite>(&operation);
        if (write == nullptr) continue;
        const auto target = device->second.resources.find(write->resource);
        if (target == device->second.resources.end() || target->second.generation != write->generation) continue;
        auto& resource = target->second;
        const uint32_t offset = (write->discard_unwritten ? 0 : write->offset);
        const uint32_t size = (write->discard_unwritten ? resource.size : write->size);
        const uint64_t version = ++serial_;
        internal::WriteBytes(&resource.bytes, resource.size, offset, size, {}, version);
        const auto invalidate_draws = [&](std::vector<internal::Draw>* draws) {
          for (auto& draw : *draws) {
            for (auto& bound : draw.bindings) {
              const auto& binding = bound.location;
              if (bound.bytes != nullptr && binding.resource == write->resource && binding.resource_generation == write->generation
                  && binding.offset < offset + size && offset < binding.offset + binding.size) {
                internal::WriteBytes(&bound.bytes, resource.size, offset, size, {}, bound.bytes->version);
              }
            }
          }
        };
        // A foreign submit may overlap the most recently sealed frame even
        // when the owner already opened its next observation interval.
        for (auto& [queue_id, queue] : queues_) {
          if (queue.source.device != source.device) continue;
          invalidate_draws(&queue.draws);
          if (!queue.history.empty()) {
            invalidate_draws(&queue.history.back().draws);
          }
        }
      }
    }
  }

  void InvalidateSurface(uint64_t device, uint64_t identity, uint64_t Surface::* member) {
    for (auto& [key, list] : lists_) {
      if (list.source.device != device) continue;
      if (list.surface.*member == identity) {
        list.surface.depth_view = 0;
        list.surface.depth_resource = 0;
        list.surface.depth_owner.reset();
      }
      std::erase_if(list.operations, [identity, member](const auto& operation) {
        const auto* draw = std::get_if<internal::Draw>(&operation);
        return draw != nullptr && !draw->indirect && draw->surface.*member == identity;
      });
    }
    for (auto& [native_queue, queue] : queues_) {
      if (queue.source.device != device) continue;
      std::erase_if(queue.draws, [identity, member](const internal::Draw& draw) {
        return !draw.indirect && draw.surface.*member == identity;
      });
      for (auto& frame : queue.history) {
        if (frame.identity.surface.*member == identity) {
          frame.depth_claim_retired = true;
        }
      }
    }
  }

  void InvalidateSubmission(DeviceQueue source) {
    if (const auto owner = devices_.find(source.device); owner != devices_.end()) {
      for (auto& [handle, resource] : owner->second.resources) {
        resource.bytes.reset();
      }
    }
    if (const auto queue = queues_.find(source.queue); queue != queues_.end() && queue->second.source == source) {
      queue->second.incomplete = true;
    }
  }

  void ApplyWrite(DeviceQueue source, const internal::BufferWrite& write, bool replay) {
    const auto device = devices_.find(source.device);
    if (device == devices_.end()) return;
    const auto entry = device->second.resources.find(write.resource);
    if (entry == device->second.resources.end() || entry->second.generation != write.generation) return;
    auto& resource = entry->second;
    resource.writer_queue = source.queue;
    if (resource.mapped_for_write || (replay && resource.ever_write_mapped)) {
      resource.bytes.reset();
      return;
    }
    if (write.discard_unwritten) {
      resource.bytes.reset();
    }
    if (!write.data.empty()) {
      ++device->second.legal_updates;
    }
    internal::WriteBytes(&resource.bytes, resource.size, write.offset, write.size, write.data, ++serial_);
  }
  void CollectDraw(DeviceQueue source, internal::Draw draw) {
    const auto entry = queues_.find(source.queue);
    if (entry == queues_.end() || entry->second.source != source || entry->second.token == 0 || entry->second.incomplete) return;
    auto& queue = entry->second;
    if (queue.lock) {
      std::erase_if(draw.bindings, [&queue](const internal::BoundBytes& binding) {
        return binding.location != queue.lock->view.binding && binding.location != queue.lock->projection.binding;
      });
    }
    const auto owner = devices_.find(source.device);
    for (auto& binding : draw.bindings) {
      const auto& location = binding.location;
      if (location.type != BindingType::CONSTANT_BUFFER || owner == devices_.end()) continue;
      const auto resource = owner->second.resources.find(location.resource);
      if (resource != owner->second.resources.end() && resource->second.generation == location.resource_generation
          && !resource->second.mapped_for_write
          && (location.layout_generation == 0 || resource->second.writer_queue == source.queue)) {
        binding.bytes = resource->second.bytes;
      }
    }
    if (!queue.draws.empty() && queue.draws.back() == draw) return;
    if (queue.draws.size() == internal::MAX_DRAW_STATES) {
      ++queue.draw_budget_hits;
      queue.incomplete = true;
      queue.draws.clear();
      return;
    }
    queue.draws.push_back(std::move(draw));
    queue.draw_state_high_water = std::max(queue.draw_state_high_water, static_cast<uint32_t>(queue.draws.size()));
  }
  void Replay(DeviceQueue source, internal::List* list, bool graphics) {
    if (list->source.device != source.device) return;
    if (list->incomplete) {
      RecordIncompleteReplay(source, *list);
      InvalidateSubmission(source);
      return;
    }
    if (list->kind == internal::ListKind::D11_FINISHED) {
      if (const auto owner = devices_.find(source.device); owner != devices_.end()) {
        for (auto& [handle, resource] : owner->second.resources) {
          // D3D11 Map has only device identity. An unobserved deferred map
          // playback cannot restore CPU provenance for a mapped resource.
          if (resource.ever_write_mapped) {
            resource.bytes.reset();
          }
        }
      }
    }
    const uint64_t submission = ++serial_;
    for (const auto& operation : list->operations) {
      if (const auto* write = std::get_if<internal::BufferWrite>(&operation)) {
        ApplyWrite(source, *write, true);
      } else if (graphics) {
        auto draw = std::get<internal::Draw>(operation);
        draw.command_list = list->native;
        draw.recording = list->generation;
        draw.submission = submission;
        CollectDraw(source, std::move(draw));
      }
    }
  }

  // Resource writes, list playback and frame attribution are one transaction.
  mutable std::shared_mutex mutex_;
  std::atomic_bool enabled_ = false;
  std::unordered_map<uint64_t, internal::Device> devices_;
  std::unordered_map<uint64_t, internal::List> lists_;
  std::unordered_map<uint64_t, uint64_t> native_lists_;
  std::unordered_map<uint64_t, internal::Queue> queues_;
  uint64_t serial_ = 0;
};

inline Observer observer;

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_camera_source
