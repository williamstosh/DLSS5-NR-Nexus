/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
// Camera-relative projection convention adapted from EldenRingDLSS.
// Copyright (c) 2026 Mason Petrosky. See THIRD_PARTY_NOTICES.md.
#pragma once

#include <d3d12.h>

#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>

#include "scene_program.hpp"
#include "../third_party/mfg-unlocker/source/native/scene_feed/live_policy.h"

namespace renodx::addons::dlss5::scene_feed::shader_dx12 {

// A separate method keeps older readers from treating tN, spaceM as tN
// in the default space. The register is relative to the declared range,
// never to the start of the heap or to the compacted image array.
struct DepthSrv {
  uint32_t reg = UINT32_MAX, space = 0, format = 0;
  bool direct = false;

  uint32_t Offset(uint32_t actual_space, uint32_t base, uint64_t count) const noexcept {
    return space && space == actual_space && reg >= base && reg - base < count ? reg - base : UINT32_MAX;
  }

  bool Fits(DXGI_FORMAT view) const noexcept {
    if (!space || (format && format != static_cast<uint32_t>(view))) return false;
    return view == DXGI_FORMAT_R32_FLOAT || view == DXGI_FORMAT_R16_UNORM
        || view == DXGI_FORMAT_R24_UNORM_X8_TYPELESS || view == DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
  }
};

// The indices refer to this draw/dispatch's compacted arrays. Resolve them
// while visiting actual views so a null descriptor, a heap offset or a
// nonzero register space cannot shift a shader role to another texture.
struct Targets {
  std::shared_ptr<const database::program::Bindings> program;
  uint32_t color = UINT32_MAX, depth = UINT32_MAX, motion = UINT32_MAX, history = UINT32_MAX;
  uint32_t output = UINT32_MAX;
  uint32_t dimensions = UINT32_MAX, jitter = UINT32_MAX, reset = UINT32_MAX;
  uint32_t camera = UINT32_MAX, fsr = UINT32_MAX;
  uint32_t hudless = UINT32_MAX, ui = UINT32_MAX;
  std::shared_ptr<const database::program::Bindings> vertex_program;
  uint32_t vertex_camera = UINT32_MAX;
  uint32_t next_color = UINT32_MAX, next_history = UINT32_MAX;
  uint32_t next_motion = UINT32_MAX, next_depth = UINT32_MAX;

  bool Temporal() const noexcept {
    return program && (program->pass == "taa" || program->pass == "taau" || program->pass == "tsr");
  }

  DepthSrv SpacedDepth() const noexcept {
    if (!program) return {};
    const auto& site = program->Get(database::Field::DEPTH);
    if (!site.Known() || site.method != "shader.srv.space" || site.value != "srv" || site.count != 2
        || site.slot == UINT32_MAX || !site.words[1]) return {};
    return {site.slot, site.words[1], site.format, site.Direct()};
  }

  void View(uint32_t slot, uint32_t index, DXGI_FORMAT format, bool write, bool pixel = false) noexcept {
    using database::Field;
    if (!program || slot == UINT32_MAX) return;
    if (write) {
      if (!pixel) {
        // A shader can read an older history and write its successor,
        // or read object velocity and write a different motion encoding.
        // Neither destination is automatically the displayed picture.
        const auto producer = [&](Field role, uint32_t& target) {
          const auto& field = program->GetWrite(role);
          if (field.slot != slot || !field.Direct() || !field.Fits(format)
              || field.method != "shader.uav" || field.value != "uav") return false;
          target = index;
          return true;
        };
        if (producer(Field::COLOR, next_color) || producer(Field::HISTORY, next_history)
            || producer(Field::MOTION, next_motion) || producer(Field::DEPTH, next_depth)) return;
      }
      const auto& result = program->Get(Field::PASS);
      if (result.method == "shader.output" && result.slot == slot && result.Fits(format)
          && result.value == (pixel ? "rtv" : "uav")) {
        output = index;
      }
      return;
    }
    // Keep both learning and confirmed locations. Only a confirmed role
    // can reserve this texture or exclude it from another candidate set.
    if (program->Get(Field::COLOR).Srv(slot, format)) color = index;
    if (program->Get(Field::DEPTH).Srv(slot, format)) depth = index;
    if (program->Get(Field::MOTION).Srv(slot, format)) motion = index;
    if (program->Get(Field::HISTORY).Srv(slot, format)) history = index;
    if (program->Get(Field::HUDLESS).Srv(slot, format)) hudless = index;
    if (program->Get(Field::UI).Srv(slot, format)) ui = index;
  }

  void Constant(uint32_t reg, uint32_t root, uint32_t index) noexcept {
    if (!program) return;
    const auto assign = [&](database::Field field, uint32_t* position) {
      const auto& site = program->Get(field);
      if (!site.Direct() || site.count < 2 || site.slot == UINT32_MAX) return;
      if ((site.method == "shader.cbv" && site.slot == reg)
          || (site.method == "shader.root-cbv" && site.slot == root)) {
        *position = index;
      }
    };
    assign(database::Field::DIMENSIONS, &dimensions);
    assign(database::Field::JITTER, &jitter);
    assign(database::Field::RESET, &reset);
    assign(database::Field::CAMERA, &camera);
    assign(database::Field::SR, &fsr);
    // cbFSR2 starts with the render size in both SDK layouts. This
    // identifies a preferred upload, not the final display pass.
    if (dimensions == index && !program->Get(database::Field::SR).Known()
        && (program->pass == "fsr2-accumulate" || program->pass == "fsr2-rcas")) {
      const auto& size = program->Get(database::Field::DIMENSIONS);
      if (size.count == 2 && !size.words[1] && size.value == "uint2") fsr = index;
    }
  }

  void VertexConstant(uint32_t reg, uint32_t index) noexcept {
    if (!vertex_program || reg == UINT32_MAX) return;
    const auto& site = vertex_program->Get(database::Field::CAMERA);
    if (site.Direct() && site.method == "shader.cbv" && site.slot == reg) {
      vertex_camera = index;
    }
  }

  // Read current CPU-visible constants only. The caller shares each mapped
  // range with normal discovery and never feeds a delayed sample into this
  // path. A failed read leaves just that field to the existing finder.
  template <class Offer, class Sample, class FindRegion>
  void Read(Offer* offer, Sample sample, FindRegion find_region,
            const std::array<double, 16>* prior_projection = nullptr) const {
    namespace policy = ::scene_feed::live_policy;
    using database::Field;
    // The vertex observation is tied to its own scene DSV. A register with
    // the same number in a pixel shader can refer to an unrelated range.
    const bool vertex = !program;
    if (vertex && (!vertex_program || vertex_camera == UINT32_MAX)) return;
    const auto& layout = (vertex ? *vertex_program : *program);
    std::span<const float> vertex_block;
    if (vertex) {
      vertex_block = sample(vertex_camera);
    }
    const auto source_for = [&](Field field, uint32_t fallback) {
      if (!vertex) return fallback;
      const auto& site = layout.Get(field);
      return site.Direct() && site.method == "shader.cbv" && site.slot == layout.Get(Field::CAMERA).slot
          ? vertex_camera : UINT32_MAX;
    };
    const auto values = [&](Field field, uint32_t source, uint32_t words, uint32_t offset = 1) {
      const auto& site = layout.Get(field);
      source = source_for(field, source);
      if (source == UINT32_MAX || offset >= site.count || site.words[offset] % sizeof(float)) {
        return std::span<const float>{};
      }
      const auto start = site.words[offset] / sizeof(float);
      std::span<const float> block = vertex_block;
      if (!vertex) {
        block = sample(source);
      }
      if (start > block.size() || words > block.size() - start) return std::span<const float>{};
      return block.subspan(start, words);
    };
    const auto& size = layout.Get(Field::DIMENSIONS);
    bool measured = false;
    if (const auto extents = values(Field::DIMENSIONS, dimensions, 2); !extents.empty()) {
      const auto origin = values(Field::DIMENSIONS, dimensions, 2, 2);
      const auto x = (origin.empty() ? offer->region.x : std::bit_cast<uint32_t>(origin[0]));
      const auto y = (origin.empty() ? offer->region.y : std::bit_cast<uint32_t>(origin[1]));
      const auto w = offer->color.width, h = offer->color.height;
      uint32_t width = 0, height = 0;
      if (size.value == "uint2") {
        width = std::bit_cast<uint32_t>(extents[0]);
        height = std::bit_cast<uint32_t>(extents[1]);
      } else if (size.value == "render-fraction" && !offer->region.part
                 && extents[0] > 0 && extents[0] <= 1 && extents[1] > 0 && extents[1] <= 1) {
        width = static_cast<uint32_t>(std::round(w * extents[0]));
        height = static_cast<uint32_t>(std::round(h * extents[1]));
      } else if (size.value == "float2" && extents[0] > 0 && extents[0] <= w && extents[1] > 0 && extents[1] <= h
                 && std::trunc(extents[0]) == extents[0] && std::trunc(extents[1]) == extents[1]) {
        width = static_cast<uint32_t>(extents[0]);
        height = static_cast<uint32_t>(extents[1]);
      }
      if ((size.count == 2 || !origin.empty()) && width && height && x < w && y < h && width <= w - x && height <= h - y) {
        offer->region = {width, height, width != w || height != h, x, y};
        measured = true;
      }
    }
    if (!measured) find_region();
    if (const auto current = values(Field::RESET, reset, 1); !current.empty()) {
      const auto& type = layout.Get(Field::RESET).value;
      const auto n = std::bit_cast<uint32_t>(current[0]);
      if (type == "flag") {
        offer->reset = n != 0;
      } else if (type == "counter") {
        offer->counter = n;
        offer->reset = n == 0;
      }
    }
    const auto& jitter_site = layout.Get(Field::JITTER);
    const std::string_view unit = jitter_site.value;
    const auto width = offer->region.width, height = offer->region.height;
    if (source_for(Field::JITTER, jitter) != UINT32_MAX && width && height && unit.size() >= 3) {
      const auto signs = unit.substr(unit.size() - 2);
      const auto space = unit.substr(0, unit.size() - 2);
      const bool packed = jitter_site.count == 2;
      const auto x_value = values(Field::JITTER, jitter, packed ? 2 : 1);
      const auto y_value = (packed ? x_value : values(Field::JITTER, jitter, 1, 2));
      if (!x_value.empty() && !y_value.empty() && signs.find_first_not_of("+-") == std::string_view::npos
          && (space == "ndc" || space == "pixels" || space == "uv" || space == "half-pixels")) {
        const bool pixels = space == "pixels" || space == "half-pixels";
        const float scale = (space == "ndc" || space == "half-pixels" ? .5f : 1.f);
        const float x = x_value.front() * (pixels ? scale : width * scale);
        const float y = y_value.back() * (pixels ? scale : height * scale);
        if (std::abs(x) <= 1.f && std::abs(y) <= 1.f) {
          offer->jitter_x = (signs[0] == '-' ? -x : x);
          offer->jitter_y = (signs[1] == '-' ? -y : y);
          offer->phase = true;
        }
      }
    }

    if (source_for(Field::CAMERA, camera) == UINT32_MAX) return;
    const auto& site = layout.Get(Field::CAMERA);
    std::array<float, 11> coefficients;
    if (site.value == "clip-to-prev" && site.count == 2) {
      const auto matrix = values(Field::CAMERA, camera, 16);
      if (!matrix.empty() && policy::UnrealCamera(matrix.data(), coefficients.data())) {
        offer->clip_to_previous = coefficients;
      }
      return;
    }
    const bool relative = site.value == "vp-prev" && site.count == 5;
    const bool pair = relative || (site.value == "vp-prev" && site.count == 3);
    if (!pair && !(site.value == "vp" && site.count == 2)) return;

    // SceneInfo's previous VP is stable. The camera-relative layout packs
    // columns and applies the current raster shift to both matrices.
    using Matrix = std::array<double, 16>;
    const auto read_vp = [&](uint32_t word, Matrix* result) {
      const auto source = values(Field::CAMERA, camera, 16, word);
      if (source.empty()) return false;
      for (uint32_t i = 0; i < 16; ++i) {
        if (!std::isfinite(source[i])) return false;
        (*result)[relative ? i : 4 * (i % 4) + i / 4] = source[i];
      }
      if ((word == 1 || relative) && offer->phase && width && height) {
        const double dx = 2. * offer->jitter_x / width;
        const double dy = 2. * offer->jitter_y / height;
        for (uint32_t i = 0; i < 4; ++i) {
          (*result)[i] -= dx * (*result)[12 + i];
          (*result)[4 + i] += dy * (*result)[12 + i];
        }
      }
      if (relative) {
        const auto position = values(Field::CAMERA, camera, 3, word + 2);
        if (position.empty() || !std::isfinite(position[0]) || !std::isfinite(position[1])
            || !std::isfinite(position[2])) return false;
        // Carry absolute transforms so a skipped source frame can still be
        // paired with whichever reference reached the consumer.
        for (uint32_t row = 0; row < 16; row += 4) {
          (*result)[row + 3] -= (*result)[row] * position[0] + (*result)[row + 1] * position[1]
                                + (*result)[row + 2] * position[2];
        }
      }
      return true;
    };
    Matrix current, inverse;
    if (!read_vp(1, &current)) return;
    if (!policy::Invert4(current.data(), inverse.data())) return;
    offer->world_to_clip = current;
    if (offer->reset) return;
    Matrix previous;
    if (pair) {
      if (!read_vp(2, &previous)) return;
      prior_projection = &previous;
    }
    if (!prior_projection) return;
    Matrix transform;
    policy::Multiply4(prior_projection->data(), inverse.data(), transform.data());
    if (!(transform[15] > 1.e-9)) return;
    std::array<float, 16> rows;
    for (uint32_t i = 0; i < 16; ++i) {
      rows[4 * (i % 4) + i / 4] = static_cast<float>(transform[i] / transform[15]);
    }
    if (policy::UnrealCamera(rows.data(), coefficients.data())) {
      offer->clip_to_previous = coefficients;
    }
  }
};

}  // namespace renodx::addons::dlss5::scene_feed::shader_dx12
