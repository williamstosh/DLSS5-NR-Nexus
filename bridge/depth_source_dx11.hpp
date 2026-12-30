/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <reshade.hpp>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <mutex>
#include <new>
#include <unordered_map>
#include <utility>

#include "../temporal/scene_depth_direction.hpp"
#include "host_shutdown.hpp"
#include "scene_camera_look11.hpp"

namespace renodx::addons::dlss5::bridge::depth11 {
struct Raster {
  reshade::api::viewport area{};
  uint64_t ordinal = 0;
  uint32_t first = 0, count = 0;
  bool Single() const { return ordinal && !first && count == 1 && area.width > 0 && area.height > 0; }
};
}  // namespace renodx::addons::dlss5::bridge::depth11

#if defined(NR_NEXUS_DEV_CONTROL)
#include "dev_depth_sample_dx11.hpp"
#endif

namespace renodx::addons::dlss5::bridge::depth11 {
namespace api = reshade::api;

// CPU event evidence only. Draw and clear callbacks precede the native call,
// and neither discarded contents nor pixel coverage are observable here.
struct Surface {
  uint64_t birth = 0;
  uint32_t width = 0, height = 0, format = 0, samples = 0;
  bool simple = false, srv = false, copy = false;
  bool context10 = false;

  bool D24() const { return simple && copy && samples == 1 && format == DXGI_FORMAT_R24G8_TYPELESS; }
  bool LiveD24() const {
    return D24() || (context10 && simple && copy
                     && (format == DXGI_FORMAT_R24G8_TYPELESS || format == DXGI_FORMAT_D24_UNORM_S8_UINT)
                     && (samples == 1 || samples == 2 || samples == 4 || samples == 8));
  }
};

struct Activity {
  uint32_t writes = 0, segment_writes = 0;
  bool full = false, late_clear = false, partial = false;
  // Bit 0 suggests forward Z, bit 1 suggests reversed Z. Neither proves it.
  uint32_t comparisons = 0, clears = 0;
  bool ambiguous = false, unconditional = false;
  uint64_t writer = 0;
  bool mixed_views = false, unsafe_prefix = false, reset_local = false;
  uint64_t opening_view = 0;
  float min_depth = 0, max_depth = 1;
  bool invalid_range = false, partitioned = false;

  void ObserveRange(const api::viewport& vp, bool covers_surface) {
    if (!covers_surface || !(vp.min_depth >= 0 && vp.min_depth < vp.max_depth && vp.max_depth <= 1)) {
      invalid_range = true;
    } else if (segment_writes == 1) {
      min_depth = vp.min_depth;
      max_depth = vp.max_depth;
    } else if (min_depth != vp.min_depth || max_depth != vp.max_depth) {
      // Two adjacent viewports can partition the full device-Z domain.
      // Keep the first pair for later comparisons. Stretching both pieces
      // independently would reverse ordering at the shared boundary.
      if ((min_depth == 0 && max_depth == vp.min_depth && vp.max_depth == 1)
          || (vp.min_depth == 0 && vp.max_depth == min_depth && max_depth == 1)) {
        partitioned = true;
      } else {
        invalid_range = true;
      }
    }
  }

  bool HasPriorWrites() const { return writes != segment_writes; }
  bool Directed() const {
    return (comparisons == 1 || comparisons == 2) && (!clears || comparisons == clears);
  }
  bool WholeInterval(uint64_t view) const {
    return segment_writes && !HasPriorWrites() && !ambiguous && !unconditional && !mixed_views && !invalid_range
        && (full != partial) && opening_view == view && writer == view && Directed();
  }
  bool DiscardablePrefix(uint64_t clear_view) const {
    // Local unconditional writes can initialize a sub-pass. Its comparisons
    // cease to matter only after a complete clear on this same view.
    return writes && writer == clear_view && !mixed_views && !unsafe_prefix && !ambiguous && !full
        && (!segment_writes || comparisons == 1 || comparisons == 2)
        && (!HasPriorWrites() || reset_local);
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  Raster first_view, last_view;
  uint32_t full_xy = 0, full_range = 0, unknown = 0, inherited = 0, opening_rects = 0, unclassified = 0;
  uint32_t equal = 0, always = 0, not_equal = 0;
  uint32_t first_other = 0, last_other = 0;
  uint32_t alternate_ranges = 0, alternate_begin = 0, alternate_end = 0, other_ranges = 0;
  float alternate_min = 0, alternate_max = 0;
  api::rect opening_rect{};
#endif
};

#if defined(NR_NEXUS_DEV_CONTROL)
struct BeforeClear {
  Surface surface;
  Activity interval;
  uint32_t clears = 0, spans = 0, cuts = 0, index = 0, end_bits = 0;
  bool rewritten = false;
  Raster at_clear;
  uint32_t closing_rects = 0;
  api::rect closing_rect{};
  bool bound = false, same_resource = false;
  bool tainted = false, read_only = false, wrong_thread = false;
  uint64_t closing_view = 0;
};
#endif

struct ClearedInterval {
  uint64_t view_generation = 0;
  uint32_t writes = 0;
  float min_depth = 0, max_depth = 1;
  bool reversed = false;
};

struct Observation {
  uint32_t draws = 0, dsv_draws = 0, write_draws = 0, missing = 0;
  uint32_t exact = 0, other = 0, live = 0, late = 0, cropped = 0, retired = 0;
  uint32_t indirect = 0, deferred = 0;
  bool shared = false;
  Surface representative;
  Activity activity;
  uint64_t ordinal = 0;
  ClearedInterval cleared;
#if defined(NR_NEXUS_DEV_CONTROL)
  BeforeClear before;
  uint32_t cut_surfaces = 0, cut_intervals = 0, spans = 0;
  uint32_t discards = 0, context_swaps = 0;
  bool rewritten = false;
#endif

  bool Complete() const { return !shared && !missing && !deferred && !indirect && !retired; }
  bool Unique() const { return live == 1 && Complete(); }
  bool Cleared() const {
    return Complete() && exact == 1 && !live && representative.birth && representative.D24()
        && cleared.writes && cleared.writes == activity.writes && activity.late_clear && !activity.ambiguous;
  }
  // Only the last fully cleared D24 interval is consumed. Earlier writes
  // must have been confined to known sub-rectangles of this same view.
  bool Eligible() const {
    return Unique() && exact == 1 && representative.birth && representative.LiveD24()
        && activity.full && !activity.partial && !activity.late_clear && !activity.ambiguous && !activity.unconditional
        && activity.segment_writes && (!activity.HasPriorWrites() || (activity.reset_local && !activity.mixed_views))
        && activity.opening_view && activity.Directed();
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  bool UniqueCut() const {
    return exact == 1 && cut_intervals == 1 && !rewritten && !live && Complete();
  }

  CapturePoint Point() const {
    if (UniqueCut()) return CapturePoint::BEFORE_CLEAR;
    if (Unique() && exact == 1 && !cut_intervals) return CapturePoint::PRESENT;
    return CapturePoint::NONE;
  }

  // A single fully identified texture can be inspected without inferring
  // viewport validity. Keep this entirely separate from UniqueCut/Point.
  bool PlaneOnly() const {
    return exact == 1 && spans == 1 && !cut_intervals && !rewritten && !live && Complete()
        && before.interval.segment_writes && !before.interval.opening_rects && !before.closing_rects;
  }

  Frame Identify(uint64_t hwnd, uint64_t generation, uint64_t sequence) const {
    const auto point = PlaneOnly() ? CapturePoint::PLANE_ONLY : Point();
    const auto& dsv = point == CapturePoint::PRESENT ? representative : before.surface;
    const bool eligible = dsv.D24();
    return {hwnd, generation, sequence, ordinal, dsv.birth, dsv.width, dsv.height,
            eligible ? point : CapturePoint::NONE};
  }

  Markers Evidence() const {
    const bool cut = UniqueCut() || PlaneOnly();
    const auto& segment = cut ? before.interval : activity;
    return {segment.segment_writes, segment.comparisons, segment.clears, cut ? before.end_bits : 0,
            segment.last_view, before.at_clear};
  }
#endif
};

struct Candidate {
  Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
  uint64_t generation = 0;
  bool reversed = false;
  float min_depth = 0, max_depth = 1;
  bool snapshot = false;
  SceneProjection camera;
  camera_vs::Sample11 sample;
  std::array<float, 2> jitter{};
  bool jitter_known = false;
  explicit operator bool() const noexcept { return texture != nullptr; }
};

// One per producer, shared by all export slots. A new interpretation of
// the same allocation must invalidate temporal history just like a new DSV.
struct PlaneGeneration {
  uint64_t resource = 0, epoch = 0;
  float min_depth = 0, max_depth = 1;

  uint64_t Update(const Candidate& source) noexcept {
    if (resource != source.generation || min_depth != source.min_depth || max_depth != source.max_depth) {
      resource = source.generation;
      min_depth = source.min_depth;
      max_depth = source.max_depth;
      ++epoch;
    }
    return epoch;
  }
};

using Snapshot = Microsoft::WRL::ComPtr<ID3D11Texture2D> (*)(
    api::command_list*, ID3D11Texture2D* depth, ID3D11Texture2D* reusable) noexcept;

struct SnapshotPlan {
  Snapshot capture = nullptr;
  uint64_t route = 0, generation = 0, view_generation = 0;
  bool attempted = false, recorded = false, failed = false;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> image;
  SceneProjection camera;
  camera_vs::Sample11 sample;
  std::array<float, 2> jitter{};
  bool jitter_known = false;
};

// Pause the entire source path, including the copy scheduled one frame
// before conversion. A new session never inherits the old device's delay.
class Retry {
  uint64_t route_ = 0;
  ULONGLONG retry_at_ = 0;

 public:
  void Failed(uint64_t route, ULONGLONG now = GetTickCount64()) noexcept {
    route_ = route;
    retry_at_ = now + 2000;
  }
  bool Ready(uint64_t route, const SnapshotPlan& plan, ULONGLONG now = GetTickCount64()) noexcept {
    if (plan.failed && plan.route == route) Failed(route, now);
    return route != route_ || now >= retry_at_;
  }
};

struct Receipt {
  uint64_t resource = 0, generation = 0, view = 0, view_generation = 0, ordinal = 0;
  uint32_t width = 0, height = 0;
};

struct PendingCopy {
  Snapshot capture = nullptr;
  uint64_t route = 0;
  Receipt receipt;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> depth, reusable;

  Microsoft::WRL::ComPtr<ID3D11Texture2D> Run(api::command_list* list) const noexcept {
    if (!capture || !depth) return {};
    auto image = capture(list, depth.Get(), reusable.Get());
    if (!image || image.Get() == depth.Get()) return {};
    D3D11_TEXTURE2D_DESC desc{};
    image->GetDesc(&desc);
    if (desc.Width != receipt.width || desc.Height != receipt.height || desc.ArraySize != 1 || desc.MipLevels != 1
        || desc.SampleDesc.Count != 1 || desc.SampleDesc.Quality || desc.Format != DXGI_FORMAT_R24G8_TYPELESS
        || desc.Usage != D3D11_USAGE_DEFAULT || !(desc.BindFlags & D3D11_BIND_SHADER_RESOURCE)) return {};
    return image;
  }
};

struct Retired {
  Microsoft::WRL::ComPtr<ID3D11Texture2D> source, snapshot;
};

struct Sample : Observation {
  // Window retains only Observation, never a game's native texture.
  Receipt receipt;
  SnapshotPlan plan;
#if defined(NR_NEXUS_DEV_CONTROL)
  camera_vs::Tally::Evidence camera_evidence;
#endif
  Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
  api::swapchain* chain = nullptr;
  api::command_list* context = nullptr;
  DWORD thread = 0;
  bool claimed = false, borrowed = false;
};

// Optional D3D10 immediate-stream evidence. The Present thread still owns
// the demand and consumes the receipt. Only the retained DSV may be produced
// by a different thread, and only within this one interval.
struct ImmediateHandoff {
  DWORD writer = 0;
  bool pending = false, mixed = false;

  void Returned() noexcept {
    if (!writer) return;
    if (GetCurrentThreadId() != writer) mixed = true;
    else pending = false;
  }
};

class Observer {
  struct Target {
    Surface surface;
    Activity activity;
    ClearedInterval cleared;
    bool tainted = false;
#if defined(NR_NEXUS_DEV_CONTROL)
    BeforeClear before;
#endif
  };
  struct View {
    uint64_t resource, birth, serial;
    bool read_only;
  };
  std::unordered_map<uint64_t, Target> targets_;
  std::unordered_map<uint64_t, View> views_;
  inline static std::atomic<uint64_t> serial_ = 0;
  uint64_t bound_ = 0;
  Target* cached_ = nullptr;
  api::swapchain* sealed_chain_ = nullptr;
  uint32_t width_ = 0, height_ = 0;
  DWORD demand_thread_ = 0;
  bool recording_ = false;
  Receipt held_;
  SnapshotPlan plan_;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> texture_;
  bool interrupted_ = false;
  Raster viewport_;
  // Just one interval can own a native depth reference on this context.
  bool sample_camera_ = false;
  camera_vs::Tally camera_draws_;
  std::unique_ptr<camera_vs::Looks11> looks_;

  void CaptureCamera(SnapshotPlan& plan, bool pre_clear = false) noexcept {
    plan.camera = camera.Pick(camera_draws_);
    plan.jitter_known = plan.camera && camera.Jitter(plan.jitter);
    if (looks_ && camera_draws_.width) {
      plan.sample = looks_->Finish(camera, camera_draws_.width, camera_draws_.height, static_cast<bool>(plan.camera), pre_clear);
    }
  }

  void RequestCamera(bool enable) noexcept {
    if (enable == sample_camera_) return;
    sample_camera_ = enable;
    if (enable) {
      camera_users.fetch_add(1, std::memory_order_release);
    } else {
      camera.Unknown();
      looks_.reset();
      camera_draws_ = {};
      camera_users.fetch_sub(1, std::memory_order_release);
    }
  }

  D3D11_DEPTH_STENCIL_DESC test_{TRUE, D3D11_DEPTH_WRITE_MASK_ALL, D3D11_COMPARISON_LESS};

  Target* Find(uint64_t view, bool writing) {
    const auto known = views_.find(view);
    if (known != views_.end()) {
      const auto target = targets_.find(known->second.resource);
      if (target != targets_.end() && target->second.surface.birth == known->second.birth) {
        if (writing) {
          if (known->second.read_only) return nullptr;
          // Find runs on the first qualifying write after a bind or Seal.
          auto& activity = target->second.activity;
          if (!activity.writer) activity.writer = known->second.serial;
          else if (activity.writer != known->second.serial) activity.mixed_views = true;
        }
        return &target->second;
      }
    }
    ++current.missing;
    return nullptr;
  }

 public:
  api::command_list* immediate = nullptr;
  Observation current;
  camera_vs::Observer camera;
  inline static std::atomic<uint32_t> camera_users = 0;
  inline static std::atomic<uint32_t> depth_users = 0;

  // Keep the previous interval armed through Seal/Take. An intervening
  // draw or overwrite must still invalidate the pending receipt.
  bool Recording() const noexcept { return recording_; }
  void Record(bool enable) noexcept {
    if (enable == recording_) return;
    recording_ = enable;
    if (enable) depth_users.fetch_add(1, std::memory_order_release);
    else depth_users.fetch_sub(1, std::memory_order_release);
  }

  // A skipped Present never renews the lease. Drop the shadow before the
  // next upload, even if another device still has an active request.
  bool ObservingCamera() noexcept {
    if (!demand_thread_) RequestCamera(false);
    return sample_camera_;
  }

  void UpdateCamera(api::resource resource, uint64_t offset, uint64_t size, const void* data) noexcept {
    if (ObservingCamera()) camera.Update(resource, offset, size, data, &camera_draws_);
  }

  void MapCamera(api::resource resource, uint64_t offset, uint64_t bytes, const void* data) noexcept {
    if (ObservingCamera()) camera.Map(resource, offset, bytes, data, &camera_draws_);
  }

  void UnmapCamera(api::resource resource) noexcept {
    if (ObservingCamera()) camera.Unmap(resource, &camera_draws_);
  }

  void InvalidateCamera(api::resource resource, bool mapped = false) noexcept {
    if (ObservingCamera()) camera.Invalidate(resource, &camera_draws_, mapped);
  }

#if defined(NR_NEXUS_DEV_CONTROL)
  bool diagnostics = true;
#endif
  uint64_t sealed = 0;

  Observer() = default;
  Observer(const Observer&) = delete;
  Observer& operator=(const Observer&) = delete;
  ~Observer() {
    if (HostTerminating()) {
      texture_.Detach();
      plan_.image.Detach();
      plan_.sample.values.Detach();
      if (looks_) looks_->Abandon();
    }
    Record(false);
    RequestCamera(false);
  }

  // Handles are lookup keys only. Both the view and its resource can be
  // destroyed and recreated at the same addresses inside a single frame.
  uint64_t Match(uint64_t id, uint64_t birth) const {
    const auto it = views_.find(id);
    if (it == views_.end() || it->second.birth != birth) return 0;
    const auto target = targets_.find(it->second.resource);
    if (target == targets_.end() || target->second.surface.birth != birth) return 0;
    return it->second.resource;
  }

  void InitView(uint64_t resource, uint64_t id, Surface surface, bool read_only) {
    auto [entry, fresh] = targets_.try_emplace(resource);
    if (fresh) {
      surface.birth = ++serial_;
      entry->second.surface = surface;
    }
    if (bound_ == id) cached_ = nullptr;
    views_[id] = {resource, entry->second.surface.birth, ++serial_, read_only};
  }

  void DestroyView(uint64_t id) {
    if (views_.erase(id) && bound_ == id) Bind(0);
  }

  void DestroyResource(uint64_t id) {
    camera.Destroy({id});
    if (auto entry = targets_.find(id); entry != targets_.end()) {
      if (entry->second.activity.writes) ++current.retired;
      if (cached_ == &entry->second) cached_ = nullptr;
      targets_.erase(entry);
    }
  }

  void Bind(uint64_t view) {
    bound_ = view;
    cached_ = nullptr;
  }
  void Overwrite(uint64_t resource, [[maybe_unused]] bool discarded = false) {
    if (sample_camera_) camera.Invalidate({resource}, &camera_draws_);
    if (const auto it = targets_.find(resource); it != targets_.end()) {
#if defined(NR_NEXUS_DEV_CONTROL)
      current.discards += discarded;
#endif
      it->second.activity.ambiguous = true;
      it->second.tainted = true;
      interrupted_ = true;
    }
  }
  void StateChanged() noexcept {
#if defined(NR_NEXUS_DEV_CONTROL)
    ++current.context_swaps;
#endif
    // A context-state swap can silently replace all three parts of the
    // evidence. Require fresh bindings before trusting any later draws.
    ++current.missing;
    interrupted_ = true;
    camera.Unknown();
    Bind(0);
    viewport_ = {};
    test_ = {};
  }
  void Viewport(const api::viewport& viewport, uint32_t first = 0, uint32_t count = 1) {
    viewport_ = {viewport, sealed + 1, first, count};
  }
  void DepthTest(const D3D11_DEPTH_STENCIL_DESC& desc) { test_ = desc; }

  void Draw(uint32_t count, uint32_t instances, ImmediateHandoff* handoff = nullptr, api::command_list* list = nullptr) {
    if (!count || !instances) {
      // D3D11 DrawAuto emits a draw event with no explicit counts.
      if (!count && !instances) ++current.indirect;
      return;
    }
    ++current.draws;
    if (!bound_) return;
    ++current.dsv_draws;
    if (!test_.DepthEnable || test_.DepthWriteMask != D3D11_DEPTH_WRITE_MASK_ALL
        || test_.DepthFunc == D3D11_COMPARISON_NEVER) return;
    if (!cached_) cached_ = Find(bound_, true);
    if (!cached_) return;
    auto* target = cached_;
    ++current.write_draws;
    auto& activity = target->activity;
    ++activity.writes;
    ++activity.segment_writes;
#if defined(NR_NEXUS_DEV_CONTROL)
    if (diagnostics) {
      if (activity.segment_writes == 1) activity.first_view = viewport_;
      activity.last_view = viewport_;
      if (target->before.spans) target->before.rewritten = true;
    }
#endif
    activity.late_clear = false;
    const auto& vp = viewport_.area;
    const bool single = viewport_.Single();
    const bool xy = single && vp.x == 0 && vp.y == 0 && vp.width == static_cast<float>(target->surface.width)
        && vp.height == static_cast<float>(target->surface.height);
    const bool range = single && vp.min_depth == 0 && vp.max_depth == 1;
    if (viewport_.ordinal <= sealed) activity.ambiguous = true;
    if (demand_thread_) {
      const auto tid = GetCurrentThreadId();
      if (handoff && handoff->writer && held_.generation == target->surface.birth) {
        handoff->mixed |= tid != handoff->writer;
        handoff->pending = true;
      } else if (tid != demand_thread_) {
        activity.ambiguous = true;
      }
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    if (diagnostics) {
      activity.full_xy += xy;
      activity.full_range += range;
      activity.unknown += !single;
      activity.inherited += viewport_.ordinal && viewport_.ordinal <= sealed;
      const auto& first = activity.first_view.area;
      if (xy && (vp.min_depth != first.min_depth || vp.max_depth != first.max_depth)) {
        if (!activity.alternate_ranges) {
          activity.alternate_begin = activity.segment_writes;
          activity.alternate_min = vp.min_depth;
          activity.alternate_max = vp.max_depth;
        }
        activity.alternate_end = activity.segment_writes;
        ++activity.alternate_ranges;
        activity.other_ranges += vp.min_depth != activity.alternate_min || vp.max_depth != activity.alternate_max;
      }
    }
#endif
    if (xy && range) {
      activity.full = true;
    } else {
      activity.partial = true;
      activity.ObserveRange(vp, xy);
      // Only inspect bounds on the non-full path. Reject a full XY viewport
      // with a shortened depth range, invalid extents and any overhang.
      if (!single || xy || !range || !(vp.x >= 0 && vp.y >= 0
          && static_cast<double>(vp.x) + vp.width <= target->surface.width
          && static_cast<double>(vp.y) + vp.height <= target->surface.height)) activity.unsafe_prefix = true;
    }
    if (sample_camera_ && xy && held_.generation == target->surface.birth) {
      // A split Z range cannot use a single inverse at the next clear.
      // Only stop GPU recording for this segment. DX10 shares the CPU path.
      if (list && !looks_) looks_.reset(new (std::nothrow) camera_vs::Looks11{});
      if (list && looks_ && !plan_.attempted && !activity.partitioned) {
        auto* context = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(list->get_native()));
        looks_->Draw(context, camera, camera_draws_, target->surface.width, target->surface.height);
      } else {
        camera.Draw(camera_draws_, target->surface.width, target->surface.height);
      }
    }
    if (test_.DepthFunc == D3D11_COMPARISON_LESS || test_.DepthFunc == D3D11_COMPARISON_LESS_EQUAL) {
      activity.comparisons |= 1;
    } else if (test_.DepthFunc == D3D11_COMPARISON_GREATER || test_.DepthFunc == D3D11_COMPARISON_GREATER_EQUAL) {
      activity.comparisons |= 2;
    } else {
      if (test_.DepthFunc == D3D11_COMPARISON_ALWAYS) activity.unconditional = true;
      else activity.ambiguous = true;
#if defined(NR_NEXUS_DEV_CONTROL)
      if (diagnostics) {
        ++activity.unclassified;
        activity.equal += test_.DepthFunc == D3D11_COMPARISON_EQUAL;
        activity.not_equal += test_.DepthFunc == D3D11_COMPARISON_NOT_EQUAL;
        activity.always += test_.DepthFunc == D3D11_COMPARISON_ALWAYS;
        if (!activity.first_other) activity.first_other = activity.segment_writes;
        activity.last_other = activity.segment_writes;
      }
#endif
    }
  }

  bool Clear(uint64_t view, float depth, uint32_t rect_count, [[maybe_unused]] const api::rect* rects = nullptr,
             [[maybe_unused]] bool* whole_span = nullptr, Receipt* request = nullptr, PendingCopy* copy = nullptr,
             ImmediateHandoff* handoff = nullptr) {
    interrupted_ = true;
    auto* target = Find(view, false);
    if (!target) return false;
    auto& activity = target->activity;
    const auto direction = scene_depth::FromClear(depth);
    const uint32_t bits = direction ? (*direction ? 2u : 1u) : 0u;
    const bool cut = activity.segment_writes && activity.full && !activity.partial && !rect_count;
    const auto& binding = views_.find(view)->second;
    const auto& surface = target->surface;
    const DWORD tid = demand_thread_ ? GetCurrentThreadId() : 0;
    bool wrong_thread = demand_thread_ != tid;
    if (handoff && surface.context10 && demand_thread_) {
      if (handoff->writer && held_.generation == surface.birth) {
        wrong_thread = tid != handoff->writer;
        handoff->mixed |= wrong_thread;
      } else if (wrong_thread && request && !held_.resource && !rect_count && !activity.writes
                 && !binding.read_only && surface.LiveD24() && surface.width == width_ && surface.height == height_) {
        // Reserve at the opening clear, never on a later draw or based on
        // the previous frame's worker. Ownership is still checked at Seal.
        handoff->writer = tid;
        wrong_thread = false;
      }
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    if (diagnostics) {
      auto& before = target->before;
      ++before.clears;
      // The terminating clear belongs to the next interval. Keep it apart
      // from the clear value that initialized this draw sequence.
      if (whole_span) *whole_span = activity.segment_writes && !activity.opening_rects && !rect_count;
      if (activity.segment_writes) {
        ++before.spans;
        if (cut) ++before.cuts;
        if (before.spans == 1 || (cut && before.cuts == 1)) {
          before.surface = target->surface;
          before.interval = activity;
          before.index = before.clears;
          before.end_bits = bits;
          before.at_clear = viewport_;
          before.closing_rects = rect_count;
          before.closing_rect = rect_count && rects ? *rects : api::rect{};
          before.bound = bound_ != 0;
          before.same_resource = Match(bound_, target->surface.birth) != 0;
          before.closing_view = binding.serial;
          before.tainted = target->tainted;
          before.read_only = binding.read_only;
          before.wrong_thread = wrong_thread;
        }
      }
    }
#endif
    if (rect_count || binding.read_only || wrong_thread
        || (target->cleared.writes && binding.serial != target->cleared.view_generation)) target->tainted = true;
    if (!target->tainted && !target->cleared.writes && surface.D24()
        && activity.WholeInterval(binding.serial)) {
      // As in live_d3d11.cpp, this clear starts the next segment. Decode
      // the saved image using the writer of the preceding one.
      target->cleared = {binding.serial, activity.writes, activity.partitioned ? 0.f : activity.min_depth,
                         activity.partitioned ? 1.f : activity.max_depth, activity.comparisons == 2};
      // The prior sealed frame only predicts this capture point. Validate
      // this frame before copying, then check all remaining events at Seal.
      if (copy && plan_.capture && !plan_.attempted && texture_ && demand_thread_ && current.Complete()
          && plan_.generation == surface.birth && plan_.view_generation == binding.serial
          && held_.ordinal == sealed + 1 && held_.view_generation == binding.serial && Alive(held_)) {
        bool other = false;
        for (const auto& [id, peer] : targets_) {
          if (id != binding.resource && peer.activity.writes && peer.surface.width == width_
              && peer.surface.height == height_) {
            other = true;
            break;
          }
        }
        if (!other) {
          plan_.attempted = true;
          // Pin the matrix with the before-clear image. Later uploads may
          // reuse the same buffer. Two depth ranges have no single inverse.
          if (sample_camera_ && !activity.partitioned) CaptureCamera(plan_, true);
          *copy = {plan_.capture, plan_.route, held_, std::move(texture_), std::move(plan_.image)};
        }
      }
    }
    if (sample_camera_ && held_.generation == surface.birth) camera_draws_ = {};
    const bool reset_local = !rect_count && !binding.read_only && !wrong_thread
        && activity.DiscardablePrefix(binding.serial);
    activity = {.writes = activity.writes, .late_clear = activity.writes != 0, .partial = rect_count != 0,
                .clears = bits, .ambiguous = binding.read_only || wrong_thread, .writer = activity.writer,
                .mixed_views = activity.mixed_views, .unsafe_prefix = rect_count != 0, .reset_local = reset_local,
                .opening_view = binding.serial};
#if defined(NR_NEXUS_DEV_CONTROL)
    if (diagnostics) {
      activity.opening_rects = rect_count;
      if (rect_count && rects) activity.opening_rect = *rects;
    }
#endif
    // A caller requested the next Present. Only this callback lends a real
    // DSV pointer. Reserve before entering COM to make reentrancy harmless.
    if (demand_thread_ && request && !held_.resource && !rect_count && !activity.ambiguous
        && (!activity.writes || reset_local)
        && surface.LiveD24() && surface.width == width_ && surface.height == height_) {
      held_ = {binding.resource, binding.birth, view, binding.serial, sealed + 1, width_, height_};
      *request = held_;
    }
    return cut;
  }

  bool Alive(const Receipt& receipt) const {
    return receipt.resource && Match(receipt.view, receipt.generation) == receipt.resource
        && views_.find(receipt.view)->second.serial == receipt.view_generation;
  }

  void Hold(const Receipt& receipt, Microsoft::WRL::ComPtr<ID3D11Texture2D>& texture) {
    if (!texture_ && held_.ordinal == receipt.ordinal && held_.view_generation == receipt.view_generation
        && receipt.ordinal == sealed + 1 && Alive(receipt)) texture_ = std::move(texture);
  }

  void Copied(const PendingCopy& copy, Microsoft::WRL::ComPtr<ID3D11Texture2D>& image) {
    if (!plan_.attempted || plan_.recorded || plan_.capture != copy.capture || plan_.route != copy.route
        || demand_thread_ != GetCurrentThreadId() || held_.ordinal != copy.receipt.ordinal
        || held_.view_generation != copy.receipt.view_generation || !Alive(copy.receipt) || !current.Complete()) return;
    if (!image) {
      plan_.failed = true;
      return;
    }
    plan_.image = std::move(image);
    plan_.recorded = true;
  }

  // Resize can keep both the queue and the chain address alive. Invalidate
  // the sealed ticket and any outstanding GetResource reservation, then let
  // the caller release the retained texture outside the event lock.
  [[nodiscard]] Retired Retire(api::swapchain* chain) noexcept {
    if (!chain || chain != sealed_chain_) return {};
    sealed_chain_ = nullptr;
    Record(false);
    RequestCamera(false);
    demand_thread_ = 0;
    held_ = {};
    Retired old{std::move(texture_), std::move(plan_.image)};
    plan_ = {};
    return old;
  }

  Sample Seal(uint32_t width, uint32_t height, api::swapchain* chain = nullptr) {
    Sample sample;
    static_cast<Observation&>(sample) = std::exchange(current, {});
    sample.ordinal = ++sealed;
    sample.chain = chain;
    sample.context = immediate;
    sample.thread = GetCurrentThreadId();
    sample.texture = std::move(texture_);
    sample.plan = std::exchange(plan_, {});
    if (sealed_chain_ == chain && demand_thread_ == sample.thread) sample.receipt = held_;
    if (!demand_thread_ || sealed_chain_ != chain) RequestCamera(false);
    sealed_chain_ = chain;
    held_ = {};
    demand_thread_ = 0;
    interrupted_ = false;
    cached_ = nullptr;
    width_ = width;
    height_ = height;
    // Report an example, never select a source by draw count. Prefer a
    // surviving full viewport, then an exact-size surface, then any DSV.
    int priority = 0;
    for (auto& [resource, target] : targets_) {
      const auto activity = std::exchange(target.activity, {});
      const auto cleared = std::exchange(target.cleared, {});
      const bool tainted = std::exchange(target.tainted, false);
#if defined(NR_NEXUS_DEV_CONTROL)
      const auto before = std::exchange(target.before, {});
#endif
      if (!activity.writes) continue;
      const auto& surface = target.surface;
      const bool exact = surface.width == width && surface.height == height;
      const bool live = exact && activity.full && !activity.partial;
      if (exact) {
        ++sample.exact;
        if (!tainted && cleared.writes) sample.cleared = cleared;
#if defined(NR_NEXUS_DEV_CONTROL)
        if (before.spans) {
          sample.spans += before.spans;
          sample.cut_surfaces += before.cuts != 0;
          sample.cut_intervals += before.cuts;
          sample.rewritten |= before.rewritten;
          if ((before.cuts && !sample.before.cuts) || ((before.cuts != 0) == (sample.before.cuts != 0)
              && before.interval.segment_writes > sample.before.interval.segment_writes)) sample.before = before;
        }
#endif
        if (live) ++sample.live;
        if (activity.late_clear) ++sample.late;
        if (activity.partial) ++sample.cropped;
      } else {
        ++sample.other;
      }
      const int rank = (live ? 3 : exact ? 2 : 1);
      if (rank > priority || (rank == priority && activity.writes > sample.activity.writes)) {
        priority = rank;
        sample.representative = surface;
        sample.activity = activity;
      }
    }
    if (sample_camera_) {
      if (sample.receipt.resource && sample.texture && sample.Eligible()) {
        CaptureCamera(sample.plan);
      }
      if (looks_) looks_->Seal();
#if defined(NR_NEXUS_DEV_CONTROL)
      sample.camera_evidence = camera_draws_.evidence;
      sample.camera_evidence.armed = true;
      sample.camera_evidence.selected = static_cast<bool>(sample.plan.camera);
#endif
      camera_draws_ = {};
    }
    return sample;
  }

  // GetCandidate is the one-frame demand signal. A skipped Present does not
  // renew it, so the device never holds an unrequested source across frames.
  Candidate Take(api::swapchain* chain, Sample& sample, Snapshot capture = nullptr, uint64_t route = 0,
                 bool motion = false, bool relearn_camera = false) {
    if (!chain || chain != sealed_chain_ || demand_thread_ || sample.chain != chain
        || sample.context != immediate || sample.ordinal != sealed
        || sample.thread != GetCurrentThreadId() || sample.shared || sample.claimed) return {};
    sample.claimed = true;
    demand_thread_ = sample.thread;
    RequestCamera(motion);
    if (relearn_camera && looks_) looks_->Relearn();
    plan_.route = route;
    if (capture && route && sample.Cleared() && !interrupted_ && !current.draws && current.Complete()) {
      plan_.capture = capture;
      plan_.generation = sample.representative.birth;
      plan_.view_generation = sample.cleared.view_generation;
    }
    const auto& receipt = sample.receipt;
    if (sample.plan.route != route || receipt.ordinal != sealed || interrupted_
        || current.draws || !current.Complete() || receipt.generation != sample.representative.birth
        || (sample.activity.reset_local && sample.activity.writer != receipt.view_generation)
        || receipt.width != width_ || receipt.height != height_ || !Alive(receipt)) return {};
    if (sample.plan.attempted) {
      // No fallback to a second copy on an ambiguous or failed capture.
      if (!plan_.capture || plan_.capture != sample.plan.capture || !sample.plan.recorded || !sample.plan.image
          || receipt.view_generation != plan_.view_generation || receipt.generation != sample.plan.generation
          || receipt.view_generation != sample.plan.view_generation) return {};
      plan_.image = sample.plan.image;
      sample.borrowed = true;
      return {std::move(sample.plan.image), receipt.generation, sample.cleared.reversed,
              sample.cleared.min_depth, sample.cleared.max_depth, true,
              motion ? sample.plan.camera : SceneProjection{}, motion ? sample.plan.sample : camera_vs::Sample11{},
              sample.plan.jitter, motion && sample.plan.jitter_known};
    }
    if (!sample.texture || !sample.Eligible()) return {};
    sample.borrowed = true;
    return {std::move(sample.texture), receipt.generation, sample.activity.comparisons == 2,
            0, 1, false, motion ? sample.plan.camera : SceneProjection{}, motion ? sample.plan.sample : camera_vs::Sample11{},
            sample.plan.jitter, motion && sample.plan.jitter_known};
  }
};

// D3D10 installs its Map callbacks at buffer creation. Register once with
// depth export, retain only buffer extents until a consumer requests motion.
template <auto Visit, bool MirrorUploads = false>
struct CameraEvents {
  static void Init(api::device* device, const api::resource_desc& desc, const api::subresource_data* data,
                   api::resource_usage, api::resource resource) noexcept {
    if (desc.type != api::resource_type::buffer || (desc.usage & api::resource_usage::constant_buffer) == 0) return;
    Visit(device, nullptr, [&](Observer& owner) {
      owner.camera.Init(resource, desc, owner.ObservingCamera() ? data : nullptr);
    });
  }

  static bool Update(api::device* device, const void* data, api::resource dest,
                     uint64_t offset, uint64_t size) noexcept {
    if (!Observer::camera_users.load(std::memory_order_acquire)) return false;
    Visit(device, nullptr, [&](Observer& owner) {
      owner.UpdateCamera(dest, offset, size, data);
    });
    return false;
  }

  static void Map(api::device* device, api::resource buffer, uint64_t offset, uint64_t bytes,
                  api::map_access access, void** data) noexcept {
    if (access == api::map_access::read_only || !Observer::camera_users.load(std::memory_order_acquire)) return;
    Visit(device, nullptr, [&](Observer& owner) {
      if constexpr (MirrorUploads) {
        owner.MapCamera(buffer, offset, bytes, access == api::map_access::write_discard && data ? *data : nullptr);
      } else {
        owner.InvalidateCamera(buffer, true);
      }
    });
  }

  static void Unmap(api::device* device, api::resource buffer) noexcept {
    if (!Observer::camera_users.load(std::memory_order_acquire)) return;
    Visit(device, nullptr, [&](Observer& owner) { owner.UnmapCamera(buffer); });
  }

  static bool Copy(api::command_list* list, api::resource, uint64_t, api::resource dest, uint64_t, uint64_t) noexcept {
    if (!Observer::camera_users.load(std::memory_order_acquire)) return false;
    Visit(list->get_device(), list, [&](Observer& owner) {
      owner.InvalidateCamera(dest);
    });
    return false;
  }

  static void Bind(api::command_list* list, api::shader_stage stages, api::pipeline_layout, uint32_t,
                   const api::descriptor_table_update& update) noexcept {
    if (update.type != api::descriptor_type::constant_buffer || (stages & api::shader_stage::vertex) == 0
        || !Observer::camera_users.load(std::memory_order_acquire)) return;
    Visit(list->get_device(), list, [&](Observer& owner) {
      if (owner.ObservingCamera()) owner.camera.Bind(update);
    });
  }

  static void Events(bool install) {
    if (install) {
      reshade::register_event<reshade::addon_event::init_resource>(&Init);
      reshade::register_event<reshade::addon_event::update_buffer_region>(&Update);
      reshade::register_event<reshade::addon_event::map_buffer_region>(&Map);
      if constexpr (MirrorUploads) reshade::register_event<reshade::addon_event::unmap_buffer_region>(&Unmap);
      reshade::register_event<reshade::addon_event::copy_buffer_region>(&Copy);
      reshade::register_event<reshade::addon_event::push_descriptors>(&Bind);
    } else {
      reshade::unregister_event<reshade::addon_event::init_resource>(&Init);
      reshade::unregister_event<reshade::addon_event::update_buffer_region>(&Update);
      reshade::unregister_event<reshade::addon_event::map_buffer_region>(&Map);
      if constexpr (MirrorUploads) reshade::unregister_event<reshade::addon_event::unmap_buffer_region>(&Unmap);
      reshade::unregister_event<reshade::addon_event::copy_buffer_region>(&Copy);
      reshade::unregister_event<reshade::addon_event::push_descriptors>(&Bind);
    }
  }
};

inline bool enabled = false;
inline bool source_enabled = false;
#if defined(NR_NEXUS_DEV_CONTROL)
inline bool cpu_enabled = false;
#endif

namespace internal {
inline std::mutex mutex;
inline std::unordered_map<api::device*, Observer> devices;
inline Observer* recent = nullptr;

#if defined(NR_NEXUS_DEV_CONTROL)
inline bool gpu_enabled = false;
inline std::shared_ptr<Probe> active;

inline ID3D11DeviceContext* Context(api::command_list* list) {
  return reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(list->get_native()));
}

inline bool OwnsProbe(api::command_list* list) {
  return active && active->list == list && active->thread == GetCurrentThreadId();
}

#endif

template <typename Callback>
void Observe(api::device* device, api::command_list* list, Callback callback) noexcept {
  std::unique_lock lock(mutex);
  const auto found = devices.find(device);
  if (found == devices.end() || (list && list != found->second.immediate)) return;
  try {
    callback(found->second);
  } catch (...) {
    ++found->second.current.missing;
  }
}

inline constexpr auto CAMERA_OWNER = [](api::device* device, api::command_list* list, auto visit) {
  if (device->get_api() == api::device_api::d3d11) Observe(device, list, visit);
};

inline void InitQueue(api::command_queue* queue) noexcept {
  auto* device = queue->get_device();
  if (device->get_api() != api::device_api::d3d11) return;
  auto* list = queue->get_immediate_command_list();
  try {
    std::unique_lock lock(mutex);
    auto& owner = devices[device];
    owner.immediate = list;
#if defined(NR_NEXUS_DEV_CONTROL)
    owner.diagnostics = cpu_enabled;
#endif
    recent = &owner;
  } catch (...) {
    reshade::log::message(reshade::log::level::warning, "NR-BRIDGE depth11 observer unavailable");
  }
}

inline void DestroyQueue(api::command_queue* queue) noexcept {
  auto* device = queue->get_device();
  // Final Release can re-enter resource destruction callbacks.
  decltype(devices)::node_type removed;
#if defined(NR_NEXUS_DEV_CONTROL)
  std::shared_ptr<Probe> retired;
#endif
  std::unique_lock lock(mutex);
  const auto it = devices.find(device);
  if (it == devices.end()) return;
#if defined(NR_NEXUS_DEV_CONTROL)
  if (active && it->second.immediate == active->list) retired = std::move(active);
#endif
  if (recent == &it->second) recent = nullptr;
  removed = devices.extract(it);
}

inline void InitView(api::device* device, api::resource resource, api::resource_usage usage,
                     const api::resource_view_desc&, api::resource_view view) noexcept {
  if ((usage & api::resource_usage::depth_stencil) == 0 || !view.handle
      || device->get_api() != api::device_api::d3d11) return;
  const auto desc = device->get_resource_desc(resource);
  if (desc.type != api::resource_type::texture_2d) return;
  D3D11_DEPTH_STENCIL_VIEW_DESC dsv{};
  reinterpret_cast<ID3D11DepthStencilView*>(static_cast<uintptr_t>(view.handle))->GetDesc(&dsv);
  const auto& texture = desc.texture;
  const Surface surface{
      .width = texture.width, .height = texture.height, .format = static_cast<uint32_t>(texture.format),
      .samples = texture.samples,
      .simple = texture.depth_or_layers == 1 && texture.levels == 1 && texture.samples == 1
          && dsv.ViewDimension == D3D11_DSV_DIMENSION_TEXTURE2D && dsv.Texture2D.MipSlice == 0,
      .srv = (desc.usage & api::resource_usage::shader_resource) != 0,
      .copy = (desc.usage & api::resource_usage::copy_source) != 0};
  Observe(device, nullptr, [&](Observer& owner) {
    owner.InitView(resource.handle, view.handle, surface, (dsv.Flags & D3D11_DSV_READ_ONLY_DEPTH) != 0);
  });
}

inline void DestroyView(api::device* device, api::resource_view view) noexcept {
  Observe(device, nullptr, [&](Observer& owner) { owner.DestroyView(view.handle); });
}

inline void DestroyResource(api::device* device, api::resource resource) noexcept {
  Observe(device, nullptr, [&](Observer& owner) { owner.DestroyResource(resource.handle); });
}

inline Microsoft::WRL::ComPtr<ID3D11Texture2D> Retain(ID3D11DepthStencilView* view, const Receipt& receipt) {
  Microsoft::WRL::ComPtr<ID3D11Resource> resource;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
  view->GetResource(&resource);
  if (!resource || reinterpret_cast<uintptr_t>(resource.Get()) != receipt.resource || FAILED(resource.As(&texture))) {
    return {};
  }
  D3D11_TEXTURE2D_DESC desc{};
  texture->GetDesc(&desc);
  if (desc.Width != receipt.width || desc.Height != receipt.height || desc.Format != DXGI_FORMAT_R24G8_TYPELESS
      || desc.ArraySize != 1 || desc.MipLevels != 1 || desc.SampleDesc.Count != 1 || desc.SampleDesc.Quality
      || !(desc.BindFlags & D3D11_BIND_DEPTH_STENCIL) || desc.Usage != D3D11_USAGE_DEFAULT
      || (desc.MiscFlags & (D3D11_RESOURCE_MISC_RESTRICTED_CONTENT | D3D11_RESOURCE_MISC_HW_PROTECTED))) return {};
  return texture;
}

inline void ObserveView(api::command_list* list, api::resource_view view, const float* depth, uint32_t count,
                        const api::rect* rects, Microsoft::WRL::ComPtr<ID3D11Texture2D>* saved = nullptr) noexcept {
  Receipt request;
  PendingCopy copy;
#if defined(NR_NEXUS_DEV_CONTROL)
  std::shared_ptr<Probe> probe;
  uint64_t resource = 0;
#endif
  auto* device = list->get_device();
  Observe(device, list, [&](Observer& owner) {
    if (depth && !owner.Recording()) return;
    bool written = false;
    [[maybe_unused]] const bool before = depth && owner.Clear(view.handle, *depth, count, rects, &written, &request, &copy);
    if (!depth) owner.Bind(view.handle);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (!view.handle || !OwnsProbe(list)) return;
    const auto birth = active->Wanted(owner.sealed + 1, before, written);
    if (birth && (resource = owner.Match(view.handle, birth))) probe = active;
#endif
  });
  if (copy.capture) {
    // This callback still precedes the application's native depth clear.
    // Never hold the observer lock while issuing commands or releasing COM.
    auto image = copy.Run(list);
    if (saved) *saved = image;
    Observe(device, list, [&](Observer& owner) { owner.Copied(copy, image); });
  }
  if (request.resource) {
    auto* native = reinterpret_cast<ID3D11DepthStencilView*>(static_cast<uintptr_t>(view.handle));
    auto texture = Retain(native, request);
    if (texture) Observe(device, list, [&](Observer& owner) { owner.Hold(request, texture); });
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  if (probe) {
    auto* native = reinterpret_cast<ID3D11DepthStencilView*>(static_cast<uintptr_t>(view.handle));
    probe->Reference(Context(list), native, resource);
  }
#endif
}

inline void Bind(api::command_list* list, uint32_t, const api::resource_view*, api::resource_view dsv) noexcept {
  ObserveView(list, dsv, nullptr, 0, nullptr);
}

inline void Viewport(api::command_list* list, uint32_t first, uint32_t count, const api::viewport* viewports) noexcept {
  Observe(list->get_device(), list, [&](Observer& owner) {
    owner.Viewport(count && viewports ? *viewports : api::viewport{}, first, count);
  });
}

inline void Pipeline(api::command_list* list, api::pipeline_stage stage, api::pipeline pipeline) noexcept {
  if (stage != api::pipeline_stage::depth_stencil && (stage != api::pipeline_stage::all || pipeline.handle)) return;
  auto* device = list->get_device();
  if (device->get_api() != api::device_api::d3d11) return;
  D3D11_DEPTH_STENCIL_DESC state{TRUE, D3D11_DEPTH_WRITE_MASK_ALL, D3D11_COMPARISON_LESS};
  if (pipeline.handle) {
    reinterpret_cast<ID3D11DepthStencilState*>(static_cast<uintptr_t>(pipeline.handle))->GetDesc(&state);
  }
  Observe(device, list, [&](Observer& owner) {
    if (stage == api::pipeline_stage::all) owner.camera.Unbind();
    owner.DepthTest(state);
  });
}

inline bool Draw(api::command_list* list, uint32_t count, uint32_t instances, uint32_t, uint32_t) noexcept {
  if (!Observer::depth_users.load(std::memory_order_acquire)) return false;
  // The usual immediate context needs neither a COM call nor a hash lookup.
  std::lock_guard lock(mutex);
  if (recent && recent->immediate == list) {
    if (recent->Recording()) recent->Draw(count, instances, nullptr, list);
  } else {
    for (auto& [device, owner] : devices) {
      if (owner.immediate != list) continue;
      recent = &owner;
      if (owner.Recording()) owner.Draw(count, instances, nullptr, list);
      break;
    }
  }
  return false;
}

inline bool Indexed(api::command_list* list, uint32_t count, uint32_t instances, uint32_t first, int32_t,
                    uint32_t start) noexcept {
  return Draw(list, count, instances, first, start);
}

inline bool Indirect(api::command_list* list, api::indirect_command type, api::resource, uint64_t,
                     uint32_t, uint32_t) noexcept {
  if (type == api::indirect_command::draw || type == api::indirect_command::draw_indexed) {
    Observe(list->get_device(), list, [](Observer& owner) {
      if (owner.Recording()) ++owner.current.indirect;
    });
  }
  return false;
}

inline bool Copy(api::command_list* list, api::resource, api::resource dest) noexcept {
  Observe(list->get_device(), list, [&](Observer& owner) {
    if (owner.Recording()) owner.Overwrite(dest.handle);
  });
  return false;
}

inline bool CopyRegion(api::command_list* list, api::resource source, uint32_t, const api::subresource_box*,
                       api::resource dest, uint32_t, const api::subresource_box*, api::filter_mode) noexcept {
  return Copy(list, source, dest);
}

inline void Secondary(api::command_list* list, api::command_list*) noexcept {
  Observe(list->get_device(), list, [](Observer& owner) {
    if (!owner.Recording()) return;
    ++owner.current.deferred;
    owner.camera.Unknown();
  });
}
}  // namespace internal

inline void Events(bool install, [[maybe_unused]] bool dev_gpu_sample = false,
                   [[maybe_unused]] bool dev_cpu_observe = false, bool source = false) {
  if (install == enabled) return;
#if defined(NR_NEXUS_DEV_CONTROL)
  cpu_enabled = install && dev_cpu_observe;
  internal::gpu_enabled = cpu_enabled && dev_gpu_sample;
  if (install && !source && !cpu_enabled) return;
#else
  if (install && !source) return;
#endif
  if (install ? source : source_enabled) CameraEvents<internal::CAMERA_OWNER>::Events(install);
  enabled = install;
  source_enabled = install && source;
#define NR_DEPTH_EVENT(event, callback)                                                       \
  if (install) {                                                                             \
    reshade::register_event<reshade::addon_event::event>(&internal::callback);                \
  } else {                                                                                   \
    reshade::unregister_event<reshade::addon_event::event>(&internal::callback);              \
  }
  NR_DEPTH_EVENT(init_command_queue, InitQueue)
  NR_DEPTH_EVENT(destroy_command_queue, DestroyQueue)
  NR_DEPTH_EVENT(init_resource_view, InitView)
  NR_DEPTH_EVENT(destroy_resource_view, DestroyView)
  NR_DEPTH_EVENT(destroy_resource, DestroyResource)
  NR_DEPTH_EVENT(bind_render_targets_and_depth_stencil, Bind)
  NR_DEPTH_EVENT(bind_viewports, Viewport)
  NR_DEPTH_EVENT(bind_pipeline, Pipeline)
  NR_DEPTH_EVENT(draw, Draw)
  NR_DEPTH_EVENT(draw_indexed, Indexed)
  NR_DEPTH_EVENT(draw_or_dispatch_indirect, Indirect)
  NR_DEPTH_EVENT(execute_secondary_command_list, Secondary)
  NR_DEPTH_EVENT(copy_resource, Copy)
  NR_DEPTH_EVENT(copy_texture_region, CopyRegion)
#undef NR_DEPTH_EVENT
  if (!install) {
    decltype(internal::devices) removed;
#if defined(NR_NEXUS_DEV_CONTROL)
    std::shared_ptr<internal::Probe> retired;
#endif
    std::unique_lock lock(internal::mutex);
#if defined(NR_NEXUS_DEV_CONTROL)
    retired = std::move(internal::active);
#endif
    internal::recent = nullptr;
    removed.swap(internal::devices);
  }
}

// The shared pre-clear callback hands off the exact snapshot recorded in
// this call, before either observer can move on to the next segment.
inline Microsoft::WRL::ComPtr<ID3D11Texture2D> SnapshotClear(api::command_list* list, api::resource_view view,
                                                          const float* depth, uint32_t count,
                                                          const api::rect* rects) noexcept {
  Microsoft::WRL::ComPtr<ID3D11Texture2D> saved;
  if (Observer::depth_users.load(std::memory_order_acquire)) {
    internal::ObserveView(list, view, depth, count, rects, &saved);
  }
  return saved;
}

inline void Invalidate(api::command_queue* queue, ID3D11Resource* resource) noexcept {
  if (!source_enabled || !queue) return;
  internal::Observe(queue->get_device(), queue->get_immediate_command_list(), [&](Observer& owner) {
    if (!resource) owner.StateChanged();
    else if (owner.Recording()) owner.Overwrite(reinterpret_cast<uintptr_t>(resource), true);
  });
}

inline void Retire(api::swapchain* chain, uint64_t ordinal = 0) noexcept {
  if (!enabled || !chain) return;
  Retired retired;
#if defined(NR_NEXUS_DEV_CONTROL)
  std::shared_ptr<internal::Probe> probe;
#endif
  internal::Observe(chain->get_device(), nullptr, [&](Observer& owner) {
    if (ordinal && owner.sealed != ordinal) return;
    retired = owner.Retire(chain);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (internal::active && internal::active->chain == chain) probe = std::move(internal::active);
#endif
  });
}

// An unclaimed Present closes this context, including early exits on a
// skipped output. Leave view registrations and current bindings intact.
struct PresentScope {
  const Sample* sample = nullptr;
  ~PresentScope() {
    if (sample && !sample->claimed && sample->ordinal && Observer::depth_users.load(std::memory_order_acquire)) {
      Retire(sample->chain, sample->ordinal);
    }
  }
};

inline Sample Seal(api::command_queue* queue, api::swapchain* chain) noexcept {
  Sample result;
  result.missing = 1;
  auto* device = queue->get_device();
  const auto desc = device->get_resource_desc(chain->get_current_back_buffer());
  auto* list = queue->get_immediate_command_list();
#if defined(NR_NEXUS_DEV_CONTROL)
  std::shared_ptr<internal::Probe> probe;
#endif
  internal::Observe(device, list, [&](Observer& owner) {
    result = owner.Seal(desc.texture.width, desc.texture.height, chain);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (internal::OwnsProbe(list)) probe = internal::active;
#endif
  });
#if defined(NR_NEXUS_DEV_CONTROL)
  if (probe) probe->Seal(internal::Context(list), chain, result.ordinal);
#endif
  return result;
}

// Only call this for an explicit, active source request. It renews demand
// for the next frame even when the current one could not be borrowed.
inline Candidate GetCandidate(api::command_queue* queue, api::swapchain* chain, Sample& sample,
                              Snapshot capture = nullptr, uint64_t route = 0, bool motion = false,
                              bool relearn_camera = false) noexcept {
  Candidate result;
  if (!source_enabled || !queue || !chain || !sample.ordinal) return result;
  internal::Observe(queue->get_device(), queue->get_immediate_command_list(), [&](Observer& owner) {
    result = owner.Take(chain, sample, capture, route, motion, relearn_camera);
    if (sample.claimed) owner.Record(true);
  });
  return result;
}
}  // namespace renodx::addons::dlss5::bridge::depth11

#if defined(NR_NEXUS_DEV_CONTROL)
#include "dev_depth_dx11.hpp"
#endif
