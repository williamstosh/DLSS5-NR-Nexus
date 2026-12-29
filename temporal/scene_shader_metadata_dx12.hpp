/*
 * Copyright (C) 2026
 * Portions adapted from MFG Unlocker v1.8.2, live_d3d12.cpp
 * Copyright (c) 2026 Michael Robles
 * SPDX-License-Identifier: MIT
 */
#pragma once

#if __has_include(<include/reshade_api_pipeline.hpp>)
#include <include/reshade_api_pipeline.hpp>
#else
#include <reshade_api_pipeline.hpp>
#endif

#include <algorithm>
#include <array>
#include <span>

#include "../third_party/mfg-unlocker/source/native/scene_feed/d3d12_bindings.h"

namespace renodx::addons::dlss5::scene_feed::shader_dx12 {
namespace api = reshade::api;
namespace bind = ::scene_feed::d3d12_bindings;

struct Shader {
  ::scene_feed::shader_threads::Group threads{};
  bool reflected = false;
  bool graphics_writes = false;
  uint32_t count = 0;
  std::array<bind::ShaderRegisters, 64> ranges{};
};

inline Shader Read(const api::shader_desc& code, std::span<const api::pipeline_subobject> graphics = {}) {
  Shader shader{};
  if (graphics.empty()) {
    shader.threads = ::scene_feed::shader_threads::Read(code.code, code.code_size);
  }
  const auto reflect = [&](const api::shader_desc& stage, Shader* info) {
    info->reflected = bind::ReadShader(stage.code, stage.code_size, info->ranges.data(),
                                      static_cast<uint32_t>(info->ranges.size()), info->count);
    info->graphics_writes = !graphics.empty() && info->reflected
        && std::ranges::any_of(std::span(info->ranges).first(info->count), [](const auto& range) {
             return range.kind == bind::Register::eWrite;
           });
  };
  reflect(code, &shader);
  if (!graphics.empty() && shader.reflected && !shader.graphics_writes) {
    // Replaying the compositor also runs its vertex shader. Keep its UAV
    // declarations out of the pixel reads used for scene discovery.
    for (const auto& vertex : graphics) {
      if (vertex.type != api::pipeline_subobject_type::vertex_shader || !vertex.count || !vertex.data) continue;
      Shader vs{};
      reflect(*static_cast<const api::shader_desc*>(vertex.data), &vs);
      shader.graphics_writes = vs.graphics_writes;
      break;
    }
  }
  return shader;
}

}  // namespace renodx::addons::dlss5::scene_feed::shader_dx12
