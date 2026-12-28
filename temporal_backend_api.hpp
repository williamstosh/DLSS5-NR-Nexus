/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <d3d12.h>
#include <dxgi1_4.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

#include "temporal_depth_policy.hpp"

namespace renodx::addons::dlss5::temporal_backend {

// The application and companion must agree before a supplied depth
// texture can displace the plane or invalidate an independent motion field.
namespace dx12 {
inline DXGI_FORMAT NativeDepthSrvFormat(const D3D12_RESOURCE_DESC& depth) {
  if (depth.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || depth.DepthOrArraySize != 1
      || depth.SampleDesc.Count != 1 || (depth.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) != 0) {
    return DXGI_FORMAT_UNKNOWN;
  }
  switch (depth.Format) {
    case DXGI_FORMAT_R16_FLOAT:
    case DXGI_FORMAT_R16_UNORM:
    case DXGI_FORMAT_R32_FLOAT: return depth.Format;
    case DXGI_FORMAT_R32_TYPELESS: return DXGI_FORMAT_R32_FLOAT;
    case DXGI_FORMAT_R24G8_TYPELESS: return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
    case DXGI_FORMAT_R32G8X24_TYPELESS: return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
    case DXGI_FORMAT_R16_TYPELESS:
      return (depth.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) != 0 ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_UNKNOWN;
    default: return DXGI_FORMAT_UNKNOWN;
  }
}
}  // namespace dx12

inline constexpr uint32_t ABI_VERSION = 4;
inline constexpr uint32_t RING_SIZE = 8;
inline constexpr uint32_t MIN_MOTION_ANALYSIS_EXTENT = 64;
inline constexpr uint32_t MAX_MOTION_ANALYSIS_EXTENT = D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION;

constexpr bool ValidFixedAnalysisWidth(uint32_t width, bool allow_preset = false) {
  return (allow_preset && width == 0) || (width >= MIN_MOTION_ANALYSIS_EXTENT && width <= MAX_MOTION_ANALYSIS_EXTENT);
}

enum class AmdAnalysisQuality : uint8_t { STANDARD, FINE };
enum class AmdFlowRefinement : uint32_t { STANDARD, HIGH, PENDING, UNCONFIRMED };

// Application-side sampling policies, not FidelityFX SDK quality presets.
enum class AmdAnalysisSize : uint8_t { PRESET, HALF_SOURCE, ORIGINAL_SOURCE, FIXED_WIDTH, SOURCE_SCALE };

struct AmdAnalysisSettings {
  AmdAnalysisQuality quality = AmdAnalysisQuality::STANDARD;
  AmdAnalysisSize size = AmdAnalysisSize::PRESET;
  uint32_t width_limit = 0;
  uint32_t scale_percent = 50;
  AmdFlowRefinement refinement = AmdFlowRefinement::STANDARD;
  bool operator==(const AmdAnalysisSettings&) const = default;
};

struct AnalysisExtent {
  uint32_t width = 0;
  uint32_t height = 0;
  bool operator==(const AnalysisExtent&) const = default;
};

constexpr AnalysisExtent MotionAnalysisExtent(uint32_t width, uint32_t height, uint32_t width_limit) {
  if (width == 0 || height == 0 || width_limit == 0) return {};
  const float scale = std::min(1.f, static_cast<float>(width_limit) / static_cast<float>(width));
  return {.width = std::max(MIN_MOTION_ANALYSIS_EXTENT, (static_cast<uint32_t>(width * scale) + 7u) & ~7u),
          .height = std::max(MIN_MOTION_ANALYSIS_EXTENT, (static_cast<uint32_t>(height * scale) + 7u) & ~7u)};
}

constexpr AnalysisExtent AmdAnalysisExtent(uint32_t width, uint32_t height,
                                            AmdAnalysisQuality quality = AmdAnalysisQuality::STANDARD) {
  return MotionAnalysisExtent(width, height, (quality == AmdAnalysisQuality::FINE ? 1280u : 960u));
}

constexpr AnalysisExtent MotionAnalysisExtentAtScale(uint32_t width, uint32_t height, uint32_t percent) {
  if (width == 0 || height == 0) return {};
  const auto limit = std::max(1u, static_cast<uint32_t>(static_cast<uint64_t>(width) * std::clamp(percent, 1u, 100u) / 100u));
  return MotionAnalysisExtent(width, height, limit);
}

constexpr AnalysisExtent AnalysisSourceExtent(uint32_t width, uint32_t height,
                                              uint32_t x, uint32_t y, uint32_t active_width, uint32_t active_height) {
  if (active_width == 0 || active_height == 0 || x >= width || y >= height
      || active_width > width - x || active_height > height - y) {
    return {.width = width, .height = height};
  }
  return {.width = active_width, .height = active_height};
}

constexpr AnalysisExtent AmdAnalysisExtent(uint32_t width, uint32_t height,
                                           const AmdAnalysisSettings& settings, AnalysisExtent active = {}) {
  if (settings.size == AmdAnalysisSize::PRESET
      || (settings.size == AmdAnalysisSize::FIXED_WIDTH && settings.width_limit == 0)) {
    return AmdAnalysisExtent(width, height, settings.quality);
  }
  if (active.width == 0 || active.height == 0 || active.width > width || active.height > height) {
    active = {.width = width, .height = height};
  }
  uint32_t limit = 0;
  switch (settings.size) {
    case AmdAnalysisSize::HALF_SOURCE: return MotionAnalysisExtentAtScale(active.width, active.height, 50u);
    case AmdAnalysisSize::ORIGINAL_SOURCE: return MotionAnalysisExtentAtScale(active.width, active.height, 100u);
    case AmdAnalysisSize::SOURCE_SCALE: return MotionAnalysisExtentAtScale(active.width, active.height, settings.scale_percent);
    case AmdAnalysisSize::FIXED_WIDTH:
      limit = std::clamp(settings.width_limit, 64u, uint32_t{D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION});
      break;
    default: return AmdAnalysisExtent(width, height, settings.quality);
  }
  return MotionAnalysisExtent(active.width, active.height, limit);
}

enum class Result : uint32_t { READY,
                               WARMING,
                               UNSUPPORTED,
                               INVALID_INPUT,
                               FAILED };

struct Shader {
  const void* data = nullptr;
  size_t size = 0;
};

struct CreateDx12 {
  uint32_t abi_version = ABI_VERSION;
  ID3D12Device* device = nullptr;
  uint32_t width = 0, height = 0;
  uint32_t analysis_width = 0, analysis_height = 0;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  uint32_t depth_width = 0, depth_height = 0;
  Shader guides_shader;
  const wchar_t* asset_directory = nullptr;
  bool estimate_depth = true;
  bool normalize_native_depth = false;
  bool body_only = false;
};

struct BodyRequestDx12 {
  uintptr_t resource = 0;
  uint64_t sample = 0;
  int64_t observed_ns = 0;
};

struct FrameDx12 {
  ID3D12GraphicsCommandList* commands = nullptr;
  ID3D12Resource* color = nullptr;
  D3D12_RESOURCE_STATES color_state = D3D12_RESOURCE_STATE_PRESENT;
  DXGI_COLOR_SPACE_TYPE color_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
  uint64_t source_generation = 0;
  uint64_t source_sequence = 0;
  uint32_t slot = 0;
  float minimum_luminance = 0.f;
  float maximum_luminance = 1000.f;
  bool reset = false;
  ID3D12Resource* native_motion = nullptr;
  ID3D12Resource* native_depth = nullptr;
  float motion_view_scale_x = 1.f, motion_view_scale_y = 1.f;
  float motion_view_offset_x = 0.f, motion_view_offset_y = 0.f;
  float motion_to_uv_x = 1.f, motion_to_uv_y = 1.f;
  // The absolute scale and offset name the active rectangle. Negative Y
  // reads it bottom-up against color, independently of reverse Z.
  float depth_view_scale_x = 1.f, depth_view_scale_y = 1.f;
  float depth_view_offset_x = 0.f, depth_view_offset_y = 0.f;
  bool native_depth_inverted = true;
  bool want_estimated_depth = true;
  uint32_t visible_x = 0, visible_y = 0, visible_width = 0, visible_height = 0;
  BodyRequestDx12 media_body;
  bool motion_includes_jitter = false;
  bool native_jitter_known = false;
  float native_jitter_u = 0.f, native_jitter_v = 0.f;
};


// Optional ABI 4 recorder. The source owns view correspondence, continuity,
// and the unjittered current-to-previous transform (CameraClipToPrevClip).
// Its X, Y and W coefficients, with W.w = 1 implicit, must match the depth
// as sampled. Omit D only for this frame's retained near-one depth.
// velocity_format names a UE4 packed SRV. No SRV means camera-only motion.
struct SceneMotionDx12 {
  float camera[11]{};
  DXGI_FORMAT velocity_format = DXGI_FORMAT_UNKNOWN;

  bool MatchesCamera(const FrameDx12& frame) const noexcept {
    if (frame.motion_includes_jitter || frame.media_body.sample) return false;
    for (const auto value : camera) {
      if (!std::isfinite(value)) return false;
    }
    if ((camera[0] == 0.f && camera[1] == 0.f && camera[2] == 0.f && camera[3] == 0.f)
        || (camera[4] == 0.f && camera[5] == 0.f && camera[6] == 0.f && camera[7] == 0.f)) return false;
    return true;
  }

  bool Matches(const FrameDx12& frame) const noexcept {
    if (!MatchesCamera(frame)) return false;
    if (!frame.native_motion) return velocity_format == DXGI_FORMAT_UNKNOWN;
    const auto desc = frame.native_motion->GetDesc();
    if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.DepthOrArraySize != 1
        || desc.SampleDesc.Count != 1 || (desc.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) != 0) return false;
    if (velocity_format == DXGI_FORMAT_R16G16_UNORM) {
      return desc.Format == velocity_format || desc.Format == DXGI_FORMAT_R16G16_TYPELESS;
    }
    return velocity_format == DXGI_FORMAT_R16G16B16A16_UNORM
        && (desc.Format == velocity_format || desc.Format == DXGI_FORMAT_R16G16B16A16_TYPELESS);
  }
};

// The source owner stages this after its real color writer has submitted.
enum class NvofQuality : uint8_t { QUALITY, BALANCED, SPEED };

constexpr bool ValidNvofOutputGrid(uint32_t grid) { return grid == 1 || grid == 2 || grid == 4; }

struct NvofTuningDx12 {
  uint32_t analysis_width_limit = 960;
  uint32_t output_grid = 4;
  bool temporal_hints = true;
  bool operator==(const NvofTuningDx12&) const = default;
};

struct NvofSettingsReceiptDx12 {
  uint32_t supported_grids = 0;
  uint32_t initialized_grid = 0;
  AnalysisExtent input;
  AnalysisExtent minimum, maximum;
  bool temporal_hints = true;
};

enum class NvofAnalysisSize : uint8_t { COMPATIBLE, HALF_SOURCE, FULL_SOURCE, SOURCE_SCALE, FIXED_WIDTH };

struct NvofOptionDx12 {
  Shader shader;
  NvofQuality quality = NvofQuality::BALANCED;
  NvofTuningDx12 tuning;
  NvofAnalysisSize size = NvofAnalysisSize::COMPATIBLE;
  uint32_t source_percent = 50;

  explicit operator bool() const { return shader.data != nullptr && shader.size != 0; }
};
struct StageNvofDx12 {
  const FrameDx12* source = nullptr;
  ID3D12CommandQueue* queue = nullptr;
  ID3D12Fence* source_fence = nullptr;
  uint64_t source_value = 0;
  Shader shader;
  NvofQuality quality = NvofQuality::BALANCED;
};

struct NvofOutcomeDx12 {
  Result result = Result::UNSUPPORTED;
  const char* reason = nullptr;
};

using DeviceIdentityDx12 = const void* (*)(IUnknown*) noexcept;
using StageNvofDx12Fn = Result (*)(void*, const StageNvofDx12*, NvofOutcomeDx12*) noexcept;
using StageNvofTunedDx12Fn = Result (*)(void*, const StageNvofDx12*, const NvofTuningDx12*,
                                     NvofOutcomeDx12*, NvofSettingsReceiptDx12*) noexcept;
using StageNvofWithAnalysisDx12Fn = Result (*)(void*, const StageNvofDx12*, const NvofTuningDx12*, const AnalysisExtent*,
                                            NvofOutcomeDx12*, NvofSettingsReceiptDx12*) noexcept;
using StageNvofWithDeviceIdentityDx12Fn = Result (*)(void*, const StageNvofDx12*, const NvofTuningDx12*,
                                                   const AnalysisExtent*, NvofOutcomeDx12*, NvofSettingsReceiptDx12*,
                                                   DeviceIdentityDx12) noexcept;
using DiscardNvofDx12Fn = void (*)(void*, const FrameDx12*) noexcept;

inline NvofOutcomeDx12 DispatchNvofStage(void* owner, StageNvofDx12Fn baseline, StageNvofTunedDx12Fn tuned,
                                         StageNvofWithAnalysisDx12Fn analysis, const StageNvofDx12& source,
                                         const NvofOptionDx12& options, AnalysisExtent source_texture,
                                         NvofSettingsReceiptDx12* settings = nullptr,
                                         StageNvofWithDeviceIdentityDx12Fn with_identity = nullptr,
                                         DeviceIdentityDx12 identify_device = nullptr) noexcept {
  NvofOutcomeDx12 result;
  NvofSettingsReceiptDx12 ignored;
  auto* observed = (settings != nullptr ? settings : &ignored);
  *observed = {};
  const bool has_identity = (with_identity != nullptr && identify_device != nullptr);
  const auto stage = [&](const AnalysisExtent* extent) {
    if (has_identity) {
      with_identity(owner, &source, &options.tuning, extent, &result, observed, identify_device);
    } else if (extent != nullptr) {
      analysis(owner, &source, &options.tuning, extent, &result, observed);
    } else {
      tuned(owner, &source, &options.tuning, &result, observed);
    }
  };
  if (options.size == NvofAnalysisSize::COMPATIBLE) {
    if (has_identity || tuned != nullptr) {
      stage(nullptr);
    } else if (baseline != nullptr && options.tuning == NvofTuningDx12{}) {
      baseline(owner, &source, &result);
    } else {
      result = {.result = Result::UNSUPPORTED, .reason = "nvof_tunable_companion_unavailable"};
    }
    return result;
  }
  if (!has_identity && analysis == nullptr) return {.result = Result::UNSUPPORTED, .reason = "nvof_analysis_companion_unavailable"};
  if (source.source == nullptr) return {.result = Result::INVALID_INPUT, .reason = "nvof_invalid_source"};
  const auto& frame = *source.source;
  const auto active = AnalysisSourceExtent(source_texture.width, source_texture.height,
      frame.visible_x, frame.visible_y, frame.visible_width, frame.visible_height);
  AnalysisExtent extent;
  switch (options.size) {
    case NvofAnalysisSize::HALF_SOURCE:
      extent = MotionAnalysisExtentAtScale(active.width, active.height, 50);
      break;
    case NvofAnalysisSize::FULL_SOURCE:
      extent = MotionAnalysisExtentAtScale(active.width, active.height, 100);
      break;
    case NvofAnalysisSize::SOURCE_SCALE:
      extent = MotionAnalysisExtentAtScale(active.width, active.height, options.source_percent);
      break;
    case NvofAnalysisSize::FIXED_WIDTH:
      extent = MotionAnalysisExtent(active.width, active.height, options.tuning.analysis_width_limit);
      break;
    case NvofAnalysisSize::COMPATIBLE: break;
  }
  stage(&extent);
  return result;
}

struct OutputDx12 {
  Result result = Result::FAILED;
  ID3D12Resource* motion = nullptr;
  ID3D12Resource* depth = nullptr;
  ID3D12Resource* confidence = nullptr;
  ID3D12Resource* source_color = nullptr;
  uint64_t source_generation = 0;
  uint64_t source_sequence = 0;
  uint64_t dispatched_sources = 0;
  uint32_t width = 0, height = 0;
  bool motion_ready = false;
  bool depth_ready = false;
  ID3D12Resource* body_readback = nullptr;
  BodyRequestDx12 media_body;
};

enum class MotionSourceDx12 : uint32_t { UNAVAILABLE, NATIVE, AMD_ESTIMATED, NV_ESTIMATED };
enum class AmdFlowFallback : uint32_t {
  NONE, COMPANION_UNAVAILABLE, UNSUPPORTED_GEOMETRY, WORK_BUDGET,
  SHADER_UNAVAILABLE, RESOURCES_UNAVAILABLE, ANALYSIS_UNAVAILABLE, SOURCE_CHANGED, SHADERS_PREPARING
};
enum class AmdFlowWriteStatus : uint32_t { UNKNOWN, WARMING, SCENE_CHANGE, WRITTEN };

struct AmdFlowReceiptDx12 {
  AmdFlowRefinement requested = AmdFlowRefinement::STANDARD;
  // Only the v2 entry can report a pending or unconfirmed tier.
  AmdFlowRefinement actual = AmdFlowRefinement::STANDARD;
  AmdFlowFallback fallback = AmdFlowFallback::NONE;
  AmdFlowWriteStatus write_status = AmdFlowWriteStatus::UNKNOWN;
  uint64_t product_id = 0;
  uint64_t source_generation = 0, source_sequence = 0;
  AnalysisExtent grid;
};

struct AmdFlowCompletionDx12 {
  AmdFlowRefinement actual = AmdFlowRefinement::PENDING;
  AmdFlowFallback fallback = AmdFlowFallback::NONE;
  AmdFlowWriteStatus write_status = AmdFlowWriteStatus::UNKNOWN;
  uint32_t restart_requests = 0;
  uint32_t restart_limit = 0;
};

static_assert(sizeof(AmdFlowReceiptDx12) == 48 && sizeof(AmdFlowCompletionDx12) == 20);

struct AmdFlowLocalWorkDx12 {
  static constexpr uint32_t TAPS_LIMIT = 1u;
  static constexpr uint32_t REVISITS_LIMIT = 2u;

  uint32_t restart_requests = 0;
  uint32_t restart_admitted = 0;
  uint32_t contour_requested_pixels = 0;
  uint32_t contour_admitted_pixels = 0;
  uint32_t requested_taps = 0;
  uint32_t requested_revisits = 0;
  uint32_t local_flags = 0;
  uint32_t applied_revisit_limit = 0;
  uint32_t admitted_taps = 0;
  uint32_t admitted_revisits = 0;
  uint32_t executed_revisits = 0;
  uint32_t motion_writes = 0;
  uint32_t confidence_only_writes = 0;
  uint32_t verified_unchanged = 0;
  bool available = false;
};

struct AmdFlowLocalCompletionV1Dx12 {
  AmdFlowCompletionDx12 completion;
  AmdFlowLocalWorkDx12 work;
};

static_assert(sizeof(AmdFlowLocalCompletionV1Dx12) == 80);

enum class AmdFlowCompletionState : uint32_t { PENDING, COMPLETE, UNAVAILABLE };

// Apply a successful completion read for this receipt's product_id.
inline void CompleteAmdFlowReceipt(AmdFlowReceiptDx12* receipt, const AmdFlowCompletionDx12& completion) noexcept {
  receipt->actual = completion.actual;
  if (completion.fallback != AmdFlowFallback::NONE) receipt->fallback = completion.fallback;
  receipt->write_status = completion.write_status;
}

inline void ApplyAmdFlowObservation(AmdFlowReceiptDx12* receipt, AmdFlowCompletionState state,
                                   const AmdFlowCompletionDx12& completion) noexcept {
  if (state == AmdFlowCompletionState::COMPLETE) {
    CompleteAmdFlowReceipt(receipt, completion);
  } else if (state == AmdFlowCompletionState::UNAVAILABLE && receipt->actual == AmdFlowRefinement::PENDING) {
    receipt->actual = AmdFlowRefinement::UNCONFIRMED;
  }
}

struct AmdAnalysisUse {
  AnalysisExtent grid;
  uint32_t x = 0, y = 0, width = 0, height = 0;
  AmdFlowReceiptDx12 refinement;
};

inline AmdAnalysisUse ObserveAmdAnalysis(AnalysisExtent grid, AnalysisExtent full, const FrameDx12& source,
                                        MotionSourceDx12 motion_source, const OutputDx12& delivered,
                                        AmdFlowReceiptDx12 refinement = {}) {
  if (delivered.source_generation != source.source_generation || delivered.source_sequence != source.source_sequence) return {};
  const bool same_source = refinement.source_generation == source.source_generation
      && refinement.source_sequence == source.source_sequence;
  // A lazy allocation can fall back after creation. The same source may also report a more specific HQ fallback.
  if (same_source && refinement.grid != grid && refinement.fallback != AmdFlowFallback::NONE
      && refinement.grid == AmdAnalysisExtent(full.width, full.height)) {
    grid = refinement.grid;
  }
  const bool exact = same_source && refinement.grid == grid;
  const bool warming = exact && refinement.requested == AmdFlowRefinement::HIGH
      && refinement.write_status == AmdFlowWriteStatus::WARMING;
  if (motion_source != MotionSourceDx12::AMD_ESTIMATED || (!delivered.motion_ready && !warming)) return {};
  const bool cropped = source.visible_width != 0 && source.visible_height != 0
      && source.visible_x < full.width && source.visible_y < full.height
      && source.visible_width <= full.width - source.visible_x && source.visible_height <= full.height - source.visible_y;
  return {.grid = grid, .x = (cropped ? source.visible_x : 0u), .y = (cropped ? source.visible_y : 0u),
          .width = (cropped ? source.visible_width : full.width),
          .height = (cropped ? source.visible_height : full.height), .refinement = (exact ? refinement : AmdFlowReceiptDx12{})};
}

using RecordWithMotionSourceDx12Fn = Result (*)(
    void*, const FrameDx12*, OutputDx12*, MotionSourceDx12*) noexcept;
// Optional v4 recorder for the source's explicitly decoded current motion.
// Reset still invalidates history; the normalizer keeps this current vector.
using RecordCurrentGuidesDx12Fn = Result (*)(void*, const FrameDx12*, OutputDx12*, MotionSourceDx12*, bool) noexcept;
using RecordSceneGuidesDx12Fn = Result (*)(
    void*, const FrameDx12*, OutputDx12*, MotionSourceDx12*, const SceneMotionDx12*) noexcept;

// Retain the proven sparse encoding for StoredEmpty in ComposeCS.
// The ordinary decoded texture remains available without a camera or D.
// Scales are current-to-previous pixels in the active velocity rectangle.
struct SparseMotionDx12 {
  ID3D12Resource* packed = nullptr;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  uint32_t width = 0, height = 0;
  float bias_x = 0.f, bias_y = 0.f, scale_x = 0.f, scale_y = 0.f;
  uint32_t curve = 0, flipped = 0;
  // These tags occupy the old x64 padding. R8 is a separate coverage
  // plane alongside already decoded UVs, never packed game velocity.
  enum class Empty : uint32_t { X_ZERO, XY_ZERO = 0x30305958u, COVERAGE_R8 = 0x38525643u };
  Empty empty = Empty::X_ZERO;

  bool Masked() const noexcept {
    return empty == Empty::COVERAGE_R8 && packed && format == DXGI_FORMAT_R8_UINT;
  }
};
static_assert(sizeof(void*) != 8 || sizeof(SparseMotionDx12) == 48);

// Upstream game camera intrinsics and its view rotation, when available.
// A rotation-only camera can inform a solve without claiming translation.
struct SceneLensDx12 {
  float x = 0.f, y = 0.f;
  bool turn_known = false;
  float turn[3]{};
};

// Source facts for the optional Scene Feed composer. The key belongs to the
// observed depth target, never to a rotating import or normalization slot.
// Zero leaves SDK inputs and directly supplied pass data out of depth learning.
struct CompositionSourceDx12 {
  uint64_t observed_depth = 0;
  float vertical_focal = 0.f;
  bool orthographic = false;
  SceneLensDx12 lens;
};

// Optional ABI 4 companion entry points. Record also returns true for a
// history-only frame. Submit exactly once after executing a recorded list.
// The output is sampled on that list by the existing guide normalizer.
struct SceneCompositionDx12 {
  ID3D12Resource* motion = nullptr;
  uint32_t width = 0, height = 0;
  bool with_vectors = false, fitted = false, layered = false;
  bool camera_resting = false;  // Applies to the reconstruction, not to input M/D.
  bool decoded_only = false;  // The composer only converted game M. No camera fill ran.

  bool Bind(FrameDx12& frame) const noexcept {
    if (!motion || !width || !height || frame.reset || (frame.native_motion && !with_vectors)) return false;
    frame.native_motion = motion;
    frame.motion_view_scale_x = frame.motion_view_scale_y = 1.f;
    frame.motion_view_offset_x = frame.motion_view_offset_y = 0.f;
    // Composer writes current-to-previous pixels of its active output.
    frame.motion_to_uv_x = 1.f / static_cast<float>(width);
    frame.motion_to_uv_y = 1.f / static_cast<float>(height);
    frame.motion_includes_jitter = false;
    return true;
  }
};

using RecordSceneComposeDx12Fn = bool (*)(
    void*, const FrameDx12*, const SceneMotionDx12*, uint64_t, SceneCompositionDx12*, const SparseMotionDx12*,
    CompositionSourceDx12) noexcept;
// An optional v4 entry point carries explicit flags. Older callers pass
// CompositionSourceDx12 by value, so its size and padding must not change.
inline constexpr uint32_t SCENE_COMPOSE_PICTURE_LAYERS = 1u;
// Raw depth can be usable before its convention is known. In that case
// native_depth_inverted remains a sampling hint, not an observation.
inline constexpr uint32_t SCENE_COMPOSE_DEPTH_DIRECTION_UNKNOWN = 2u;
using RecordSceneComposeOptionsDx12Fn = bool (*)(
    void*, const FrameDx12*, const SceneMotionDx12*, uint64_t, SceneCompositionDx12*, const SparseMotionDx12*,
    CompositionSourceDx12, uint32_t) noexcept;
using SubmitSceneComposeDx12Fn = void (*)(void*, ID3D12CommandQueue*) noexcept;

// Optional companion extension. The base v4 result stays the same size.
// Values below already use the near-one Z of the normalized FG inputs.
// A fit can be several frames old. Its age is not a new frame identity.
enum class GeneratorCameraSourceDx12 : uint8_t { NONE, GAME, FIT, CONFIGURED };
struct SceneGeneratorCameraDx12 {
  using Source = GeneratorCameraSourceDx12;
  std::array<float, 16> view{}, clip_to_previous{};
  uint64_t discovery_generation = 0;
  float vertical_fov = 0.f;
  uint32_t age = 0;
  Source matrix = Source::NONE, lens = Source::NONE;
  bool pose = false;

  bool Available() const noexcept { return matrix != Source::NONE || lens != Source::NONE || pose; }

  float Focal(float fallback = 0.f) const noexcept {
    if (!vertical_fov || (fallback > 0.f && lens == Source::FIT)) return fallback;
    return 1.f / std::tan(.5f * vertical_fov);
  }

  template <typename Clip>
  void Apply(float* destination, Clip& clip, bool reset) const noexcept {
    if (reset) return;
    if (pose) std::copy(view.begin(), view.end(), destination);
    if (matrix != Source::NONE && !clip) clip = clip_to_previous;
  }
};
using ReadSceneGeneratorCameraDx12Fn = bool (*)(void*, uint64_t, uint64_t, SceneGeneratorCameraDx12*) noexcept;

struct StandaloneEstimatedGuidesDx12 {
  ID3D12Resource* motion = nullptr;
  ID3D12Resource* depth = nullptr;
  uint64_t reference_sequence = 0;
};

// Both calls are serialized with Record on the source owner. Enqueue only
// follows a real Execute and submits the current model and guide conversion
// ahead of the caller's existing guide completion Signal on the same queue.
using EnableStandaloneEstimateDx12Fn = void (*)(void*, ID3D12CommandQueue*) noexcept;
using EnqueueStandaloneEstimateDx12Fn = bool (*)(void*, const FrameDx12*, StandaloneEstimatedGuidesDx12*) noexcept;

// The prefix keeps the retained scene copy and model packing on the DIRECT
// owner. Only the packed tensor crosses to the model's compute queue.
struct StandaloneDepthPrefixDx12 {
  ID3D12GraphicsCommandList* commands = nullptr;
  ID3D12CommandQueue* owner = nullptr;
  ID3D12CommandQueue* compute = nullptr;
  ID3D12Fence* depth_fence = nullptr;
  uint64_t depth_value = 0;
  bool recorded = false;
  bool packed = false;
};

struct SubmittedDx12 {
  ID3D12Fence* fence = nullptr;
  uint64_t value = 0;
  uint64_t source_generation = 0, source_sequence = 0;
  uint32_t slot = 0;
};

// Bundled optional producer/consumer pair; these types do not change the frame ABI.
struct MediaTicketDx12 {
  uint64_t producer = 0, epoch = 0, sample = 0;
  uint64_t owner = 0;  // one output route; never reused after that route retires

  bool operator==(const MediaTicketDx12&) const = default;
};

struct MediaImageDx12 {
  uint32_t width = 0, height = 0;
  uint32_t left = 0, top = 0, visible_width = 0, visible_height = 0;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  DXGI_COLOR_SPACE_TYPE space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;

  bool operator==(const MediaImageDx12&) const = default;
};

struct StageMediaDx12 {
  ID3D12Resource* color = nullptr;
  ID3D12Fence* available = nullptr;
  uint64_t available_value = 0;
  MediaTicketDx12 ticket;
  MediaImageDx12 analysis;
  MediaImageDx12 target;
  int64_t deadline_qpc = 0;
  int64_t retain_until_qpc = 0;
};

struct StagedMediaDx12 {
  // Take a reference before releasing the context. The producer must not
  // overwrite color until both its own write and this backend read retire.
  ID3D12Fence* retired = nullptr;
  uint64_t retired_value = 0;
};

// A Stage READY result accepts an asynchronous job, not a current frame.
// color is a dedicated, shader-readable COMMON Texture2D leased to the worker.
// With both native pointers and available_value unset, READY is advisory only
// and acquires no lease. Use the same image/ticket/deadline for real submission.
// deadline_qpc bounds unselected work; retain_until_qpc bounds an already-ready ticket.
// Only the actual visible-frame owner can supply a confirmed ticket to RecordMedia.
using StageMediaDx12Fn = Result (*)(void*, const StageMediaDx12*, StagedMediaDx12*) noexcept;
using RecordMediaDx12Fn = Result (*)(void*, const FrameDx12*, const MediaTicketDx12*, OutputDx12*) noexcept;
using RetireMediaDx12Fn = void (*)(void*, uint64_t) noexcept;

// Optional Record extensions use this signature with the ABI 4 layouts.
// v1 reports a fixed tier. v2 negotiates asynchronous per-frame selection.
// A repeated source returns its existing product even when the request changes.
using RecordAmdFlowDx12Fn = Result (*)(void*, const FrameDx12*, const MediaTicketDx12*, AmdFlowRefinement,
                                     OutputDx12*, MotionSourceDx12*, AmdFlowReceiptDx12*) noexcept;
using RecordAmdFlowWithDepthPrefixDx12Fn = Result (*)(void*, const FrameDx12*, AmdFlowRefinement,
    OutputDx12*, MotionSourceDx12*, AmdFlowReceiptDx12*, StandaloneDepthPrefixDx12*) noexcept;
// Keeps the ABI 4 frame and output layouts available to existing companions.
// The ResolvedGuides export records a whole-domain SDK depth. ReadDepthCoverage
// reports the model candidate's coverage before the ordered plane selection.
using RecordSharedGuidesDx12Fn = Result (*)(void*, const FrameDx12*, AmdFlowRefinement,
    OutputDx12*, MotionSourceDx12*, AmdFlowReceiptDx12*, StandaloneDepthPrefixDx12*, DepthPolicy) noexcept;
enum class DepthCoverage : uint32_t { UNAVAILABLE, PENDING, FULL, INCOMPLETE };
using ReadDepthCoverageDx12Fn = DepthCoverage (*)(void*, const OutputDx12*, ID3D12Fence*, uint64_t) noexcept;
// A product id refers to one recorded AMD output until its slot is recycled.
// This reports the GPU write gate only, independently of downstream consumption.
using ReadAmdFlowStatusDx12Fn = AmdFlowWriteStatus (*)(uint64_t product_id) noexcept;
// Optional GPU completion for the exact product. False leaves the destination
// unchanged. Restart counts are raw GPU requests and the applicable limit;
// both are zero for products without a dynamic budget.
using ReadAmdFlowCompletionDx12Fn = bool (*)(uint64_t product_id, AmdFlowCompletionDx12* completion) noexcept;
// v2 polling distinguishes an in-flight product from unavailable evidence.
using QueryAmdFlowCompletionDx12Fn = AmdFlowCompletionState (*)(
    uint64_t product_id, AmdFlowCompletionDx12* completion) noexcept;
// Optional versioned query for the same product and fence. Only COMPLETE writes
// the destination. Fixed-tier products complete with work.available == false.
using QueryAmdFlowLocalCompletionV1Dx12Fn = AmdFlowCompletionState (*)(
    uint64_t product_id, AmdFlowLocalCompletionV1Dx12* completion) noexcept;


// Optional companion extensions. They do not change the base v4 frame ABI.
struct CameraEstimateDx12 {
  float view[16]{}, projection[16]{};
  uint64_t epoch = 0, sequence = 0;
  uint32_t visible_x = 0, visible_y = 0, visible_width = 0, visible_height = 0;
  bool reset_history = false;
};
using EnableCameraDx12Fn = bool (*)(void*, const Shader*) noexcept;
using CameraDeviceIdentityDx12 = DeviceIdentityDx12;
using EnableCameraWithDeviceIdentityDx12Fn = bool (*)(void*, const Shader*, CameraDeviceIdentityDx12) noexcept;
using EnableCameraWithDepthDomainDx12Fn = bool (*)(void*, const Shader*, const Shader*, CameraDeviceIdentityDx12) noexcept;
using ReadCameraDx12Fn = bool (*)(void*, uint64_t, uint64_t, CameraEstimateDx12*) noexcept;

inline constexpr uint32_t CAMERA_SAMPLE_COUNT_DX12 = 192;
enum class CameraSampleDepthDx12 : uint32_t { UNAVAILABLE, NATIVE_DEVICE, ESTIMATED_RELATIVE_INVERSE };
struct CameraSampleFrameDx12 {
  uint64_t epoch = 0, sequence = 0;
  uint32_t visible_x = 0, visible_y = 0, visible_width = 0, visible_height = 0;
  CameraSampleDepthDx12 depth = CameraSampleDepthDx12::UNAVAILABLE;
  bool native_depth_inverted = false;  // Original native input, before near-one normalization.
  bool jitter_known = false;
  bool motion_is_unjittered = false;  // The normalized native vector guide; optical flow follows the raster.
  float raster_jitter_u = 0.f, raster_jitter_v = 0.f;  // Offsets in full source UV.
};
struct CameraSamplesDx12 {
  CameraSampleFrameDx12 current, previous;
  // Current UV, previous UV, current depth, previous depth, confidence, visibility.
  // UV is local to each visible rect and corrected when jitter_known. Native
  // depth is near-one device depth. Estimated depth is relative inverse depth.
  float samples[CAMERA_SAMPLE_COUNT_DX12][8]{};
};
// Same owner serialization as ReadCamera. Returns the newest readable pair in
// epoch strictly before before_sequence, without waiting or consuming the solve.
// On false the output is untouched. History only validates the sample pair's source.
using ReadCameraSamplesDx12Fn = bool (*)(void*, uint64_t, uint64_t, CameraSamplesDx12*) noexcept;
enum class CameraReadStageDx12 : uint32_t {
  INVALID_INPUT, DISABLED, NO_MATCHING_SAMPLE, PENDING, WRONG_FRAME, READBACK_FAILED, FIT_REJECTED, READY,
  GATHER_RESOURCE_MISMATCH, DEPTH_DOMAIN_UNCONFIRMED, DEPTH_MAP_CONSUMER_REQUIRED, DEPTH_DOMAIN_REJECTED,
  ESTIMATED_DEPTH_NOT_CURRENT_VIEW, CPU_SOURCE_UNAVAILABLE
};
enum class CameraFitCodeDx12 : uint32_t {
  NOT_ATTEMPTED, READY, NO_PAIR, TOO_FEW_MATCHES, DEGENERATE_GEOMETRY, UNOBSERVABLE_CALIBRATION,
  NON_RIGID_GEOMETRY, INCONSISTENT_PROJECTION, HELD_OUT_MISMATCH,
  INVALID_MEASURED_PROJECTION, ESTIMATED_DEPTH_GAUGE, INVALID_CLIP_PROJECTION, RELATIVE_DEPTH_NOT_CURRENT_VIEW
};
// Optional status from the same consuming camera read. No extra GPU work or polling.
struct CameraReadStatusDx12 {
  CameraReadStageDx12 stage = CameraReadStageDx12::INVALID_INPUT;
  CameraFitCodeDx12 fit_code = CameraFitCodeDx12::NOT_ATTEMPTED;
  uint32_t fit_matches = 0, fit_inliers = 0;
  uint32_t held_out_matches = 0, held_out_inliers = 0;
  float held_out_p80_px = 0.f, held_out_p80_depth = 0.f;
};
using ReadCameraWithStatusDx12Fn = bool (*)(void*, uint64_t, uint64_t, CameraEstimateDx12*, CameraReadStatusDx12*) noexcept;
struct CameraDepthMapDx12 {
  float scale = 1.f, bias = 0.f;
  bool Needed() const noexcept { return scale != 1.f || bias != 0.f; }
};
using ReadCameraWithDeviceDepthDx12Fn = bool (*)(void*, uint64_t, uint64_t, CameraEstimateDx12*, CameraReadStatusDx12*, CameraDepthMapDx12*) noexcept;
using DiscardCameraDx12Fn = void (*)(void*, const FrameDx12*) noexcept;
using CommitDx12Fn = void (*)(void*, const SubmittedDx12*) noexcept;
using CreateDx12Fn = Result (*)(const CreateDx12*, void**) noexcept;
using RecordDx12Fn = Result (*)(void*, const FrameDx12*, OutputDx12*) noexcept;
// The caller releases its context only after the final GPU reader completes.
using DestroyDx12Fn = void (*)(void*) noexcept;

}  // namespace renodx::addons::dlss5::temporal_backend
