/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <stdexcept>

#include "../temporal/scene_taa_dx12.hpp"

namespace renodx::addons::dlss5::scene_feed::taa_dx12::camera_test {

inline void CheckProgramCamera() {
  using database::Field;
  const auto require = [](bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
  };
  auto program = std::make_shared<database::program::Bindings>();
  program->pass = "taa";
  auto& camera = program->Get(Field::CAMERA);
  camera = {.state = database::State::CONFIRMED, .slot = 0, .method = "shader.cbv",
            .value = "vp-prev", .words = {0, 0, 288}, .count = 3};
  auto& phase = program->Get(Field::JITTER);
  phase = {.state = database::State::CONFIRMED, .slot = 0, .method = "shader.cbv",
           .value = "ndc-+", .words = {0, 168}, .count = 2};
  program->Get(Field::DIMENSIONS) = {.state = database::State::CONFIRMED, .slot = 0, .method = "shader.cbv",
                                   .value = "float2", .words = {0, 368}, .count = 2};
  program->Get(Field::RESET) = {.state = database::State::CONFIRMED, .slot = 0, .method = "shader.cbv",
                               .value = "counter", .words = {0, 352}, .count = 2};
  shader_dx12::Targets targets{.program = program};
  targets.Constant(0, 5, 2);
  std::array<float, 96> cb{};
  cb[92] = 1024;
  cb[93] = 512;
  cb[42] = .5f / cb[92];
  cb[43] = 1.f / cb[93];
  // Row-vector reverse-Z camera with an off-origin eye. Moving the eye
  // horizontally changes the coefficient multiplying device depth.
  const auto matrix = [&](uint32_t base, float tx, bool shifted) {
    cb[base] = 2;
    cb[base + 5] = 4;
    cb[base + 8] = (shifted ? -cb[42] : 0.f);
    cb[base + 9] = (shifted ? -cb[43] : 0.f);
    cb[base + 11] = 1;
    cb[base + 12] = tx;
    cb[base + 14] = .25f;
  };
  matrix(0, 1.f, true);
  matrix(72, 1.5f, false);
  Sampling history;
  uint32_t generation = 1;
  size_t available = cb.size();
  const auto observe = [&](uint64_t frame, uint32_t counter) {
    cb[88] = std::bit_cast<float>(counter);
    Offer offer{.color = {.width = 2048, .height = 1024}, .region = {2048, 1024},
                .frame = frame, .generation = generation, .shape = 11, .pipeline = 3,
                .guides_only = program->pass == "scene"};
    unsigned calls = 0;
    history.Observe(offer, 4, [&](size_t index, std::span<float> data) {
      require(index == 2 && ++calls == 1, "camera scanned or mapped unrelated constants");
      std::copy_n(cb.begin(), available, data.begin());
      return available;
    }, false, &targets);
    return offer;
  };
  auto pair = observe(1, 7);
  require(pair.world_to_clip && (*pair.world_to_clip)[2] == 0. && (*pair.world_to_clip)[6] == 0.
          && (*pair.world_to_clip)[3] == 1. && pair.clip_to_previous && (*pair.clip_to_previous)[2] == 2.f
          && pair.jitter_x == -.25f && pair.jitter_y == .5f, "row-vector pair or current phase was misinterpreted");
  cb[72] = std::numeric_limits<float>::quiet_NaN();
  pair = observe(2, 8);
  require(pair.world_to_clip && !pair.clip_to_previous && pair.phase, "bad previous matrix discarded current fields");
  cb[72] = 2;
  cb[0] = 0;
  pair = observe(3, 9);
  require(!pair.world_to_clip && !pair.clip_to_previous && pair.phase && pair.counter == 9u, "singular camera escaped");
  matrix(0, 1.f, true);
  camera.value = "vp";
  camera.count = 2;
  program->pass = "scene";
  require(!observe(4, 10).clip_to_previous, "single projection reused a different recipe");
  matrix(0, .75f, true);
  auto next = observe(5, 11);
  require(next.clip_to_previous && (*next.clip_to_previous)[2] == 1.f, "consecutive camera pair lost its translation");
  require(!observe(7, 13).clip_to_previous, "missing frame reused stale projection");
  require(!observe(8, 15).clip_to_previous, "counter discontinuity reused stale projection");
  ++generation;
  require(!observe(9, 16).clip_to_previous, "stream change reused stale projection");
  available = 8;
  require(!observe(10, 17).world_to_clip, "truncated projection accepted");
  available = cb.size();
  require(!observe(11, 18).clip_to_previous, "truncated frame became the reference");
  phase.words[2] = 176;
  phase.count = 3;
  cb[44] = cb[43];
  cb[43] = 100;
  require(observe(12, 19).jitter_y == .5f, "split phase read adjacent padding");

  // The Bridge must pair camera positions at actual delivery, not export
  // the previous draw's relative motion as an absolute transform.
  uintptr_t identity = 0;
  const std::array outputs{Binding{.resource = reinterpret_cast<ID3D12Resource*>(&identity),
                                   .width = 2048, .height = 1024, .format = DXGI_FORMAT_R16G16B16A16_FLOAT}};
  const fsr2_dx12::Pass pass{.writes = outputs, .targets = &targets, .pixel = false};
  auto bridge = SourceInputs(pass, [&](uint32_t) { return std::span(cb); });
  require(bridge && bridge->world_to_clip && (*bridge->world_to_clip)[3] == .75
          && (*bridge->world_to_clip)[2] == 0. && bridge->numbers.renderWidth == 1024,
          "scene-only compute dispatch did not publish stable absolute camera");
  camera.value = "clip-to-prev";
  bridge = SourceInputs(pass, [&](uint32_t) { return std::span(cb); });
  require(bridge && !bridge->world_to_clip, "clip-to-previous is not a world transform");

  auto vertex = std::make_shared<database::program::Bindings>();
  vertex->Get(Field::CAMERA) = {.state = database::State::CONFIRMED, .slot = 8, .method = "shader.cbv",
                              .value = "vp-prev", .words = {8, 384, 464, 48, 448}, .count = 5};
  vertex->Get(Field::JITTER) = {.state = database::State::CONFIRMED, .slot = 8, .method = "shader.cbv",
                              .value = "ndc+-", .words = {8, 264, 280}, .count = 3};
  vertex->Get(Field::DIMENSIONS) = {.state = database::State::CONFIRMED, .slot = 8, .method = "shader.cbv",
                                  .value = "render-fraction", .words = {8, 1376}, .count = 2};
  shader_dx12::Targets vs{.vertex_program = vertex};
  vs.Constant(8, 0, 1);
  vs.VertexConstant(7, 3);
  require(vs.vertex_camera == UINT32_MAX, "VS camera came from the pixel stage or another register");
  vs.VertexConstant(8, 2);
  std::array<float, 356> scene{};
  scene[344] = scene[345] = .5f;
  scene[66] = .5f / 1024;
  scene[70] = -1.f / 512;
  scene[12] = 8;
  scene[112] = 7;
  for (uint32_t start : {96u, 116u}) {
    scene[start] = 2;
    scene[start + 2] = scene[66];
    scene[start + 5] = 4;
    scene[start + 6] = scene[70];
    scene[start + 11] = .25f;
    scene[start + 14] = 1;
  }
  const auto vertex_frame = [&](bool viewport) {
    Offer frame{.color = {.width = 2048, .height = 1024}, .region = {2048, 1024}};
    if (viewport) {
      frame.region = {512, 256, true, 20, 40};
    }
    unsigned reads = 0;
    vs.Read(&frame, [&](uint32_t index) {
      require(index == 2 && ++reads == 1, "vertex constants were read more than once");
      return std::span(scene);
    }, [] {});
    return frame;
  };
  auto local = vertex_frame(false);
  require(local.world_to_clip && (*local.world_to_clip)[3] == -16. && (*local.world_to_clip)[2] == 0.
          && (*local.world_to_clip)[6] == 0. && local.jitter_x == .25f && local.jitter_y == .5f
          && local.clip_to_previous && (*local.clip_to_previous)[2] == 8.f && (*local.clip_to_previous)[3] == 0.f,
          "camera-relative vertex matrices need the eye translation and a common current phase");
  local = vertex_frame(true);
  require(local.region.width == 512 && local.region.height == 256 && local.region.x == 20
          && local.region.y == 40 && local.jitter_x == .125f, "render fraction replaced a measured viewport");
  scene[112] = std::numeric_limits<float>::quiet_NaN();
  local = vertex_frame(false);
  require(local.world_to_clip && !local.clip_to_previous, "missing previous eye erased absolute projection");
  scene[12] = std::numeric_limits<float>::quiet_NaN();
  local = vertex_frame(false);
  require(!local.world_to_clip && local.phase, "missing current eye became an absolute camera");
}

}  // namespace renodx::addons::dlss5::scene_feed::taa_dx12::camera_test
