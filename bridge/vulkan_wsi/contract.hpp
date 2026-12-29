/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <type_traits>

#include "../scene_camera.hpp"
#include "../scene_feedback.hpp"

namespace renodx::addons::dlss5::bridge::vulkan_wsi {

// One call within the source process. Never retain a caller address. VkSwapchainKHR
// is 64 bits even on Win32. No loader or add-on object crosses the module boundary.
struct Request {
  enum class Action : uint32_t { POLICY, INSPECT, METADATA };
  enum Flag : uint32_t { FSE = 1, INTENT = 2, APPLIED = 4, ACQUIRED = 8, BLOCKED = 16, PQ = 32, HDR = 64 };
  Action action = Action::INSPECT;
  uint32_t window = 0;
  uint64_t device = 0;
  uint64_t chain = 0;
  uint64_t generation = 0;
  uint32_t frontend = 0;
  uint32_t mode = 0;
  uint32_t flags = 0;
  uint32_t requested = 0;
  uint32_t effective = 0;
  int32_t result = 0;
  float metadata[12]{};  // VkHdrMetadataEXT from displayPrimaryRed through maxFrameAverageLightLevel
};
static_assert(sizeof(Request) == 104 && std::is_trivially_copyable_v<Request>);
using Query = BOOL(WINAPI*)(Request*, uint32_t);

// In-process only. The layer retains the buffer until both its recording
// and the source's consumer lease retire. No CRT objects cross the DLL ABI.
struct DepthRequest {
  enum class Action : uint32_t { SEAL, RELEASE };
  Action action = Action::SEAL;
  uint32_t needed = 0;
  uint64_t device = 0, chain = 0, queue = 0;
  uint32_t index = 0, width = 0, height = 0;
  uint32_t format = 0, row_bytes = 0, reversed = 0;
  uint64_t buffer = 0, generation = 0, lease = 0;
};
static_assert(sizeof(DepthRequest) == 80 && std::is_trivially_copyable_v<DepthRequest>);
using DepthQuery = BOOL(WINAPI*)(DepthRequest*, uint32_t);

struct MotionCandidate {
  uint64_t buffer = 0, generation = 0, lease = 0;
  uint32_t width = 0, height = 0, format = 0, row_bytes = 0;
};

// One acquisition is sealed once even when the source wants both planes.
struct SceneRequest {
  DepthRequest depth;
  uint32_t motion_needed = 0, supported = 0;
  MotionCandidate motion;
};
static_assert(sizeof(SceneRequest) == 128 && offsetof(SceneRequest, depth) == 0
              && std::is_standard_layout_v<SceneRequest> && std::is_trivially_copyable_v<SceneRequest>);

// An optional absolute camera for this depth snapshot. The request size
// expresses demand. An empty projection leaves both plane leases intact.
struct CameraRequest {
  SceneRequest scene;
  SceneProjection camera;
};
static_assert(sizeof(CameraRequest) == 256 && offsetof(CameraRequest, scene) == 0
              && std::is_standard_layout_v<CameraRequest> && std::is_trivially_copyable_v<CameraRequest>);

// Optional suffix of the same in-process query. The returned offset is
// normalized by the game viewport before a depth export can resize it.
struct RasterRequest {
  CameraRequest view;
  enum Flag : uint32_t { CAMERA = 1, MOVE = 2 };
  uint32_t flags = 0;
  float jitter_u = 0.f, jitter_v = 0.f;
};
static_assert(sizeof(RasterRequest) == 272 && offsetof(RasterRequest, view) == 0
              && std::is_standard_layout_v<RasterRequest> && std::is_trivially_copyable_v<RasterRequest>);

// Append-only query. An older layer can still answer RasterRequest and
// release every returned lease through the original DepthRequest.
struct AuditRequest {
  RasterRequest raster;
  MotionFeedback feedback;
  MotionCandidate other_motion, other_depth;
  uint64_t depth_key = 0;
  enum Fact : uint32_t {
    DIRECTION_KNOWN = 1, OTHER_DIRECTION_KNOWN = 2, OTHER_REVERSED = 4,
    JITTER_KNOWN = 8, JITTER_MIXED = 16
  };
  uint32_t facts = 0, reserved = 0;
};
static_assert(sizeof(AuditRequest) == 416 && offsetof(AuditRequest, raster) == 0
              && std::is_standard_layout_v<AuditRequest> && std::is_trivially_copyable_v<AuditRequest>);

struct LayoutRequest {
  AuditRequest audit;
  uint64_t motion_layout = 0, other_motion_layout = 0;
};
static_assert(sizeof(LayoutRequest) == 432 && offsetof(LayoutRequest, audit) == 0
              && std::is_standard_layout_v<LayoutRequest> && std::is_trivially_copyable_v<LayoutRequest>);

#if defined(NR_NEXUS_DEV_CONTROL)
// Read-only, opt-in query. The 80-byte source and release calls stay unchanged.
struct DepthProbe {
  static constexpr auto action = static_cast<DepthRequest::Action>(2);
  DepthRequest request{.action = action};
  uint32_t active = 0, images = 0, views = 0, passes = 0, framebuffers = 0;
  uint32_t width = 0, height = 0, format = 0, samples = 0, usage = 0;
  uint32_t created = 0, multisampled = 0, no_transfer = 0, declared = 0, stored = 0;
  uint32_t acquisitions = 0, matched = 0, begins = 0, covered = 0, declared_uses = 0, bound = 0;
  uint32_t before = 0, before_draws = 0, before_clears = 0, ambiguous = 0;
  uint32_t eligible = 0, draws = 0, clears = 0, wanted = 0, directed = 0, snapshots = 0;
  uint32_t foreign = 0, submitted = 0, tracked = 0, selected = 0, leased = 0;
  uint32_t all_draws = 0;
  uint32_t msaa_resolves = 0, leased_msaa = 0;
  uint32_t lease_width = 0, lease_height = 0, lease_samples = 0, lease_draws = 0;
  uint32_t camera_requested = 0, camera_owner = 0, camera_active = 0;
  uint32_t camera_maps = 0, camera_sets = 0, camera_draws = 0, camera_calls = 0, camera_answers = 0;
  uint32_t camera_submits = 0, camera_queries = 0;
  char camera_state[112]{};
  uint32_t msaa_attempts = 0, paired = 0, same_batch = 0, first_gt = 0, second_ge = 0;
  uint32_t msaa_submitted = 0, paired_key = 0, paired_segment = 0;
  uint32_t won_first = 0, won_second = 0, won_later = 0, replaced_first = 0, replaced_equal = 0;
  uint32_t msaa_no_buffer = 0, msaa_no_resolve = 0, depth_pool_busy = 0;
  uint32_t msaa_reused = 0, msaa_slots = 0;
  uint32_t seal_candidates = 0, seal_recorded = 0, seal_jobs = 0;
  uint32_t seal_depth = 0, seal_motion = 0, seal_msaa = 0;
  struct Attempt {
    uint32_t draws = 0, total = 0, ordinal = 0, expected = 0;
    uint32_t samples = 0, one_time = 0, replayable_family = 0, recorded = 0;
  };
  struct Attempts {
    uint32_t count = 0, same_batch = 0, same_key = 0, same_segment = 0, winner = 0;
    uint32_t first_ready = 0, second_ready = 0;
    Attempt first, second;
  } attempts;
  struct Target {
    uint32_t width = 0, height = 0, format = 0, samples = 0, usage = 0;
    uint32_t draws = 0, covered = 0, before = 0, eligible = 0, direction = 0, clears = 0;
    uint32_t longest = 0, load = 0, store = 0, layout = 0, final_layout = 0;
  } peak;
};
static_assert(std::is_standard_layout_v<DepthProbe> && std::is_trivially_copyable_v<DepthProbe>);
#endif

}  // namespace renodx::addons::dlss5::bridge::vulkan_wsi
