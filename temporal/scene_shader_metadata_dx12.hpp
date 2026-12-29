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
#include <cstdint>
#include <cstring>
#include <span>

#include "scene_program.hpp"
#include "../third_party/mfg-unlocker/source/native/scene_feed/d3d12_bindings.h"

namespace renodx::addons::dlss5::scene_feed::shader_dx12 {
namespace api = reshade::api;
namespace bind = ::scene_feed::d3d12_bindings;

struct Shader {
  uint64_t fingerprint = 0;
  ::scene_feed::shader_threads::Group threads{};
  bool reflected = false;
  bool graphics_writes = false;
  database::program::Tag program{};
  database::program::Tag vertex_program{};
  uint32_t count = 0;
  std::array<bind::ShaderRegisters, 64> ranges{};
};

inline Shader Read(const api::shader_desc& code, std::span<const api::pipeline_subobject> graphics = {}) {
  Shader shader{};
  shader.program = database::program::Identify(database::Api::DX12, graphics.empty(), code.code, code.code_size);
  if (graphics.empty()) {
    shader.threads = ::scene_feed::shader_threads::Read(code.code, code.code_size);
  }
  // DXBC and DXIL containers carry their compiler checksum after the
  // magic. A stripped checksum leaves the normal discovery path intact.
  if (code.code && code.code_size >= 20 && std::memcmp(code.code, "DXBC", 4) == 0) {
    std::array<uint64_t, 2> digest;
    std::memcpy(digest.data(), static_cast<const uint8_t*>(code.code) + 4, sizeof(digest));
    if (digest[0] || digest[1]) {
      shader.fingerprint = database::Layout({digest[0], digest[1]});
    }
  }
  const auto reflect = [&](const api::shader_desc& stage, Shader* info) {
    info->reflected = bind::ReadShader(stage.code, stage.code_size, info->ranges.data(),
                                      static_cast<uint32_t>(info->ranges.size()), info->count);
    info->graphics_writes = !graphics.empty() && info->reflected
        && std::ranges::any_of(std::span(info->ranges).first(info->count), [](const auto& range) {
             return range.kind == bind::Register::eWrite;
           });
  };
  if (code.code && code.code_size) reflect(code, &shader);
  if (!graphics.empty()) {
    // Replaying the compositor also runs its vertex shader. Keep its UAV
    // declarations out of the pixel reads used for scene discovery.
    for (const auto& vertex : graphics) {
      if (vertex.type != api::pipeline_subobject_type::vertex_shader || !vertex.count || !vertex.data) continue;
      const auto& desc = *static_cast<const api::shader_desc*>(vertex.data);
      shader.vertex_program = database::program::Identify(database::Api::DX12, false, desc.code, desc.code_size, 0, 0, true);
      if (shader.reflected && !shader.graphics_writes) {
        Shader vs{};
        reflect(desc, &vs);
        shader.graphics_writes = vs.graphics_writes;
      }
      break;
    }
  }
  return shader;
}

}  // namespace renodx::addons::dlss5::scene_feed::shader_dx12
