/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <windows.h>
#include <dxgi1_6.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <type_traits>

#include "../version.h"
#include "../temporal/scene_layer_rule.hpp"
#include "capture.hpp"
#include "fullscreen_mode.hpp"
#include "memory.hpp"
#include "scene_camera.hpp"
#include "scene_transport.hpp"
#include "source_tuning.hpp"

namespace renodx::addons::dlss5::bridge {

inline constexpr uint32_t WIRE_MAGIC = 0x4258524e;  // NRXB
inline constexpr uint32_t WIRE_VERSION = 11;

enum class DepthDemand : LONG { NONE = 0, AUTO = 1, FLOAT32 = 2 };

// Values match the ReShade device API. Keep the receiver independent of the
// add-on SDK (and its in-process virtual interfaces).
enum class Api : uint32_t {
  D3D9 = 0x9000,
  D3D10 = 0xa000,
  D3D11 = 0xb000,
  D3D12 = 0xc000,
  OPENGL = 0x10000,
  VULKAN = 0x20000,
};

enum class Status : LONG {
  STARTING,
  OPENING,
  RUNNING,
  STOPPING,
  STOPPED,
  LAUNCH_FAILED,
  INVALID_SESSION,
  WRONG_ADAPTER,
  IMPORT_FAILED,
  COLOR_UNSUPPORTED,
  OUTPUT_FAILED,
  DEVICE_LOST,
  HOST_MISSING,
  UNRESPONSIVE,
};

// Only one owner at a time. Interlocked operations on state publish the entire
// payload, including its 64-bit fields on x86. GPU completion is separate.
enum class Owner : LONG { FREE, SOURCE, POSTED, RECEIVER };

// Each frame carries a complete snapshot, not a delta. A dropped frame or an
// asynchronous legacy readback must never move a metadata change to another image.
enum class HdrMetadataKind : uint32_t { UNKNOWN, CLEAR, HDR10 };

struct HdrMetadata {
  HdrMetadataKind kind = HdrMetadataKind::UNKNOWN;
  DXGI_HDR_METADATA_HDR10 value{};
};

// The handle is duplicated into this session's child once per color slot.
// Its texture always stores near = 1. Reversed describes the source DSV.
struct DepthFrame {
  uint64_t texture = 0;
  // Session-local source and depth mapping generation, independent of slot rotation.
  uint64_t resource_generation = 0;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  uint8_t reversed = 0;
  uint8_t before_clear = 0;
  uint16_t reserved = 0;
  SceneProjection camera;
};

// Optional fields travel with the source color and its ready fence. A
// decoded field is already in previous UV minus current UV, without jitter.
// Decoded fields share the active render extent. Legacy depth fills its own plane.
enum class MotionKind : uint8_t { NONE, DISCOVERED, RECONSTRUCTED };

struct SceneFrame {
  uint64_t motion = 0, reference = 0;
  uint32_t width = 0, height = 0;
  float jitter_u = 0.f, jitter_v = 0.f;
  MotionKind kind = MotionKind::NONE;
  // Phase in source UV. 1 is measured, 2 was applied to the source raster.
  uint8_t jitter_known = 0, camera_known = 0, has_depth = 0;
  // Optional unjittered row-vector transforms. The relative transform
  // refers to "reference", never to an arbitrary previous displayed frame.
  std::array<float, 16> clip_to_previous{}, view_to_clip{};
  // Carrier-local only. The wire carries raw M's extent on MotionCandidate.
  // Preserve the source D rectangle when decoded M occupies a different one.
  static constexpr uint8_t SEPARATE_DEPTH = 2;
  uint16_t depth_width = 0, depth_height = 0;
};

// Raw game vectors are private to the color-reprojection audit. They
// never enter SceneDelivery until decoding succeeds.
struct MotionCandidate {
  uint64_t texture = 0, key = 0, reference = 0;
  uint32_t width = 0, height = 0;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
};

// Each typed candidate needs its own persistent handle per slot, even
// when two formats occupy the same number of bytes.
inline constexpr std::array MOTION_FORMATS{
    DXGI_FORMAT_R16G16_FLOAT, DXGI_FORMAT_R32G32_FLOAT, DXGI_FORMAT_R16G16B16A16_SNORM,
    DXGI_FORMAT_R16G16_UNORM, DXGI_FORMAT_R16G16B16A16_UNORM, DXGI_FORMAT_R16G16_SNORM};

inline constexpr size_t MotionFormatIndex(DXGI_FORMAT format) noexcept {
  for (size_t i = 0; i < MOTION_FORMATS.size(); ++i) {
    if (MOTION_FORMATS[i] == format) return i;
  }
  return MOTION_FORMATS.size();
}

inline bool MotionFormat(DXGI_FORMAT format) noexcept {
  return MotionFormatIndex(format) < MOTION_FORMATS.size();
}

struct Frame {
  uint64_t sequence = 0;
  uint64_t ready_value = 0;
  int64_t source_qpc = 0;
  int64_t input_qpc = 0;
  int64_t submitted_qpc = 0;
  uint32_t input_ping = 0;
  // Previously zero (no engine hint). Never evidence of a valid vector.
  uint32_t motion_family = 0;
  HdrMetadata hdr;
  DepthFrame depth;
  SceneFrame scene;
  MotionCandidate candidate;
};

struct alignas(64) Mailbox {
  volatile LONG owner = 0;
  // This v11 word was always zero. Only this marker authorizes reading
  // the corresponding optional handle in the session's old padding.
  static constexpr uint32_t HUDLESS = 0x3148524e;  // NRH1
  static constexpr uint32_t NOTHING_OVER = 0x3151524e;  // NRQ1: the source colour itself, no handle
  uint32_t layer = 0;
  Frame frame;

  bool Claim(Owner from, Owner to) {
    const auto expected = static_cast<LONG>(from);
    return InterlockedCompareExchange(&owner, static_cast<LONG>(to), expected) == expected;
  }

  void Publish(Owner to) {
    InterlockedExchange(&owner, static_cast<LONG>(to));
  }
};

// All kernel object values in Route are explicitly inherited NT handles. Each
// session is private to a single child and immutable for the resource generation.
// KMT handles, API pointers and CPU virtual addresses never enter the mapping.
struct Route {
  uint32_t magic = WIRE_MAGIC;
  uint32_t version = WIRE_VERSION;
  uint32_t size = 0;
  uint32_t source_pid = 0;
  char product[48] = NR_NEXUS_VERSION;
  AddressSpace source_space;
  uint64_t generation = 0;
  uint64_t source_window = 0;
  int64_t frequency = 0;
  LUID luid{};
  Api api{};
  uint32_t width = 0;
  uint32_t height = 0;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  DXGI_COLOR_SPACE_TYPE color = DXGI_COLOR_SPACE_CUSTOM;
  // Initial diagnostic snapshot only. Delivery always follows the chosen Frame.
  uint32_t has_metadata = 0;
  DXGI_HDR_METADATA_HDR10 metadata{};
  uint32_t output_width = 0;
  uint32_t output_height = 0;
  uint64_t source = 0;
  uint64_t stop = 0;
  uint64_t wake = 0;
  std::array<uint64_t, SLOT_COUNT> textures{};
  std::array<uint64_t, SLOT_COUNT> fences{};
  // Transport capability. Per-frame demand comes from the live session.
  uint32_t depth_enabled = 0;
  // Optional v11 tail word. Relays may carry M, camera and HUD without a DSV.
  static constexpr uint32_t SCENE = 0x3143534e;  // NSC1
  uint32_t scene_channel = 0;
};

// The output is known by the Carrier's SR pass. The source owns the
// actual game setting. Carry one complete request, never a saved setting.
struct ScreenRequest {
  static constexpr uint16_t AUTOMATIC = 0x8000, DELIVERED = 0x4000;
  uint16_t width = 0, height = 0, selection = 0;

  static ScreenRequest For(uint32_t w, uint32_t h, uint32_t ratio, bool automatic) noexcept {
    if (!w || !h || w > UINT16_MAX || h > UINT16_MAX || !ratio) return {};
    return {static_cast<uint16_t>(w), static_cast<uint16_t>(h),
            static_cast<uint16_t>(ratio | (automatic ? AUTOMATIC : 0))};
  }
  uint32_t Ratio() const noexcept { return selection & 0x3fffu; }
  bool Automatic() const noexcept { return (selection & AUTOMATIC) != 0; }
  bool Delivered() const noexcept { return (selection & DELIVERED) != 0; }

  LONG64 Pack() const noexcept {
    return width | (LONG64{height} << 16) | (LONG64{selection} << 32);
  }
  static ScreenRequest Unpack(LONG64 bits) noexcept {
    return {static_cast<uint16_t>(bits), static_cast<uint16_t>(bits >> 16), static_cast<uint16_t>(bits >> 32)};
  }
};

// A source camera sample shares its color slot and publication. An old
// producer leaves this v11 padding unmarked. No cross-process pointer.
struct SceneLens {
  enum class Kind : uint16_t { UNKNOWN, PERSPECTIVE = 0x5031, ORTHOGRAPHIC = 0x4F31 };
  Kind kind = Kind::UNKNOWN;
  float vertical_focal = 0.f;

  static SceneLens From(float focal, bool ortho) noexcept {
    return ortho ? SceneLens{Kind::ORTHOGRAPHIC} : focal > 0.f ? SceneLens{Kind::PERSPECTIVE, focal} : SceneLens{};
  }
};

struct alignas(64) Session {
  Route route;
  FullscreenControl fullscreen;
  volatile LONG status = 0;
  volatile LONG error = 0;
  volatile LONG processor_pid = 0;
  volatile LONG heartbeat = 0;
  volatile LONG presented = 0;
  volatile LONG superseded = 0;
  volatile LONG visible = 0;
  volatile LONG editing = 0;
  // The source announces each current Present, even if it cannot obtain a
  // slot. An older asynchronous copy must never count as the latest image.
  alignas(8) volatile LONG64 source_sequence = 0;
  volatile LONG depth_requested = 0;
  volatile LONG camera_requested = 0;
  volatile LONG motion_requested = 0;
  volatile LONG discover_requested = 0;
  volatile LONG attempted = 0;
  volatile LONG submitted = 0;
  volatile LONG busy = 0;
  volatile LONG replaced = 0;
  volatile LONG source_us = 0;
  mutable volatile LONG budget_lock = 0;
  GpuMemory source_gpu;
  std::array<Mailbox, SLOT_COUNT> slots{};
  SourceTuningControl source_tuning;
  // Reuse the v11 tail padding. A peer predating the request never
  // sets the bit and does not interpret these bytes.
  alignas(8) mutable volatile LONG64 screen_request = 0;
  std::array<uint64_t, SLOT_COUNT> hudless{};
  std::array<SceneLens, SLOT_COUNT> lenses{};
  static constexpr LONG HUDLESS = 8;
  static constexpr LONG HUDLESS_REDRAW = 16;
  bool RequestedHudless() const noexcept { return (discover_requested & HUDLESS) != 0; }
  bool RequestedHudlessRedraw() const noexcept { return (discover_requested & HUDLESS_REDRAW) != 0; }

  // Published with the frame, while the producer owns this mailbox.
  void PublishHudless(uint32_t slot, uint64_t texture, bool nothing_over = false) noexcept {
    auto& box = slots[slot];
    box.layer = 0;
    if (texture && RequestedHudless()) {
      hudless[slot] = texture;
      box.layer = Mailbox::HUDLESS;
    } else if (nothing_over && RequestedHudless()) {
      box.layer = Mailbox::NOTHING_OVER;
    }
  }

  static constexpr LONG SCREEN = 4;
  ScreenRequest RequestedScreen() const noexcept {
    return discover_requested & SCREEN ? ScreenRequest::Unpack(InterlockedCompareExchange64(&screen_request, 0, 0))
                                       : ScreenRequest{};
  }

  // The carrier withdraws discovery before clearing the individual requests.
  // A legacy precision preference cannot keep an observer running on its own.
  bool RequestedScene() const noexcept { return discover_requested != 0; }
  // One atomic field withdraws both discovery and the optional DXVK offset.
  static constexpr LONG MOVE_VIEWPORT = 2;
  bool RequestedRaster() const noexcept { return (discover_requested & MOVE_VIEWPORT) != 0; }
  bool RequestedMotion() const noexcept { return RequestedScene() && motion_requested != 0; }
  bool RequestedCamera() const noexcept { return RequestedScene() && camera_requested != 0; }
  DepthDemand RequestedDepth() const noexcept {
    if (!RequestedScene()) return DepthDemand::NONE;
    const auto request = static_cast<DepthDemand>(depth_requested);
    return request == DepthDemand::AUTO || request == DepthDemand::FLOAT32 ? request : DepthDemand::NONE;
  }

  bool ReadBudget(GpuMemory* result) const {
    if (!result || InterlockedCompareExchange(&budget_lock, 1, 0)) return false;
    *result = source_gpu;
    InterlockedExchange(&budget_lock, 0);
    return result->valid != 0;
  }

  void WriteBudget(const GpuMemory& value) {
    if (InterlockedCompareExchange(&budget_lock, 1, 0)) return;
    source_gpu = value;
    InterlockedExchange(&budget_lock, 0);
  }

  void Report(Status next, HRESULT reason = S_OK) {
    InterlockedExchange(&error, reason);
    InterlockedExchange(&status, static_cast<LONG>(next));
  }
};

static_assert(sizeof(NR_NEXUS_VERSION) <= sizeof(Route::product));
static_assert(sizeof(HdrMetadata) == 32 && offsetof(HdrMetadata, value) == 4);
static_assert(sizeof(DepthFrame) == 152 && offsetof(DepthFrame, camera) == 24 && offsetof(DepthFrame, before_clear) == 21 && offsetof(Frame, depth) == 80);
static_assert(sizeof(SceneFrame) == 168 && offsetof(Frame, scene) == 232 && offsetof(SceneFrame, clip_to_previous) == 36);
static_assert(offsetof(SceneFrame, depth_width) == 164 && offsetof(Route, scene_channel) == 252);
static_assert(sizeof(MotionCandidate) == 40 && offsetof(Frame, candidate) == 400);
static_assert(sizeof(Frame) == 440 && offsetof(Frame, hdr) == 48 && sizeof(Mailbox) == 448);
static_assert(std::is_standard_layout_v<Session> && std::is_trivially_copyable_v<Session>);
static_assert(offsetof(Session, lenses) == 1896 && sizeof(SceneLens) == 8);
static_assert(offsetof(Session, hudless) == 1872 && offsetof(Mailbox, layer) == 4);
static_assert(offsetof(Session, screen_request) == 1864 && sizeof(ScreenRequest) == 6);
static_assert(sizeof(Route) == 256 && offsetof(Session, status) == 264 && offsetof(Session, attempted) == 320);
static_assert(offsetof(Session, fullscreen) == 256);
static_assert(offsetof(Session, source_sequence) == 296 && offsetof(Session, depth_requested) == 304);
static_assert(offsetof(Session, slots) == 384 && offsetof(Session, source_tuning) == 1728 && sizeof(Session) == 1920);

// Optional suffix of the v11 mapping. Never alter the prefix read by an
// older peer. One claim and one completion point cover both candidates.
struct SceneSample {
  SceneSupplement facts;
  DepthFrame depth;
  MotionCandidate motion;
  // Optional R8_UINT plane for the decoded UVs in Frame::scene.motion.
  uint64_t coverage = 0;
};

struct SceneSlot {
  SceneSample other;
  MotionFeedback feedback;
};

struct SharedSession {
  Session base;
  static constexpr uint32_t SCENE = 0x3253434e;  // NCS2
  uint32_t magic = SCENE, stride = sizeof(SceneSlot);
  std::array<SceneSlot, SLOT_COUNT> extra{};

  bool Extended() const noexcept { return magic == SCENE && stride == sizeof(SceneSlot); }
};

static_assert(offsetof(SharedSession, base) == 0 && offsetof(SharedSession, magic) == sizeof(Session));
static_assert(std::is_standard_layout_v<SharedSession> && std::is_trivially_copyable_v<SharedSession>);
static_assert(sizeof(SceneSupplement) == 72 && sizeof(MotionFeedback) == 48);

// Keep both earlier mappings and their slot strides intact. These facts
// travel under the very same mailbox claim as the resources they describe.
struct SceneLayout {
  uint64_t motion_layout = 0, other_motion_layout = 0;
  scene_feed::layer_rule::Sample layer;
  // A decoder supplied by the database can keep its live texture
  // selected, but must not count as new proof of its binding.
  uint64_t direct_motion = 0;
};

struct LayoutSession {
  SharedSession shared;
  static constexpr uint32_t LAYOUTS = 0x314c534e;  // NSL1
  uint32_t magic = LAYOUTS, stride = sizeof(SceneLayout);
  std::array<SceneLayout, SLOT_COUNT> layouts{};
  bool Extended() const noexcept {
    return shared.Extended() && magic == LAYOUTS && stride == sizeof(SceneLayout);
  }
};
static_assert(offsetof(LayoutSession, shared) == 0 && offsetof(LayoutSession, magic) == sizeof(SharedSession));
static_assert(sizeof(SceneLayout) == 72 && std::is_standard_layout_v<LayoutSession>
              && std::is_trivially_copyable_v<LayoutSession>);

// Carrier-local, one per Session. A posted image may still be waiting on
// its fence when the next request starts. A relay may even post it later.
struct SceneRequestWindow {
  uint64_t retired_through = 0;

  bool Withdraw(Session& session) noexcept {
    if (!InterlockedExchange(&session.discover_requested, FALSE)) return false;
    // BeginFrame announces the sequence before sampling field requests.
    // Include a producer already recording, but never advance while idle.
    retired_through = static_cast<uint64_t>(InterlockedCompareExchange64(&session.source_sequence, 0, 0));
    return true;
  }

  SceneLens Lens(const Session& session, uint32_t slot) const noexcept {
    return session.RequestedScene() && slot < SLOT_COUNT && session.slots[slot].frame.sequence > retired_through
        ? session.lenses[slot] : SceneLens{};
  }

  bool NothingOver(const Session& session, uint32_t slot) const noexcept {
    return session.RequestedHudless() && slot < SLOT_COUNT && session.slots[slot].frame.sequence > retired_through
        && session.slots[slot].layer == Mailbox::NOTHING_OVER;
  }

  uint64_t Hudless(const Session& session, uint32_t slot) const noexcept {
    if (!session.RequestedHudless() || slot >= SLOT_COUNT) return 0;
    const auto& box = session.slots[slot];
    return box.layer == Mailbox::HUDLESS && box.frame.sequence > retired_through ? session.hudless[slot] : 0;
  }

  void Filter(Frame& frame) const noexcept {
    if (frame.sequence > retired_through) return;
    frame.depth = {};
    frame.scene = {};
    frame.candidate = {};
    frame.motion_family = 0;
  }
};

inline int64_t Counter() {
  LARGE_INTEGER now{};
  QueryPerformanceCounter(&now);
  return now.QuadPart;
}

inline HANDLE Inherited(uint64_t value) {
  return reinterpret_cast<HANDLE>(static_cast<uintptr_t>(value));
}

inline DXGI_FORMAT ShareFormat(DXGI_FORMAT format) {
  switch (format) {
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: return DXGI_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_R10G10B10A2_UNORM: return DXGI_FORMAT_R10G10B10A2_UNORM;
    case DXGI_FORMAT_R16G16B16A16_FLOAT: return DXGI_FORMAT_R16G16B16A16_FLOAT;
    default: return DXGI_FORMAT_UNKNOWN;
  }
}

inline bool ValidColor(DXGI_FORMAT format, DXGI_COLOR_SPACE_TYPE color) {
  if (format == DXGI_FORMAT_UNKNOWN || ShareFormat(format) != format) return false;
  switch (color) {
    case DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709: return format != DXGI_FORMAT_R16G16B16A16_FLOAT;
    case DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709: return format == DXGI_FORMAT_R16G16B16A16_FLOAT;
    case DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020: return format == DXGI_FORMAT_R10G10B10A2_UNORM;
    default: return false;
  }
}

inline bool MetadataRoute(const Route& route) noexcept {
  return (route.api == Api::D3D10 || route.api == Api::D3D11 || route.api == Api::D3D12 || route.api == Api::VULKAN)
      && route.format == DXGI_FORMAT_R10G10B10A2_UNORM && route.color == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
}

inline bool ValidFrameMetadata(const Route& route, const Frame& frame) noexcept {
  if (frame.hdr.kind == HdrMetadataKind::HDR10) return MetadataRoute(route);
  // VK_EXT_hdr_metadata replaces the current values and has no explicit NONE call.
  if (frame.hdr.kind != HdrMetadataKind::UNKNOWN
      && (frame.hdr.kind != HdrMetadataKind::CLEAR || route.api == Api::VULKAN || !MetadataRoute(route))) return false;
  constexpr DXGI_HDR_METADATA_HDR10 empty{};
  return std::memcmp(&frame.hdr.value, &empty, sizeof(empty)) == 0;
}

// These APIs use the direct D3D12 and Vulkan scene discovery paths.
inline bool SceneCandidateApi(Api api) noexcept {
  return api == Api::D3D9 || api == Api::D3D10 || api == Api::OPENGL
      || api == Api::D3D12 || api == Api::VULKAN;
}

inline bool SourceDepthApi(Api api) noexcept {
  return api == Api::D3D11 || SceneCandidateApi(api);
}

// Older DX11 producers deliver decoded fields even without DSV transport.
// Other pre-extension relays advertise only the planes they actually export.
inline bool SceneLayers(const Route& route) noexcept {
  return route.api == Api::D3D11 || route.scene_channel == Route::SCENE;
}

inline bool SceneChannel(const Route& route) noexcept {
  return route.depth_enabled == 1 || SceneLayers(route);
}

inline bool SceneCandidates(const Route& route) noexcept {
  return SceneCandidateApi(route.api)
      && (route.scene_channel == Route::SCENE || route.api == Api::D3D12 || route.api == Api::VULKAN);
}

inline bool ValidSceneHandle(const Route& route, uint64_t handle) noexcept {
  if (!handle || handle >= UINT32_MAX || handle == route.source || handle == route.stop || handle == route.wake) return false;
  for (uint32_t i = 0; i < SLOT_COUNT; ++i) {
    if (handle == route.textures[i] || handle == route.fences[i]) return false;
  }
  return true;
}

inline bool ActiveSceneRegion(const Route& route, const SceneFrame& scene) noexcept {
  return scene.width && scene.height && scene.width <= route.width && scene.height <= route.height;
}

inline bool ValidCandidate(const Route& route, const MotionCandidate& field) noexcept {
  return SceneCandidateApi(route.api) && MotionFormat(field.format) && ValidSceneHandle(route, field.texture)
      && field.width && field.height && field.width <= route.width && field.height <= route.height;
}

inline bool ValidMotion(const Route& route, const SceneFrame& scene) noexcept {
  return ActiveSceneRegion(route, scene) && ValidSceneHandle(route, scene.motion)
      && (scene.kind == MotionKind::DISCOVERED || scene.kind == MotionKind::RECONSTRUCTED);
}

// An absent or malformed optional guide must not disqualify valid color.
inline bool ValidDepth(const Route& route, const DepthFrame& depth, bool decoded = false) noexcept {
  if (!SourceDepthApi(route.api) || (depth.before_clear && route.api != Api::D3D11 && route.api != Api::D3D9)
      || (!route.depth_enabled && !(route.api == Api::D3D11 && decoded)) || !ValidSceneHandle(route, depth.texture)
      || !depth.resource_generation || depth.reversed > 1 || depth.before_clear > 1 || depth.reserved
      || (depth.format != DXGI_FORMAT_R16_FLOAT && depth.format != DXGI_FORMAT_R32_FLOAT)) return false;
  return true;
}

inline bool ValidRoute(const Route& route) {
  if (route.magic != WIRE_MAGIC || route.version != WIRE_VERSION || route.size != sizeof(Session)
      || std::memcmp(route.product, NR_NEXUS_VERSION, sizeof(NR_NEXUS_VERSION)) != 0
      || !route.generation || !route.source_pid || !route.source_window || route.frequency <= 0
      || (route.source_space.pointer_bits != 32 && route.source_space.pointer_bits != 64)
      || !route.source || !route.stop || !route.wake || (!route.luid.HighPart && !route.luid.LowPart)
      || !route.width || !route.height || route.width > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION
      || route.height > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION || !ValidColor(route.format, route.color)
      || !route.output_width || !route.output_height || route.output_width > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION
      || route.output_height > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION
      || route.depth_enabled > 1 || (route.depth_enabled && !SourceDepthApi(route.api))
      || route.has_metadata > 1 || (route.has_metadata && !MetadataRoute(route))) {
    return false;
  }
  for (uint32_t i = 0; i < SLOT_COUNT; ++i) {
    if (!route.textures[i] || !route.fences[i]) return false;
  }
  switch (route.api) {
    case Api::D3D9:
    case Api::D3D10:
    case Api::D3D11:
    case Api::D3D12:
    case Api::OPENGL:
    case Api::VULKAN: return true;
    default: return false;
  }
}

struct CloseHandleDeleter {
  void operator()(void* handle) const noexcept { CloseHandle(handle); }
};

struct UnmapDeleter {
  void operator()(Session* mapping) const noexcept { UnmapViewOfFile(mapping); }
};

using OwnedHandle = std::unique_ptr<void, CloseHandleDeleter>;
using MappedSession = std::unique_ptr<Session, UnmapDeleter>;

}  // namespace renodx::addons::dlss5::bridge
