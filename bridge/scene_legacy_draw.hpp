/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <reshade.hpp>
#include <dxgiformat.h>

#include <cstdint>
#include <optional>
#include <span>

#include "../temporal/scene_depth_direction.hpp"
#include "../temporal/scene_rule.hpp"
#include "scene_legacy_types.hpp"

namespace renodx::addons::dlss5::bridge::legacy {

namespace api = reshade::api;
namespace database = ::renodx::addons::dlss5::scene_feed::database;

// All handles are borrowed. The key identifies a live allocation and
// subresource in one source device, including different views of it.
struct Surface {
  api::resource resource{};
  api::resource_view view{};
  uint64_t id = 0;
  api::format format = api::format::unknown;
  uint32_t width = 0, height = 0, subresource = 0, samples = 1, slot = 0;
  bool depth = false;
  uint32_t x = 0, y = 0, storage_height = 0;
  uint64_t writer = 0;  // Structural producer identity, retained by a saved version.
  explicit operator bool() const noexcept { return resource.handle != 0; }
  uint64_t Layout() const noexcept {
    if (!writer || !resource.handle) return 0;
    return database::Layout({writer, slot, static_cast<uint32_t>(format), subresource, samples});
  }
};

// Internal scene copies and state restoration can re-enter the same
// immediate API. Do not log them as new game work.
class ScopedIgnore {
  inline static thread_local unsigned depth_ = 0;

 public:
  ScopedIgnore() noexcept { ++depth_; }
  ~ScopedIgnore() { --depth_; }
  ScopedIgnore(const ScopedIgnore&) = delete;
  ScopedIgnore& operator=(const ScopedIgnore&) = delete;
  static bool Active() noexcept { return depth_ != 0; }
};

inline DXGI_FORMAT Dxgi(api::format format) noexcept {
  // ReShade also represents legacy formats by FourCCs.
  switch (format) {
    case api::format::intz:
    case api::format::d24_unorm_x8_uint: return DXGI_FORMAT_D24_UNORM_S8_UINT;
    case api::format::d16_unorm_s8_uint: return DXGI_FORMAT_D16_UNORM;
    case api::format::r8g8b8x8_unorm: return DXGI_FORMAT_R8G8B8A8_UNORM;
    case api::format::r8g8b8x8_unorm_srgb: return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    default:
      return static_cast<uint32_t>(format) <= DXGI_FORMAT_BC7_UNORM_SRGB
          ? static_cast<DXGI_FORMAT>(format) : DXGI_FORMAT_UNKNOWN;
  }
}

inline Image ToImage(const Surface& source, std::optional<bool> reversed = {}) noexcept {
  return {.handle = source.resource.handle, .key = source.id, .width = source.width, .height = source.height,
          .format = Dxgi(source.format), .subresource = source.subresource, .samples = source.samples,
          .view = source.view.handle, .reversed = scene_depth::RawInverted(reversed), .reversed_known = reversed.has_value(),
          .x = source.x, .y = source.y, .storage_height = source.storage_height};
}

struct Clip {
  bool upper_left = false, zero_to_one = false;
  float min_depth = 0.f, max_depth = 1.f;
};

// Sampler bindings include immutable material textures which never
// appear as targets in the scene graph. Only their view and unit matter.
struct Material {
  api::resource_view view{};
  uint32_t slot = 0;
  explicit operator bool() const noexcept { return view.handle != 0; }
};

// Resolved for one draw only. GL sampler uniforms can be reassigned without
// relinking the program. The camera position is in floats in the active bank.
struct ProgramInputs {
  uint64_t color = 0, depth = 0, motion = 0, history = 0;
  uint32_t camera = UINT32_MAX;
  bool tonemap = false;
};

struct Draw {
  api::command_list* list = nullptr;
  uint64_t sequence = 0, pipeline = 0;
  uint32_t order = 0, vertices = 0, instances = 0;
  bool indexed = false, compute = false, blend = false, depth_write = false;
  uint32_t color_mask = 15;
  api::viewport viewport{};
  std::span<const Surface> reads, colors;
  Surface depth;
  uint32_t first = 0, first_instance = 0;
  int32_t base_vertex = 0;
  bool direct = true;
  std::optional<bool> reversed;
  Surface displayed;
  bool blend_known = false;
  api::blend_factor src = api::blend_factor::one, dst = api::blend_factor::zero;
  api::blend_op op = api::blend_op::add;
  bool factors_known = false, mask_known = false;
  Clip (*clip)() noexcept = nullptr;
  std::span<const Material> materials;
  ProgramInputs program;
};

namespace raster {
inline void Replay(const Draw& draw) noexcept {
  if (draw.indexed) {
    draw.list->draw_indexed(draw.vertices, draw.instances, draw.first, draw.base_vertex, draw.first_instance);
  } else {
    draw.list->draw(draw.vertices, draw.instances, draw.first, draw.first_instance);
  }
}
}  // namespace raster

// One independently ranked image from the same base frame. Its read can
// precede the primary pass and its depth convention can differ from it.
struct Probe {
  Surface image;
  uint32_t order = 0;
  std::optional<bool> reversed;
  bool linked = false;
};

struct Pass {
  Surface color, depth, motion, history, output;
  uint64_t pipeline = 0, layout = 0;
  uint32_t order = 0;
  bool temporal = false, stable = false;
  bool motion_stable = false, depth_stable = false;
  std::optional<bool> reversed;
  api::viewport viewport{};
  uint32_t motion_order = 0, depth_order = 0;
  bool linked_motion = false, linked_depth = false;
  Probe alternate_motion, alternate_depth;
};

struct Demand {
  bool motion = false, depth = false, temporal = false, layers = false, camera = false;
  database::Api source_api = database::Api::SOURCE;
  bool Any() const noexcept { return motion || depth || temporal || layers || camera; }
};

// The render thread calls these synchronously. A Draw's spans are valid
// only for that callback. An edit may consume the original call only when
// it actually replayed it or committed its replacement.
struct Sink {
  void* context = nullptr;
  void (*draw)(void*, const Draw&) noexcept = nullptr;
  void (*clear)(void*, const Surface&, const float*, bool full) noexcept = nullptr;
  void (*transfer)(void*, const Surface& dst, const Surface& src, bool resolve, bool full, api::filter_mode) noexcept = nullptr;
  void (*destroy)(void*, api::resource) noexcept = nullptr;
  void (*descriptors)(void*, api::command_list*, api::shader_stage, api::pipeline_layout, uint32_t,
                      const api::descriptor_table_update&) noexcept = nullptr;
  void (*constants)(void*, api::command_list*, api::shader_stage, api::pipeline_layout, uint32_t, uint32_t, uint32_t,
                    const void*) noexcept = nullptr;
  void (*forget_program)(void*, uint64_t) noexcept = nullptr;
  void (*init)(void*, api::device*, const api::resource_desc&, const api::subresource_data*, api::resource_usage,
               api::resource) noexcept = nullptr;
  void (*copy)(void*, api::resource dst) noexcept = nullptr;
  void (*map)(void*, api::device*, api::resource, uint64_t, uint64_t, api::map_access, void**) noexcept = nullptr;
  void (*unmap)(void*, api::device*, api::resource) noexcept = nullptr;
  void (*update)(void*, api::device*, const void*, api::resource, uint64_t, uint64_t) noexcept = nullptr;
  bool (*temporal)(void*, const Draw&, const Pass&) noexcept = nullptr;
  bool (*edit)(void*, const Draw&) noexcept = nullptr;
  void (*skip)(void*) noexcept = nullptr;
  Clip (*clip)() noexcept = nullptr;
};

}  // namespace renodx::addons::dlss5::bridge::legacy
