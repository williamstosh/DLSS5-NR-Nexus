/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <stdexcept>

#include "../temporal/scene_camera_dx11.hpp"
#include "../temporal/scene_constants_dx11.hpp"

namespace {
using namespace renodx::addons::dlss5::scene_feed::dx11;

void Check(bool ok, const char* message) {
  if (!ok) throw std::runtime_error(message);
}

constexpr uint32_t WIDTH = 640, HEIGHT = 360;
constexpr float FOCAL = float(HEIGHT) / WIDTH;
constexpr std::array<float, 8> DX{0.f, -.25f, .25f, -.375f, .125f, -.125f, .375f, -.4375f};
constexpr std::array<float, 8> DY{-.1875f, .1875f, -.375f, -.0625f, .25f, -.25f, .0625f, .375f};

struct Fixture {
  Pass pass;
  Resources resources;
  SceneCameraHistory history;

  explicit Fixture(bool compute = true) {
    pass.compute = resources.constants_compute = compute;
    pass.frame = {.epoch = 1, .width = WIDTH * 2, .height = HEIGHT * 2};
    pass.shader.reflected = true;
    pass.shader.generation = 12;
    pass.shader.buffers.set(0).set(1);
    pass.shader.globals_registers = 1;
    pass.shader.view_registers = 4;
    pass.graph = {.temporal = true, .accepted = true, .layout = 3, .color = 0, .depth = 1, .motion = 2,
                  .history = 3, .output = 0, .width = WIDTH, .height = HEIGHT, .reversed = true};
    pass.input_count = 4;
    pass.output_count = 1;
    pass.inputs[0] = {.id = 10, .width = WIDTH, .height = HEIGHT, .kind = Kind::COLOR};
    pass.inputs[1] = {.id = 11, .width = WIDTH, .height = HEIGHT, .kind = Kind::DEPTH};
    pass.inputs[2] = {.id = 12, .width = WIDTH, .height = HEIGHT, .kind = Kind::MOTION};
    pass.inputs[3] = pass.outputs[0] = {.width = WIDTH * 2, .height = HEIGHT * 2, .kind = Kind::COLOR};
    resources.globals_bytes = resources.view_bytes = 512;
    resources.globals_offset = 256;
    resources.globals_size = resources.globals_valid_bytes = 16;
    resources.view_size = resources.view_valid_bytes = 64;
  }

  // A translating camera with an infinite, reverse-Z projection. The gate
  // must remove only raster jitter and retain x motion and z displacement.
  void Frame(uint32_t n, bool columns = false, float angle = 0.f, int phase = 0) {
    pass.frame.sequence = n + 1;
    pass.qpc = 100 * pass.frame.sequence;
    pass.inputs[3].id = 20 + (n % 2);
    pass.outputs[0].id = 21 - (n % 2);
    const std::array<float, 4> phase_values{DX[n % 8], -DY[n % 8]};
    std::memcpy(resources.globals.data(), phase_values.data(), sizeof(phase_values));
    const uint32_t sample = (n + phase) % 8;
    const float x = 2 * DX[sample] / WIDTH, y = -2 * DY[sample] / HEIGHT;
    const float tx = 1.f + float(n) / 32, tz = 0.5f + float(n) / 64;
    const float c = std::cos(angle), s = std::sin(angle);
    std::array<float, 16> vp{
        FOCAL * c + x * s, 0, -FOCAL * s + x * c, -FOCAL * tx - x * tz,
        y * s, 1, y * c, -y * tz,
        0, 0, 0, .125f,
        s, 0, c, -tz};
    if (columns) {
      for (uint32_t i = 0; i < 4; ++i) {
        for (uint32_t j = i + 1; j < 4; ++j) std::swap(vp[4 * i + j], vp[4 * j + i]);
      }
    }
    std::memcpy(resources.view.data(), vp.data(), sizeof(vp));
  }

  SceneCameraEvidence Train(bool columns = false) {
    SceneCameraEvidence e;
    for (uint32_t i = 0; i < 160; ++i) {
      Frame(i, columns);
      e = history.Observe(pass, resources);
      if (i < 159) Check(!e.phase_known && !e.camera_pair, "no provisional phase");
    }
    return e;
  }
};

void CheckTransform(bool compute, bool columns) {
  Fixture f(compute);
  auto e = f.Train(columns);
  Check(e.continuous && e.history_frames == 160 && e.jitter.found && e.jitter.period == 8
            && e.jitter.index == 0 && e.phase_known && e.camera_pair, "camera and independent periodic pair");
  Check(std::abs(e.jitter_x - DX[7]) < 1.e-5f && std::abs(e.jitter_y - DY[7]) < 1.e-5f
            && std::abs(e.previous_jitter_x - DX[6]) < 1.e-5f && std::abs(e.previous_jitter_y - DY[6]) < 1.e-5f,
        "stored sign, active render size and previous phase");
  Check(std::abs(e.clip_to_previous[2] - FOCAL / 4) < 1.e-5f && std::abs(e.clip_to_previous[10] - .125f) < 1.e-5f
            && std::abs(e.clip_to_previous[3]) < 1.e-5f && std::abs(e.clip_to_previous[7]) < 1.e-5f,
        "current-to-previous transform retains translation and removes jitter");
  const auto& m = e.clip_to_previous_full;
  const double previous_z = (.25 * m[10] + m[11]) / (.25 * m[14] + m[15]);
  Check(std::abs(previous_z - 0.25 / 1.03125) < 1.e-6, "homogeneous z for visibility");
  f.Frame(160, columns);
  e = f.history.Observe(f.pass, f.resources);
  Check(e.camera_pair && std::abs(e.previous_jitter_y - DY[7]) < 1.e-5f, "ring wraps to the adjacent frame");

  f.Frame(161, columns);
  const float replaced = .125f;
  std::memcpy(f.resources.globals.data(), &replaced, sizeof(replaced));
  e = f.history.Observe(f.pass, f.resources);
  Check(!e.jitter.found && !e.phase_known && !e.camera_pair, "a missed repeat never authorizes predicted data");
  for (uint32_t i = 162; i < 186; ++i) {
    f.Frame(i, columns);
    e = f.history.Observe(f.pass, f.resources);
  }
  Check(e.history_frames == 24 && e.camera_pair, "rapid refind uses a fresh run only");
}

void CheckRefusals() {
  Fixture f;
  f.resources.view_valid_bytes = 0;
  auto e = f.Train();
  Check(e.jitter.found && !e.phase_known && !e.camera_pair, "write-mapped view cannot establish phase");
  f.resources.view_valid_bytes = 64;
  f.pass.graph.reversed.reset();
  e = f.Train();
  Check(e.phase_known && !e.camera_pair, "unknown device depth direction");
  f.pass.graph.reversed = true;
  f.resources.globals_valid_bytes = 0;
  e = f.Train(true);
  Check(e.jitter.found && !e.phase_known && !e.camera_pair, "projection cannot corroborate its own entries");
  f.resources.globals_valid_bytes = 16;

  Check(f.Train().camera_pair, "reset restores fresh data");
  f.Frame(160, false, 0, -1);
  e = f.history.Observe(f.pass, f.resources);
  Check(e.jitter.found && !e.phase_known && !e.camera_pair, "one-frame camera lag");
  Check(f.Train().camera_pair, "retrain after lag");
  f.Frame(160, false, 1.2f);
  e = f.history.Observe(f.pass, f.resources);
  Check(e.jitter.found && !e.phase_known && !e.camera_pair, "camera cut");
  f.pass.shader.view_registers = 8;
  f.resources.view_size = f.resources.view_valid_bytes = 128;
  for (uint32_t i = 0; i < 160; ++i) {
    f.Frame(i);
    std::memcpy(f.resources.view.data() + 64, f.resources.view.data(), 64);
    const float other_view = -8.f;
    std::memcpy(f.resources.view.data() + 64 + 3 * sizeof(float), &other_view, sizeof(other_view));
    e = f.history.Observe(f.pass, f.resources);
  }
  Check(e.jitter.found && !e.phase_known && !e.camera_pair, "two inconsistent cameras at a temporal pass");
}

void CheckHistory() {
  const auto discontinuity = [](auto mutate) {
    Fixture f;
    f.Frame(0);
    f.history.Observe(f.pass, f.resources);
    f.Frame(1);
    mutate(f);
    const auto e = f.history.Observe(f.pass, f.resources);
    Check(!e.continuous && e.history_frames <= 1 && !e.phase_known && !e.camera_pair, "route or history break");
  };
  discontinuity([](Fixture& f) { ++f.pass.frame.epoch; });
  discontinuity([](Fixture& f) { ++f.pass.frame.sequence; });
  discontinuity([](Fixture& f) { --f.pass.frame.sequence; });
  discontinuity([](Fixture& f) { ++f.pass.shader.generation; });
  discontinuity([](Fixture& f) { ++f.pass.graph.layout; });
  discontinuity([](Fixture& f) { f.pass.graph.accepted = false; });
  discontinuity([](Fixture& f) { f.pass.qpc = 1; });
  discontinuity([](Fixture& f) { f.pass.inputs[3].id = 99; });
  discontinuity([](Fixture& f) { ++f.pass.inputs[1].id; });
  discontinuity([](Fixture& f) { f.resources.view_offset += 16; });
  discontinuity([](Fixture& f) { f.resources.constants_compute = false; });
  discontinuity([](Fixture& f) { f.pass.compute = f.resources.constants_compute = false; });
  discontinuity([](Fixture& f) { f.pass.shader.buffers.reset(); });
  discontinuity([](Fixture& f) { f.resources.view_valid_bytes = 0; });
}

void CheckShortConstants() {
  internal::ConstantSlot<64> slot;
  internal::ConstantRange range{.bytes = 512, .offset = 256, .size = 16};
  std::array<std::byte, 64> data{};
  std::array<std::byte, 16> update{};
  update.fill(std::byte{0x5a});
  Check(!slot.Read(1, range, &data), "learn a bound subrange");
  slot.Observe(1, 512, 256, 16, update.data());
  Check(slot.Read(1, range, &data) && data[15] == update[15] && data[16] == std::byte{},
        "short constant range never leaks its tail");
  range.compute = false;
  Check(!slot.Read(1, range, &data), "a PS binding cannot consume cached CS bytes");
  slot.Observe(1, 512, 256, 16, update.data());
  Check(slot.Read(1, range, &data), "fresh PS update");
  slot.Observe(1, 512, 256, 8, update.data());
  Check(!slot.Read(1, range, &data), "reject partial writes");
}
}  // namespace

int main() {
  try {
    CheckShortConstants();
    CheckTransform(true, false);
    CheckTransform(false, true);
    CheckRefusals();
    CheckHistory();
    std::cout << "PASS DX11 temporal pass camera, jitter phase, history and conflicting views (CPU)\n";
#if defined(NR_NEXUS_DEV_CONTROL)
    std::cout << "PASS scene-camera-dx11 dev=1\n";
#else
    std::cout << "PASS scene-camera-dx11 dev=0\n";
#endif
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "FAIL " << error.what() << '\n';
    return 1;
  }
}
