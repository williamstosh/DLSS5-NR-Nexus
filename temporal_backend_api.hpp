/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <d3d12.h>
#include <dxgi1_4.h>

#include <cstddef>
#include <cstdint>

namespace renodx::addons::dlss5::temporal_backend {

inline constexpr uint32_t ABI_VERSION = 4;
inline constexpr uint32_t RING_SIZE = 8;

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


using CommitDx12Fn = void (*)(void*, const SubmittedDx12*) noexcept;
using CreateDx12Fn = Result (*)(const CreateDx12*, void**) noexcept;
using RecordDx12Fn = Result (*)(void*, const FrameDx12*, OutputDx12*) noexcept;
// The caller releases its context only after the final GPU reader completes.
using DestroyDx12Fn = void (*)(void*) noexcept;

}  // namespace renodx::addons::dlss5::temporal_backend