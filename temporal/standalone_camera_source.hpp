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
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

#include "../bridge/depth_format_dx12.hpp"
#include "../bridge/scene_feedback.hpp"
#include "../third_party/mfg-unlocker/source/native/scene_feed/capture_order.h"
#include "scene_depth_copy_dx12.hpp"
#include "scene_depth_direction.hpp"
#include "scene_rule.hpp"
#include "standalone_camera_geometry.hpp"

#include <d3d12.h>
#include <dxgi.h>
#include <unknwn.h>

namespace renodx::addons::dlss5::scene_feed::dx12 {
struct DepthRequest;
}

namespace renodx::addons::dlss5::temporal_backend::standalone_camera_source {

namespace database = scene_feed::database;

// ReShade reports native Map with a nonempty read range as read_write.
// An observer-owned read must neither dirty nor unmap an application CB.
inline thread_local uintptr_t reading_upload = 0;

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

struct DepthSubresource {
  uint32_t format = 0, dimension = 0;
  uint32_t mip = 0, first_slice = 0, slice_count = 1;
  // Read-only access does not change the depth subresource.
  uint32_t flags = 0;
  bool dx12 = false;
  bool operator==(const DepthSubresource&) const = default;
};

#if defined(NR_NEXUS_DEV_CONTROL)
struct DsvLayout12 {
  uint32_t format = 0, resource_format = 0, width = 0, height = 0;
};
#endif

struct Surface {
  uint64_t depth_view = 0;
  uint64_t depth_resource = 0;
  Viewport viewport;
  std::shared_ptr<void> depth_owner;
  std::optional<DepthSubresource> depth_subresource;
#if defined(NR_NEXUS_DEV_CONTROL)
  DsvLayout12 dsv;
#endif

  bool operator==(const Surface& other) const {
    return depth_view == other.depth_view && depth_resource == other.depth_resource && viewport == other.viewport
           && depth_subresource == other.depth_subresource;
  }

  bool MatchesDepthView(uint64_t view, const std::optional<DepthSubresource>& subresource) const {
    return depth_subresource == subresource && (depth_view == view || subresource.has_value());
  }

  bool MatchesDepthSurface(const Surface& other) const {
    return depth_resource == other.depth_resource && viewport == other.viewport
           && MatchesDepthView(other.depth_view, other.depth_subresource);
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

// A raw velocity target, never a decoded field. Its consumer still has
// to establish direction, units and coverage against the actual color.
inline bool VelocityView(const D3D12_RESOURCE_DESC& desc, DXGI_FORMAT format, bool direct = false) noexcept {
  return desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && desc.DepthOrArraySize == 1
      && desc.MipLevels == 1 && desc.SampleDesc.Count == 1 && (desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET)
      && !(desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS)
      && ::scene_feed::live_policy::VelocityRank(format)
      && (((format == DXGI_FORMAT_R16G16_FLOAT || format == DXGI_FORMAT_R16G16_UNORM || format == DXGI_FORMAT_R16G16_SNORM)
           && (desc.Format == format || desc.Format == DXGI_FORMAT_R16G16_TYPELESS))
          || (format == DXGI_FORMAT_R32G32_FLOAT && (desc.Format == format || desc.Format == DXGI_FORMAT_R32G32_TYPELESS))
          || ((format == DXGI_FORMAT_R16G16B16A16_UNORM || format == DXGI_FORMAT_R16G16B16A16_SNORM)
              && (desc.Format == format || desc.Format == DXGI_FORMAT_R16G16B16A16_TYPELESS))
          || (direct && (format == DXGI_FORMAT_R8G8_SNORM || format == DXGI_FORMAT_R8G8_UNORM)
              && (desc.Format == format || desc.Format == DXGI_FORMAT_R8G8_TYPELESS)));
}

struct VelocityTarget {
  std::shared_ptr<void> owner;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  uint32_t width = 0, height = 0;
  D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
  uint64_t key = 0, token = 0;
  uint32_t x = 0, y = 0;
  uint64_t motion_layout = 0;
};

enum class ProjectionPhase : uint8_t { OPTICAL_CENTER, UNKNOWN, DECLARED };

inline bool ProjectionJitter(::scene_feed::live_policy::CameraOffsets& offsets, ProjectionPhase phase,
                             const std::array<float, 2>& pixels) noexcept {
  if (phase != ProjectionPhase::OPTICAL_CENTER) {
    offsets = {};
    return phase == ProjectionPhase::DECLARED;
  }
  offsets.Add(pixels[0], pixels[1]);
  return offsets.Known();
}

// A lens shift in a different root range is not a change of sample phase.
struct ProjectionPlace {
  uint64_t layout = 0;
  uint32_t parameter = 0, offset = 0;
  ::scene_feed::live_policy::CameraForm form{};
  bool columns = false;
  ProjectionPhase phase = ProjectionPhase::OPTICAL_CENTER;
  bool operator==(const ProjectionPlace&) const = default;
};

struct ProjectionInfo {
  float x = 0.f, y = 0.f;
  bool turn_only = false;
  ProjectionPhase phase = ProjectionPhase::OPTICAL_CENTER;
};

struct DepthSource {
  DeviceQueue source;
  FrameId frame;
  uint64_t token = 0, producer = 0, recording = 0, generation = 0;
  Surface surface;
  D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
  uint32_t width = 0, height = 0;
  bool reversed = false, direction_known = false;
  std::weak_ptr<scene_feed::dx12::DepthRequest> request;
  uint64_t copied_generation = 0;
  ColorAllocation allocation = nullptr;
  uint64_t field_key = 0;

  bool MatchesColor(ID3D12Resource* current) const {
    return !copied_generation || (current && allocation && allocation(current) == copied_generation);
  }
};

// Only the sealed interval and the GPU submission retain the attachments.
// The picker keeps allocation generations and never keeps a texture alive.
struct SceneAlternates {
  VelocityTarget motion;
  DepthSource primary_depth, depth;
  uint64_t watched_depth_key = 0;
};

struct FrameTarget {
  DeviceQueue source;
  FrameId frame;
  Viewport viewport;
  uint64_t depth_resource = 0;
  uint64_t depth_view = 0;
  std::optional<std::array<float, 2>> jitter_ndc;
  bool follow_primary = false;
};

enum class CaptureStatus { NO_FRAME,
                           NO_DEPTH_DRAW,
                           AMBIGUOUS_DEPTH,
                           INCOMPLETE,
                           UNKNOWN_JITTER,
                           NEEDS_VALIDATION,
                           READY };

struct FrameProvenanceDiagnostics {
  bool bindings_unproven = false;
  // The first native binding verification failure, one-based within this domain.
  uint32_t first_unproven_draw = 0;
  // Range observations on processed draws after any binding lock filter.
  // A CPU byte object can contain gaps. Missing reasons apply only without it.
  uint64_t bound_ranges = 0, cpu_byte_ranges = 0;
  uint64_t never_legal_ranges = 0, map_invalidated_ranges = 0, overwritten_ranges = 0, unknown_ranges = 0;
  // Counts actual discovery visits, once per window before layout testing.
  // A changed version can revisit a window. A binding lock skips discovery.
  uint64_t scanned_windows = 0, known64_windows = 0, finite_windows = 0;
  uint32_t discovery_draws = 0, max_active_v_fields = 0, max_active_p_fields = 0;
  uint32_t view_only_draws = 0, projection_only_draws = 0, view_projection_draws = 0;
};

#if defined(NR_NEXUS_DEV_CONTROL)
// One native queue call before the observer splits the batch into single lists.
// No addresses, handles, or thread IDs cross into the snapshot.
struct SubmitSite {
  uint32_t call = 0, count = 0, index = 0, neutral = 0;
  bool dxgi = false, same_thread = false, pending = false, single = false, host = false;
};

struct DepthImpact {
  const char* indirect = nullptr;
  bool foreign_unproven = false;
};

// Native calls observed while recording, independent of the single-list proof.
struct DepthEvents {
  uint32_t clears = 0, last_clear = 0, draws = 0, color = 0, backbuffer = 0;
  uint32_t transitions = 0, last_after = 0, last_flags = 0;
};

struct SubmittedDepth {
  DepthEvents events;
  uint32_t lists = 0, unobserved = 0;
  std::array<uint32_t, 3> last_lists{};  // Clear, draw, transition in native submission order.

  void Submit(const DepthEvents& recorded) {
    ++lists;
    if (recorded.clears) {
      last_lists[0] = lists;
      events.last_clear = recorded.last_clear;
    }
    if (recorded.draws) last_lists[1] = lists;
    if (recorded.transitions) {
      last_lists[2] = lists;
      events.last_after = recorded.last_after;
      events.last_flags = recorded.last_flags;
    }
    events.clears += recorded.clears;
    events.draws += recorded.draws;
    events.color += recorded.color;
    events.backbuffer += recorded.backbuffer;
    events.transitions += recorded.transitions;
  }
};

// Facts from one armed interval. Recording counts may include lists that
// never execute. Only the final producer and its reader have queue receipts.
struct ArmedDepthDiagnostics {
  FrameId frame;
  DepthImpact impact;
  SubmittedDepth queue;
  bool same_surface = false, borrowed = false;
  uint32_t tail_draws = 0, tail_directions = 0;
  std::optional<D3D12_RESOURCE_STATES> tail_state;
  bool tail_written = false, foreign_depth = false;
  std::array<uint32_t, 4> rtvs{};
  uint32_t unmatched_size = 0, paired_clears = 0, draws = 0, qualified = 0;
  uint32_t closed = 0, invalid = 0, transitioned = 0, direct = 0, copied = 0;
  const char* first_draw_reject = nullptr;
  bool producer = false, submitted = false, after_submit = false, foreign = false, invalid_window = false;
  bool seal = false, registered = false, forwarded = false, confirmed = false;
};

// One camera interval. Count the submitted recordings even after the first
// invalidation, when CollectDraw can no longer use their geometry as proof.
struct NativeListDiagnostics {
  DepthImpact impact;
  uint32_t known = 0, unmapped = 0, open = 0, wrong_device = 0, incomplete = 0;
  uint32_t unordered = 0, draws = 0, ignored_dxgi = 0;
  SubmitSite first_unmapped, turn_end;
  struct Sample {
    DsvLayout12 layout;
    Viewport viewport;
    uint32_t states = 0;
  };
  std::array<Sample, 2> views{};
  bool same_resource = false;
  const char* first_failure = nullptr;

  void Reject(uint32_t& hits, const char* reason) {
    ++hits;
    if (!first_failure) first_failure = reason;
  }
};
#endif

struct FrameDiagnostics {
  FrameId frame;
  CaptureStatus status = CaptureStatus::NO_FRAME;
  uint64_t legal_updates = 0, mapped_invalidations = 0;
  uint32_t matching_views = 0, draw_states = 0, bound_draw_states = 0, candidates_tested = 0, validated = 0;
  uint32_t draw_state_high_water = 0, draw_budget_hits = 0;
  uint32_t d11_unproven_secondary_executes = 0, replayed_list_budget_hits = 0;
  uint32_t summary_surfaces = 0, summary_candidates = 0, summary_budget_hits = 0, deferred_candidates = 0;
  FrameProvenanceDiagnostics provenance;
#if defined(NR_NEXUS_DEV_CONTROL)
  NativeListDiagnostics native_lists;
  ArmedDepthDiagnostics armed;
#endif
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
                      D12_COMPUTE,
                      D12_OTHER };

inline bool IsD12(ListKind kind) {
  return kind == ListKind::D12_DIRECT || kind == ListKind::D12_COMPUTE || kind == ListKind::D12_OTHER;
}

inline constexpr uint32_t MAX_BUFFER_BYTES = 64 * 1024;
inline constexpr uint32_t ROOT_CONSTANT_BYTES = 64 * sizeof(uint32_t);
inline constexpr size_t MAX_SURFACE_SUMMARIES = 32;
inline constexpr size_t MAX_DEPTH_VIEWS_PER_SURFACE = 32;
inline constexpr size_t MAX_CAMERA_SUMMARIES = 192;
inline constexpr size_t MAX_DISCOVERY_BINDINGS = 192;
inline constexpr size_t MAX_DISCOVERY_FIELDS = 384;
inline constexpr size_t MAX_DISCOVERY_BYTES = 4 * 1024 * 1024;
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
  static constexpr uint32_t CHANGE_CHUNK_BYTES = 16;
  std::vector<std::byte> data;
  std::vector<uint8_t> known;
  std::vector<uint64_t> change_versions;
  uint64_t lineage = 0, version = 0;

  std::optional<Matrix> ReadMatrix(size_t offset, bool transpose, bool* fully_known = nullptr) const {
    if (fully_known != nullptr) *fully_known = false;
    if (offset > data.size() || sizeof(Matrix) > data.size() - offset) return {};
    const auto first = known.begin() + offset;
    if (std::find(first, first + sizeof(Matrix), 0) != first + sizeof(Matrix)) return {};
    if (fully_known != nullptr) *fully_known = true;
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

struct RawCamera {
  Matrix view;
  DeviceProjection projection;
  std::array<float, 2> center_min{}, center_max{};
  std::optional<std::array<float, 2>> center_without_jitter;
  BindingVersion view_binding, projection_binding;
};

struct CameraSummary {
  CameraLocation location;
  bool eligible = false, conflicted = false;
  std::optional<RawCamera> value;

  void Observe(const Draw& draw) {
    if (conflicted) return;
    const auto v = std::ranges::find(draw.bindings, location.view.binding, &BoundBytes::location);
    const auto p = std::ranges::find(draw.bindings, location.projection.binding, &BoundBytes::location);
    // A missing binding is not a joint use. In particular, object or shadow
    // roles that use one of the fields do not vote on this pair.
    if (v == draw.bindings.end() || p == draw.bindings.end()) return;
    if (v->bytes == nullptr || p->bytes == nullptr) {
      conflicted = true;
      return;
    }
    if (!value || value->view_binding.version != v->bytes->version || value->projection_binding.version != p->bytes->version) {
      const auto view = v->bytes->ReadMatrix(location.view.offset, location.view.transposed);
      const auto raw_projection = p->bytes->ReadMatrix(location.projection.offset, location.projection.transposed);
      const auto projection = (raw_projection ? ReadPerspectiveProjection(*raw_projection) : std::nullopt);
      if (!view || !IsRigidView(*view) || !projection) {
        conflicted = true;
        return;
      }
      const auto& raw = projection->matrix;
      if (!value) {
        value = RawCamera{.view = *view, .projection = *projection, .center_min = {raw[8], raw[9]}, .center_max = {raw[8], raw[9]}};
      } else {
        const auto& first = value->projection.matrix;
        if (value->view != *view || !std::equal(first.begin(), first.begin() + 8, raw.begin())
            || !std::equal(first.begin() + 10, first.end(), raw.begin() + 10)) {
          conflicted = true;
          return;
        }
        for (size_t axis = 0; axis < 2; ++axis) {
          value->center_min[axis] = std::min(value->center_min[axis], raw[8 + axis]);
          value->center_max[axis] = std::max(value->center_max[axis], raw[8 + axis]);
        }
      }
    }
    const auto binding = [&draw](const MatrixLocation& field, uint64_t version) {
      return BindingVersion{.location = field.binding, .matrix_offset = field.offset, .version = version, .command_list = draw.command_list, .recording = draw.recording, .submission = draw.submission};
    };
    value->view_binding = binding(location.view, v->bytes->version);
    value->projection_binding = binding(location.projection, p->bytes->version);
  }
};

struct ShapedField {
  MatrixLocation location;
  bool active = true;
};

struct BindingShapes {
  BindingLocation binding;
  std::vector<ShapedField> views, projections;
  uint64_t lineage = 0, version = 0;
  uint32_t active_views = 0, active_projections = 0;
};

inline bool HasDepthView(const std::vector<uint64_t>& views, uint64_t view) {
  return std::ranges::find(views, view) != views.end();
}

struct SurfaceSummary {
  Surface surface;
  std::vector<uint64_t> depth_views;
  std::vector<uint64_t> destroyed_depth_views;
  std::vector<CameraSummary> cameras;
  std::vector<BindingShapes> shapes;
  std::vector<size_t> last_discovery_bindings;
  size_t discovery_bytes = 0, discovery_fields = 0;
  uint32_t draw_count = 0, bound_draw_count = 0;
  bool bindings_unproven = false, budget_exhausted = false, depth_claim_retired = false;
  FrameProvenanceDiagnostics provenance;

  bool Covers(const Surface& other) const {
    return surface.MatchesDepthSurface(other);
  }
};

struct CapturedFrame {
  FrameView identity;
  bool unique_direct_view = false;
  std::vector<uint64_t> depth_views;
  std::vector<CameraSummary> cameras;
  bool depth_claim_retired = false;
  bool foreign_submission_unproven = false;
  bool bindings_unproven = false;

  // Once a binding has been identified, each draw that uses both of its
  // locations must agree. A subsequent unknown or per-object value cannot
  // leave an earlier plausible value eligible for this frame.
  std::optional<Snapshot> Resolve(const CameraLocation& location) const {
    if (foreign_submission_unproven || bindings_unproven || !identity.jitter_ndc) return {};
    const auto camera = std::ranges::find(cameras, location, &CameraSummary::location);
    if (camera == cameras.end() || !camera->eligible || camera->conflicted || !camera->value
        || !camera->value->center_without_jitter) return {};
    const auto& raw = *camera->value;
    auto projection = raw.projection.matrix;
    projection[8] = (*raw.center_without_jitter)[0];
    projection[9] = (*raw.center_without_jitter)[1];
    return Snapshot{.frame = identity, .view = raw.view, .projection = projection, .depth_direction = raw.projection.direction, .near_plane = raw.projection.near_plane, .far_plane = raw.projection.far_plane, .forward_sign = raw.projection.forward_sign, .view_binding = raw.view_binding, .projection_binding = raw.projection_binding};
  }
};

enum class MissingCpuBytes { NEVER_OBSERVED,
                             WRITE_MAP,
                             OVERWRITTEN,
                             UNKNOWN };

struct Resource {
  uint64_t generation = 0;
  uint32_t size = 0;
  bool mapped_for_write = false;
  bool ever_write_mapped = false;
  uint64_t writer_queue = 0;
  std::shared_ptr<Bytes> bytes;
  MissingCpuBytes missing_bytes = MissingCpuBytes::NEVER_OBSERVED;

  void InvalidateBytes(MissingCpuBytes reason = MissingCpuBytes::UNKNOWN) {
    bytes.reset();
    missing_bytes = reason;
  }
};

// NoteCameraCandidates, MFG Unlocker 1.8.2 (Michael Robles, MIT).
// A list keeps binding identities only. Resolve the camera from the most
// drawn places in submitted work, outside this observer's lock.
struct CameraBinding {
  uint64_t signature = 0, buffer = 0, offset = 0;
  uint32_t parameter = 0, descriptors = 0, draws = 0;
};

struct CameraBindings {
  uint64_t cpu = 0, gpu = 0;
  uint32_t descriptors = 0;
  std::vector<CameraBinding> active;

  void Heap(uint64_t next_cpu, uint64_t next_gpu, uint32_t count) {
    if (cpu != next_cpu || gpu != next_gpu) {
      std::erase_if(active, [](const auto& slot) { return slot.descriptors; });
    }
    cpu = next_cpu;
    gpu = next_gpu;
    descriptors = count;
  }

  void Bind(CameraBinding place) {
    auto at = std::ranges::find(active, place.parameter, &CameraBinding::parameter);
    if (!place.buffer) {
      if (at != active.end()) active.erase(at);
    } else if (at != active.end()) {
      *at = place;
    } else {
      active.push_back(place);
    }
  }
};

// A shape alone can also identify a static matrix. The normal extraction
// of the next scene frame can prove motion at the same unjittered location.
struct CameraEvidence {
  FrameId frame;
  ::scene_feed::live_policy::SceneCamera previous;
  bool proven = false;

  void Observe(const database::Key& key, const database::Recipe& recipe, FrameId current,
               const ::scene_feed::live_policy::SceneCamera& camera) noexcept {
    if (!previous.found) {
      database::Record(key, recipe, database::Evidence::LOCATED);
    } else if (frame.epoch == current.epoch && frame.sequence + 1 == current.sequence
               && previous.turnOnly == camera.turnOnly && !::scene_feed::live_policy::SameSceneCamera(previous, camera)) {
      database::Record(key, recipe, database::Evidence::PROVEN);
      proven = true;
    }
    previous = camera;
    frame = current;
  }
};

// Adapted from MFG Unlocker 1.8.2 live_d3d12.cpp (Michael Robles, MIT).
// Retain the most-used root payload per parameter in the submitted depth
// segment. PushConstants already keeps immutable versions across rewrites.
struct DepthRoots {
  struct ShaderCamera {
    std::array<double, 16> world_to_clip;
    std::array<float, 2> pixels;
    ProjectionPhase phase;
  };
  struct Site {
    database::Key key{.api = database::Api::DX12, .field = database::Field::CAMERA, .method = "camera.vs.root"};
    uint32_t index = UINT32_MAX, offset = 0;
    ::scene_feed::live_policy::CameraForm form{};
    bool columns = false, direct = false;
    CameraEvidence evidence;
  };
  struct Run {
    uint64_t layout = 0;
    uint32_t parameter = 0;
    uint64_t current = 0;
    uint32_t draws = 0, best = 0;
    std::shared_ptr<const Bytes> bytes;
  };
  std::vector<Run> runs;
  std::vector<CameraBinding> uploads;
  std::optional<ShaderCamera> shader;

  void Note(CameraBinding place, uint32_t draws) {
    for (auto& kept : uploads) {
      if (kept.signature != place.signature || kept.parameter != place.parameter) continue;
      place.draws = kept.draws + draws;
      kept = place;
      return;
    }
    place.draws = draws;
    if (uploads.size() < 24) uploads.push_back(place);
  }

  Run* At(uint64_t layout, uint32_t parameter) {
    for (auto& run : runs) {
      if (run.layout == layout && run.parameter == parameter) return &run;
    }
    if (runs.size() == 24) return nullptr;  // Upstream kCameraCandidates.
    return &runs.emplace_back(Run{.layout = layout, .parameter = parameter});
  }

  void Draw(const std::vector<BoundBytes>& bindings) {
    for (const auto& binding : bindings) {
      if (binding.location.type != BindingType::ROOT_CONSTANTS || !binding.bytes) continue;
      // A contiguous matrix crosses at least one 16-float boundary. Skip
      // scalar and short roots here. Check every word at the seal.
      const auto& known = binding.bytes->known;
      size_t end = sizeof(Matrix);
      while (end <= known.size() && !known[end - 1]) end += sizeof(Matrix);
      if (end > known.size()) continue;
      auto* run = At(binding.location.layout_generation, binding.location.parameter);
      if (!run) continue;
      if (run->current != binding.bytes->version) {
        run->current = binding.bytes->version;
        run->draws = 0;
      }
      if (++run->draws > run->best) {
        run->best = run->draws;
        run->bytes = binding.bytes;
      }
    }
  }

  void Append(const DepthRoots& next) {
    if (next.shader) {
      shader = next.shader;
    }
    for (const auto& place : next.uploads) Note(place, place.draws);
    for (const auto& run : next.runs) {
      if (auto* held = At(run.layout, run.parameter); held && run.best > held->best) *held = run;
    }
  }

  std::array<double, 16> Projection(Site& site, FrameId frame, uint32_t width, uint32_t height,
                                    std::array<float, 2>* jitter = nullptr,
                                    ProjectionInfo* lens = nullptr, ProjectionPlace* place = nullptr) const noexcept {
    namespace policy = ::scene_feed::live_policy;
    if (shader) {
      if (jitter) *jitter = shader->pixels;
      if (lens) *lens = {.phase = shader->phase};
      if (place) *place = {.phase = shader->phase};
      return shader->world_to_clip;
    }
    if (runs.empty()) return {};
    constexpr uint32_t words = ROOT_CONSTANT_BYTES / sizeof(float);
    // A run's layout generation is local to the device. Use the root
    // parameter and the written DWORDs to identify its submitted role.
    if (database::Ready()) {
      auto layout = database::Layout({runs.size(), lens != nullptr});
      std::array<uint64_t, 24> roles;
      size_t count = 0;
      for (const auto& run : runs) {
        uint64_t written = 0;
        for (uint32_t i = 0; i < words; ++i) {
          if (run.bytes->known[i * sizeof(float)]) written |= uint64_t{1} << i;
        }
        const auto role = database::Layout({run.parameter, written});
        if (std::find(roles.begin(), roles.begin() + count, role) != roles.begin() + count) {
          layout = 0;
          break;
        }
        roles[count++] = role;
        layout = database::Layout({layout, role});
      }
      if (layout != site.key.layout) {
        site = {};
        site.key.layout = layout;
        if (layout) {
          const auto reading = database::Lookup(site.key);
          const auto& at = reading.recipe.words;
          if (reading.Known() && reading.recipe.count == 4 && std::string_view("matrix") == reading.recipe.value
              && at[0] < runs.size() && at[1] < words && at[2] <= 1
              && at[3] <= static_cast<uint32_t>(policy::CameraForm::eProjectionView)) {
            site.index = at[0];
            site.offset = at[1];
            site.columns = at[2] != 0;
            site.form = static_cast<policy::CameraForm>(at[3]);
            site.direct = reading.Direct();
          }
        }
      }
    } else {
      site = {};
    }
    // Keep both pixel shapes and both kinds of camera. The upstream
    // picker prefers one that can describe translation when available.
    std::array<policy::SceneCamera, 4> best;
    const Run* locations[4]{};
    uint32_t weights[4]{};
    uint32_t count = 0;
    const auto read = [](const Run& run) {
      const auto& bytes = *run.bytes;
      std::array<float, words> values;
      std::memcpy(values.data(), bytes.data.data(), sizeof(values));
      // Root writes are whole DWORDs. SceneCameraAt rejects non-finite words,
      // including unwritten zeroes that would otherwise complete a matrix.
      for (size_t i = 0; i < values.size(); ++i) {
        if (!bytes.known[i * sizeof(float)]) values[i] = std::numeric_limits<float>::quiet_NaN();
      }
      return values;
    };
    if (site.direct) {
      const auto& run = runs[site.index];
      const auto values = read(run);
      best[0] = policy::SceneCameraAt(values.data(), words, site.offset, site.columns, width, height, site.form);
      if (best[0].found && (!best[0].turnOnly || lens)) {
        locations[0] = &run;
        weights[0] = run.best;
        count = 1;
      }
    }
    const auto search = count ? std::span<const Run>{} : std::span(runs);
    for (const auto& run : search) {
      const auto values = read(run);
      policy::SceneCamera found[4];
      const auto n = policy::FindSceneCameras(values.data(), static_cast<uint32_t>(values.size()),
                                               width, height, found, 4);
      for (uint32_t i = 0; i < n; ++i) {
        if (found[i].turnOnly && !lens) continue;
        uint32_t slot = 0;
        while (slot < count && (best[slot].turnOnly != found[i].turnOnly
            || policy::SquarePixels(best[slot]) != policy::SquarePixels(found[i]))) ++slot;
        if (weights[slot] >= run.best) continue;
        best[slot] = found[i];
        locations[slot] = &run;
        weights[slot] = run.best;
        if (slot == count) ++count;
      }
    }
    const auto pick = policy::ChooseSceneCamera(count, false, [&](uint32_t i) -> const auto& { return best[i]; },
        [&](uint32_t i) { return weights[i]; }, [&](uint32_t i) {
          return site.index < runs.size() && locations[i] == &runs[site.index] && best[i].offset == site.offset
              && best[i].form == site.form && best[i].columns == site.columns;
        });
    std::array<double, 16> matrix{};
    if (pick >= 0) {
      const auto& camera = best[static_cast<size_t>(pick)];
      const auto& run = *locations[static_cast<size_t>(pick)];
      if (site.key.layout && !site.direct && !site.evidence.proven) {
        const auto index = static_cast<uint32_t>(&run - runs.data());
        if (index != site.index || site.offset != camera.offset || site.columns != camera.columns || site.form != camera.form) {
          site.index = index;
          site.offset = camera.offset;
          site.columns = camera.columns;
          site.form = camera.form;
          site.evidence = {};
        }
        database::Recipe recipe{.words = {index, camera.offset, camera.columns, static_cast<uint32_t>(camera.form)}, .count = 4};
        recipe.Set("matrix");
        site.evidence.Observe(site.key, recipe, frame, camera);
      }
      if (place) {
        *place = {run.layout, run.parameter, camera.offset, camera.form, camera.columns};
      }
      std::copy_n(camera.viewProjection, matrix.size(), matrix.begin());
      if (jitter) *jitter = {camera.jitterX, camera.jitterY};
      if (lens) *lens = {static_cast<float>(camera.focalX), static_cast<float>(camera.focalY), camera.turnOnly};
    }
    return matrix;
  }
};

// Present can sample a selected DSV without a transition. Fold
// native list tails at Execute, never in the order in which workers Close.
// A destructive operation cuts the prefix, including earlier state evidence.
struct DepthPass {
  DepthRoots roots;
  uint32_t direct_buffers = 0;
  uint32_t draws = 0;
  uint32_t directions = 0;
  std::optional<D3D12_RESOURCE_STATES> state;
  bool restart = false, touched = false, written = false;

  void Cut() { *this = {.restart = true, .touched = true}; }

  void Clear(std::optional<bool> reversed) {
    Cut();
    if (reversed) directions = *reversed ? 2u : 1u;
    state = D3D12_RESOURCE_STATE_DEPTH_WRITE;
  }

  void Draw(std::optional<bool> writer, uint32_t buffers) {
    touched = true;
    ++draws;
    if (writer) {
      direct_buffers = buffers;
      directions |= *writer ? 2u : 1u;
      written = true;
      state = D3D12_RESOURCE_STATE_DEPTH_WRITE;
    }
  }

  void Append(const DepthPass& next) {
    if (next.restart) Cut();
    roots.Append(next.roots);
    if (next.state) state = next.state;
    if (next.draws) direct_buffers = next.direct_buffers;
    touched |= next.touched;
    written |= next.written;
    directions |= next.directions;
    draws += next.draws;
  }
};

// The optional private copy still needs one self-contained producer.
struct DepthRecording {
  struct Attachments {
    uint64_t auxiliary = 0;
    DXGI_FORMAT color_format = DXGI_FORMAT_UNKNOWN, auxiliary_format = DXGI_FORMAT_UNKNOWN;
    bool unresolved = false;
#if defined(NR_NEXUS_DEV_CONTROL)
    uint32_t rtvs = 1;
#endif
  };
  Attachments attachments;
  CameraBindings cameras;
  uint64_t drawn_auxiliary = 0;
  DXGI_FORMAT pipeline_color = DXGI_FORMAT_UNKNOWN, pipeline_auxiliary = DXGI_FORMAT_UNKNOWN;
  std::optional<bool> pipeline_mrt;
  uint64_t token = 0, resource = 0, target = 0, color = 0;
  uint64_t pending_clear = 0, unrelated_clear = 0;
  std::optional<bool> pipeline, clear, writer;
  DepthPass pass;
  // The RTV binding and the PSO can change in either order. Keep the
  // watched swap-chain buffer bit at each slot separate from its write mask.
  std::array<uint32_t, D3D12_SIMULTANEOUS_RENDER_TARGET_COUNT> displays{};
  uint8_t rgb_slots = 0;
  bool watch_only = false, root_camera = false;
  D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
  bool full_scissor = false, drawn = false, invalid = false;
  DepthColorPath copy;
#if defined(NR_NEXUS_DEV_CONTROL)
  bool observed = false;
  DepthEvents events;
#endif

  void Overwrite(uint64_t destination) {
    if (destination == resource) pass.Cut();
    // An unresolvable native RTV clear can replace the selected color. Before
    // the first proven draw there is no color provenance for it to invalidate.
    if (destination == resource || (drawn && (!destination || destination == color || destination == copy.displayed))) invalid = true;
  }

  uint64_t Output() const { return copy.displayed ? copy.displayed : color; }
};

struct DepthWindow {
  DepthSource source;
  // The output registry also records a canonical identity for proxied buffers.
  std::array<uintptr_t, 2 * DXGI_MAX_SWAP_CHAIN_BUFFERS> buffers{};
  uint64_t color = 0, geometry = 0;
  ColorAllocation allocation = nullptr;
  bool submitted = false, invalid = false;
  bool allow_mrt = false, foreign_depth = false, watch_only = false;
  DepthPass pass;
#if defined(NR_NEXUS_DEV_CONTROL)
  ArmedDepthDiagnostics audit;
#endif

  uint32_t BufferBit(uint64_t id) const {
    static_assert(2 * DXGI_MAX_SWAP_CHAIN_BUFFERS <= 32);
    if (!id) return 0;
    const auto it = std::ranges::find(buffers, id);
    return it == buffers.end() ? 0u : 1u << (it - buffers.begin());
  }

  bool HasBuffer(uint64_t id) const { return BufferBit(id) != 0; }
};

// Adapted from MFG Unlocker 1.8.2 live_d3d12.cpp (Michael Robles, MIT).
// Submission order can differ from recording order. Keep transition-only
// lists too, including those recorded before the render target was bound.
struct VelocityRecording {
  struct Event {
    uint64_t resource = 0;
    std::optional<D3D12_RESOURCE_STATES> state;
    uint32_t width = 0, height = 0, draws = 0;
    uint32_t directions = 0;
    bool written = false, srv_only = false;
    uint32_t x = 0, y = 0;
    uint64_t motion_layout = 0;
  };
  uint64_t depth = 0, clear_view = 0, clear_resource = 0;
  uint64_t depth_hint = 0;
  std::optional<bool> writer;
  uint64_t token = 0;
  std::array<uint64_t, D3D12_SIMULTANEOUS_RENDER_TARGET_COUNT> bound{};
  std::array<uint64_t, D3D12_SIMULTANEOUS_RENDER_TARGET_COUNT> layouts{};
  uint32_t count = 0, unsupported = 0;
  std::vector<Event> events;
  std::optional<std::unordered_set<uint64_t>> overflow;

  void Record(Event event) {
    if (!event.resource) return;
    if (event.resource == depth_hint && (event.draws || !event.state)) depth_hint = 0;
    // One draw can write every RTV and the DSV. Fold repeated draws
    // into the latest event for each attachment, never past a transition,
    // clear or extent change for that same resource.
    if (event.draws) {
      const size_t count_to_check = std::min(events.size(), bound.size() + 1);
      for (size_t i = 1; i <= count_to_check; ++i) {
        auto& previous = events[events.size() - i];
        if (previous.resource != event.resource) continue;
        if (previous.draws && previous.state == event.state && previous.width == event.width
            && previous.height == event.height && previous.x == event.x && previous.y == event.y
            && previous.motion_layout == event.motion_layout) {
          previous.draws += event.draws;
          previous.directions |= event.directions;
          previous.written |= event.written;
          return;
        }
        break;
      }
    }
    if (events.size() < MAX_LIST_OPERATIONS) {
      events.push_back(event);
    } else {
      // Lost tail evidence for this resource says nothing about other targets.
      if (!overflow) overflow.emplace();
      overflow->insert(event.resource);
    }
  }

  void Cut(uint64_t resource) { Record({.resource = resource}); }

  void Barriers(std::span<const D3D12_RESOURCE_BARRIER> barriers) {
    for (const auto& barrier : barriers) {
      if (barrier.Type == D3D12_RESOURCE_BARRIER_TYPE_ALIASING) {
        Cut(reinterpret_cast<uintptr_t>(barrier.Aliasing.pResourceBefore));
        Cut(reinterpret_cast<uintptr_t>(barrier.Aliasing.pResourceAfter));
      } else if (barrier.Type == D3D12_RESOURCE_BARRIER_TYPE_TRANSITION) {
        const auto& change = barrier.Transition;
        if (change.Subresource && change.Subresource != D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES) continue;
        const auto resource = reinterpret_cast<uintptr_t>(change.pResource);
        if (barrier.Flags != D3D12_RESOURCE_BARRIER_FLAG_NONE
            || (change.StateAfter & (D3D12_RESOURCE_STATE_UNORDERED_ACCESS | D3D12_RESOURCE_STATE_COPY_DEST
                                    | D3D12_RESOURCE_STATE_RESOLVE_DEST))) Cut(resource);
        else Record({.resource = resource, .state = change.StateAfter, .written = change.StateBefore == D3D12_RESOURCE_STATE_DEPTH_WRITE});
      }
    }
  }
};

// One opt-in application interval. Only this interval owns the extra references;
// closed and replayable recordings retain no application resources here.
struct VelocityWatch {
  struct Use {
    VelocityTarget target;
    uint32_t width = 0, height = 0, draws = 0, x = 0, y = 0;
    bool foreign = false;
    std::unique_ptr<Surface> depth;
    bool needs_copy = false;
    uint32_t directions = 0;
    bool written = false;
  };
  bool depths = false, direct = false;
  DeviceQueue source;
  uint64_t token = 0;
  uint64_t depth_hint = 0;
  std::array<uintptr_t, 2 * DXGI_MAX_SWAP_CHAIN_BUFFERS> buffers{};
  std::unordered_map<uint64_t, Use> uses;

  void Bind(VelocityRecording& list, std::span<const VelocityTarget> targets) {
    list.count = list.unsupported = 0;
    for (const auto& target : targets) {
      const auto id = reinterpret_cast<uintptr_t>(target.owner.get());
      if (!id || std::ranges::find(buffers, id) != buffers.end()) continue;
      if (!::scene_feed::live_policy::VelocityRank(target.format)) {
        list.unsupported |= 1u << list.count;
      } else {
        uses.try_emplace(id, Use{target});
      }
      list.layouts[list.count] = target.motion_layout;
      list.bound[list.count++] = id;
      if (list.count == list.bound.size()) break;
    }
  }

  void BindDepth(VelocityRecording& list, const Surface& surface, const D3D12_RESOURCE_DESC* desc) {
    list.depth = 0;
    const auto& sub = surface.depth_subresource;
    if (!desc || !sub || !sub->dx12 || sub->mip || sub->first_slice || sub->slice_count != 1
        || !surface.depth_owner || reinterpret_cast<uintptr_t>(surface.depth_owner.get()) != surface.depth_resource
        || !desc->MipLevels || !(desc->Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL)
        || (desc->Flags & (D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER | D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS))) return;
    const auto format = bridge::ReadDepth12(*desc);
    if (!format || (direct && !scene_feed::dx12::BorrowableDepth(*desc, static_cast<uint32_t>(desc->Width), desc->Height))) return;
    auto& use = uses[surface.depth_resource];
    if (!use.depth) {
      use.depth = std::make_unique<Surface>(surface);
      use.needs_copy = format.copy != DXGI_FORMAT_UNKNOWN;
      use.target.width = static_cast<uint32_t>(desc->Width);
      use.target.height = desc->Height;
    }
    list.depth = surface.depth_resource;
  }

  void Draw(VelocityRecording& list, const Viewport& area, bool unpredicated) {
    if (!unpredicated) return;
    if (list.depth) {
      const auto found = uses.find(list.depth);
      if (found != uses.end() && found->second.depth) {
        const auto& target = found->second.target;
        const auto region = ::scene_feed::live_policy::RegionOf(area.x, area.y, area.width, area.height,
                                                                 target.width, target.height, true);
        if ((region.part && !direct) || (area.x == 0 && area.y == 0
            && area.width == static_cast<float>(target.width) && area.height == static_cast<float>(target.height))) {
          list.Record({.resource = list.depth, .state = D3D12_RESOURCE_STATE_DEPTH_WRITE,
                       .width = region.width, .height = region.height, .draws = 1,
                       .directions = list.writer ? (*list.writer ? 2u : 1u) : 0u, .written = list.writer.has_value(),
                       .x = region.x, .y = region.y});
        }
      }
    }
    for (uint32_t i = 0; i < list.count; ++i) {
      const auto id = list.bound[i];
      if (list.unsupported & (1u << i)) {
        list.Cut(id);
        continue;
      }
      const auto use = uses.find(id);
      if (use == uses.end()) continue;
      const auto& target = use->second.target;
      if (!direct && (area.x || area.y)) {
        const auto region = ::scene_feed::live_policy::RegionOf(area.x, area.y, area.width, area.height,
                                                                 target.width, target.height, true);
        if (region.part) {
          list.Record({.resource = id, .state = D3D12_RESOURCE_STATE_RENDER_TARGET,
                       .width = region.width, .height = region.height, .draws = 1, .x = region.x, .y = region.y,
                       .motion_layout = list.layouts[i]});
          continue;
        }
      }
      if (area.x != 0.f || area.y != 0.f
          || !(area.width >= 1 && area.width <= static_cast<float>(target.width) && area.width == std::floor(area.width)
               && area.height >= 1 && area.height <= static_cast<float>(target.height)
               && area.height == std::floor(area.height))) {
        // A local draw does not replace the origin or extent of the full view.
        list.Record({id, D3D12_RESOURCE_STATE_RENDER_TARGET});
        continue;
      }
      list.Record({.resource = id, .state = D3D12_RESOURCE_STATE_RENDER_TARGET,
                   .width = static_cast<uint32_t>(area.width), .height = static_cast<uint32_t>(area.height),
                   .draws = 1, .motion_layout = list.layouts[i]});
    }
  }

  void Submit(const VelocityRecording* list, bool local) {
    if (!list) return;
    for (const auto& event : list->events) {
      if (event.resource == depth_hint && (event.draws || !event.state)) depth_hint = 0;
      if (!local) {
        // The other queue may submit before the first local RTV binding.
        uses[event.resource].foreign = true;
        continue;
      }
      const auto found = uses.find(event.resource);
      if (found == uses.end()) continue;
      auto& use = found->second;
      if (!event.state || (event.srv_only && !use.depth) || (event.draws && list->token != token)) {
        // Replaying an earlier writer replaces only the image it wrote.
        use.draws = 0;
        use.directions = event.directions;
        use.written = false;
        continue;
      }
      if (!use.depth || !event.draws || event.written) use.target.state = *event.state;
      use.directions |= event.directions;
      use.written |= event.written;
      if (event.draws) {
        // Recording order is not submission order. An attachment used by
        // several different MRT layouts still needs the image comparison.
        if (!use.draws) {
          use.target.motion_layout = event.motion_layout;
        } else if (use.target.motion_layout != event.motion_layout) {
          use.target.motion_layout = 0;
        }
        if (!use.draws || uint64_t{event.width} * event.height > uint64_t{use.width} * use.height) {
          use.x = event.x;
          use.y = event.y;
          use.width = event.width;
          use.height = event.height;
        }
        use.draws += event.draws;
      }
    }
    if (local && list->token == token && list->depth_hint) {
      const auto found = uses.find(list->depth_hint);
      if (found != uses.end() && found->second.draws && found->second.written && !found->second.foreign)
        depth_hint = list->depth_hint;
    }
    if (!list->overflow) return;
    for (const auto resource : *list->overflow) {
      if (!local) uses[resource].foreign = true;
      else if (auto it = uses.find(resource); it != uses.end()) it->second.draws = 0;
    }
  }
};

// MFG Unlocker live_d3d12.cpp UpdatePicksLocked and graph::Alternative.
// The graph here consumes the actual submitted candidates. It has no
// shader-read links to invent, and uses only picture feedback for ties.
// Adapted from live_d3d12.cpp VelocityPicker (Michael Robles, MIT).
// Prefer proven motion, otherwise keep the current view through brief
// changes in workload. A one-draw field is still a candidate for audit.
struct ScenePicks {
  // The DSV snapshot pool is unordered. A sorted set of submitted roles
  // is stable across launches, while equal roles stay ambiguous.
  struct DepthRole {
    uint64_t layout = 0, key = 0;
    bool scene = false;
  };
  std::array<DepthRole, ::scene_feed::graph::kFrontier> roles;
  size_t role_count = 0;
  database::Key selection{.api = database::Api::DX12, .field = database::Field::DEPTH, .method = "depth.attachment"};
  uint64_t since = 0;
  uint32_t selected = UINT32_MAX;
  bool direct = false, reported = false;

  bool Unique(size_t index) const noexcept {
    return index < role_count && (!index || roles[index].layout != roles[index - 1].layout)
        && (index + 1 == role_count || roles[index].layout != roles[index + 1].layout);
  }

  uint64_t velocity = 0, challenger = 0;
  uint32_t streak = 0;

  uint64_t PickVelocity(std::span<const ::scene_feed::graph::Candidate> pool) {
    const auto preferred = graph.Preferred(true, frame.sequence);
    const auto better = [](const auto& a, const auto& b) {
      return a.rank > b.rank || (a.rank == b.rank && a.draws > b.draws);
    };
    const ::scene_feed::graph::Candidate* current = nullptr;
    const ::scene_feed::graph::Candidate* best = nullptr;
    for (const auto& item : pool) {
      if (!item.motion) continue;
      if (item.key == preferred) {
        challenger = streak = 0;
        return velocity = preferred;
      }
      if (item.key == velocity) current = &item;
      if (!best || better(item, *best) || (!better(*best, item) && item.key < best->key)) best = &item;
    }
    if (!best) return 0;
    if (!current || !better(*best, *current)) {
      challenger = streak = 0;
      if (!current) velocity = best->key;
    } else {
      streak = challenger == best->key ? streak + 1 : 1;
      challenger = best->key;
      if (streak >= ::scene_feed::live_policy::kDepthSwitchFrames) {
        velocity = challenger;
        challenger = streak = 0;
      }
    }
    return velocity;
  }

  ::scene_feed::graph::Discovery graph;
  ::scene_feed::live_policy::DepthPicker depths;
  FrameId frame;
};

struct List {
  DeviceQueue source;
  ListKind kind;
  uint64_t native = 0, generation = 0, layout = 0, layout_generation = 0;
  Surface surface;
  DepthRecording depth;
  std::unique_ptr<VelocityRecording> velocity;
  std::vector<BoundBytes> bindings;
  std::vector<std::variant<BufferWrite, Draw>> operations;
  bool closed = false, incomplete = false;
  bool operation_budget_exhausted = false;
  bool dx11_indirect_draw = false;
};

struct Queue {
  DeviceQueue source;
  DepthWindow depth;
  mutable DepthRoots::Site root_site;
  ::scene_feed::live_policy::DepthPicker picker;
  std::unique_ptr<ScenePicks> picks;
  uint64_t borrowed_token = 0, convention_generation = 0;
  uint32_t convention = 0;
  uint64_t token = 0;
  uint64_t dx11_device_identity = 0;
  bool observe_matrices = true;
  bool dx11_indirect_draw = false;
  bool incomplete = false;
  bool foreign_submission_unproven = false;
  std::vector<SurfaceSummary> surfaces;
  std::vector<Surface> indirect_surfaces;
  std::optional<Viewport> seed_viewport;
  std::vector<CameraLocation> seeds;
  std::deque<CapturedFrame> history;
  std::optional<CameraLocation> lock;
  FrameId validated;
  uint64_t start_updates = 0, start_invalidations = 0;
  uint32_t draw_state_high_water = 0;
  uint32_t d11_unproven_secondary_executes = 0, replayed_list_budget_hits = 0;
  uint32_t summary_budget_hits = 0;
  FrameDiagnostics diagnostics;
#if defined(NR_NEXUS_DEV_CONTROL)
  NativeListDiagnostics native_lists;
#endif

  void SetMatrixObservation(bool enabled) {
    if (observe_matrices == enabled) return;
    history.clear();
    seeds.clear();
    seed_viewport.reset();
    lock.reset();
    validated = {};
    observe_matrices = enabled;
  }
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
                                           .known = std::vector<uint8_t>(capacity),
                                           .change_versions = std::vector<uint64_t>((capacity + Bytes::CHANGE_CHUNK_BYTES - 1)
                                                                                    / Bytes::CHANGE_CHUNK_BYTES),
                                           .lineage = version});
  } else if (bytes->use_count() != 1) {
    *bytes = std::make_shared<Bytes>(**bytes);
  }
  auto& dest = **bytes;
  dest.version = version;
  const uint32_t end = offset + size;
  for (uint32_t begin = offset; begin < end;) {
    const uint32_t chunk = begin / Bytes::CHANGE_CHUNK_BYTES;
    const uint32_t next = std::min(end, (chunk + 1) * Bytes::CHANGE_CHUNK_BYTES);
    const auto known = std::span{dest.known.data() + begin, next - begin};
    const bool changed = (data.empty()
                              ? std::ranges::any_of(known, [](uint8_t valid) { return valid != 0; })
                              : std::memcmp(dest.data.data() + begin, data.data() + (begin - offset), next - begin) != 0
                                    || std::ranges::find(known, 0) != known.end());
    if (changed) {
      dest.change_versions[chunk] = version;
    }
    begin = next;
  }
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
  uint64_t Activate(DeviceQueue source, bool observe_matrices = true, uint64_t dx11_device_identity = 0) {
    if (source.device == 0 || source.queue == 0) return 0;
    const internal::ObservationLock lock(mutex_);
    auto& queue = queues_[source.queue];
    DisarmDepth(source.queue);
    queue.depth = {};
    if (queue.source != source || queue.token != 0) {
      queue = {.source = source};
    }
    queue.SetMatrixObservation(observe_matrices);
    queue.dx11_device_identity = dx11_device_identity;
    queue.dx11_indirect_draw = false;
    queue.surfaces.clear();
    queue.indirect_surfaces.clear();
    queue.incomplete = false;
    queue.foreign_submission_unproven = false;
    queue.draw_state_high_water = 0;
    queue.d11_unproven_secondary_executes = 0;
    queue.replayed_list_budget_hits = 0;
    queue.summary_budget_hits = 0;
#if defined(NR_NEXUS_DEV_CONTROL)
    queue.native_lists = {};
#endif
    auto& device = devices_[source.device];
    queue.start_updates = device.legal_updates;
    queue.start_invalidations = device.mapped_invalidations;
    queue.token = ++serial_;
    enabled_.store(true, std::memory_order_release);
    return queue.token;
  }

  void BeginDx11MatrixObservation(uint64_t device_identity) {
    if (device_identity == 0 || !Enabled()) return;
    const internal::ObservationLock lock(mutex_);
    for (auto& [_, queue] : queues_) {
      if (queue.dx11_device_identity == device_identity && queue.token != 0 && !queue.incomplete
          && queue.draw_state_high_water == 0 && !queue.dx11_indirect_draw) {
        queue.SetMatrixObservation(true);
      }
    }
  }

  bool Enabled() const noexcept { return enabled_.load(std::memory_order_acquire); }

  bool DepthArmed() const noexcept { return depth_queue_.load(std::memory_order_acquire) != 0; }

  bool VelocityArmed() const noexcept { return velocity_armed_.load(std::memory_order_acquire); }

  bool DirectVelocity() const noexcept { return (velocity_armed_.load(std::memory_order_acquire) & 2u) != 0; }
  bool WatchMotionTargets() const noexcept { return (velocity_armed_.load(std::memory_order_acquire) & 3u) != 0; }
  bool WatchDepthTargets() const noexcept { return (velocity_armed_.load(std::memory_order_acquire) & 4u) != 0; }

  bool WatchVelocity(uint64_t token, DeviceQueue source, std::span<const uintptr_t> buffers, bool direct = false,
                     bool depth = false, bool motion = true) {
    const internal::ObservationLock lock(mutex_);
    const auto it = queues_.find(source.queue);
    if (!token || it == queues_.end() || it->second.source != source || it->second.token != token
        || buffers.empty() || buffers.size() > 2 * DXGI_MAX_SWAP_CHAIN_BUFFERS) return false;
    velocity_ = std::make_unique<internal::VelocityWatch>();
    velocity_->source = source;
    velocity_->token = token;
    std::ranges::copy(buffers, velocity_->buffers.begin());
    velocity_->depths = depth;
    velocity_->direct = direct;
    velocity_armed_.store(static_cast<uint8_t>((motion ? (direct ? 2u : 1u) : 0u) | (depth ? 4u : 0u)),
                          std::memory_order_release);
    return true;
  }

  void BindVelocity(uint64_t list, std::span<const VelocityTarget> targets) {
    const internal::ObservationLock lock(mutex_);
    if (auto* state = VelocityList(list)) velocity_->Bind(*state->velocity, targets);
  }

  // A named shader read only nominates an already owned DSV. The
  // submitted writer, readable state and polarity remain independent.
  void HintDepth(uint64_t native, uint64_t resource) {
    if (!resource || !WatchDepthTargets()) return;
    const internal::ObservationLock lock(mutex_);
    if (auto* state = NativeVelocityList(native)) {
      const auto found = velocity_->uses.find(resource);
      if (found != velocity_->uses.end() && found->second.depth) state->velocity->depth_hint = resource;
    }
  }

  bool DepthMrtArmed() const noexcept { return DepthArmed() && depth_mrt_armed_.load(std::memory_order_acquire); }

  bool ArmDepth(uint64_t token, const FrameView& previous, uint64_t generation, std::span<const uintptr_t> buffers,
                std::weak_ptr<scene_feed::dx12::DepthRequest> request = {}, ColorAllocation allocation = nullptr,
                bool allow_mrt = false) {
    if (previous.frame.sequence == UINT64_MAX) return false;
    return BeginDepthWatch(token, previous.source, {.epoch = previous.frame.epoch, .sequence = previous.frame.sequence + 1},
                           previous.surface, generation, buffers, &previous, std::move(request), allocation, allow_mrt);
  }

  // A candidate only selects which resource to observe. It cannot request
  // a private copy. BorrowDepth still requires this interval's sealed draw.
  bool WatchDepth(uint64_t token, DeviceQueue source, FrameId frame, const Surface& candidate,
                  uint64_t generation, std::span<const uintptr_t> buffers) {
    return BeginDepthWatch(token, source, frame, candidate, generation, buffers, nullptr, {}, nullptr, false);
  }

 private:
  bool BeginDepthWatch(uint64_t token, DeviceQueue source, FrameId frame, const Surface& surface, uint64_t generation,
                       std::span<const uintptr_t> buffers, const FrameView* previous,
                       std::weak_ptr<scene_feed::dx12::DepthRequest> request, ColorAllocation allocation, bool allow_mrt) {
    const auto& viewport = surface.viewport;
    if (token == 0 || generation == 0
        || surface.depth_resource == 0 || surface.depth_view == 0
        || (surface.depth_subresource && !surface.depth_subresource->dx12)
        || reinterpret_cast<uintptr_t>(surface.depth_owner.get()) != surface.depth_resource
        || !(viewport.width >= 1 && viewport.width <= D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION
             && viewport.height >= 1 && viewport.height <= D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION)
        || !(viewport.x >= 0 && viewport.y >= 0)
        || viewport != Viewport{.x = previous ? 0.f : std::floor(viewport.x), .y = previous ? 0.f : std::floor(viewport.y),
                                .width = std::floor(viewport.width), .height = std::floor(viewport.height)}) return false;
    const internal::ObservationLock lock(mutex_);
    auto found = queues_.find(source.queue);
    if (found == queues_.end() || DepthArmed() || found->second.token != token || found->second.dx11_device_identity != 0
        || found->second.source != source || (previous && !MatchesSealedDepthView(found->second, *previous))) return false;
    auto& window = found->second.depth;
    if (buffers.empty() || buffers.size() > window.buffers.size()) return false;
    std::ranges::copy(buffers, window.buffers.begin());
    window.allocation = allocation;
    window.allow_mrt = allow_mrt;
    window.watch_only = !previous;
    depth_mrt_armed_.store(allow_mrt, std::memory_order_release);
    window.source = {.source = source, .frame = frame,
                     .token = token, .generation = generation, .surface = surface,
                     .width = static_cast<uint32_t>(viewport.width), .height = static_cast<uint32_t>(viewport.height),
                     .request = std::move(request)};
    depth_queue_.store(source.queue, std::memory_order_release);
    return true;
  }

 public:
  // Called under the native queue's camera submission lock. A successful
  // Close alone cannot authorize touching the game's DSV at a later Execute.
  bool CanReadDepth(uint64_t queue, uint64_t token, uint64_t depth, std::span<ID3D12CommandList* const> batch) const {
    if (!queue || !token || !depth || batch.empty()) return false;
    const std::shared_lock lock(mutex_);
    if (depth_queue_.load(std::memory_order_relaxed) != queue) return false;
    const auto found = queues_.find(queue);
    if (found == queues_.end() || found->second.token != token) return false;
    const auto& window = found->second.depth;
    const auto& proof = window.source;
    if (window.invalid || window.submitted || proof.token != token || proof.request.expired()
        || !proof.recording || !proof.producer || proof.surface.depth_resource != depth
        || proof.producer != reinterpret_cast<uintptr_t>(batch.back())) return false;
    for (auto* list : batch) {
      const auto identity = reinterpret_cast<uintptr_t>(list);
      const auto id = native_lists_.find(identity);
      if (id == native_lists_.end()) return false;
      const auto state = lists_.find(id->second);
      if (state == lists_.end() || !state->second.closed || state->second.incomplete
          || state->second.source.device != proof.source.device) return false;
      if (identity == proof.producer) {
        const auto& record = state->second;
        if (record.generation != proof.recording || record.depth.token != token || record.depth.invalid
            || record.depth.Output() != window.color || record.depth.copy.displayed_generation != proof.copied_generation
            || record.depth.state != proof.state || !record.depth.drawn || record.depth.pending_clear) return false;
      }
    }
    return true;
  }

  // Called under the application's queue lock after the current frame is
  // sealed. The camera's matrix and indirect-work verdicts do not classify
  // this texture. Identity, writes and the final SRV state are independent.
  std::optional<DepthSource> BorrowDepth(const FrameView& view, uint64_t generation, uint64_t displayed,
                                         std::array<double, 16>* camera = nullptr, std::array<float, 2>* jitter = nullptr,
                                         ProjectionInfo* lens = nullptr, ProjectionPlace* place = nullptr,
                                         bool copy_source = false) {
    if (camera) *camera = {};
    if (jitter) *jitter = {};
    if (lens) *lens = {};
    if (place) *place = {};
    const internal::ObservationLock lock(mutex_);
    const auto found = queues_.find(view.source.queue);
    if (found == queues_.end() || found->second.token || !MatchesSealedDepthView(found->second, view)) return {};
    auto& queue = found->second;
    const auto& window = queue.depth;
    const auto& pass = window.pass;
    const auto& source = window.source;
    if (!generation || source.generation != generation || view.frame != source.frame
        || !source.surface.MatchesDepthSurface(view.surface) || source.surface.depth_owner != view.surface.depth_owner
        || !window.HasBuffer(displayed) || window.foreign_depth || queue.foreign_submission_unproven) return {};
    if (queue.convention_generation != generation || pass.directions || queue.convention == 3) {
      queue.convention_generation = generation;
      queue.convention = pass.directions;
    }
    // MFG Unlocker ReadableNow: another queue can keep sampling the same
    // plane. Both readers leave the full read mask (including COPY_SOURCE) intact.
    constexpr UINT readable = D3D12_RESOURCE_STATE_DEPTH_READ | D3D12_RESOURCE_STATE_GENERIC_READ
                            | D3D12_RESOURCE_STATE_RESOLVE_SOURCE;
    const auto read = window.watch_only && copy_source ? D3D12_RESOURCE_STATE_COPY_SOURCE
                                                       : D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    const bool readable_now = pass.written && pass.state && !(*pass.state & ~readable)
                              && (*pass.state & read) && queue.convention != 3;
    // A root projection is a value from a submitted draw. Reading it does
    // not access the texture or require a shader-readable final state.
    if (!pass.draws || (!readable_now && !(window.watch_only && camera))) return {};
    const ::scene_feed::live_policy::DepthUse use{generation, pass.draws, source.width, source.height};
    // A submitted RGB + depth draw to this back buffer identifies the
    // bridge's unique full-size DSV directly. Other targets still need
    // the upstream workload-based selection.
    if (queue.picker.Update(&use, 1, generation) != generation
        && !(window.watch_only && (pass.direct_buffers & window.BufferBit(displayed)))) {
      return {};
    }
    if (camera) {
      *camera = pass.roots.Projection(queue.root_site, source.frame, source.width, source.height, jitter, lens, place);
    }
    if (!readable_now) return {};
    auto result = source;
    result.producer = result.recording = result.copied_generation = 0;
    result.state = *pass.state;
    // A readable submitted plane survives missing direction evidence. Mixed
    // writes above still conflict, and a recycled allocation learns anew.
    result.direction_known = queue.convention != 0;
    result.reversed = queue.convention == 2;
    queue.borrowed_token = source.token;
    return result;
  }

  // The source queue lock spans this lookup and recording the reader.
  // A later transition changes the read state, not the pixels.
  void Feedback(DeviceQueue source, uint64_t epoch, const bridge::MotionFeedback& result) {
    const internal::ObservationLock lock(mutex_);
    const auto it = queues_.find(source.queue);
    if (it == queues_.end() || it->second.source != source || !it->second.picks) return;
    auto& picks = *it->second.picks;
    if (picks.frame.epoch != epoch) return;
    const auto known = [&](uint64_t key) {
      return key && std::ranges::any_of(velocity_keys_, [&](const auto& item) {
        return item.source == source && item.key == key;
      });
    };
    const auto sequence = picks.frame.sequence;
    if (known(result.key)) picks.graph.feedback.Observe(result.key, false, sequence);
    if (known(result.other_rejected)) picks.graph.feedback.Observe(result.other_rejected, false, sequence);
    if (known(result.accepted_motion)) picks.graph.feedback.Observe(result.accepted_motion, true, sequence);
    if (known(result.accepted_depth)) {
      picks.graph.feedback.Depth(result.accepted_depth, sequence);
      if (picks.selection.layout && (!result.sequence || result.sequence >= picks.since)) {
        for (uint32_t i = 0; i < picks.role_count; ++i) {
          if (picks.roles[i].key != result.accepted_depth || !picks.Unique(i)) continue;
          if (picks.selected == i && picks.reported) break;
          database::Recipe recipe{.words = {i}, .count = 1};
          recipe.Set("dsv");
          if (picks.direct && picks.selected != i) {
            auto prior = recipe;
            prior.words[0] = picks.selected;
            database::Record(picks.selection, prior, database::Evidence::CONTRADICTION);
            picks.direct = false;
          }
          database::Record(picks.selection, recipe, database::Evidence::PROVEN);
          picks.selected = i;
          picks.reported = true;
          break;
        }
      }
    }
    if (known(result.standing_motion)) picks.graph.Stands(result.standing_motion, sequence);
  }

  bool CurrentVelocity(uint64_t token, D3D12_RESOURCE_STATES& state) const {
    const std::shared_lock lock(mutex_);
    if (!token) return false;
    for (const auto& field : fields_) {
      if (field.token != token) continue;
      state = field.state;
      return true;
    }
    return false;
  }

  bool CurrentBorrow(const DepthSource& source) const {
    const std::shared_lock lock(mutex_);
    if (source.field_key && source.token && std::ranges::any_of(fields_, [&](const auto& item) {
          return item.token == source.token && item.source == source.source && item.key == source.field_key
              && item.id == source.surface.depth_resource && item.state == source.state;
        })) return true;
    const auto found = queues_.find(source.source.queue);
    return source.token && found != queues_.end() && found->second.source == source.source
        && found->second.borrowed_token == source.token && !found->second.history.empty()
        && found->second.history.back().identity.frame == source.frame
        && !found->second.history.back().depth_claim_retired;
  }

  bool ConfirmDepth(const DepthSource& proof, const FrameView& current, uint64_t generation, uint64_t displayed,
                    std::array<double, 16>* camera = nullptr, std::array<float, 2>* jitter = nullptr,
                    ProjectionInfo* lens = nullptr) const {
    const std::unique_lock lock(mutex_);
    const auto found = queues_.find(proof.source.queue);
    if (found == queues_.end() || found->second.token != 0 || !DepthFrame(found->second, current)) return false;
    const auto& window = found->second.depth;
    const auto& actual = window.source;
    const bool matched = window.submitted && !window.invalid && displayed != 0 && displayed == window.color
           && proof.source == actual.source && actual.source == current.source && actual.token == proof.token
           && actual.producer == proof.producer && actual.recording == proof.recording
           && actual.generation == generation && generation == proof.generation
           && proof.copied_generation == actual.copied_generation && proof.allocation == actual.allocation
           && actual.frame == proof.frame && proof.frame == current.frame
           && actual.surface == proof.surface && proof.surface.MatchesDepthSurface(current.surface)
           && actual.surface.depth_owner == proof.surface.depth_owner && proof.surface.depth_owner == current.surface.depth_owner
           && actual.width == proof.width && actual.height == proof.height
           && actual.state == proof.state && actual.reversed == proof.reversed;
    if (matched && camera) {
      *camera = window.pass.roots.Projection(found->second.root_site, proof.frame, proof.width, proof.height, jitter, lens);
    }
    return matched;
  }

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
    for (const auto& surface : queue->second.surfaces) {
      if (!surface.depth_claim_retired) views.push_back(surface.surface);
    }
    return views;
  }

  void Forget(DeviceQueue source) {
    const internal::ObservationLock lock(mutex_);
    if (const auto queue = queues_.find(source.queue); queue != queues_.end() && queue->second.source == source) {
      DisarmDepth(source.queue);
      for (auto& field : fields_) if (field.source == source) field = {};
      for (auto& item : velocity_keys_) {
        if (item.source == source) item = {};
      }
      queues_.erase(queue);
      if (std::ranges::none_of(queues_, [source](const auto& item) { return item.second.source.device == source.device; })) {
        devices_.erase(source.device);
        std::erase_if(lists_, [source](const auto& item) { return item.second.source.device == source.device; });
        std::erase_if(native_lists_, [this](const auto& item) { return !lists_.contains(item.second); });
      }
    }
    enabled_.store(!queues_.empty(), std::memory_order_release);
  }

  std::optional<FrameView> SealFrame(uint64_t token, const FrameTarget& target,
                                     VelocityTarget* velocity = nullptr, const Viewport* color_viewport = nullptr,
                                     SceneAlternates* other = nullptr) {
    if (other) *other = {};
    if (velocity) *velocity = {};
    const internal::ObservationLock lock(mutex_);
    const auto entry = queues_.find(target.source.queue);
    if (entry == queues_.end() || entry->second.source != target.source || token == 0 || entry->second.token != token) return {};
    auto& queue = entry->second;
    // A velocity-only render pass need not have a DSV. Seal it against
    // the same queue interval before the independent depth selection.
    if ((velocity || other) && velocity_ && velocity_->token == token) {
      PickFields(queue, target, color_viewport ? *color_viewport : target.viewport, velocity, other);
    }
    DisarmDepth(target.source.queue);
    queue.token = 0;
    const auto& device = devices_.at(target.source.device);
    queue.diagnostics = {.frame = target.frame,
                         .legal_updates = device.legal_updates - queue.start_updates,
                         .mapped_invalidations = device.mapped_invalidations - queue.start_invalidations,
                         .draw_state_high_water = queue.draw_state_high_water,
                         .d11_unproven_secondary_executes = queue.d11_unproven_secondary_executes,
                         .replayed_list_budget_hits = queue.replayed_list_budget_hits,
                         .summary_surfaces = static_cast<uint32_t>(queue.surfaces.size()),
                         .summary_budget_hits = queue.summary_budget_hits};
#if defined(NR_NEXUS_DEV_CONTROL)
    queue.diagnostics.native_lists = queue.native_lists;
    auto& impact = queue.diagnostics.native_lists.impact;
    impact.foreign_unproven = queue.foreign_submission_unproven;
    const auto& window = queue.depth;
    if (window.source.token == token && window.source.frame == target.frame) {
      auto& armed = queue.diagnostics.armed;
      armed = window.audit;
      armed.impact = impact;
      armed.frame = target.frame;
      armed.producer = window.source.recording != 0;
      armed.submitted = window.submitted;
      armed.invalid_window = window.invalid;
      armed.tail_draws = window.pass.draws;
      armed.tail_directions = window.pass.directions;
      armed.tail_state = window.pass.state;
      armed.tail_written = window.pass.written;
      armed.foreign_depth = window.foreign_depth;
    }
#endif
    const auto reject = [&queue](CaptureStatus status) -> std::optional<FrameView> {
      queue.diagnostics.status = status;
      queue.history.clear();
      queue.lock.reset();
      queue.validated = {};
      queue.surfaces.clear();
      queue.indirect_surfaces.clear();
      queue.seeds.clear();
      queue.seed_viewport.reset();
      return {};
    };
    if (queue.incomplete || target.frame.epoch == 0 || target.frame.sequence == 0) return reject(CaptureStatus::INCOMPLETE);
    // The Bridge may have selected a smaller scene inside a padded DSV.
    // Match the actual draw region, not the dimensions of the display.
    const auto* primary = target.follow_primary && other && other->primary_depth.token ? &other->primary_depth.surface : nullptr;
    internal::SurfaceSummary* selected = nullptr;
    for (auto& summary : queue.surfaces) {
      const auto& surface = summary.surface;
      if ((primary ? !surface.MatchesDepthSurface(*primary) : surface.viewport != target.viewport)
          || (target.depth_resource != 0 && surface.depth_resource != target.depth_resource)
          || (target.depth_view != 0 && !internal::HasDepthView(summary.depth_views, target.depth_view))) continue;
#if defined(NR_NEXUS_DEV_CONTROL)
      auto& samples = queue.diagnostics.native_lists;
      if (!selected) samples.views = {};
      samples.views[selected ? 1 : 0] = {surface.dsv, surface.viewport, summary.draw_count};
      if (selected) samples.same_resource = surface.depth_resource == selected->surface.depth_resource;
#endif
      if (selected != nullptr) {
        queue.diagnostics.matching_views = 2;
        return reject(CaptureStatus::AMBIGUOUS_DEPTH);
      }
      selected = &summary;
    }
    if (selected == nullptr) return reject(CaptureStatus::NO_DEPTH_DRAW);
    queue.diagnostics.matching_views = 1;
    queue.diagnostics.draw_states = selected->draw_count;
    queue.diagnostics.bound_draw_states = selected->bound_draw_count;
    queue.diagnostics.provenance = selected->provenance;
    queue.diagnostics.summary_candidates = static_cast<uint32_t>(selected->cameras.size());
    queue.diagnostics.deferred_candidates = static_cast<uint32_t>(std::ranges::count_if(selected->cameras,
                                                                                        [](const internal::CameraSummary& camera) { return !camera.eligible; }));
    if (selected->budget_exhausted) return reject(CaptureStatus::INCOMPLETE);
    if (selected->depth_claim_retired) return reject(CaptureStatus::NO_DEPTH_DRAW);
    FrameView frame{.source = target.source, .frame = target.frame, .surface = selected->surface, .jitter_ndc = target.jitter_ndc};
    if (target.depth_view != 0) frame.surface.depth_view = target.depth_view;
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
    const auto affects_view = [&frame](const Surface& surface) {
      if (surface.depth_resource != 0 && surface.depth_resource != frame.surface.depth_resource) return false;
      const auto& indirect = surface.viewport;
      const auto& viewport = frame.surface.viewport;
      if (!(indirect.width > 0.f && indirect.height > 0.f)) return true;
      return !(indirect.x >= viewport.x + viewport.width || indirect.y >= viewport.y + viewport.height
               || indirect.x + indirect.width <= viewport.x || indirect.y + indirect.height <= viewport.y);
    };
    const bool has_indirect = std::ranges::any_of(queue.indirect_surfaces, affects_view);
#if defined(NR_NEXUS_DEV_CONTROL)
    bool bound = false, unknown = false;
    if (has_indirect) {
      for (const auto& surface : queue.indirect_surfaces) {
        if (!affects_view(surface)) continue;
        if (surface.depth_resource) bound = true;
        else unknown = true;
      }
    }
    impact.indirect = bound ? (unknown ? "both" : "depth") : (unknown ? "unknown" : "none");
    if (auto& armed = queue.diagnostics.armed; armed.frame == target.frame) {
      armed.impact = impact;
      armed.same_surface = window.source.surface.MatchesDepthSurface(frame.surface);
    }
#endif
    queue.diagnostics.status = (has_indirect || queue.foreign_submission_unproven ? CaptureStatus::INCOMPLETE
                                : frame.jitter_ndc                                ? CaptureStatus::NEEDS_VALIDATION
                                                                                  : CaptureStatus::UNKNOWN_JITTER);
    queue.seed_viewport = frame.surface.viewport;
    queue.seeds.clear();
    if (!selected->bindings_unproven && !has_indirect && !queue.foreign_submission_unproven) {
      for (auto& camera : selected->cameras) {
        if (!camera.value || camera.conflicted) continue;
        if (frame.jitter_ndc) {
          auto& raw = *camera.value;
          std::array<float, 2> center;
          for (size_t axis = 0; axis < center.size(); ++axis) {
            const float shift = (*frame.jitter_ndc)[axis] * raw.projection.forward_sign;
            const float low = raw.center_min[axis] - shift;
            const float high = raw.center_max[axis] - shift;
            // Subtracting the same finite shift is monotone after rounding.
            // Equal endpoints certify every center observed in this frame.
            if (!std::isfinite(low) || low != high) {
              camera.conflicted = true;
              break;
            }
            center[axis] = raw.projection.matrix[8 + axis] - shift;
          }
          if (!camera.conflicted) {
            raw.center_without_jitter = center;
          }
        }
        if (!camera.conflicted) {
          queue.seeds.push_back(camera.location);
        }
      }
    }
    queue.history.push_back({.identity = frame,
                             .unique_direct_view = std::ranges::count_if(queue.surfaces, [&frame](const auto& summary) {
                               return summary.surface.viewport == frame.surface.viewport;
                             }) == 1,
                             .depth_views = std::move(selected->depth_views),
                             .cameras = std::move(selected->cameras),
                             .foreign_submission_unproven = queue.foreign_submission_unproven,
                             .bindings_unproven = selected->bindings_unproven || has_indirect});
    queue.surfaces.clear();
    queue.indirect_surfaces.clear();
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
        && !queue.history.back().depth_claim_retired && queue.surfaces.empty() && queue.indirect_surfaces.empty()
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

    std::optional<internal::CameraLocation> selected;
    for (const auto& summary : curr->cameras) {
      if (!summary.eligible || !summary.value || summary.conflicted) continue;
      const auto& candidate = summary.location;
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
    if (queue.source != frame.source || !queue.surfaces.empty() || !queue.indirect_surfaces.empty()
        || queue.history.empty() || queue.history.back().identity != frame
        || queue.history.back().depth_claim_retired
        || !frame.jitter_ndc || !queue.lock
        || queue.validated.epoch != frame.frame.epoch || queue.validated.sequence > frame.frame.sequence
        || frame.frame.sequence - queue.validated.sequence >= internal::HISTORY_LENGTH) return {};
    return queue.history.back().Resolve(*queue.lock);
  }

  void AddList(uint64_t list, uint64_t native, uint64_t device, internal::ListKind kind) {
    const internal::ObservationLock lock(mutex_);
    if (!devices_.contains(device)) return;
    auto [entry, created] = lists_.try_emplace(list,
        internal::List{.source = {.device = device}, .kind = kind, .native = native, .generation = ++serial_});
    if (created && velocity_ && velocity_->source.device == device) {
      entry->second.velocity = std::make_unique<internal::VelocityRecording>();
      entry->second.velocity->token = velocity_->token;
    }
    if (internal::IsD12(kind)) {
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
    auto recording = std::move(state.velocity);
    state = {.source = state.source, .kind = state.kind, .native = state.native, .generation = ++serial_};
    if (velocity_ && velocity_->source.device == state.source.device) {
      if (!recording) recording = std::make_unique<internal::VelocityRecording>();
      recording->token = velocity_->token;
      recording->count = 0;
      recording->events.clear();
      recording->overflow.reset();
      state.velocity = std::move(recording);
    }
    if (auto* window = ActiveDepth(state.source.device); window && internal::IsD12(state.kind)) {
      state.depth.token = window->source.token;
      state.depth.watch_only = window->watch_only;
      state.depth.resource = window->source.surface.depth_resource;
    }
  }

  // Copy a VS upload while the draw still owns its bytes. Its matrix has
  // the same submit, clear and alias lifetime as the watched DSV's roots.
  void KnownCamera(uint64_t native, uint64_t resource, auto read) {
    if (!DepthArmed()) return;
    uint64_t token, generation;
    uint32_t width, height;
    {
      const std::shared_lock lock(mutex_);
      const auto* state = NativeDepthList(native);
      if (!state || state->depth.resource != resource) return;
      const auto& shader = state->depth.pass.roots.shader;
      if (shader && shader->phase == ProjectionPhase::DECLARED) return;
      const auto& target = ActiveDepth(state->source.device)->source;
      if (!target.surface.MatchesDepthSurface(state->surface) || target.surface.depth_owner != state->surface.depth_owner) return;
      token = state->depth.token;
      generation = state->generation;
      width = target.width;
      height = target.height;
    }
    // The host can re-enter the observer while reading an upload. Pass
    // the actual viewport, even when the DSV allocation has padding.
    read(width, height, [&](const std::array<double, 16>& world_to_clip, bool phase, float x, float y) {
      const internal::ObservationLock lock(mutex_);
      auto* state = NativeDepthList(native);
      if (!state || state->depth.token != token || state->generation != generation || state->surface.depth_resource != resource) return;
      state->depth.pass.roots.shader = internal::DepthRoots::ShaderCamera{
          world_to_clip, {x, y}, phase ? ProjectionPhase::DECLARED : ProjectionPhase::UNKNOWN};
    });
  }

  std::optional<bool> RecordedDepthDirection(uint64_t native, uint64_t resource) {
    if (!DepthArmed()) return {};
    const std::shared_lock lock(mutex_);
    const auto* state = NativeDepthList(native);
    if (!state || state->depth.resource != resource) return {};
    const auto& depth = state->depth;
    if (depth.pass.directions == 1 || depth.pass.directions == 2) return depth.pass.directions == 2;
    return depth.clear;
  }

  void DepthPipeline(uint64_t list, std::optional<bool> reversed, std::optional<bool> writer = {},
                     uint8_t mrt_rgb = 0) {
    const internal::ObservationLock lock(mutex_);
    if (velocity_ && velocity_->depths) {
      if (auto* state = VelocityList(list)) state->velocity->writer = writer ? writer : reversed;
    }
    if (auto* state = DepthList(list)) {
      state->depth.pipeline = reversed;
      state->depth.writer = writer ? writer : reversed;
      if (state->depth.watch_only) state->depth.rgb_slots = reversed ? uint8_t{1} : mrt_rgb;
    }
  }

  bool AllowsDepthMrt(uint64_t list) {
    if (!DepthMrtArmed()) return false;
    const std::shared_lock lock(mutex_);
    const auto* state = DepthList(list);
    return state && ActiveDepth(state->source.device)->allow_mrt;
  }

  void DepthMrtPipeline(uint64_t native, std::optional<bool> reversed, DXGI_FORMAT color, DXGI_FORMAT auxiliary,
                        bool clear_state) {
    const internal::ObservationLock lock(mutex_);
    if (auto* state = NativeDepthList(native); state && ActiveDepth(state->source.device)->allow_mrt) {
      state->depth.pipeline_mrt = reversed;
      state->depth.pipeline_color = color;
      state->depth.pipeline_auxiliary = auxiliary;
      if (clear_state && (state->depth.attachments.auxiliary || state->depth.drawn_auxiliary)) state->depth.invalid = true;
    }
  }

  void DepthScissor(uint64_t list, uint32_t width, uint32_t height) {
    const internal::ObservationLock lock(mutex_);
    if (auto* state = DepthList(list)) {
      const auto& target = ActiveDepth(state->source.device)->source;
      state->depth.full_scissor = width == target.width && height == target.height;
    }
  }

  ColorAllocation OffscreenAllocation(uint64_t list, uint64_t color) {
    const std::shared_lock lock(mutex_);
    auto* state = DepthList(list);
    if (!state || state->depth.invalid) return nullptr;
    const auto& window = *ActiveDepth(state->source.device);
    return window.invalid || window.HasBuffer(color) ? nullptr : window.allocation;
  }

  void DepthTargets(uint64_t list, uint64_t resource, uint64_t view, uint64_t color, uint32_t width, uint32_t height,
                    uint64_t allocation = 0, internal::DepthRecording::Attachments attachments = {},
                    const std::optional<DepthSubresource>& subresource = {},
                    std::span<const uint64_t> outputs = {}) {
    const internal::ObservationLock lock(mutex_);
    auto* state = DepthList(list);
    if (!state) return;
    const auto& target = ActiveDepth(state->source.device)->source;
    auto& depth = state->depth;
#if defined(NR_NEXUS_DEV_CONTROL)
    if (resource == target.surface.depth_resource) {
      depth.observed = true;
      auto& audit = ActiveDepth(state->source.device)->audit;
      ++audit.rtvs[std::min(attachments.rtvs, 3u)];
      if (width != target.width || height != target.height) ++audit.unmatched_size;
    }
#endif
    depth.target = color;
    if (depth.watch_only) {
      const auto& window = *ActiveDepth(state->source.device);
      depth.displays = {};
      depth.displays[0] = window.BufferBit(color);
      for (size_t i = 0; i < outputs.size() && i < depth.displays.size(); ++i) {
        depth.displays[i] = window.BufferBit(outputs[i]);
      }
    }
    depth.attachments = attachments;
    if (!ActiveDepth(state->source.device)->allow_mrt && (attachments.auxiliary || attachments.unresolved)) depth.invalid = true;
    depth.copy.target_generation = allocation;
    if (resource == target.surface.depth_resource
        && (!target.surface.MatchesDepthView(view, subresource) || width != target.width || height != target.height)) {
      depth.invalid = true;
    }
  }

  void DepthClearView(uint64_t list, uint64_t resource, uint64_t view) {
    const internal::ObservationLock lock(mutex_);
    if (velocity_ && velocity_->depths) {
      if (auto* state = VelocityList(list)) {
        state->velocity->clear_resource = resource;
        state->velocity->clear_view = view;
      }
    }
    auto* state = DepthList(list);
    if (!state) return;
    const auto& target = ActiveDepth(state->source.device)->source;
    auto& depth = state->depth;
    depth.unrelated_clear = 0;
    if (resource != target.surface.depth_resource) {
      if (resource && view != target.surface.depth_view) depth.unrelated_clear = view;
      return;
    }
    if (depth.drawn || depth.pending_clear || view != target.surface.depth_view) depth.invalid = true;
    depth.pending_clear = view;
  }

  // Only a forwarded native clear contributes evidence. ReShade's callback
  // can be cancelled and is only used to associate the descriptor with D.
  void DepthClear(uint64_t native, uint64_t view, std::optional<bool> reversed, bool whole = true) {
    const internal::ObservationLock lock(mutex_);
    if (velocity_ && velocity_->depths) {
      if (auto* item = NativeVelocityList(native)) {
        auto& list = *item->velocity;
        const auto id = std::exchange(list.clear_resource, uint64_t{0});
        if (view && view == std::exchange(list.clear_view, uint64_t{0})) {
          list.Record({.resource = id, .directions = whole && reversed ? (*reversed ? 2u : 1u) : 0u});
        } else if (item->surface.depth_view == view) list.Cut(list.depth);
      }
    }
    auto* state = NativeDepthList(native);
    if (!state) return;
    auto& depth = state->depth;
    const auto unrelated = std::exchange(depth.unrelated_clear, uint64_t{0});
    if (depth.pending_clear && view == depth.pending_clear) depth.pass.Clear(reversed);
    else if (view != unrelated) depth.pass.Cut();
    if (!depth.pending_clear && view != ActiveDepth(state->source.device)->source.surface.depth_view) {
      // Another descriptor may alias the same resource. Only a matched
      // callback for another resource can exclude that after our clear.
      if (depth.clear && (!unrelated || view != unrelated)) depth.invalid = true;
      return;
    }
    if (depth.drawn || !whole || view != depth.pending_clear) depth.invalid = true;
#if defined(NR_NEXUS_DEV_CONTROL)
    if (depth.pending_clear && view == depth.pending_clear && reversed) {
      depth.observed = true;
      ++ActiveDepth(state->source.device)->audit.paired_clears;
      ++depth.events.clears;
      depth.events.last_clear = *reversed ? 0u : 1u;
    }
#endif
    depth.pending_clear = 0;
    if (reversed) depth.clear = reversed;
  }

  void DepthOverwrite(uint64_t list, uint64_t resource) {
    const internal::ObservationLock lock(mutex_);
    if (velocity_) {
      if (auto* state = VelocityList(list)) state->velocity->Cut(resource);
    }
    if (auto* state = DepthList(list)) state->depth.Overwrite(resource);
  }

  void NativeDepthOverwrite(uint64_t native, uint64_t destination) {
    const internal::ObservationLock lock(mutex_);
    if (velocity_) {
      if (auto* state = NativeVelocityList(native)) state->velocity->Cut(destination);
    }
    if (auto* state = NativeDepthList(native)) state->depth.Overwrite(destination);
  }

  // Every forwarded copy is a write. Only a write from the proven offscreen
  // color to this output merits the additional native descriptor queries.
  std::optional<internal::DepthCopyQuery> BeginDepthCopy(uint64_t native, uint64_t origin, uint64_t destination) {
    const internal::ObservationLock lock(mutex_);
    auto* state = NativeDepthList(native);
    if (!state) return {};
    auto& depth = state->depth;
    depth.Overwrite(destination);
    if (depth.invalid || !depth.drawn || !depth.copy.origin_generation || origin != depth.color) return {};
    auto& window = *ActiveDepth(state->source.device);
    if (window.invalid || !window.allocation || !window.HasBuffer(destination) || window.HasBuffer(origin)) return {};
    if (depth.copy.displayed) {
      depth.invalid = true;
      return {};
    }
    return internal::DepthCopyQuery{.native = native, .token = depth.token, .recording = state->generation,
                                    .device = state->source.device, .origin = origin, .destination = destination,
                                    .width = window.source.width, .height = window.source.height, .allocation = window.allocation};
  }

  void FinishDepthCopy(const internal::DepthCopyQuery& query, uint64_t origin_generation, uint64_t destination_generation) {
    const internal::ObservationLock lock(mutex_);
    auto* state = NativeDepthList(query.native);
    if (!state || state->generation != query.recording || state->depth.token != query.token) return;
    auto& depth = state->depth;
    const auto& window = *ActiveDepth(state->source.device);
    if (depth.invalid || window.invalid || !depth.drawn || depth.color != query.origin
        || depth.copy.displayed || !window.HasBuffer(query.destination)
        || !origin_generation || origin_generation != depth.copy.origin_generation
        || !destination_generation || destination_generation == origin_generation) {
      depth.invalid = true;
      return;
    }
    depth.copy.Transfer(query.origin, query.destination, destination_generation);
  }

  void DepthDraw(uint64_t native, bool unpredicated) {
    const internal::ObservationLock lock(mutex_);
    if (velocity_) {
      if (auto* state = NativeVelocityList(native)) {
        velocity_->Draw(*state->velocity, state->surface.viewport, unpredicated);
      }
    }
    auto* state = NativeDepthList(native);
    if (!state) return;
    auto& depth = state->depth;
    depth.unrelated_clear = 0;
    const auto& target = ActiveDepth(state->source.device)->source;
    if (state->surface.depth_resource != target.surface.depth_resource) {
      if (depth.drawn) {
        depth.Overwrite(depth.target);
        if (depth.attachments.auxiliary) depth.Overwrite(depth.attachments.auxiliary);
        if (depth.attachments.unresolved) depth.invalid = true;
      }
      return;
    }
    depth.pass.touched = true;
    if (unpredicated && target.surface.MatchesDepthSurface(state->surface)
        && state->surface.depth_owner == target.surface.depth_owner) {
      uint32_t displays = 0;
      for (uint32_t mask = depth.rgb_slots, slot = 0; mask; mask >>= 1, ++slot) {
        if (mask & 1u) displays |= depth.displays[slot];
      }
      depth.pass.Draw(depth.writer ? depth.writer : depth.pipeline_mrt, displays);
      if (depth.root_camera || velocity_) depth.pass.roots.Draw(state->bindings);
      for (const auto& place : depth.cameras.active) depth.pass.roots.Note(place, 1);
    }
    const auto& attachments = depth.attachments;
    const bool known_attachments = !attachments.unresolved
        && (!attachments.auxiliary || (attachments.auxiliary != depth.resource && attachments.auxiliary != depth.target
            && attachments.color_format == depth.pipeline_color && attachments.auxiliary_format == depth.pipeline_auxiliary))
        && (!depth.drawn || attachments.auxiliary == depth.drawn_auxiliary);
    const auto& pipeline = attachments.auxiliary ? depth.pipeline_mrt : depth.pipeline;
#if defined(NR_NEXUS_DEV_CONTROL)
    auto& audit = ActiveDepth(state->source.device)->audit;
    depth.observed = true;
    ++audit.draws;
    ++depth.events.draws;
    if (depth.target) ++depth.events.color;
    if (ActiveDepth(state->source.device)->HasBuffer(depth.target)) ++depth.events.backbuffer;
#endif
    // A directional writer also establishes the convention for a LOAD.
    // A pending (cancelled) clear is still checked by CloseDepth.
    if (!depth.clear && pipeline) depth.clear = pipeline;
    if (!known_attachments || !unpredicated || !pipeline || depth.clear != pipeline || !depth.full_scissor
        || depth.copy.displayed || (depth.drawn && depth.copy.target_generation != depth.copy.origin_generation)
        || !depth.target || (depth.drawn && depth.target != depth.color)
        || !target.surface.MatchesDepthSurface(state->surface) || state->surface.depth_owner != target.surface.depth_owner
        || depth.state != D3D12_RESOURCE_STATE_COMMON) {
#if defined(NR_NEXUS_DEV_CONTROL)
      if (!audit.first_draw_reject) {
        audit.first_draw_reject = !known_attachments ? "attachments" : !unpredicated ? "predication"
            : !pipeline ? "pipeline" : depth.clear != pipeline ? "direction"
            : !depth.full_scissor ? "scissor" : !depth.target ? "no_color"
            : depth.state != D3D12_RESOURCE_STATE_COMMON ? "state" : "surface_or_color";
      }
#endif
      depth.invalid = true;
      return;
    }
    if (!depth.drawn && depth.copy.target_generation) {
      depth.copy.origin_generation = depth.copy.target_generation;
      depth.copy.Geometry(depth.resource, depth.target);
    }
    depth.color = depth.target;
    depth.drawn_auxiliary = attachments.auxiliary;
    depth.drawn = true;
#if defined(NR_NEXUS_DEV_CONTROL)
    ++audit.qualified;
#endif
  }

  using PlacementReader = ::scene_feed::order::Placement (*)(ID3D12Resource*);

  void DepthBarriers(uint64_t native, std::span<const D3D12_RESOURCE_BARRIER> barriers,
                     PlacementReader placement_of = nullptr) {
    const internal::ObservationLock lock(mutex_);
    if (velocity_) {
      if (auto* state = NativeVelocityList(native)) state->velocity->Barriers(barriers);
    }
    auto* state = NativeDepthList(native);
    if (!state) return;
    auto& depth = state->depth;
    const auto& surface = ActiveDepth(state->source.device)->source.surface;
    const auto resource = surface.depth_resource;
    // The legacy copy predicate can reject an earlier barrier in this call.
    // Record the complete ordered sequence for plane zero independently.
    for (const auto& barrier : barriers) {
      if (barrier.Type == D3D12_RESOURCE_BARRIER_TYPE_ALIASING) {
        const auto before = reinterpret_cast<uintptr_t>(barrier.Aliasing.pResourceBefore);
        const auto after = reinterpret_cast<uintptr_t>(barrier.Aliasing.pResourceAfter);
        // MFG Unlocker #266: DLSS-G's asynchronous compute lists can
        // contain nameless barriers while the game renders on Direct.
        if (!before && !after && state->kind == internal::ListKind::D12_COMPUTE) continue;
        if (!before) {
          // An unnamed outgoing allocation can still invalidate color.
          // Keep the in-place DSV when its own bytes are known to be separate.
          depth.invalid = true;
          if (after && after != resource && placement_of) {
            const auto taken = placement_of(barrier.Aliasing.pResourceAfter);
            if (taken.Known() && ::scene_feed::order::Apart(taken, placement_of(
                    static_cast<ID3D12Resource*>(surface.depth_owner.get())))) continue;
          }
          depth.pass.Cut();
        } else {
          depth.Overwrite(before);
          if (after) depth.Overwrite(after);
        }
        continue;
      }
      if (barrier.Type != D3D12_RESOURCE_BARRIER_TYPE_TRANSITION) continue;
      const auto& change = barrier.Transition;
      if (reinterpret_cast<uintptr_t>(change.pResource) != resource
          || (change.Subresource && change.Subresource != D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES)) continue;
      if (barrier.Flags != D3D12_RESOURCE_BARRIER_FLAG_NONE) {
        depth.pass.Cut();
      } else {
        depth.pass.touched = true;
        depth.pass.written |= change.StateBefore == D3D12_RESOURCE_STATE_DEPTH_WRITE;
        depth.pass.state = change.StateAfter;
      }
#if defined(NR_NEXUS_DEV_CONTROL)
      ++depth.events.transitions;
      depth.events.last_after = static_cast<uint32_t>(change.StateAfter);
      depth.events.last_flags = static_cast<uint32_t>(barrier.Flags);
#endif
    }
    constexpr UINT reads = D3D12_RESOURCE_STATE_DEPTH_READ | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE
                           | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    for (const auto& barrier : barriers) {
      if (barrier.Type == D3D12_RESOURCE_BARRIER_TYPE_UAV) {
        if (reinterpret_cast<uintptr_t>(barrier.UAV.pResource) == resource) depth.invalid = true;
        continue;
      }
      if (barrier.Type == D3D12_RESOURCE_BARRIER_TYPE_ALIASING) continue;
      if (barrier.Type != D3D12_RESOURCE_BARRIER_TYPE_TRANSITION) {
        depth.invalid = true;
        return;
      }
      const auto& transition = barrier.Transition;
      if (reinterpret_cast<uintptr_t>(transition.pResource) != resource) continue;
      // Accepted DSVs have one mip and one layer. Subresource 1, when
      // present, can only change stencil. The reader touches plane 0 alone.
      if (transition.Subresource == 1) continue;
      if (barrier.Flags != D3D12_RESOURCE_BARRIER_FLAG_NONE
          || (transition.Subresource != D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES && transition.Subresource != 0)) {
        depth.invalid = true;
        return;
      }
      if (!depth.clear && !depth.drawn && transition.StateAfter == D3D12_RESOURCE_STATE_DEPTH_WRITE) continue;
      if (!depth.drawn || depth.state != D3D12_RESOURCE_STATE_COMMON
          || transition.StateBefore != D3D12_RESOURCE_STATE_DEPTH_WRITE
          || transition.StateAfter == D3D12_RESOURCE_STATE_COMMON || (transition.StateAfter & ~reads) != 0) {
        depth.invalid = true;
        return;
      }
      depth.state = transition.StateAfter;
    }
  }

  // Adapted from MFG Unlocker's OnEnhancedBarrier and ReadableNow
  // (Michael Robles, MIT). Only plane zero feeds the existing compute SRV.
  void DepthLayouts(uint64_t native, std::span<const D3D12_BARRIER_GROUP> groups) {
    const internal::ObservationLock lock(mutex_);
    auto* state = NativeDepthList(native);
    auto* motion = velocity_ ? NativeVelocityList(native) : nullptr;
    if (!state && !motion) return;
    for (const auto& group : groups) {
      if (group.Type != D3D12_BARRIER_TYPE_TEXTURE || !group.pTextureBarriers) continue;
      for (const auto& barrier : std::span{group.pTextureBarriers, group.NumBarriers}) {
        if (!barrier.pResource || !::scene_feed::order::IncludesBase(barrier.Subresources)) continue;
        const auto id = reinterpret_cast<uintptr_t>(barrier.pResource);
        const auto layout = ::scene_feed::order::Layout::Read(barrier);
        const bool readable = layout.Complete()
            && (layout.after == D3D12_BARRIER_LAYOUT_GENERIC_READ || layout.after == D3D12_BARRIER_LAYOUT_SHADER_RESOURCE
                || layout.after == D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_GENERIC_READ
                || layout.after == D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_SHADER_RESOURCE);
        if (motion && (layout.before != layout.after || layout.discard)) {
          // A local compute SRV needs no legacy barrier on a readable
          // enhanced layout. The Bridge's copy still needs COPY_SOURCE.
          if ((DirectVelocity() || velocity_->depths) && readable && !layout.discard
              && layout.before != D3D12_BARRIER_LAYOUT_UNDEFINED) {
            motion->velocity->Record({.resource = id, .state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                      .written = layout.before == D3D12_BARRIER_LAYOUT_DEPTH_STENCIL_WRITE,
                                      .srv_only = !DirectVelocity()});
          } else {
            motion->velocity->Cut(id);
          }
        }
        if (!state) continue;
        auto& depth = state->depth;
        if (layout.discard || layout.before == D3D12_BARRIER_LAYOUT_UNDEFINED) {
          depth.Overwrite(id);
          continue;
        }
        if (id != depth.resource) continue;
        // Never issue a legacy COPY_SOURCE transition against an enhanced
        // layout. The mask below describes the in-place SRV only.
        depth.invalid = true;
        if (readable && layout.before == layout.after && state->kind == internal::ListKind::D12_COMPUTE) continue;
        depth.pass.touched = true;
        depth.pass.written |= layout.before == D3D12_BARRIER_LAYOUT_DEPTH_STENCIL_WRITE;
        depth.pass.state = readable ? D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE : D3D12_RESOURCE_STATE_COMMON;
      }
    }
  }

  void InvalidateDepthRecording(uint64_t native, bool indirect = false) {
    const internal::ObservationLock lock(mutex_);
    if (auto* state = NativeDepthList(native)) {
      state->depth.invalid = true;
      // ExecuteIndirect cannot transition resources or replace the DSV.
      if (!indirect) state->depth.pass.Cut();
    }
  }

  std::optional<DepthSource> CloseDepth(uint64_t native) {
    const internal::ObservationLock lock(mutex_);
    auto* state = NativeDepthList(native);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (state && state->depth.observed) {
      const auto& record = state->depth;
      auto& target = *ActiveDepth(state->source.device);
      auto& audit = target.audit;
      ++audit.closed;
      if (record.invalid || state->incomplete || record.pending_clear) ++audit.invalid;
      if (record.state != D3D12_RESOURCE_STATE_COMMON) ++audit.transitioned;
      if (record.drawn && target.HasBuffer(record.color)) ++audit.direct;
      if (record.copy.displayed) ++audit.copied;
    }
#endif
    if (!state || state->incomplete || state->kind != internal::ListKind::D12_DIRECT) return {};
    const auto& depth = state->depth;
    if (depth.invalid || !depth.drawn || depth.pending_clear || depth.state == D3D12_RESOURCE_STATE_COMMON) return {};
    auto& window = *ActiveDepth(state->source.device);
    if (window.invalid || !window.HasBuffer(depth.Output())) return {};
    if (depth.copy.displayed && !depth.copy.Matches(depth.resource, window.source.generation, window.source.frame.sequence)) return {};
    if (window.source.recording != 0) {
      window.invalid = true;
      return {};
    }
    window.geometry = depth.color;
    window.color = depth.Output();
    window.source.copied_generation = depth.copy.displayed_generation;
    if (depth.copy.displayed) window.source.allocation = window.allocation;
    window.source.producer = native;
    window.source.recording = state->generation;
    window.source.state = depth.state;
    window.source.direction_known = depth.clear.has_value();
    window.source.reversed = scene_depth::RawInverted(depth.clear);
    return window.source;
  }

  void CloseList(uint64_t list) {
    const internal::ObservationLock lock(mutex_);
    if (const auto entry = lists_.find(list); entry != lists_.end()) {
      entry->second.closed = true;
    }
  }

  void IndirectCommands(uint64_t list, bool graphics = false) {
    const internal::ObservationLock lock(mutex_);
    const auto entry = lists_.find(list);
    if (entry == lists_.end()) return;
    auto& state = entry->second;
    if (state.kind == internal::ListKind::D12_DIRECT) {
      state.depth.invalid = true;
      if (auto* recording = state.velocity.get()) {
        for (uint32_t i = 0; i < recording->count; ++i) recording->Cut(recording->bound[i]);
      }
      // The native D3D12 event cannot distinguish an indirect dispatch from
      // a draw that changes root parameters and writes this view.
      if (state.operations.size() < internal::MAX_LIST_OPERATIONS) {
        state.operations.emplace_back(internal::Draw{.surface = state.surface, .bindings_unproven = true, .indirect = true});
      } else {
        state.incomplete = true;
        state.operation_budget_exhausted = true;
      }
      state.bindings.clear();
    } else if (graphics && state.kind == internal::ListKind::D11_IMMEDIATE) {
      NoteDx11IndirectDraw({.device = state.source.device, .queue = state.native});
    } else if (graphics && state.kind == internal::ListKind::D11_DEFERRED) {
      state.dx11_indirect_draw = true;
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
    for (auto& field : fields_) if (field.source.device == device && field.id == resource) field = {};
    for (auto& item : velocity_keys_) {
      if (item.source.device == device && item.id == resource) item = {};
    }
    if (velocity_ && velocity_->source.device == device) velocity_->uses.erase(resource);
    entry->second.resources.erase(resource);
    InvalidateCandidateFields(device, [resource](const internal::MatrixLocation& field) {
      return field.binding.type == BindingType::CONSTANT_BUFFER && field.binding.resource == resource;
    });
    InvalidateSurface(device, resource, &Surface::depth_resource);
  }

  void RemoveDepthView(uint64_t device, uint64_t view) {
    const internal::ObservationLock lock(mutex_);
    if (!devices_.contains(device)) return;
    InvalidateSurface(device, view, &Surface::depth_view);
  }

  void RemoveDevice(uint64_t device) {
    const internal::ObservationLock lock(mutex_);
    for (auto& field : fields_) if (field.source.device == device) field = {};
    for (auto& item : velocity_keys_) {
      if (item.source.device == device) item = {};
    }
    if (velocity_ && velocity_->source.device == device) DisarmDepth(velocity_->source.queue);
    if (ActiveDepth(device)) depth_queue_.store(0, std::memory_order_release);
    devices_.erase(device);
    std::erase_if(lists_, [device](const auto& entry) { return entry.second.source.device == device; });
    std::erase_if(native_lists_, [this](const auto& item) { return !lists_.contains(item.second); });
    std::erase_if(queues_, [device](const auto& entry) { return entry.second.source.device == device; });
    enabled_.store(!queues_.empty(), std::memory_order_release);
  }

  void Clear() {
    enabled_.store(false, std::memory_order_release);
    const internal::ObservationLock lock(mutex_);
    depth_queue_.store(0, std::memory_order_release);
    velocity_.reset();
    velocity_armed_.store(0, std::memory_order_release);
    fields_ = {};
    velocity_keys_ = {};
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
      entry->second.InvalidateBytes();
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
      entry->second.InvalidateBytes();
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
      entry->second.InvalidateBytes();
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
      buffer.InvalidateBytes((discard || size == UINT64_MAX) ? internal::MissingCpuBytes::WRITE_MAP : internal::MissingCpuBytes::UNKNOWN);
      return;
    }
    buffer.missing_bytes = (offset == 0 && size == buffer.size ? internal::MissingCpuBytes::WRITE_MAP : internal::MissingCpuBytes::UNKNOWN);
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
  std::optional<Surface> DepthBinding(uint64_t list, uint64_t depth_view, uint64_t* watched_resource = nullptr,
                                      bool* watch_only = nullptr) const {
    const std::shared_lock lock(mutex_);
    const auto entry = lists_.find(list);
    if (watched_resource) *watched_resource = entry != lists_.end() ? entry->second.depth.resource : 0;
    if (watch_only) *watch_only = entry != lists_.end() && entry->second.depth.watch_only;
    if (entry == lists_.end() || entry->second.surface.depth_view != depth_view
        || !entry->second.surface.depth_owner) return {};
    return entry->second.surface;
  }

  void BindDepth(uint64_t list, uint64_t depth_view, uint64_t depth_resource, std::shared_ptr<void> depth_owner = {},
#if defined(NR_NEXUS_DEV_CONTROL)
                 std::optional<DepthSubresource> depth_subresource = {}, DsvLayout12 dsv = {},
#else
                 std::optional<DepthSubresource> depth_subresource = {},
#endif
                 const D3D12_RESOURCE_DESC* candidate = nullptr) {
    const internal::ObservationLock lock(mutex_);
    if (const auto entry = lists_.find(list); entry != lists_.end()) {
      entry->second.surface.depth_view = depth_view;
      entry->second.surface.depth_resource = depth_resource;
      entry->second.surface.depth_owner = std::move(depth_owner);
      entry->second.surface.depth_subresource = depth_subresource;
#if defined(NR_NEXUS_DEV_CONTROL)
      entry->second.surface.dsv = dsv;
#endif
      if (velocity_ && velocity_->depths && entry->second.velocity && entry->second.velocity->token == velocity_->token) {
        velocity_->BindDepth(*entry->second.velocity, entry->second.surface, candidate);
      }
    }
  }
  void BindViewport(uint64_t list, const Viewport& viewport) {
    const internal::ObservationLock lock(mutex_);
    if (const auto entry = lists_.find(list); entry != lists_.end()) {
      entry->second.surface.viewport = viewport;
    }
  }
  void CameraHeap(uint64_t native, uint64_t cpu, uint64_t gpu, uint32_t descriptors) {
    const internal::ObservationLock lock(mutex_);
    if (auto* state = NativeDepthList(native)) state->depth.cameras.Heap(cpu, gpu, descriptors);
  }

  std::vector<internal::CameraBinding> CameraUploads(const DepthSource& source) const {
    const std::shared_lock lock(mutex_);
    const auto found = queues_.find(source.source.queue);
    if (found == queues_.end() || found->second.depth.source.token != source.token) return {};
    return found->second.depth.pass.roots.uploads;
  }

  void BindLayout(uint64_t list, uint64_t layout, uint32_t first, uint32_t count, bool depth_roots = false,
                  uint64_t table = 0) {
    const internal::ObservationLock lock(mutex_);
    const auto entry = lists_.find(list);
    if (entry == lists_.end()) return;
    auto& state = entry->second;
    if (!internal::IsD12(state.kind)) return;
    if (depth_roots) {
      if (state.kind != internal::ListKind::D12_DIRECT || !DepthList(list)) return;
      state.depth.root_camera = true;
    }
    if (state.layout != layout) {
      state.layout = layout;
      state.layout_generation = (layout == 0 ? 0 : devices_[state.source.device].layouts.try_emplace(layout, ++serial_).first->second);
      state.bindings.clear();
      state.depth.cameras.active.clear();
    }
    if (count && state.depth.token && DirectVelocity()) {
      auto& camera = state.depth.cameras;
      const bool valid = table && camera.gpu && table >= camera.gpu;
      camera.Bind({layout, valid ? camera.cpu : 0, valid ? table - camera.gpu : 0, first, camera.descriptors});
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
    InvalidateCandidateFields(device, [layout](const internal::MatrixLocation& field) {
      return field.binding.layout == layout && field.binding.layout_generation != 0;
    });
    for (auto& [key, list] : lists_) {
      if (list.source.device == device && list.layout == layout) {
        list.layout = 0;
        list.layout_generation = 0;
        list.bindings.clear();
        list.depth.cameras.active.clear();
      }
    }
  }
  void BindBuffer(uint64_t list, uint32_t stages, uint64_t layout, uint32_t parameter, uint32_t slot,
                  uint64_t resource, uint64_t offset, uint64_t size) {
    const internal::ObservationLock lock(mutex_);
    const auto entry = lists_.find(list);
    if (entry == lists_.end()) return;
    auto& state = entry->second;
    const bool d12 = internal::IsD12(state.kind);
    std::erase_if(state.bindings, [d12, stages, parameter, slot](const internal::BoundBytes& binding) {
      return (binding.location.stages & stages) != 0 && binding.location.parameter == parameter
             && (d12 || binding.location.slot == slot);
    });
    // ReShade resolves a graphics root CBV to a buffer and byte offset.
    // It has no descriptor size. Retain just the key for the UPLOAD owner.
    if (d12 && state.depth.token && DirectVelocity() && layout && layout == state.layout) {
      state.depth.cameras.Bind({layout, resource, offset, parameter});
    }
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
  struct ImmediateDrawBindings {
    uint64_t token = 0;
    bool observe_matrices = false;
    std::vector<BindingLocation> ranges;
  };

  std::optional<ImmediateDrawBindings> ImmediateBindings(uint64_t list) const {
    const std::shared_lock lock(mutex_);
    const auto entry = lists_.find(list);
    if (entry == lists_.end() || entry->second.kind != internal::ListKind::D11_IMMEDIATE) return {};
    const auto& state = entry->second;
    const auto queue = queues_.find(state.native);
    if (queue == queues_.end() || queue->second.source.device != state.source.device || queue->second.token == 0) return {};
    ImmediateDrawBindings bindings{.token = queue->second.token, .observe_matrices = queue->second.observe_matrices};
    if (!bindings.observe_matrices) return bindings;
    for (const auto& bound : state.bindings) {
      if (!queue->second.lock || bound.location == queue->second.lock->view.binding
          || bound.location == queue->second.lock->projection.binding) {
        bindings.ranges.push_back(bound.location);
      }
    }
    return bindings;
  }

  void DrawGeometry(uint64_t list, const Surface* verified_surface = nullptr, bool bindings_unproven = false,
                    const ImmediateDrawBindings* immediate = nullptr) {
    const internal::ObservationLock lock(mutex_);
    const auto entry = lists_.find(list);
    if (entry == lists_.end()) return;
    auto& state = entry->second;
    // Root camera votes live on the native depth tail. Keep draw deduplication
    // independent of them, and never replay those draws as FG matrix evidence.
    bool observe_matrices = !state.depth.root_camera;
    bindings_unproven |= state.depth.root_camera;
    if (state.kind == internal::ListKind::D11_IMMEDIATE) {
      const auto queue = queues_.find(state.native);
      if (queue == queues_.end() || queue->second.source.device != state.source.device || queue->second.token == 0) return;
      if (immediate != nullptr && immediate->token != queue->second.token) {
        // The draw executes after the callback. Its verification belongs to
        // the previous interval and cannot establish this frame's provenance.
        queue->second.incomplete = true;
        return;
      }
      observe_matrices = queue->second.observe_matrices;
      if (observe_matrices && immediate != nullptr && !immediate->observe_matrices) {
        bindings_unproven = true;
      }
    }
    const auto& surface = (verified_surface != nullptr ? *verified_surface : state.surface);
    const auto& viewport = surface.viewport;
    if (surface.depth_view == 0 || surface.depth_resource == 0 || !std::isfinite(viewport.x) || !std::isfinite(viewport.y)
        || !std::isfinite(viewport.width) || !std::isfinite(viewport.height) || viewport.width <= 0.f || viewport.height <= 0.f
        || viewport.min_depth != 0.f || viewport.max_depth != 1.f) return;
    internal::Draw draw{.surface = surface, .command_list = state.native, .recording = state.generation,
                        .bindings_unproven = bindings_unproven};
    if (observe_matrices) draw.bindings = state.bindings;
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
  void NativeSubmit(DeviceQueue source, bool graphics, std::span<ID3D12CommandList* const> lists,
#if defined(NR_NEXUS_DEV_CONTROL)
                    bool system_present = false, const SubmitSite& site = {}) {
#else
                    bool system_present = false) {
#endif
    const internal::ObservationLock lock(mutex_);
    const auto watched = queues_.find(source.queue);
    const bool foreign = watched == queues_.end() || watched->second.source != source;
    if (system_present && !foreign && graphics && lists.size() == 1 && lists.front() != nullptr
        && !native_lists_.contains(reinterpret_cast<uintptr_t>(lists.front()))) {
#if defined(NR_NEXUS_DEV_CONTROL)
      if (watched->second.token) ++watched->second.native_lists.ignored_dxgi;
#endif
      return;
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    auto* audit = !foreign && watched->second.token && lists.size() == 1 ? &watched->second.native_lists : nullptr;
    const bool first = audit && !audit->unmapped;
#endif
    ObserveNativeSubmission(source, graphics, lists, foreign);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (first && audit->unmapped) audit->first_unmapped = site;
#endif
  }

  void NativeForeignSubmit(DeviceQueue source, std::span<ID3D12CommandList* const> lists) {
    const internal::ObservationLock lock(mutex_);
    ObserveNativeSubmission(source, false, lists, true);
  }

  void InvalidateNativeSubmission(DeviceQueue source) {
    const internal::ObservationLock lock(mutex_);
    const auto watched = queues_.find(source.queue);
    if (watched != queues_.end() && watched->second.source == source) {
#if defined(NR_NEXUS_DEV_CONTROL)
      if (watched->second.token) {
        auto& audit = watched->second.native_lists;
        audit.Reject(audit.unordered, "unordered");
      }
#endif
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
      state.dx11_indirect_draw = std::exchange(source->second.dx11_indirect_draw, false);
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
  // A sealed direct view can nominate the next watch even if the previous
  // frame did not prove the provenance needed to deliver depth.
  static bool MatchesSealedDepthView(const internal::Queue& queue, const FrameView& frame) {
    if (queue.source != frame.source || queue.history.empty()) return false;
    const auto& last = queue.history.back();
    return last.unique_direct_view && !last.depth_claim_retired
           && last.identity == frame && last.identity.surface.depth_owner == frame.surface.depth_owner;
  }

  static bool DepthFrame(const internal::Queue& queue, const FrameView& frame) {
    return queue.diagnostics.status != CaptureStatus::INCOMPLETE && MatchesSealedDepthView(queue, frame)
           && !queue.history.back().foreign_submission_unproven;
  }

  void PickFields(internal::Queue& queue, const FrameTarget& target, const Viewport& output,
                  VelocityTarget* velocity, SceneAlternates* other) {
    namespace graph = ::scene_feed::graph;
    namespace policy = ::scene_feed::live_policy;
    if (!queue.picks || queue.picks->frame.epoch != target.frame.epoch) {
      queue.picks = std::make_unique<internal::ScenePicks>();
    }
    auto& picks = *queue.picks;
    picks.frame = target.frame;
    std::array<graph::Candidate, graph::kFrontier> pool;
    std::array<policy::DepthUse, graph::kFrontier> depths;
    std::array<uint32_t, graph::kFrontier> conventions{};
    const bool learn_depth = other && database::Ready();
    size_t count = 0, depth_count = 0;
    for (const auto& [id, use] : velocity_->uses) {
      if (use.foreign || !use.draws || (!other && (use.x || use.y)) || static_cast<float>(use.width) > output.width
          || static_cast<float>(use.height) > output.height) continue;
      if (use.depth) {
        constexpr UINT readable = D3D12_RESOURCE_STATE_DEPTH_READ | D3D12_RESOURCE_STATE_GENERIC_READ
                                | D3D12_RESOURCE_STATE_RESOLVE_SOURCE;
        const auto read = use.needs_copy ? D3D12_RESOURCE_STATE_COPY_SOURCE : D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        const bool readable_now = (use.target.state & read) && !(use.target.state & ~readable);
        // The source Bridge can transition an exclusive DSV and restore
        // it on the same queue. A shared read mask must remain unchanged.
        const bool exclusive = !velocity_->direct && use.target.state == D3D12_RESOURCE_STATE_DEPTH_WRITE;
        if (!other || queue.incomplete || queue.foreign_submission_unproven || !use.written
            || (!readable_now && !exclusive) || use.directions == 3
            || !policy::SceneSized(use.width, use.height, static_cast<uint32_t>(output.width),
                                   static_cast<uint32_t>(output.height))) continue;
      } else if (!velocity || !use.target.owner) {
        continue;
      }
      auto* identity = &velocity_keys_.front();
      for (auto& item : velocity_keys_) {
        if (item.source == target.source && item.id == id) {
          identity = &item;
          break;
        }
        if (item.last < identity->last) identity = &item;
      }
      if (identity->source != target.source || identity->id != id) *identity = {target.source, id, ++serial_};
      identity->last = velocity_->token;
      const auto key = identity->key;
      if (use.depth) {
        if (id == queue.depth.source.surface.depth_resource) other->watched_depth_key = key;
        if (use.directions) identity->directions = use.directions;
        conventions[count] = identity->directions;
        if (learn_depth) {
          const auto& view = *use.depth->depth_subresource;
          picks.roles[depth_count] = {.layout = database::Layout({
              view.format, view.dimension, use.needs_copy, use.x != 0, use.y != 0,
              use.width == use.target.width, use.height == use.target.height,
              static_cast<float>(use.width) == output.width, static_cast<float>(use.height) == output.height,
              identity->directions}), .key = key, .scene = use.draws >= policy::kMinSceneDraws};
        }
        depths[depth_count++] = {key, use.draws, use.width, use.height};
        // DepthPicker keeps the first equal draw count. Only break a
        // cold tie, preserving established selections and every alternate.
        if (id == velocity_->depth_hint && !picks.depths.Main() && depth_count > 1) {
          std::rotate(depths.begin(), depths.begin() + depth_count - 1, depths.begin() + depth_count);
        }
      } else if (picks.graph.feedback.Rejected(key, target.frame.sequence)) {
        continue;
      }
      pool[count++] = {static_cast<graph::Id>(id), key, !use.depth, use.draws,
                       policy::VelocityRank(use.target.format)};
      if (count == pool.size()) break;
    }
    const auto sequence = target.frame.sequence;
    const auto first_motion = velocity ? picks.PickVelocity({pool.data(), count}) : 0;
    auto preferred_depth = picks.graph.Preferred(false, sequence);
    uint64_t direct_depth = 0;
    picks.role_count = (learn_depth && depth_count > 1 ? depth_count : 0);
    if (picks.role_count) {
      auto roles = std::span(picks.roles).first(picks.role_count);
      std::ranges::sort(roles, {}, &internal::ScenePicks::DepthRole::layout);
      uint64_t shape = database::Layout({velocity_->direct, depth_count});
      for (const auto& role : roles) {
        shape = database::Layout({shape, role.layout});
      }
      if (shape != picks.selection.layout) {
        picks.selection.layout = shape;
        picks.since = sequence;
        const auto reading = database::Lookup(picks.selection);
        picks.selected = (reading.Known() && reading.recipe.count == 1 && std::string_view("dsv") == reading.recipe.value
            ? reading.recipe.words[0] : UINT32_MAX);
        picks.direct = reading.Direct() && picks.Unique(picks.selected);
        picks.reported = picks.direct;
      }
      if (picks.Unique(picks.selected) && roles[picks.selected].scene) {
        const auto key = roles[picks.selected].key;
        const auto verified = picks.graph.feedback.Verified(false, sequence);
        if (!verified || verified == key) {
          preferred_depth = key;
          if (picks.direct) {
            direct_depth = key;
          }
        }
      }
    }
    auto first_depth = picks.depths.Update(depths.data(), depth_count, preferred_depth);
    // DepthPicker predicts the next frame. If its allocation is resting,
    // only a target used in this frame can be handed to the consumer.
    if (depth_count && std::none_of(depths.begin(), depths.begin() + depth_count,
                                   [&](const auto& use) { return use.key == first_depth; })) {
      first_depth = policy::DepthPicker{}.Update(depths.data(), depth_count);
    }
    const auto second_motion = other ? picks.graph.Alternative(pool.data(), count, true, first_motion, sequence) : 0;
    const auto second_depth = (direct_depth && first_depth == direct_depth
        ? 0 : picks.graph.Alternative(pool.data(), count, false, first_depth, sequence));
    fields_ = {};
    for (size_t i = 0; i < count; ++i) {
      const auto& item = pool[i];
      const size_t slot = item.key == first_motion ? 0 : item.key == second_motion ? 1
                        : item.key == first_depth ? 2 : item.key == second_depth ? 3 : 4;
      if (slot == fields_.size()) continue;
      const auto& use = velocity_->uses.at(item.resource);
      auto& field = fields_[slot];
      field = {target.source, item.resource, item.key, ++serial_, use.target.state};
      if (item.motion) {
        auto& out = slot ? other->motion : *velocity;
        out = {use.target.owner, use.target.format, use.width, use.height, field.state, field.key, field.token,
               use.x, use.y, use.target.motion_layout};
        if (out.motion_layout) {
          for (const auto& [id, peer] : velocity_->uses) {
            if (id != item.resource && !peer.foreign && peer.draws && peer.target.motion_layout == out.motion_layout) {
              out.motion_layout = 0;
              break;
            }
          }
        }
      } else {
        auto& out = slot == 2 ? other->primary_depth : other->depth;
        out = {.source = target.source, .frame = target.frame, .token = field.token, .generation = field.key,
               .surface = *use.depth, .state = field.state, .width = use.width, .height = use.height,
               .reversed = conventions[i] == 2, .direction_known = conventions[i] != 0, .field_key = field.key};
        out.surface.viewport = {static_cast<float>(use.x), static_cast<float>(use.y),
                                static_cast<float>(use.width), static_cast<float>(use.height)};
      }
    }
  }

  internal::List* VelocityList(uint64_t list) {
    const auto entry = lists_.find(list);
    if (!velocity_ || entry == lists_.end() || !entry->second.velocity
        || entry->second.velocity->token != velocity_->token) return nullptr;
    return &entry->second;
  }

  internal::List* NativeVelocityList(uint64_t native) {
    const auto id = native_lists_.find(native);
    return id == native_lists_.end() ? nullptr : VelocityList(id->second);
  }

  void DisarmDepth(uint64_t queue) {
    if (velocity_ && velocity_->source.queue == queue) {
      velocity_.reset();
      velocity_armed_.store(0, std::memory_order_release);
    }
    if (depth_queue_.load(std::memory_order_relaxed) == queue) depth_queue_.store(0, std::memory_order_release);
  }

  internal::DepthWindow* ActiveDepth(uint64_t device) {
    const uint64_t queue = depth_queue_.load(std::memory_order_relaxed);
    if (queue == 0) return nullptr;
    auto found = queues_.find(queue);
    if (found == queues_.end() || found->second.source.device != device) return nullptr;
    return &found->second.depth;
  }

  internal::List* DepthList(uint64_t list) {
    auto found = lists_.find(list);
    if (found == lists_.end() || !found->second.depth.token) return nullptr;
    auto* window = ActiveDepth(found->second.source.device);
    return window && window->source.token == found->second.depth.token ? &found->second : nullptr;
  }

  internal::List* NativeDepthList(uint64_t native) {
    const auto id = native_lists_.find(native);
    return id != native_lists_.end() ? DepthList(id->second) : nullptr;
  }

  void NoteDx11IndirectDraw(DeviceQueue source) {
    if (const auto queue = queues_.find(source.queue);
        queue != queues_.end() && queue->second.source == source && queue->second.token != 0) {
      queue->second.dx11_indirect_draw = true;
    }
  }

  void InvalidateCandidateFields(uint64_t device, const auto& matches) {
    const auto invalidate = [&matches](std::vector<internal::CameraSummary>* candidates) {
      for (auto& candidate : *candidates) {
        if (candidate.value && (matches(candidate.location.view) || matches(candidate.location.projection))) {
          candidate.conflicted = true;
        }
      }
    };
    for (auto& [queue_id, queue] : queues_) {
      if (queue.source.device != device) continue;
      for (auto& surface : queue.surfaces) {
        invalidate(&surface.cameras);
      }
      if (!queue.history.empty()) {
        invalidate(&queue.history.back().cameras);
      }
    }
  }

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
    for (auto& field : fields_) if (field.source.device == device) field.token = 0;
    for (auto& [handle, resource] : owner->second.resources) {
      resource.InvalidateBytes();
    }
    for (auto& [queue_id, queue] : queues_) {
      if (queue.source.device != device) continue;
      queue.foreign_submission_unproven = true;
      queue.borrowed_token = 0;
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
      if (!velocity_ || (known && !entry->second.velocity)) {
        // A gap between observations has no per-resource tail to replay.
        for (auto& field : fields_) if (field.source.device == source.device) field.token = 0;
      }
      if (velocity_ && source.device == velocity_->source.device) {
        if (entry != lists_.end() && entry->second.closed && entry->second.source.device == source.device) {
          const auto* recorded = entry->second.velocity.get();
          const bool local = graphics && source == velocity_->source;
          velocity_->Submit(recorded, local);
          // SealFrame may precede the actual Present reader. Retire only
          // writes/aliasing of the borrowed image and keep its final state.
          if (recorded) {
            for (auto& field : fields_) {
              if (!field.token || field.source.device != source.device) continue;
              for (const auto& event : recorded->events) {
                if (event.resource != field.id) continue;
                if (event.draws || !event.state || !graphics || field.source != source) field.token = 0;
                else field.state = *event.state;
              }
              if (recorded->overflow && recorded->overflow->contains(field.id)) field.token = 0;
            }
          }
        }
      }
      if (auto* window = ActiveDepth(source.device)) {
        const auto& proof = window->source;
        {
          const auto* recorded = known && entry->second.depth.token == proof.token ? &entry->second.depth.pass : nullptr;
          const bool local = !foreign && graphics && source == proof.source;
          if (local) {
            if (recorded) window->pass.Append(*recorded);
            else window->pass.Cut();
          } else if (!known || (entry->second.depth.resource == proof.surface.depth_resource
                                && entry->second.depth.pass.touched)) {
            window->foreign_depth = true;
          }
          if (!recorded || recorded->touched) queues_.at(proof.source.queue).borrowed_token = 0;
        }
#if defined(NR_NEXUS_DEV_CONTROL)
        window->audit.foreign |= foreign || source != proof.source;
        window->audit.after_submit |= window->submitted;
        if (!foreign && graphics && source == proof.source) {
          auto& submitted = window->audit.queue;
          if (known && entry->second.depth.token == proof.token) submitted.Submit(entry->second.depth.events);
          else ++submitted.unobserved;
        }
#endif
        if (foreign || source != proof.source || !graphics || !known || window->submitted) {
          window->invalid = true;
        } else if (proof.producer == identity) {
          const auto& state = entry->second;
          window->invalid |= state.depth.invalid || state.generation != proof.recording || state.depth.token != proof.token;
          window->submitted = true;
        }
      } else {
        // A submission in a gap between watches has no target-specific
        // recording. It cannot preserve an earlier in-place read.
        for (auto& [_, queue] : queues_) {
          if (queue.source.device == source.device) queue.borrowed_token = 0;
        }
      }
      if (!foreign) {
#if defined(NR_NEXUS_DEV_CONTROL)
        if (auto& queue = queues_.at(source.queue); queue.token) {
          auto& audit = queue.native_lists;
          if (known) ++audit.known;
          else if (entry == lists_.end()) audit.Reject(audit.unmapped, "unmapped");
          else if (entry->second.source.device != source.device) audit.Reject(audit.wrong_device, "wrong_device");
          else if (!entry->second.closed) audit.Reject(audit.open, "open");
          else audit.Reject(audit.incomplete, entry->second.operation_budget_exhausted ? "list_budget" : "incomplete");
        }
#endif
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
        resource.missing_bytes = (write->offset == 0 && write->size == resource.size
                                      ? internal::MissingCpuBytes::OVERWRITTEN
                                      : internal::MissingCpuBytes::UNKNOWN);
        internal::WriteBytes(&resource.bytes, resource.size, offset, size, {}, version);
        InvalidateCandidateFields(source.device, [write, offset, size](const internal::MatrixLocation& field) {
          const auto& binding = field.binding;
          return binding.type == BindingType::CONSTANT_BUFFER && binding.resource == write->resource
                 && binding.resource_generation == write->generation
                 && field.offset < offset + size && offset < field.offset + sizeof(Matrix);
        });
      }
    }
  }

  void InvalidateSurface(uint64_t device, uint64_t identity, uint64_t Surface::* member) {
    for (auto& [key, list] : lists_) {
      if (list.source.device != device) continue;
      // A recycled RTV pointer must not bridge a draw to an unrelated present.
      if (member == &Surface::depth_resource && identity && list.depth.token
          && (list.depth.target == identity || list.depth.color == identity || list.depth.copy.displayed == identity
              || list.depth.attachments.auxiliary == identity || list.depth.drawn_auxiliary == identity)) {
        list.depth.invalid = true;
      }
      if (list.surface.*member == identity) {
        list.surface.depth_view = 0;
        list.surface.depth_resource = 0;
        list.surface.depth_owner.reset();
        list.surface.depth_subresource.reset();
      }
      std::erase_if(list.operations, [identity, member, &list](const auto& operation) {
        const auto* draw = std::get_if<internal::Draw>(&operation);
        if (draw == nullptr || draw->indirect || draw->surface.*member != identity) return false;
        // Replaying only the surviving aliases would lose the removed draw's evidence.
        list.incomplete |= draw->surface.depth_subresource.has_value();
        return true;
      });
    }
    const auto matches = [identity, member](const Surface& surface, const std::vector<uint64_t>& depth_views) {
      return member == &Surface::depth_view ? internal::HasDepthView(depth_views, identity) : surface.*member == identity;
    };
    for (auto& [native_queue, queue] : queues_) {
      if (queue.source.device != device) continue;
      if (queue.depth.source.token && (queue.depth.source.surface.*member == identity
                                     || (member == &Surface::depth_resource
                                         && (queue.depth.geometry == identity || queue.depth.HasBuffer(identity))))) queue.depth.invalid = true;
      for (auto& summary : queue.surfaces) {
        if (!matches(summary.surface, summary.depth_views)) continue;
        // Only destroyed members can indicate reuse in a different domain.
        // This list is a subset of the bounded observed handles.
        if (member == &Surface::depth_view && !internal::HasDepthView(summary.destroyed_depth_views, identity)) {
          summary.destroyed_depth_views.push_back(identity);
        }
        // Preserve the retired domain until the token closes. A surviving
        // alias or a reused handle cannot restore the partial-frame proof.
        summary.depth_claim_retired = true;
        summary.surface.depth_owner.reset();
      }
      for (auto& frame : queue.history) {
        if (matches(frame.identity.surface, frame.depth_views)) {
          frame.depth_claim_retired = true;
        }
      }
    }
  }

  void InvalidateSubmission(DeviceQueue source) {
    for (auto& field : fields_) if (field.source == source) field.token = 0;
    if (const auto owner = devices_.find(source.device); owner != devices_.end()) {
      for (auto& [handle, resource] : owner->second.resources) {
        resource.InvalidateBytes();
      }
    }
    if (const auto queue = queues_.find(source.queue); queue != queues_.end() && queue->second.source == source) {
      queue->second.incomplete = true;
      queue->second.borrowed_token = 0;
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
      resource.InvalidateBytes(internal::MissingCpuBytes::WRITE_MAP);
      return;
    }
    if (write.discard_unwritten) {
      resource.InvalidateBytes();
    }
    if (!write.data.empty()) {
      ++device->second.legal_updates;
    }
    resource.missing_bytes = (write.data.empty() && write.offset == 0 && write.size == resource.size
                                  ? internal::MissingCpuBytes::OVERWRITTEN
                                  : internal::MissingCpuBytes::UNKNOWN);
    internal::WriteBytes(&resource.bytes, resource.size, write.offset, write.size, write.data, ++serial_);
  }
  void CollectDraw(DeviceQueue source, internal::Draw draw) {
    const auto entry = queues_.find(source.queue);
    if (entry == queues_.end() || entry->second.source != source || entry->second.token == 0) return;
    auto& queue = entry->second;
#if defined(NR_NEXUS_DEV_CONTROL)
    ++queue.native_lists.draws;
    // A submission failure can precede every depth draw. Keep only the first
    // and last direct samples until SealFrame has actual matching surfaces.
    if (!draw.indirect && draw.surface.dsv.width) {
      auto& views = queue.native_lists.views;
      views[views[0].layout.width ? 1 : 0] = {draw.surface.dsv, draw.surface.viewport};
    }
#endif
    if (queue.incomplete) return;
    const auto surface_budget_exhausted = [&queue] {
      if (queue.surfaces.size() + queue.indirect_surfaces.size() < internal::MAX_SURFACE_SUMMARIES) return false;
      ++queue.summary_budget_hits;
      queue.incomplete = true;
      return true;
    };
    if (draw.indirect) {
      if (std::ranges::find(queue.indirect_surfaces, draw.surface) == queue.indirect_surfaces.end() && !surface_budget_exhausted()) {
        queue.indirect_surfaces.push_back(std::move(draw.surface));
      }
      return;
    }
    ++queue.draw_state_high_water;
    auto surface = queue.surfaces.end();
    for (auto it = queue.surfaces.begin(); it != queue.surfaces.end(); ++it) {
      if (it->Covers(draw.surface)) {
        surface = it;
      } else if (internal::HasDepthView(it->destroyed_depth_views, draw.surface.depth_view)) {
        queue.incomplete = true;
        return;
      }
    }
    if (surface == queue.surfaces.end()) {
      if (surface_budget_exhausted()) return;
      queue.surfaces.push_back({.surface = draw.surface, .depth_views = {draw.surface.depth_view}});
      surface = std::prev(queue.surfaces.end());
      if (queue.lock) {
        surface->cameras.push_back({.location = *queue.lock, .eligible = true});
      } else if (queue.seed_viewport == draw.surface.viewport) {
        for (const auto& seed : queue.seeds) {
          surface->cameras.push_back({.location = seed, .eligible = true});
        }
      }
    }
    ++surface->draw_count;
    auto& provenance = surface->provenance;
    if (draw.bindings_unproven && !provenance.bindings_unproven) {
      provenance.bindings_unproven = true;
      provenance.first_unproven_draw = surface->draw_count;
    }
    if (surface->depth_claim_retired || surface->budget_exhausted) return;
    if (!internal::HasDepthView(surface->depth_views, draw.surface.depth_view)) {
      if (surface->depth_views.size() == internal::MAX_DEPTH_VIEWS_PER_SURFACE) {
        ++queue.summary_budget_hits;
        surface->budget_exhausted = true;
        return;
      }
      surface->depth_views.push_back(draw.surface.depth_view);
    }
    if (!queue.observe_matrices) return;
    surface->bindings_unproven |= draw.bindings_unproven;
    if (surface->bindings_unproven) return;
    if (queue.lock) {
      std::erase_if(draw.bindings, [&queue](const internal::BoundBytes& binding) {
        return binding.location != queue.lock->view.binding && binding.location != queue.lock->projection.binding;
      });
    }
    const auto owner = devices_.find(source.device);
    bool has_cpu_bytes = false;
    for (auto& binding : draw.bindings) {
      const auto& location = binding.location;
      auto missing = internal::MissingCpuBytes::UNKNOWN;
      ++provenance.bound_ranges;
      if (location.layout_generation != 0) {
        if (owner == devices_.end()) {
          binding.bytes.reset();
          ++provenance.unknown_ranges;
          continue;
        }
        const auto layout = owner->second.layouts.find(location.layout);
        if (layout == owner->second.layouts.end() || layout->second != location.layout_generation) {
          binding.bytes.reset();
          ++provenance.unknown_ranges;
          continue;
        }
      }
      if (location.type == BindingType::CONSTANT_BUFFER && owner != devices_.end()) {
        const auto resource = owner->second.resources.find(location.resource);
        if (resource != owner->second.resources.end() && resource->second.generation == location.resource_generation) {
          if (resource->second.mapped_for_write) {
            missing = internal::MissingCpuBytes::WRITE_MAP;
          } else if (location.layout_generation == 0 || resource->second.writer_queue == source.queue) {
            binding.bytes = resource->second.bytes;
            missing = resource->second.missing_bytes;
          } else if (resource->second.writer_queue == 0 && !resource->second.bytes) {
            missing = resource->second.missing_bytes;
          }
        }
      }
      if (binding.bytes) {
        has_cpu_bytes = true;
        ++provenance.cpu_byte_ranges;
      } else {
        switch (missing) {
          case internal::MissingCpuBytes::NEVER_OBSERVED: ++provenance.never_legal_ranges; break;
          case internal::MissingCpuBytes::WRITE_MAP:      ++provenance.map_invalidated_ranges; break;
          case internal::MissingCpuBytes::OVERWRITTEN:    ++provenance.overwritten_ranges; break;
          case internal::MissingCpuBytes::UNKNOWN:        ++provenance.unknown_ranges; break;
        }
      }
    }
    if (has_cpu_bytes) {
      ++surface->bound_draw_count;
    }
    if (!queue.lock) {
      const auto reject_summary_budget = [&queue, &surface] {
        ++queue.summary_budget_hits;
        surface->budget_exhausted = true;
      };
      std::array<size_t, internal::MAX_DISCOVERY_BINDINGS> layout;
      size_t layout_count = 0;
      bool shapes_changed = false;
      uint32_t active_views = 0, active_projections = 0;
      for (const auto& bound : draw.bindings) {
        if (bound.bytes == nullptr) continue;
        auto shapes = std::ranges::find(surface->shapes, bound.location, &internal::BindingShapes::binding);
        if (shapes == surface->shapes.end()) {
          surface->discovery_bytes += bound.location.size;
          if (surface->discovery_bytes > internal::MAX_DISCOVERY_BYTES || surface->shapes.size() == internal::MAX_DISCOVERY_BINDINGS) {
            reject_summary_budget();
            return;
          }
          surface->shapes.push_back({.binding = bound.location});
          shapes = std::prev(surface->shapes.end());
        }
        const auto& bytes = *bound.bytes;
        if (shapes->lineage != bytes.lineage || shapes->version != bytes.version) {
          const uint32_t step = (bound.location.type == BindingType::ROOT_CONSTANTS ? 4u : 16u);
          const uint32_t end = bound.location.offset + bound.location.size;
          constexpr uint32_t matrix_bytes = sizeof(Matrix);
          const uint32_t last_window = end - matrix_bytes;
          const auto scan = [&](uint32_t offset) {
            bool fully_known = false;
            const auto raw = bytes.ReadMatrix(offset, false, &fully_known);
            ++provenance.scanned_windows;
            provenance.known64_windows += fully_known;
            provenance.finite_windows += raw.has_value();
            for (const bool transposed : {false, true}) {
              const internal::MatrixLocation field{.binding = bound.location, .offset = offset, .transposed = transposed};
              const auto matrix = (raw && transposed ? std::optional(internal::Transpose(*raw)) : raw);
              const bool distinct = matrix && (!transposed || *matrix != *raw);
              const auto update_field = [&](std::vector<internal::ShapedField>* fields, uint32_t* count, bool active) {
                const auto found = std::ranges::find(*fields, field, &internal::ShapedField::location);
                if (found == fields->end()) {
                  if (!active) return true;
                  if (surface->discovery_fields == internal::MAX_DISCOVERY_FIELDS) return false;
                  ++surface->discovery_fields;
                  fields->push_back({.location = field});
                  ++*count;
                  shapes_changed = true;
                } else if (found->active != active) {
                  found->active = active;
                  if (active) {
                    ++*count;
                  } else {
                    --*count;
                  }
                  shapes_changed = true;
                }
                return true;
              };
              if (!update_field(&shapes->views, &shapes->active_views, distinct && internal::IsRigidView(*matrix))
                  || !update_field(&shapes->projections, &shapes->active_projections,
                                   distinct && internal::ReadPerspectiveProjection(*matrix).has_value())) return false;
            }
            return true;
          };
          uint32_t next_window = bound.location.offset;
          if (shapes->lineage != bytes.lineage || bytes.version < shapes->version) {
            // A reset or playback of an earlier recorded version cannot use
            // the forward change stamps from the previously seen bytes.
            for (; next_window <= last_window; next_window += step) {
              if (!scan(next_window)) {
                reject_summary_budget();
                return;
              }
            }
          } else {
            constexpr uint32_t chunk_bytes = internal::Bytes::CHANGE_CHUNK_BYTES;
            const uint32_t last_chunk = (end - 1) / chunk_bytes;
            for (uint32_t chunk = bound.location.offset / chunk_bytes; chunk <= last_chunk && next_window <= last_window; ++chunk) {
              if (bytes.change_versions[chunk] <= shapes->version) continue;
              const uint32_t begin = chunk * chunk_bytes;
              const uint32_t earliest = (begin >= matrix_bytes - 1 ? begin - (matrix_bytes - 1) : 0);
              if (earliest > next_window) {
                next_window += ((earliest - next_window + step - 1) / step) * step;
              }
              const uint32_t last_affected = std::min(last_window, begin + chunk_bytes - 1);
              for (; next_window <= last_affected; next_window += step) {
                if (!scan(next_window)) {
                  reject_summary_budget();
                  return;
                }
              }
            }
          }
          shapes->lineage = bytes.lineage;
          shapes->version = bytes.version;
        }
        active_views += shapes->active_views;
        active_projections += shapes->active_projections;
        if (shapes->active_views != 0 || shapes->active_projections != 0) {
          layout[layout_count++] = static_cast<size_t>(shapes - surface->shapes.begin());
        }
      }
      ++provenance.discovery_draws;
      provenance.max_active_v_fields = std::max(provenance.max_active_v_fields, active_views);
      provenance.max_active_p_fields = std::max(provenance.max_active_p_fields, active_projections);
      if (active_views != 0 && active_projections != 0) {
        ++provenance.view_projection_draws;
      } else if (active_views != 0) {
        ++provenance.view_only_draws;
      } else if (active_projections != 0) {
        ++provenance.projection_only_draws;
      }
      const std::span<const size_t> discovery_layout{layout.data(), layout_count};
      if (shapes_changed || !std::ranges::equal(discovery_layout, surface->last_discovery_bindings)) {
        // Only fields bound together at this draw may nominate a pair.
        for (size_t view : discovery_layout) {
          for (const auto& v : surface->shapes[view].views) {
            if (!v.active) continue;
            for (size_t projection : discovery_layout) {
              for (const auto& p : surface->shapes[projection].projections) {
                if (!p.active) continue;
                const internal::CameraLocation location{.view = v.location, .projection = p.location};
                if (std::ranges::find(surface->cameras, location, &internal::CameraSummary::location) != surface->cameras.end()) continue;
                if (surface->cameras.size() == internal::MAX_CAMERA_SUMMARIES) {
                  reject_summary_budget();
                  return;
                }
                surface->cameras.push_back({.location = location, .eligible = surface->draw_count == 1});
              }
            }
          }
        }
        surface->last_discovery_bindings.assign(discovery_layout.begin(), discovery_layout.end());
      }
    }
    for (auto& candidate : surface->cameras) {
      candidate.Observe(draw);
    }
  }
  void Replay(DeviceQueue source, internal::List* list, bool graphics) {
    if (list->source.device != source.device) return;
    if (list->incomplete) {
      RecordIncompleteReplay(source, *list);
      InvalidateSubmission(source);
      return;
    }
    if (list->kind == internal::ListKind::D11_FINISHED) {
      if (list->dx11_indirect_draw) NoteDx11IndirectDraw(source);
      if (const auto owner = devices_.find(source.device); owner != devices_.end()) {
        for (auto& [handle, resource] : owner->second.resources) {
          // D3D11 Map has only device identity. An unobserved deferred map
          // playback cannot restore CPU provenance for a mapped resource.
          if (resource.ever_write_mapped) {
            resource.InvalidateBytes(internal::MissingCpuBytes::WRITE_MAP);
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
  std::atomic_uint64_t depth_queue_ = 0;
  std::atomic_bool depth_mrt_armed_ = false;
  std::atomic_uint8_t velocity_armed_ = 0;  // 1 = exported, 2 = local SRV
  std::unique_ptr<internal::VelocityWatch> velocity_;
  // Identity only. RemoveResource retires it before a reused address can match.
  struct VelocityIdentity {
    DeviceQueue source;
    uint64_t id = 0, key = 0, token = 0;
    D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
  };
  std::array<VelocityIdentity, 4> fields_{};
  struct VelocityKey {
    DeviceQueue source;
    uint64_t id = 0, key = 0, last = 0;
    uint32_t directions = 0;
  };
  std::array<VelocityKey, ::scene_feed::graph::kFrontier> velocity_keys_{};
  std::unordered_map<uint64_t, internal::Device> devices_;
  std::unordered_map<uint64_t, internal::List> lists_;
  std::unordered_map<uint64_t, uint64_t> native_lists_;
  std::unordered_map<uint64_t, internal::Queue> queues_;
  uint64_t serial_ = 0;
};

inline Observer observer;

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_camera_source
