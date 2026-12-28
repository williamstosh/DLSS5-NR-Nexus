/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <windows.h>
#include <d3d9.h>
#include <wrl/client.h>
#include <reshade.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "scene_camera.hpp"

namespace renodx::addons::dlss5::bridge::depth9 {
namespace api = reshade::api;
using Microsoft::WRL::ComPtr;

struct Candidate {
  ComPtr<IDirect3DTexture9> texture;
  uint64_t generation = 0;
  bool reversed = false;
  float min_depth = 0.f;
  float max_depth = 1.f;
  std::optional<SceneCamera> camera;
  // The converter owns the normalized copy until this interval's Present.
  uint64_t snapshot_ticket = 0;
  explicit operator bool() const noexcept { return (texture || snapshot_ticket) && generation; }
};

using Capture = bool (*)(api::swapchain*, IDirect3DDevice9*, IDirect3DTexture9*, bool, uint64_t) noexcept;
inline bool enabled = false;

enum class SelectionResult : uint8_t {
  NO_SCOPE,
  UNSUPPORTED_DEVICE,
  UNARMED,
  NO_CLEAR,
  UNMATCHED_CLEAR,
  CONFLICT,
  NO_WRITE,
  WRONG_THREAD,
  SOURCE_CHANGED,
  BORROW_FAILED,
  BORROWED,
  COUNT
};

namespace internal {
constexpr auto INTZ = static_cast<D3DFORMAT>(MAKEFOURCC('I', 'N', 'T', 'Z'));

struct Target {
  uint64_t color = 0;
  UINT width = 0;
  UINT height = 0;
  bool motion = false;
  bool pure = false;
};

enum class Write { NONE, FORWARD, REVERSED, UNKNOWN, ATTACHED_DRAW };

enum class Cause : uint8_t {
  NONE, STATE, Z_MODE, COMPARE, DIRECTION, VIEWPORT, SCISSOR, THREAD, COLOR, REBIND, CLEAR, CLEAR_BIND,
  COPY, RETIRED, BUSY, DEVICE, NO_DRAW, OTHER_DEPTH, STREAM, TEST_OFF, MASK_OFF, TEST_REJECT, COUNT
};

struct DrawEvidence {
  Write state;
  Cause detail = Cause::NONE;
};

#if defined(NR_NEXUS_DEV_CONTROL)
struct Failure {
  Cause cause = Cause::NONE;
  bool previous_draw = false, other_color = false, pure_unset = false;
};
#endif

inline bool Full(const D3DVIEWPORT9& view, const Target& target) noexcept {
  return !view.X && !view.Y && view.Width == target.width && view.Height == target.height
      && view.MinZ == 0.f && view.MaxZ == 1.f;
}

inline bool Supported(const D3DSURFACE_DESC& desc, const Target& target) noexcept {
  return desc.Format == INTZ && desc.Type == D3DRTYPE_SURFACE && desc.Pool == D3DPOOL_DEFAULT
      && desc.Usage == D3DUSAGE_DEPTHSTENCIL && desc.MultiSampleType == D3DMULTISAMPLE_NONE
      && !desc.MultiSampleQuality && desc.Width == target.width && desc.Height == target.height;
}

template <class Device>
bool FullScissor(Device* native, const Target& target) noexcept {
  RECT area{};
  return SUCCEEDED(native->GetScissorRect(&area)) && !area.left && !area.top
      && area.right == static_cast<LONG>(target.width) && area.bottom == static_cast<LONG>(target.height);
}

// StateBlock::Apply can change depth state and viewport without a public
// bind event. Read the effective state only for draws after a matching clear.
template <class Device>
DrawEvidence ObserveWrite(Device* native, const Target& target) noexcept {
  DWORD test = 0, write = 0, compare = 0, scissor = 0;
  D3DVIEWPORT9 view{};
  if (FAILED(native->GetRenderState(D3DRS_ZENABLE, &test))
      || FAILED(native->GetRenderState(D3DRS_ZWRITEENABLE, &write))) return {Write::UNKNOWN, Cause::STATE};
  if (!write) return {Write::NONE, Cause::MASK_OFF};
  if (test == D3DZB_FALSE) return {Write::NONE, Cause::TEST_OFF};
  if (test != D3DZB_TRUE || write != TRUE) return {Write::UNKNOWN, Cause::Z_MODE};
  if (FAILED(native->GetRenderState(D3DRS_ZFUNC, &compare))) return {Write::UNKNOWN, Cause::STATE};
  if (FAILED(native->GetViewport(&view)) || !Full(view, target)) return {Write::UNKNOWN, Cause::VIEWPORT};
  if (FAILED(native->GetRenderState(D3DRS_SCISSORTESTENABLE, &scissor))
      || (scissor && !FullScissor(native, target))) return {Write::UNKNOWN, Cause::SCISSOR};
  switch (compare) {
    case D3DCMP_LESS:
    case D3DCMP_LESSEQUAL: return {Write::FORWARD};
    case D3DCMP_GREATER:
    case D3DCMP_GREATEREQUAL: return {Write::REVERSED};
    default: return {Write::UNKNOWN, Cause::COMPARE};
  }
}

// PURE devices expose GetViewport and surface interfaces, but not
// GetRenderState. A full clear establishes the direction. State changes
// observed this interval can veto a draw, never certify effective state:
// StateBlock::Apply does not go through SetRenderState.
struct PureState {
  std::optional<uint32_t> test, write;
  std::optional<api::compare_op> compare;
  bool scissor = false;

  DrawEvidence Observe(IDirect3DDevice9* native, const Target& target, bool reversed) const noexcept {
    if (test == D3DZB_FALSE) return {Write::NONE, Cause::TEST_OFF};
    if (write == 0u) return {Write::NONE, Cause::MASK_OFF};
    if (compare == api::compare_op::never || compare == api::compare_op::equal) return {Write::NONE, Cause::TEST_REJECT};
    if ((test && *test != D3DZB_TRUE) || (write && *write != TRUE)) return {Write::UNKNOWN, Cause::Z_MODE};
    if (compare) {
      const bool forward = *compare == api::compare_op::less || *compare == api::compare_op::less_equal;
      const bool reverse = *compare == api::compare_op::greater || *compare == api::compare_op::greater_equal;
      if (reversed ? !reverse : !forward) {
        return {Write::UNKNOWN, forward || reverse ? Cause::DIRECTION : Cause::COMPARE};
      }
    }
    D3DVIEWPORT9 view{};
    if (FAILED(native->GetViewport(&view)) || !Full(view, target)) return {Write::UNKNOWN, Cause::VIEWPORT};
    if (scissor && !FullScissor(native, target)) return {Write::UNKNOWN, Cause::SCISSOR};
    return {Write::ATTACHED_DRAW};
  }
};

inline bool SameObject(IUnknown* left, IUnknown* right) noexcept {
  if (!left || !right) return false;
  if (left == right) return true;
  ComPtr<IUnknown> a, b;
  return SUCCEEDED(left->QueryInterface(IID_PPV_ARGS(&a))) && SUCCEEDED(right->QueryInterface(IID_PPV_ARGS(&b)))
      && a && a.Get() == b.Get();
}

enum class BoundStage : uint8_t {
  NONE, DEPTH_GET, DEPTH_VIEW, DEPTH_DESC, DEPTH_UNSUPPORTED,
  COLOR_GET, COLOR_NOT_BACKBUFFER, COLOR_DESC, COLOR_UNSUPPORTED,
  CONTAINER, LEVELS, LEVEL_ZERO, DEVICE, CAPS, EXTRA_RT, MATCHED, COUNT
};

#if defined(NR_NEXUS_DEV_CONTROL)
// These are first-failing native conditions, counted per clear attempt, not
// per source frame. Descriptors are only the ones the selector already read.
struct BoundProbe {
  BoundStage stage = BoundStage::NONE;
  HRESULT hr = S_OK;
  UINT width = 0, height = 0;
  bool depth_known = false, color_known = false;
  D3DSURFACE_DESC depth{}, color{};
  DWORD detail = 0;
};

inline constexpr std::array CAUSE_NAMES = {"unknown", "state_query", "z_mode", "compare", "direction", "viewport",
        "scissor", "thread", "other_color", "rebind", "clear", "clear_bind", "copy", "retired", "busy",
        "device", "no_draw", "other_depth", "stream", "test_off", "mask_off", "test_reject"};
static_assert(CAUSE_NAMES.size() == static_cast<size_t>(Cause::COUNT));

struct BoundReport {
  struct Segment {
    uint64_t vertices = 0;
    uint32_t count = 0, draws = 0, conflicts = 0, empty = 0, attempts = 0, captured = 0;
    Cause first = Cause::NONE;
  };
  std::array<Segment, 8> segments{};  // Last bucket also counts later passes. Logging only.

  void Close(const auto& frame, bool attempted, bool captured) noexcept {
    auto& segment = segments[(std::min<size_t>)(frame.segment, segments.size()) - 1];
    ++segment.count;
    segment.vertices += frame.geometry;
    segment.draws += frame.draws;
    segment.attempts += attempted;
    segment.captured += captured;
    if (frame.contaminated || frame.invalid) {
      ++segment.conflicts;
      if (segment.first == Cause::NONE) segment.first = frame.conflict.cause;
    } else if (!frame.HasDraw()) {
      ++segment.empty;
      if (segment.first == Cause::NONE) {
        segment.first = frame.skipped.cause == Cause::NONE ? Cause::NO_DRAW : frame.skipped.cause;
      }
    }
  }

  struct Bucket {
    uint32_t count = 0;
    BoundProbe sample;
  };
  std::array<Bucket, static_cast<size_t>(BoundStage::COUNT)> stages{};
  uint64_t since = 0, first = 0, last = 0;

  void Add(const BoundProbe& probe, uint64_t ticket, uint64_t now) noexcept {
    if (probe.stage == BoundStage::NONE) return;
    if (!since) {
      since = now;
      first = ticket;
    }
    last = ticket;
    auto& bucket = stages[static_cast<size_t>(probe.stage)];
    if (!bucket.count++) bucket.sample = probe;
  }

  void Report() const noexcept {
    for (size_t i = 0; i < segments.size(); ++i) {
      const auto& segment = segments[i];
      if (!segment.count) continue;
      char text[384];
      std::snprintf(text, sizeof(text),
          "NR-BRIDGE depth9_segment evidence=before_clear first_ticket=%llu last_ticket=%llu "
          "segment=%zu overflow_bucket=%u count=%u draws=%u vertices=%llu conflicts=%u empty=%u "
          "first_rejection=%s attempts=%u captured=%u",
          first, last, i + 1, static_cast<unsigned>(i + 1 == segments.size()), segment.count, segment.draws,
          segment.vertices, segment.conflicts, segment.empty,
          segment.first == Cause::NONE ? "none" : CAUSE_NAMES[static_cast<size_t>(segment.first)],
          segment.attempts, segment.captured);
      reshade::log::message(reshade::log::level::info, text);
    }
    constexpr std::array names = {"none", "depth_get", "depth_view", "depth_desc", "depth_unsupported",
        "color_get", "color_not_backbuffer", "color_desc", "color_unsupported", "container",
        "levels", "level_zero", "device", "caps", "extra_rt", "matched"};
    static_assert(names.size() == static_cast<size_t>(BoundStage::COUNT));
    for (size_t i = 1; i != stages.size(); ++i) {
      const auto& bucket = stages[i];
      if (!bucket.count) continue;
      const auto& probe = bucket.sample;
      const auto& depth = probe.depth;
      const auto& color = probe.color;
      char text[480];
      std::snprintf(text, sizeof(text),
          "NR-BRIDGE depth9_bound evidence=clear_attempts first_ticket=%llu last_ticket=%llu stage=%s count=%u "
          "hr=%08lx target=%ux%u depth_known=%u depth_format=%08x depth_size=%ux%u depth_type=%u "
          "depth_pool=%u depth_usage=%08lx depth_samples=%u depth_quality=%lu "
          "color_known=%u color_format=%08x color_size=%ux%u color_samples=%u color_quality=%lu detail=%lu",
          first, last, names[i], bucket.count, static_cast<unsigned long>(probe.hr), probe.width, probe.height,
          static_cast<unsigned>(probe.depth_known), static_cast<unsigned>(depth.Format), depth.Width, depth.Height,
          static_cast<unsigned>(depth.Type), static_cast<unsigned>(depth.Pool), depth.Usage,
          static_cast<unsigned>(depth.MultiSampleType), depth.MultiSampleQuality,
          static_cast<unsigned>(probe.color_known), static_cast<unsigned>(color.Format), color.Width, color.Height,
          static_cast<unsigned>(color.MultiSampleType), color.MultiSampleQuality, probe.detail);
      reshade::log::message(reshade::log::level::info, text);
    }
  }
};

// A game's D24S8 request can be backed by an INTZ texture. Sample only the
// native surface still bound at Present, independent of any earlier draw.
inline void ReportDevice(IDirect3DDevice9* native, uint64_t ticket, HRESULT query, HRESULT creation, DWORD flags) noexcept {
  ComPtr<IDirect3DSurface9> surface;
  ComPtr<IDirect3DTexture9> texture;
  D3DSURFACE_DESC desc{};
  const HRESULT bound = native ? native->GetDepthStencilSurface(&surface) : E_POINTER;
  const HRESULT description = SUCCEEDED(bound) && surface ? surface->GetDesc(&desc) : E_PENDING;
  const HRESULT container = SUCCEEDED(bound) && surface ? surface->GetContainer(IID_PPV_ARGS(&texture)) : E_PENDING;
  char text[448]{};
  std::snprintf(text, sizeof(text),
      "NR-BRIDGE depth9_device evidence=%s ticket=%llu ex_hr=%08lx creation_hr=%08lx "
      "flags=%08lx pure=%u dsv_hr=%08lx desc_hr=%08lx depth_format=%08x depth_size=%ux%u depth_samples=%u "
      "texture_hr=%08lx texture_levels=%u",
      SUCCEEDED(creation) ? "pure_present" : "unsupported_present", ticket,
      static_cast<unsigned long>(query), static_cast<unsigned long>(creation), flags,
      static_cast<unsigned>(SUCCEEDED(creation) && (flags & D3DCREATE_PUREDEVICE)),
      static_cast<unsigned long>(bound), static_cast<unsigned long>(description), static_cast<unsigned>(desc.Format),
      desc.Width, desc.Height, static_cast<unsigned>(desc.MultiSampleType), static_cast<unsigned long>(container),
      SUCCEEDED(container) && texture ? texture->GetLevelCount() : 0u);
  reshade::log::message(reshade::log::level::info, text);
}
#endif

// The public DSV is a surface, not a texture. Reacquire the bound surface
// from the original device, never dereference a saved event handle.
inline ComPtr<IDirect3DTexture9> Bound(IDirect3DDevice9* native, Target target, uint64_t view,
                                        uint64_t selected = 0
#if defined(NR_NEXUS_DEV_CONTROL)
                                        , BoundProbe* probe = nullptr
#endif
                                        ) noexcept {
  const auto reject = [&](BoundStage stage, HRESULT hr = S_OK) {
#if defined(NR_NEXUS_DEV_CONTROL)
    if (probe) {
      probe->stage = stage;
      probe->hr = hr;
    }
#else
    (void)stage;
    (void)hr;
#endif
    return ComPtr<IDirect3DTexture9>{};
  };
  ComPtr<IDirect3DSurface9> depth, color, level;
  ComPtr<IDirect3DTexture9> texture;
  ComPtr<IDirect3DDevice9> owner;
  D3DSURFACE_DESC desc{};
#if defined(NR_NEXUS_DEV_CONTROL)
  if (probe) {
    *probe = {.width = target.width, .height = target.height};
  }
#endif
  if (!view) return reject(BoundStage::DEPTH_VIEW);
  HRESULT hr = native->GetDepthStencilSurface(&depth);
  if (FAILED(hr) || !depth) return reject(BoundStage::DEPTH_GET, hr);
  if (reinterpret_cast<uintptr_t>(depth.Get()) != view) return reject(BoundStage::DEPTH_VIEW);
  hr = depth->GetDesc(&desc);
  if (FAILED(hr)) return reject(BoundStage::DEPTH_DESC, hr);
#if defined(NR_NEXUS_DEV_CONTROL)
  if (probe) {
    probe->depth_known = true;
    probe->depth = desc;
  }
#endif
  if (!Supported(desc, target)) return reject(BoundStage::DEPTH_UNSUPPORTED);
  // Match the output at initial discovery. Games can subsequently render
  // the same scene depth into several color targets before compositing.
  if (!selected) {
    hr = native->GetRenderTarget(0, &color);
    if (FAILED(hr) || !color) return reject(BoundStage::COLOR_GET, hr);
    if (reinterpret_cast<uintptr_t>(color.Get()) != target.color) return reject(BoundStage::COLOR_NOT_BACKBUFFER);
    hr = color->GetDesc(&desc);
    if (FAILED(hr)) return reject(BoundStage::COLOR_DESC, hr);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (probe) {
      probe->color_known = true;
      probe->color = desc;
    }
#endif
    if (desc.Width != target.width || desc.Height != target.height
        || desc.MultiSampleType != D3DMULTISAMPLE_NONE || desc.MultiSampleQuality)
      return reject(BoundStage::COLOR_UNSUPPORTED);
  }
  hr = depth->GetContainer(IID_PPV_ARGS(&texture));
  if (FAILED(hr) || !texture) return reject(BoundStage::CONTAINER, hr);
  if (const auto levels = texture->GetLevelCount(); levels != 1) {
#if defined(NR_NEXUS_DEV_CONTROL)
    if (probe) { probe->detail = levels; }
#endif
    return reject(BoundStage::LEVELS);
  }
  hr = texture->GetSurfaceLevel(0, &level);
  if (FAILED(hr) || !SameObject(level.Get(), depth.Get())) return reject(BoundStage::LEVEL_ZERO, hr);
  hr = texture->GetDevice(&owner);
  if (FAILED(hr) || !SameObject(owner.Get(), native)) return reject(BoundStage::DEVICE, hr);
  if (selected) {
    if (reinterpret_cast<uintptr_t>(texture.Get()) != selected) return reject(BoundStage::DEPTH_VIEW);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (probe) probe->stage = BoundStage::MATCHED;
#endif
    return texture;
  }
  D3DCAPS9 caps{};
  hr = native->GetDeviceCaps(&caps);
  if (FAILED(hr) || !caps.NumSimultaneousRTs || caps.NumSimultaneousRTs > 4) {
#if defined(NR_NEXUS_DEV_CONTROL)
    if (probe) { probe->detail = caps.NumSimultaneousRTs; }
#endif
    return reject(BoundStage::CAPS, hr);
  }
  for (DWORD index = 1; index < caps.NumSimultaneousRTs; ++index) {
    ComPtr<IDirect3DSurface9> extra;
    hr = native->GetRenderTarget(index, &extra);
    if (hr != D3DERR_NOTFOUND || extra) {
#if defined(NR_NEXUS_DEV_CONTROL)
      if (probe) { probe->detail = index; }
#endif
      return reject(BoundStage::EXTRA_RT, hr);
    }
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  if (probe) { probe->stage = BoundStage::MATCHED; }
#endif
  return texture;
}

struct CameraSample {
  SceneCamera camera;
  uint32_t vertices = 0;
};

struct FrameCameras {
  std::array<CameraSample, 6> samples{};
  uint32_t count = 0;

  std::optional<SceneCamera> Main() const noexcept {
    const auto same_matrix = [](const auto& a, const auto& b) {
      for (size_t i = 0; i < a.size(); ++i) {
        if (std::abs(a[i] - b[i]) > 1.e-6f * (1.f + std::abs(a[i]))) return false;
      }
      return true;
    };
    uint64_t total = 0;
    for (uint32_t i = 0; i < count; ++i) total += samples[i].vertices;
    for (uint32_t i = 0; i < count; ++i) {
      const auto& candidate = samples[i].camera;
      uint64_t support = 0;
      for (uint32_t j = 0; j < count; ++j) {
        const auto& other = samples[j].camera;
        if (same_matrix(candidate.view, other.view) && same_matrix(candidate.projection, other.projection)) {
          support += samples[j].vertices;
        }
      }
      if (support > total - support) return candidate;
    }
    return {};
  }
};

struct Frame {
  Target target;
  uint64_t view = 0;
  uint64_t texture = 0;
  DWORD thread = 0;
  bool reversed = false;
  bool written = false, attached_draw = false;
  bool invalid = false, contaminated = false;
  bool other_depth = false, other_color = false, recheck = false;
  uint32_t segment = 0;
  uint64_t geometry = 0;
  PureState states;
  uint32_t camera_draws = 0, largest_camera_sample = 0, extra_camera_samples = 0;
#if defined(NR_NEXUS_DEV_CONTROL)
  bool clear_seen = false;
  uint32_t draws = 0;
  Failure conflict, skipped;

  void Remember(Failure& first, Cause cause) const noexcept {
    if (first.cause == Cause::NONE) {
      first = {cause, HasDraw(), other_color, target.pure && (!states.test || !states.write || !states.compare)};
    }
  }
#endif

  void Contaminate([[maybe_unused]] Cause cause) noexcept {
#if defined(NR_NEXUS_DEV_CONTROL)
    Remember(conflict, cause);
#endif
    contaminated = true;
  }
  void Invalidate([[maybe_unused]] Cause cause) noexcept {
#if defined(NR_NEXUS_DEV_CONTROL)
    Remember(conflict, cause);
#endif
    invalid = true;
  }

  void Clear(uint64_t surface, uint64_t resource, float depth, bool full) noexcept {
    if (!full || !surface || !resource || (depth != 0.f && depth != 1.f)) {
      if (view && view != surface) Bind(0, surface);
      else Contaminate(Cause::CLEAR);
      return;
    }
    if (view && thread != GetCurrentThreadId()) {
      Invalidate(Cause::THREAD);
      return;
    }
    // A new full clear replaces the depth contents, including any earlier
    // incompatible writes. Thread/lifetime failures remain frame-wide.
    ++segment;
    geometry = 0;
#if defined(NR_NEXUS_DEV_CONTROL)
    conflict = skipped = {};
    draws = 0;
#endif
    camera_draws = largest_camera_sample = extra_camera_samples = 0;
    written = attached_draw = contaminated = false;
    other_depth = other_color = recheck = false;
    view = surface;
    texture = resource;
    // DX9 callbacks announce writes before the native command. Without a
    // proven handoff between render threads, only one thread can attest
    // that its depth writes are ordered before this Present.
    thread = GetCurrentThreadId();
    reversed = depth == 0.f;
  }
  void Draw(DrawEvidence draw, uint64_t count) noexcept {
    if (!view || other_depth) return;
    if (draw.state == Write::NONE) {
#if defined(NR_NEXUS_DEV_CONTROL)
      Remember(skipped, draw.detail);
#endif
      return;
    }
    if (thread != GetCurrentThreadId()) Invalidate(Cause::THREAD);
    else if (draw.state == Write::ATTACHED_DRAW) attached_draw = true;
    else if (draw.state != (reversed ? Write::REVERSED : Write::FORWARD)) {
      Contaminate(draw.state == Write::UNKNOWN ? draw.detail : Cause::DIRECTION);
    } else written = true;
    if (!invalid && !contaminated) {
      geometry += count;
#if defined(NR_NEXUS_DEV_CONTROL)
      ++draws;
#endif
    }
  }
  bool ProbeCamera(uint32_t vertices) noexcept {
    ++camera_draws;
    // Sample early and across the scene. Reserve two extra samples for
    // unusually large later draws, with no shader or matrix reads otherwise.
    const bool scheduled = camera_draws == 1 || camera_draws == 8 || camera_draws == 64 || camera_draws == 512;
    if (!scheduled) {
      if (extra_camera_samples == 2 || vertices / 2 <= largest_camera_sample) return false;
      ++extra_camera_samples;
    }
    largest_camera_sample = std::max(largest_camera_sample, vertices);
    return true;
  }
  void Bind(uint64_t rt, uint64_t ds) noexcept {
    if (!view) return;
    other_depth = ds != view;
    other_color = rt != target.color;
    recheck |= other_depth || other_color;
  }
  bool HasDraw() const noexcept { return target.pure ? attached_draw : written; }

  bool Ready(const Target& next) const noexcept {
    return SameTarget(next) && !contaminated && HasDraw() && view && texture && thread == GetCurrentThreadId();
  }
  bool SameTarget(const Target& next) const noexcept {
    return !invalid && target.pure == next.pure
        && target.color && target.color == next.color
        && target.width == next.width && target.height == next.height;
  }
};

// The previous interval predicts only when to preserve depth. Resources,
// direction, camera samples and delivery tickets always come from this one.
struct ClearPoint {
  uint64_t texture = 0;
  uint32_t segment = 0;
  uint64_t vertices = 0;
};

struct BeforeClear {
  api::swapchain* chain = nullptr;
  Capture save = nullptr;
  uint64_t ticket = 0;
  bool closing = false, captured = false;
};

struct Saved {
  uint64_t ticket = 0, texture = 0, vertices = 0;
  bool reversed = false;
  std::optional<SceneCamera> camera;
};

inline Capture capture = nullptr;

struct Owner {
  api::command_queue* queue = nullptr;
  api::command_list* list = nullptr;
  std::unordered_set<api::swapchain*> chains;
  Frame frame;
  FrameCameras cameras;
  ClearPoint plan, best;
  Saved saved;
#if defined(NR_NEXUS_DEV_CONTROL)
  BoundReport bound_report;
  // Keep the device sample throttle across unarmed Finish calls.
  ULONGLONG next_device_probe = 0;
#endif
  Target next;
  uint64_t ticket = 0;
  uint64_t texture = 0;
  uint64_t generation = 0;
  bool active = false;
  bool reading = false;
  bool stream = false;

  bool Single(api::swapchain* chain) const noexcept { return chains.size() == 1 && chains.contains(chain); }
  void Stop() noexcept {
    ticket = texture = generation = 0;
    plan = best = {};
    saved = {};
    frame = {};
    cameras = {};
#if defined(NR_NEXUS_DEV_CONTROL)
    bound_report = {};
#endif
    next = {};
    active = reading = stream = false;
  }
  void Seal(uint64_t serial) noexcept {
    if (!active || reading) {
      frame = {};
      best = {};
      saved = {};
    }
    active = reading = false;
    next = {};
    ticket = serial;
  }
  void Finish() noexcept {
    if (!next.color) {
      Stop();
      return;
    }
    // Favor the later interval on ties. Leave a viable final segment in
    // place when it would win anyway, avoiding a redundant copy next frame.
    const auto final_vertices = frame.Ready(next) ? frame.geometry : 0;
    plan = frame.SameTarget(next) && best.vertices > final_vertices ? best : ClearPoint{};
    best = {};
    saved = {};
    frame = {next};
    cameras = {};
    next = {};
    active = true;
  }
  void Retire(uint64_t handle) noexcept {
    if (!handle) return;
    if (frame.texture == handle || frame.view == handle || frame.target.color == handle || reading) {
      frame.Invalidate(Cause::RETIRED);
    }
    if (texture == handle || frame.view == handle) texture = generation = 0;
    if (plan.texture == handle) plan = {};
    if (best.texture == handle) best = {};
    if (saved.texture == handle) saved = {};
    if (next.color == handle) next = {};
  }
};

inline std::mutex mutex;
inline std::unordered_map<api::device*, Owner> devices;
inline std::atomic<bool> recording = false, pure_recording = false;
inline uint64_t serial = 0;

inline uint64_t Next() noexcept {
  if (!++serial) ++serial;
  return serial;
}

inline void Refresh() noexcept {
  bool active = false, pure = false;
  for (const auto& [device, owner] : devices) {
    active |= owner.active;
    pure |= owner.active && owner.frame.target.pure;
  }
  recording.store(active, std::memory_order_release);
  pure_recording.store(pure, std::memory_order_release);
}

template <class Callback>
void With(api::device* device, Callback callback) noexcept {
  std::lock_guard lock(mutex);
  const auto it = devices.find(device);
  if (it != devices.end()) callback(it->second);
}

inline void Init(api::command_queue* queue) noexcept {
  auto* device = queue->get_device();
  if (device->get_api() != api::device_api::d3d9) return;
  auto* list = queue->get_immediate_command_list();
  std::lock_guard lock(mutex);
  devices.erase(device);
  try {
    auto& owner = devices[device];
    owner.queue = queue;
    owner.list = list;
  } catch (...) {
    // No owner means no observation or candidate for this device.
  }
  Refresh();
}

inline void Destroy(api::command_queue* queue) noexcept {
  auto* device = queue->get_device();
  std::lock_guard lock(mutex);
  auto it = devices.find(device);
  if (it != devices.end() && it->second.queue == queue) devices.erase(it);
  Refresh();
}

inline void InitChain(api::swapchain* chain, bool) noexcept {
  With(chain->get_device(), [&](Owner& owner) {
    owner.Stop();
    try {
      owner.chains.insert(chain);
    } catch (...) {
      owner.queue = nullptr;  // The complete set is no longer knowable.
    }
    Refresh();
  });
}

inline void DestroyChain(api::swapchain* chain, bool) noexcept {
  With(chain->get_device(), [&](Owner& owner) {
    owner.Stop();
    owner.chains.erase(chain);
    Refresh();
  });
}

inline void DestroyView(api::device* device, api::resource_view view) noexcept {
  if (device->get_api() != api::device_api::d3d9) return;
  With(device, [&](Owner& owner) { owner.Retire(view.handle); });
}
inline void DestroyResource(api::device* device, api::resource resource) noexcept {
  if (device->get_api() != api::device_api::d3d9) return;
  With(device, [&](Owner& owner) { owner.Retire(resource.handle); });
}

template <class Callback>
void Observe(api::command_list* list, Callback callback) noexcept {
  if (!recording.load(std::memory_order_acquire)) return;
  With(list->get_device(), [&](Owner& owner) {
    if (owner.active && owner.list == list) {
      if (owner.reading) owner.frame.Invalidate(Cause::BUSY);
      else callback(owner);
    }
  });
}

inline void States(api::command_list* list, uint32_t count, const api::dynamic_state* states,
                   const uint32_t* values) noexcept {
  if (!pure_recording.load(std::memory_order_acquire)) return;
  using State = api::dynamic_state;
  uint32_t first = 0;
  while (first < count && states[first] != State::depth_enable && states[first] != State::depth_write_mask
         && states[first] != State::depth_func && states[first] != State::scissor_enable) ++first;
  if (first == count) return;
  With(list->get_device(), [&](Owner& owner) {
    auto& frame = owner.frame;
    if (!owner.active || owner.list != list || !frame.target.pure || frame.invalid) return;
    if (owner.reading || (frame.view && frame.thread != GetCurrentThreadId())) {
      frame.Invalidate(owner.reading ? Cause::BUSY : Cause::THREAD);
      return;
    }
    for (uint32_t i = first; i < count; ++i) {
      switch (states[i]) {
        case State::depth_enable: frame.states.test = values[i]; break;
        case State::depth_write_mask: frame.states.write = values[i]; break;
        case State::depth_func: frame.states.compare = static_cast<api::compare_op>(values[i]); break;
        case State::scissor_enable: frame.states.scissor = values[i] != 0; break;
        default: break;
      }
    }
  });
}

inline void Bind(api::command_list* list, uint32_t count, const api::resource_view* targets,
                 api::resource_view view) noexcept {
  Observe(list, [&](Owner& owner) { owner.frame.Bind(count == 1 && targets ? targets->handle : 0, view.handle); });
}

inline void Stream(api::command_list* list, uint32_t, uint32_t count, const api::resource* buffers, const uint64_t*,
                   const uint64_t*, const api::resource*, const uint64_t*) noexcept {
  // D3D9 ProcessVertices is also reported as a draw, but never rasterizes.
  Observe(list, [&](Owner& owner) { owner.stream = count && buffers && buffers->handle; });
}

// No COM call, lock acquisition by another subsystem, or object release is
// allowed under the registry lock. An overlapping mutation spoils this frame.
template <class Read>
void Sample(api::command_list* list, BeforeClear* clear, Read read
#if defined(NR_NEXUS_DEV_CONTROL)
            , const BoundProbe* probe = nullptr
#endif
            ) noexcept {
  if (!recording.load(std::memory_order_acquire)) return;
  auto* device = list->get_device();
  uint64_t ticket = 0;
  Frame frame;
  With(device, [&](Owner& owner) {
    if (!owner.active || owner.list != list || owner.frame.invalid) return;
    if (owner.reading) {
      owner.frame.Invalidate(Cause::BUSY);
      return;
    }
    if (!clear && (!owner.frame.view || owner.frame.other_depth || owner.frame.contaminated || owner.stream)) {
#if defined(NR_NEXUS_DEV_CONTROL)
      if (owner.frame.view && !owner.frame.contaminated) {
        owner.frame.Remember(owner.frame.skipped, owner.frame.other_depth ? Cause::OTHER_DEPTH : Cause::STREAM);
      }
#endif
      return;
    }
    ticket = owner.ticket;
    frame = owner.frame;
    if (clear && capture && owner.plan.texture && owner.plan.texture == frame.texture
        && owner.plan.segment == frame.segment && frame.Ready(frame.target)) {
      clear->chain = *owner.chains.begin();  // Only a single swapchain can arm this interval.
      clear->save = capture;
      clear->ticket = ticket;
    }
    owner.reading = true;
  });
  if (!ticket) return;
  std::optional<CameraSample> camera;
  auto* native = reinterpret_cast<IDirect3DDevice9*>(static_cast<uintptr_t>(device->get_native()));
  if (native) read(native, &frame, &camera);
  else frame.Invalidate(Cause::DEVICE);
  With(device, [&](Owner& owner) {
    if (owner.ticket != ticket || !owner.reading) return;
    owner.reading = false;
    if (!owner.frame.invalid) {
      if (clear && clear->closing) {
        const auto& prior = owner.frame;
#if defined(NR_NEXUS_DEV_CONTROL)
        owner.bound_report.Close(prior, clear->ticket != 0, clear->captured);
#endif
        if (clear->ticket) owner.plan = {};
        if (prior.Ready(prior.target) && prior.geometry >= owner.best.vertices) {
          owner.best = {prior.texture, prior.segment, prior.geometry};
        }
        if (clear->captured) {
          owner.saved = {ticket, prior.texture, prior.geometry, prior.reversed, owner.cameras.Main()};
        }
      }
      if (owner.frame.segment != frame.segment) owner.cameras = {};
      owner.frame = frame;
      if (camera && owner.cameras.count < owner.cameras.samples.size()) {
        owner.cameras.samples[owner.cameras.count++] = *camera;
      }
#if defined(NR_NEXUS_DEV_CONTROL)
      if (probe) {
        owner.bound_report.Add(*probe, ticket, GetTickCount64());
      }
#endif
    }
  });
}

inline bool Clear(api::command_list* list, api::resource_view view, const float* depth, const uint8_t*,
                  uint32_t count, const api::rect*) noexcept {
  if (!depth) return false;
#if defined(NR_NEXUS_DEV_CONTROL)
  BoundProbe probe;
#endif
  BeforeClear before;
  Sample(list, &before, [&](IDirect3DDevice9* native, Frame* frame, std::optional<CameraSample>*) {
#if defined(NR_NEXUS_DEV_CONTROL)
    frame->clear_seen = true;
#endif
    // The callback precedes the native clear. Even a partial clear from
    // another thread can reach this surface after our next full clear.
    if (frame->view && frame->view == view.handle && frame->thread != GetCurrentThreadId()) {
      frame->Invalidate(Cause::THREAD);
      return;
    }
    const auto selected = frame->view == view.handle ? frame->texture : 0;
    auto texture = Bound(native, frame->target, view.handle, selected
#if defined(NR_NEXUS_DEV_CONTROL)
                         , &probe
#endif
                         );
    if (!texture) {
      if (frame->view && frame->view == view.handle) frame->Contaminate(Cause::CLEAR_BIND);
      else frame->Bind(0, view.handle);
      return;
    }
    if (selected) {
      before.closing = true;
      if (before.ticket) {
        before.captured = before.save(before.chain, native, texture.Get(), frame->reversed, before.ticket);
      }
    }
    D3DVIEWPORT9 viewport{};
    const bool full = !count && SUCCEEDED(native->GetViewport(&viewport)) && Full(viewport, frame->target);
    frame->Clear(view.handle, reinterpret_cast<uintptr_t>(texture.Get()), *depth, full);
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  , &probe
#endif
  );
  return false;
}

inline bool Draw(api::command_list* list, uint32_t vertices, uint32_t instances, uint32_t, uint32_t) noexcept {
  if (vertices && instances) {
    const uint64_t total = static_cast<uint64_t>(vertices) * instances;
    Sample(list, nullptr, [vertices, total](IDirect3DDevice9* native, Frame* frame, std::optional<CameraSample>* camera) {
      if (frame->recheck) {
        if (!Bound(native, frame->target, frame->view, frame->texture)) {
          frame->Contaminate(Cause::REBIND);
          return;
        }
        frame->recheck = false;
      }
      if (frame->target.pure) {
        frame->Draw(frame->states.Observe(native, frame->target, frame->reversed), total);
        return;  // GetTransform also cannot supply a PURE camera.
      }
      const auto draw = ObserveWrite(native, frame->target);
      frame->Draw(draw, total);
      if (!frame->target.motion || frame->invalid || frame->contaminated || draw.state == Write::NONE
          || !frame->ProbeCamera(vertices)) return;

      ComPtr<IDirect3DVertexShader9> shader;
      if (FAILED(native->GetVertexShader(&shader)) || shader) return;
      DWORD fvf = 0;
      if (SUCCEEDED(native->GetFVF(&fvf)) && fvf) {
        switch (fvf & D3DFVF_POSITION_MASK) {
          case D3DFVF_XYZ:
          case D3DFVF_XYZB1:
          case D3DFVF_XYZB2:
          case D3DFVF_XYZB3:
          case D3DFVF_XYZB4:
          case D3DFVF_XYZB5: break;
          default: return;  // XYZRHW is already transformed.
        }
      } else {
        ComPtr<IDirect3DVertexDeclaration9> declaration;
        std::array<D3DVERTEXELEMENT9, MAXD3DDECLLENGTH + 1> elements{};
        UINT count = static_cast<UINT>(elements.size());
        if (FAILED(native->GetVertexDeclaration(&declaration)) || !declaration
            || FAILED(declaration->GetDeclaration(elements.data(), &count))
            || count == 0 || count > elements.size() || elements[count - 1].Stream != 0xff) return;
        bool object_position = false;
        for (UINT i = 0; i + 1 < count; ++i) {
          const auto& element = elements[i];
          if (element.Usage == D3DDECLUSAGE_POSITIONT) return;
          object_position |= element.Usage == D3DDECLUSAGE_POSITION && element.UsageIndex == 0
              && element.Type == D3DDECLTYPE_FLOAT3 && element.Method == D3DDECLMETHOD_DEFAULT;
        }
        if (!object_position) return;
      }

      D3DMATRIX view{}, projection{};
      if (FAILED(native->GetTransform(D3DTS_VIEW, &view))
          || FAILED(native->GetTransform(D3DTS_PROJECTION, &projection))) return;
      // A perspective scene camera has depth that changes with clip W.
      // The sign of P43 is the near-one convention of the original depth.
      if (view._14 != 0.f || view._24 != 0.f || view._34 != 0.f || view._44 != 1.f
          || projection._34 == 0.f || projection._44 != 0.f || projection._43 == 0.f
          || (projection._43 > 0.f) != frame->reversed
          || projection._11 == 0.f || projection._22 == 0.f) return;
      CameraSample measured{.vertices = vertices};
      static_assert(sizeof(view) == sizeof(measured.camera.view));
      std::memcpy(measured.camera.view.data(), &view, sizeof(view));
      std::memcpy(measured.camera.projection.data(), &projection, sizeof(projection));
      const auto finite = [](float value) { return std::isfinite(value); };
      if (std::ranges::all_of(measured.camera.view, finite)
          && std::ranges::all_of(measured.camera.projection, finite)) {
        *camera = measured;
      }
    });
  }
  return false;
}

inline bool Indexed(api::command_list* list, uint32_t vertices, uint32_t instances, uint32_t first, int32_t,
                    uint32_t base) noexcept {
  return Draw(list, vertices, instances, first, base);
}

inline bool Copy(api::command_list* list, api::resource, api::resource dest) noexcept {
  Observe(list, [&](Owner& owner) {
    if (dest.handle && (dest.handle == owner.frame.texture || dest.handle == owner.frame.view)) {
      if (owner.frame.thread != GetCurrentThreadId()) owner.frame.Invalidate(Cause::THREAD);
      else owner.frame.Contaminate(Cause::COPY);
    }
  });
  return false;
}

inline bool Region(api::command_list* list, api::resource source, uint32_t, const api::subresource_box*,
                   api::resource dest, uint32_t, const api::subresource_box*, api::filter_mode) noexcept {
  return Copy(list, source, dest);
}
inline bool Resolve(api::command_list* list, api::resource source, uint32_t, const api::subresource_box*,
                    api::resource dest, uint32_t, uint32_t, uint32_t, uint32_t, api::format) noexcept {
  return Copy(list, source, dest);
}

inline void Finish(api::command_queue* queue, api::swapchain* chain) noexcept {
  With(queue->get_device(), [&](Owner& owner) {
    if (owner.queue != queue) return;
    if (owner.Single(chain)) owner.Finish();
    else owner.Stop();
    Refresh();
  });
}
}  // namespace internal

#if defined(NR_NEXUS_DEV_CONTROL)
// One first rejection for each conflicting or unwritten depth request.
// A PURE state that was not observed is context, never itself a rejection.
struct FailureReport {
  struct Bucket {
    uint32_t count = 0, previous_draw = 0, other_color = 0, pure_unset = 0;
    SelectionResult reason = SelectionResult::NO_SCOPE;
  };
  std::array<Bucket, static_cast<size_t>(internal::Cause::COUNT)> buckets{};

  void Add(SelectionResult reason, const internal::Failure& failure) noexcept {
    if (reason != SelectionResult::CONFLICT && reason != SelectionResult::NO_WRITE) return;
    auto& bucket = buckets[static_cast<size_t>(failure.cause)];
    bucket.reason = reason;
    ++bucket.count;
    bucket.previous_draw += failure.previous_draw;
    bucket.other_color += failure.other_color;
    bucket.pure_unset += failure.pure_unset;
  }

  void Report(uint64_t generation, uint64_t first, uint64_t last) const noexcept {
    for (size_t i = 0; i != buckets.size(); ++i) {
      const auto& bucket = buckets[i];
      if (!bucket.count) continue;
      char text[320];
      std::snprintf(text, sizeof(text),
          "NR-BRIDGE depth9_cause evidence=cpu_events generation=%llu first=%llu last=%llu "
          "reason=%s cause=%s count=%u previous_draw=%u other_color=%u pure_unset=%u",
          generation, first, last, bucket.reason == SelectionResult::CONFLICT ? "conflict" : "no_write",
          internal::CAUSE_NAMES[i], bucket.count, bucket.previous_draw, bucket.other_color, bucket.pure_unset);
      reshade::log::message(reshade::log::level::info, text);
    }
  }
};
#endif

// Begin at the top of the source Present callback, before any try-lock or
// early return. Only a demanded, selected source can arm a new interval.
// Recording resumes at finish_present, after other add-ons have rendered.
class PresentScope {
  api::device* device_ = nullptr;
  api::swapchain* chain_ = nullptr;
  uint64_t ticket_ = 0;
#if defined(NR_NEXUS_DEV_CONTROL)
  SelectionResult selection_ = SelectionResult::NO_SCOPE;
  internal::Failure failure_;
#endif

 public:
#if defined(NR_NEXUS_DEV_CONTROL)
  SelectionResult Selection() const noexcept { return selection_; }
  void ReportFailure(FailureReport& report) const noexcept { report.Add(selection_, failure_); }
#endif
  PresentScope() = default;
  PresentScope(const PresentScope&) = delete;
  PresentScope& operator=(const PresentScope&) = delete;

  void Begin(api::command_queue* queue, api::swapchain* chain) noexcept {
    if (device_ || !enabled || !queue || !chain || queue->get_device() != chain->get_device()) return;
    auto* device = queue->get_device();
    if (device->get_api() != api::device_api::d3d9) return;
    internal::With(device, [&](internal::Owner& owner) {
      if (owner.queue == queue && owner.Single(chain)) {
        device_ = device;
        chain_ = chain;
        ticket_ = internal::Next();
        owner.Seal(ticket_);
      } else {
        owner.Stop();
      }
      internal::Refresh();
    });
  }

  Candidate GetCandidate(UINT width, UINT height, bool motion = false) noexcept {
    const auto reject = [&](SelectionResult reason) -> Candidate {
#if defined(NR_NEXUS_DEV_CONTROL)
      selection_ = reason;
#else
      (void)reason;
#endif
      return {};
    };
    const auto ticket = std::exchange(ticket_, 0);
    if (!ticket || !width || !height) return reject(SelectionResult::NO_SCOPE);
    auto* native = reinterpret_cast<IDirect3DDevice9*>(static_cast<uintptr_t>(device_->get_native()));
    ComPtr<IDirect3DDevice9Ex> ex;
    D3DDEVICE_CREATION_PARAMETERS params{};
    const HRESULT query = native ? native->QueryInterface(IID_PPV_ARGS(&ex)) : E_POINTER;
    const HRESULT creation = SUCCEEDED(query) && ex ? native->GetCreationParameters(&params) : E_PENDING;
    const bool pure = (params.BehaviorFlags & D3DCREATE_PUREDEVICE) != 0;
#if defined(NR_NEXUS_DEV_CONTROL)
    if (FAILED(creation) || pure) {
      bool sample = false;
      const auto sampled_at = GetTickCount64();
      internal::With(device_, [&](internal::Owner& owner) {
        if (owner.ticket == ticket && sampled_at >= owner.next_device_probe) {
          owner.next_device_probe = sampled_at + 1000;
          sample = true;
        }
      });
      if (sample) internal::ReportDevice(native, ticket, query, creation, params.BehaviorFlags);
    }
#endif
    if (FAILED(creation)) return reject(SelectionResult::UNSUPPORTED_DEVICE);
    const internal::Target next{chain_->get_current_back_buffer().handle, width, height, motion, pure};
    if (!next.color) return reject(SelectionResult::SOURCE_CHANGED);
    internal::Frame frame;
    internal::Saved saved;
#if defined(NR_NEXUS_DEV_CONTROL)
    std::optional<internal::BoundReport> report;
    const auto now = GetTickCount64();
#endif
    internal::With(device_, [&](internal::Owner& owner) {
      if (owner.ticket != ticket || !owner.Single(chain_)) return;
      owner.next = next;
      frame = owner.frame;
      if (frame.SameTarget(next)) saved = owner.saved;
#if defined(NR_NEXUS_DEV_CONTROL)
      if (owner.bound_report.since && now - owner.bound_report.since >= 1000) {
        report = std::exchange(owner.bound_report, {});
      }
#endif
    });
#if defined(NR_NEXUS_DEV_CONTROL)
    if (report) {
      report->Report();
    }
#endif
    const bool direct = frame.Ready(next);
    if (!direct && !saved.ticket) {
#if defined(NR_NEXUS_DEV_CONTROL)
      if (!frame.target.color) return reject(SelectionResult::UNARMED);
      if (frame.invalid || frame.contaminated) {
        failure_ = frame.conflict;
        return reject(SelectionResult::CONFLICT);
      }
      if (!frame.view) return reject(frame.clear_seen ? SelectionResult::UNMATCHED_CLEAR : SelectionResult::NO_CLEAR);
      if (!frame.HasDraw()) {
        frame.Remember(frame.skipped, internal::Cause::NO_DRAW);
        failure_ = frame.skipped;
        return reject(SelectionResult::NO_WRITE);
      }
      if (frame.thread != GetCurrentThreadId()) return reject(SelectionResult::WRONG_THREAD);
#endif
      return reject(SelectionResult::SOURCE_CHANGED);
    }
    ComPtr<IDirect3DTexture9> texture;
    if (direct && frame.geometry >= saved.vertices) {
      texture = internal::Bound(native, next, frame.view, frame.texture);
    }
    if (!texture && !saved.ticket) return reject(SelectionResult::BORROW_FAILED);
    const auto source = texture ? frame.texture : saved.texture;
    uint64_t generation = 0;
    std::optional<SceneCamera> camera;
    internal::With(device_, [&](internal::Owner& owner) {
      if (owner.ticket != ticket || !owner.frame.SameTarget(next)) return;
      if (!texture && owner.saved.ticket != saved.ticket) return;
      if (owner.texture != source) {
        owner.texture = source;
        owner.generation = internal::Next();
      }
      generation = owner.generation;
      camera = texture ? owner.cameras.Main() : saved.camera;
    });
    if (!generation) return reject(SelectionResult::BORROW_FAILED);
#if defined(NR_NEXUS_DEV_CONTROL)
    selection_ = SelectionResult::BORROWED;
#endif
    if (!texture) {
      return {.generation = generation, .reversed = saved.reversed, .camera = camera, .snapshot_ticket = saved.ticket};
    }
    return {.texture = std::move(texture), .generation = generation, .reversed = frame.reversed, .camera = camera};
  }
};

inline void Events(bool install, Capture before_clear = nullptr) {
  if (enabled == install) return;
  enabled = install;
  if (install) internal::capture = before_clear;
#define NR_DEPTH9_EVENT(event, callback) \
  if (install) reshade::register_event<reshade::addon_event::event>(&internal::callback); \
  else reshade::unregister_event<reshade::addon_event::event>(&internal::callback)
  NR_DEPTH9_EVENT(init_command_queue, Init);
  NR_DEPTH9_EVENT(destroy_command_queue, Destroy);
  NR_DEPTH9_EVENT(init_swapchain, InitChain);
  NR_DEPTH9_EVENT(destroy_swapchain, DestroyChain);
  NR_DEPTH9_EVENT(destroy_resource_view, DestroyView);
  NR_DEPTH9_EVENT(destroy_resource, DestroyResource);
  NR_DEPTH9_EVENT(bind_render_targets_and_depth_stencil, Bind);
  NR_DEPTH9_EVENT(bind_stream_output_buffers, Stream);
  NR_DEPTH9_EVENT(bind_pipeline_states, States);
  NR_DEPTH9_EVENT(clear_depth_stencil_view, Clear);
  NR_DEPTH9_EVENT(draw, Draw);
  NR_DEPTH9_EVENT(draw_indexed, Indexed);
  NR_DEPTH9_EVENT(copy_resource, Copy);
  NR_DEPTH9_EVENT(copy_texture_region, Region);
  NR_DEPTH9_EVENT(resolve_texture_region, Resolve);
  NR_DEPTH9_EVENT(finish_present, Finish);
#undef NR_DEPTH9_EVENT
  if (!install) {
    std::lock_guard lock(internal::mutex);
    internal::capture = nullptr;
    internal::devices.clear();
    internal::Refresh();
  }
}
}  // namespace renodx::addons::dlss5::bridge::depth9
