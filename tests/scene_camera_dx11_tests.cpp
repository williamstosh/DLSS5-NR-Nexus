/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
// CheckMotionRestart adapts TestAuditHint from MFG Unlocker.
// Copyright (c) 2026 Michael Robles. See third_party/mfg-unlocker/LICENSE.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <utility>

#include "../bridge/scene_camera_vs.hpp"
#include "../temporal/scene_camera_dx11.hpp"
#include "../temporal/scene_constants_dx11.hpp"
#include "scene_camera_fixture.hpp"

namespace {
using namespace renodx::addons::dlss5::scene_feed::dx11;

void Check(bool ok, const char* message) {
  if (!ok) throw std::runtime_error(message);
}

using namespace renodx::addons::dlss5::scene_feed::dx11::camera_test;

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
    WriteProjection(resources, n, columns, angle, phase);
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

  // Two disturbed frames leave one bad sample in the first three periods.
  // The next window is clean without a full rescan.
  for (uint32_t i = 186; i <= 211; ++i) {
    f.Frame(i, columns);
    if (i < 188) std::memcpy(f.resources.globals.data(), &replaced, sizeof(replaced));
    e = f.history.Observe(f.pass, f.resources);
    if (i < 211) Check(!e.phase_known && !e.camera_pair, "do not reuse phase from a disturbed period");
  }
  Check(e.history_frames == 25 && e.jitter.period == 8 && e.camera_pair
            && std::abs(e.jitter_x - DX[3]) < 1.e-5f && std::abs(e.previous_jitter_x - DX[2]) < 1.e-5f,
        "recover the current and previous offsets when the bad sample leaves the window");
}

void CheckPhaseOnly() {
  for (auto family : {MotionFamily::eUnityBuiltIn, MotionFamily::eUnreal4, MotionFamily::eUnreal5,
                      MotionFamily::eCreation, MotionFamily::eDunia, MotionFamily::eNone}) {
    Fixture f;
    f.pass.frame.family = family;
    SceneCameraEvidence e;
    for (uint32_t n = 0; n < 160; ++n) {
      f.Frame(n);
      f.pass.inputs[2].id = 12 + (n & 1);
      f.resources.view.fill(std::byte{});
      e = f.history.Observe(f.pass, f.resources);
    }
    const float sign = (family == MotionFamily::eUnreal4 || family == MotionFamily::eUnreal5 ? 1.f : -1.f);
    Check(e.jitter.found && !e.camera_pair && e.image_history, "an absent camera cannot break adjacent images");
    Check(e.phase_known, "a confirmed periodic pass offset does not require a second camera mirror");
    if (e.phase_known) {
      Check(e.jitter_x == sign * DX[7] && e.jitter_y == -sign * DY[7]
                && e.previous_jitter_x == sign * DX[6] && e.previous_jitter_y == -sign * DY[6],
            "use both real phases without assuming a camera transform");
    }
    f.Frame(160);
    f.resources.view.fill(std::byte{});
    f.resources.globals.fill(std::byte{});
    Check(!f.history.Observe(f.pass, f.resources).phase_known, "repeat violation cannot predict an offset");
  }
}

void CheckRefusals() {
  Fixture f;
  f.resources.view_valid_bytes = 0;
  auto e = f.Train();
  Check(e.jitter.found && e.phase_known && !e.camera_pair,
        "the pass still supplies valid jitter when a separate camera view is write-mapped");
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
  Check(e.jitter.found && !e.phase_known && !e.camera_pair && !e.image_history, "one-frame camera lag");
  Check(f.Train().camera_pair, "retrain after lag");
  f.Frame(160, false, 1.2f);
  e = f.history.Observe(f.pass, f.resources);
  Check(e.jitter.found && !e.phase_known && !e.camera_pair && !e.image_history, "camera cut");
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
  {
    Fixture f;
    Check(f.Train().camera_pair, "continuous camera before the depth binding changes");
    f.Frame(160);
    f.pass.graph.depth = UINT32_MAX;
    f.pass.graph.reversed.reset();
    const auto saved = f.history.Observe(f.pass, f.resources, nullptr, true);
    Check(saved.image_history && saved.phase_known && saved.camera_pair, "the DSV supplies the current raw Z convention");
    f.Frame(161);
    const auto missing = f.history.Observe(f.pass, f.resources);
    Check(missing.image_history && missing.phase_known && !missing.camera_pair, "losing D preserves the raster phase");
    f.Frame(162);
    f.pass.graph.depth = 1;
    f.pass.graph.reversed = true;
    Check(f.history.Observe(f.pass, f.resources).camera_pair, "the depth SRV resumes on the same color history");
  }
  {
    Fixture f;
    f.Frame(0);
    f.history.Observe(f.pass, f.resources);
    f.Frame(1);
    f.resources.globals_valid_bytes = f.resources.view_valid_bytes = 0;
    auto e = f.history.Observe(f.pass, f.resources);
    Check(e.image_history && !e.continuous && !e.phase_known && !e.camera_pair,
          "missing mirrors preserve only the adjacent image evidence");
    f.Frame(2);
    f.pass.inputs[3].id = 42;
    e = f.history.Observe(f.pass, f.resources);
    Check(!e.image_history && !e.continuous, "missing mirrors cannot hide an unrelated history");
  }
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
  discontinuity([](Fixture& f) { f.pass.frame.family = MotionFamily::eCreation; });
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

void CheckLearnedMotion() {
  namespace feed = renodx::addons::dlss5::scene_feed;
  namespace policy = ::scene_feed::live_policy;
  const feed::MotionProfile profile{MotionFamily::eNone, true};
  constexpr auto format = DXGI_FORMAT_R16G16_FLOAT;
  policy::Hypothesis set[policy::kMaxHypotheses]{};
  const auto count = profile.Build(format, set);
  feed::LearnedMotion memory;
  policy::Audit audit;
  feed::ReadingLayout layout{.route = feed::ReadingLayout::Route::DX11, .pass = 18,
                             .depth = DXGI_FORMAT_R32_FLOAT, .same_grid = true};
  const auto start = [&] { memory.Start(profile, audit, format, count, set, layout); };
  const auto observe = [&](uint32_t winner, std::optional<double> pixels) {
    policy::AuditPair pair{.samples = 4000, .still = 16000};
    std::fill_n(pair.warped, count, pair.still);
    if (winner < count) pair.warped[winner] = 1000;
    memory.Add(audit, pair, count, set, pixels);
  };
  start();
  for (uint32_t i = 0; i < policy::kMinAuditPairs; ++i) observe(3, std::nullopt);
  Check(audit.FlipKnown() && audit.Best() == 3, "image evidence establishes the reading");
  ++layout.pass;
  start();
  Check(!audit.Hinted(), "unrelated pass cannot inherit the reading");
  --layout.pass;
  layout.same_grid = false;
  start();
  Check(!audit.Hinted(), "unrelated depth grid");
  layout.same_grid = true;
  set[0].declared = true;
  start();
  Check(!audit.Hinted(), "SDK declarations are not discovery hints");
  set[0].declared = false;
  layout.upside_down = true;
  start();
  const auto index = audit.Measured();
  Check(audit.Hinted() && !audit.FlipKnown() && !audit.Pairs() && index < count
            && set[index].flipped != set[3].flipped && set[index].signY == -set[3].signY
            && set[index].signX == set[3].signX, "screen hint is turned only for an inverted reference");
  for (uint32_t i = 0; i < policy::kMinAuditPairs; ++i) {
    observe(4, std::nullopt);
    if (i + 1 < policy::kMinAuditPairs) Check(!audit.FlipKnown(), "a stale hint never promotes its competitor");
  }
  Check(audit.FlipKnown() && audit.Best() == 4, "current images overrule the hint");
  std::array<uint32_t, feed::CAMERA_OFFSET + 4> words{};
  Check(!feed::CameraMotionPixels(0, words.data()), "no valid projection has no camera measurement");
  words[feed::CAMERA_OFFSET] = 65536;
  const auto stationary = feed::CameraMotionPixels(0, words.data());
  Check(stationary == 0. && !feed::CameraMotionPixels(UINT32_MAX, words.data()), "zero motion needs an actual sample");
  words[feed::CAMERA_OFFSET + 1] = 0x80000000u;
  words[feed::CAMERA_OFFSET + 2] = 1u;
  const auto moved = feed::CameraMotionPixels(0, words.data());
  Check(moved == policy::kCameraMovedPixels, "pixel mean includes the carry at the upstream movement threshold");
  const auto skipped = audit.Skipped();
  for (uint32_t i = 0; i < policy::kRejectAuditPairs; ++i) {
    observe(count, std::nullopt);
    observe(count, stationary);
    observe(count, *moved - .001);
  }
  Check(audit.FlipKnown() && !audit.Losses() && audit.Skipped() == skipped + 3 * policy::kRejectAuditPairs,
        "neutral frames without measured camera movement must not retire a known reading");
  for (uint32_t i = 0; i < policy::kWatchWindowPairs * policy::kLostWindows; ++i) observe(count, moved);
  start();
  Check(!audit.Hinted(), "watch loss retires the obsolete suggestion");
}

using SavedReading = renodx::addons::dlss5::scene_feed::MotionReading;
SavedReading persisted;
uint32_t writes = 0;

void WINAPI Exchange(uint32_t bytes, SavedReading* read, const SavedReading* keep) noexcept {
  if (bytes != sizeof(persisted)) return;
  if (read) *read = persisted;
  if (keep && *keep != persisted) {
    persisted = *keep;
    ++writes;
  }
}

void CheckMotionRestart() {
  namespace feed = renodx::addons::dlss5::scene_feed;
  namespace policy = ::scene_feed::live_policy;
  using Route = feed::ReadingLayout::Route;
  constexpr auto format = DXGI_FORMAT_R16G16_FLOAT;
  const feed::MotionProfile profile{MotionFamily::eNone, true};
  feed::exchange_motion_reading = Exchange;
  policy::Hypothesis set[policy::kMaxHypotheses]{};
  const auto count = profile.Build(format, set);
  // Upstream TestAuditHint: a unique, consistently cheaper current
  // reading can revalidate early. A different winner takes the full audit.
  const auto prove = [&](auto& memory, auto& audit, uint32_t winner, uint32_t pairs) {
    policy::AuditPair pair{.samples = 4000, .still = 40000};
    std::fill_n(pair.warped, count, pair.still);
    pair.warped[winner] = 12000;
    for (uint32_t i = 0; i < pairs; ++i) {
      Check(audit.State() == policy::AuditState::eLearning, "cache must not skip current image pairs");
      memory.Add(audit, pair, count, set, std::nullopt);
    }
    Check(audit.FlipKnown() && audit.Best() == winner, "expected confirmed reading");
  };
  for (auto route : {Route::DX11, Route::DX12, Route::TAA_DX12, Route::VULKAN, Route::CARRIER}) {
    const auto view = route == Route::CARRIER ? DXGI_FORMAT_R16G16B16A16_FLOAT : format;
    feed::ReadingLayout layout{.route = route, .pass = 18, .depth = DXGI_FORMAT_R32_FLOAT, .same_grid = true};
    if (route == Route::TAA_DX12) layout.local_pass = 0x101;
    policy::Audit audit;
    feed::LearnedMotion cold;
    cold.Start(profile, audit, format, count, set, layout, view);
    Check(!audit.Hinted(), "another API has its own reading layout");
    const auto before = writes;
    prove(cold, audit, 3, policy::kMinAuditPairs);
    const auto expected = persisted;
    Check(writes == before + 1 && std::string_view(expected.text).find("@screen2/") != std::string_view::npos,
          "save one screen-relative decoding");
    feed::LearnedMotion warm;
    if (route == Route::TAA_DX12) layout.local_pass = 0x202;
    layout.upside_down = true;
    warm.Start(profile, audit, format, count, set, layout, view);
    const auto index = feed::TurnedReading(3, count, set, true);
    Check(index != 3 && audit.Hinted() && audit.Measured() == index && !audit.Pairs() && !audit.FlipKnown(),
          "new stream uses a turned hint without inheriting proof or a process address");
    prove(warm, audit, index, policy::kHintPairs);
    Check(persisted == expected && writes == before + 1, "same reading is not rewritten upside down");
    feed::LearnedMotion changed;
    layout.upside_down = false;
    layout.offset = true;
    changed.Start(profile, audit, format, count, set, layout, view);
    Check(!audit.Hinted(), "a changed active origin needs fresh learning");
    layout.offset = false;
    changed.Start(profile, audit, format, count, set, layout, DXGI_FORMAT_R32G32_FLOAT);
    Check(!audit.Hinted(), "not the same velocity view");
    changed.Start(profile, audit, format, count, set, layout, view);
    Check(audit.Measured() == 3, "original signed reading restored");
    prove(changed, audit, 4, policy::kMinAuditPairs);
    Check(persisted != expected && writes == before + 2, "a stale reading yields to current picture evidence");
    audit.Carry(count, set, 3, true, true);
    changed.Keep(audit, count, set);
    audit.Carry(count, set, 3, false);
    changed.Keep(audit, count, set);
    set[0].declared = true;
    changed.Start(profile, audit, format, count, set, layout, view);
    Check(!audit.Hinted(), "declared input remains independent of saved readings");
    audit.Carry(count, set, 0, true);
    changed.Keep(audit, count, set);
    set[0].declared = false;
    Check(writes == before + 2, "no writes for movers, unresolved orientation or SDK declarations");
  }
  for (const auto* old : {"10:plain/uv/x+/y+", "10:plain/uv/x+/y+@screen", "10:unknown@screen2/1", "invalid"}) {
    std::snprintf(persisted.text, sizeof(persisted.text), "%s", old);
    Check(feed::LearnedReading(format, 1, count, set) == -1, "unusable cache leaves the normal learner in control");
  }
  feed::exchange_motion_reading = nullptr;
  std::cout << "PASS Scene Feed screen reading restart and current image revalidation (CPU)\n";
}

void CheckFamilyProfiles() {
  namespace policy = ::scene_feed::live_policy;
  namespace motion = ::scene_feed::engine_motion;
  policy::Hypothesis readings[policy::kMaxHypotheses]{};
  Fixture f(false);
  auto& pass = f.pass;
  auto& vectors = pass.inputs[2];
  for (const auto family : {MotionFamily::eNone, MotionFamily::eFromSoftware, MotionFamily::eUnityBuiltIn,
                            MotionFamily::eCreation, MotionFamily::eUnreal4, MotionFamily::eUnreal5}) {
    pass.frame.family = family;
    vectors.format = family == MotionFamily::eUnreal4 || family == MotionFamily::eUnreal5
        ? DXGI_FORMAT_R16G16_UNORM : DXGI_FORMAT_R16G16_FLOAT;
    const auto profile = internal::ReadMotionProfile(pass, f.resources);
    const auto count = profile.Build(vectors.format, readings);
    Check(profile.valid && count, "missing generic motion candidates");
    policy::Audit audit;
    profile.Start(audit, vectors.format, count, readings);
    Check(!audit.FlipKnown() && audit.Hinted() == (family != MotionFamily::eNone), "hints do not prove readings");
    if (family == MotionFamily::eNone) continue;
    policy::Hypothesis expected;
    Check(motion::UsualReading(family, vectors.format, expected)
              && motion::IndexOf(readings, count, expected) < count, "family reading not in audit");
  }
  pass.frame.family = MotionFamily::eCreation;
  vectors.format = DXGI_FORMAT_R16G16_UNORM;
  Check(!internal::ReadMotionProfile(pass, f.resources).valid, "Creation normals cannot be motion");

  pass.frame.family = MotionFamily::eDunia;
  pass.shader.textures.set(0).set(1).set(2);
  pass.inputs[0].slot = 2;
  pass.inputs[0].format = DXGI_FORMAT_R16G16B16A16_FLOAT;
  pass.inputs[1].slot = 3;
  pass.inputs[3].slot = 4;
  vectors.slot = 0;
  vectors.format = DXGI_FORMAT_R8G8_UNORM;
  pass.graph.motion_previous = pass.input_count;
  auto& previous = pass.inputs[pass.input_count++];
  previous = vectors;
  previous.slot = 1;
  previous.id = 500;
  const auto profile = internal::ReadMotionProfile(pass, f.resources);
  Check(profile.Build(vectors.format, readings) && readings[0].bias == policy::Bias::eDunia
            && profile.Decode(readings[0], WIDTH, HEIGHT).curve == 2, "Dunia full-size vector pair");
  previous.id = vectors.id;
  Check(!internal::ReadMotionProfile(pass, f.resources).valid, "aliased motion pair");
  previous.id = 500;
  previous.width = vectors.width = WIDTH / 2;
  previous.height = vectors.height = HEIGHT / 2;
  pass.other_views = true;
  Check(internal::ReadMotionProfile(pass, f.resources).valid, "Dunia maps t0/t1 to t2 with an auxiliary view");
  vectors.width += 2;
  previous.width = vectors.width;
  Check(!internal::ReadMotionProfile(pass, f.resources).valid, "unrelated vector dimensions");
}

void CheckRespawn() {
  namespace policy = ::scene_feed::live_policy;
  Fixture f(false);
  auto& pass = f.pass;
  pass.frame.family = MotionFamily::eRespawn;
  pass.inputs[3].width = pass.outputs[0].width = pass.frame.width = WIDTH;
  pass.inputs[3].height = pass.outputs[0].height = pass.frame.height = HEIGHT;
  pass.inputs[2].format = DXGI_FORMAT_R16G16_FLOAT;
  std::array<float, 16> values{};
  values[0] = .25f / WIDTH;
  values[1] = -.125f / HEIGHT;
  values[14] = 1.f - .5f / WIDTH;
  values[15] = 1.f - .5f / HEIGHT;
  const auto observe = [&](uint32_t n) {
    f.Frame(n);
    std::memcpy(f.resources.view.data(), values.data(), sizeof(values));
    return f.history.Observe(pass, f.resources);
  };
  pass.other_views = true;
  Check(!observe(0).phase_known, "Respawn needs an adjacent phase");
  values[0] *= -1;
  const auto e = observe(1);
  Check(e.continuous && e.phase_known && !e.camera_pair && std::abs(e.jitter_x - .25f) < 1.e-6f
            && std::abs(e.jitter_y - .125f) < 1.e-6f && std::abs(e.previous_jitter_x + .25f) < 1.e-6f,
        "Respawn reports raster displacement in pixels");
  const auto profile = internal::ReadMotionProfile(pass, f.resources);
  policy::Hypothesis readings[policy::kMaxHypotheses]{}, expected;
  const auto count = profile.Build(pass.inputs[2].format, readings);
  Check(count && readings[0].bias == policy::Bias::eRespawn
            && ::scene_feed::engine_motion::UsualReading(pass.frame.family, pass.inputs[2].format, expected),
        "Respawn motion candidates");
  const auto decode = profile.Decode(expected, WIDTH, HEIGHT);
  Check(decode.biasX == -1024.f * values[0] && decode.biasY == -1024.f * values[1]
            && decode.scaleX == -float(WIDTH) / 1024.f, "Respawn decoder uses this frame's unmodified UV offset");
  f.resources.view_valid_bytes = 0;
  Check(!observe(2).phase_known && !internal::ReadMotionProfile(pass, f.resources).valid, "write-only pass buffer");
  f.resources.view_valid_bytes = 64;
  Check(!observe(3).phase_known, "missing offset breaks adjacency");
  values[14] -= .5f;
  values[15] -= .5f;
  Check(!observe(4).phase_known && internal::ReadMotionProfile(pass, f.resources).valid, "new TSAA area resets history");
  const auto smaller = observe(5);
  Check(smaller.phase_known && std::abs(smaller.jitter_x - .125f) < 1.e-6f
            && std::abs(smaller.jitter_y - .0625f) < 1.e-6f, "TSAA offset uses the active part");
  values[14] += .125f;
  observe(6);
  Check(!internal::ReadMotionProfile(pass, f.resources).valid, "incompatible TSAA aspect");
}

void CheckEnginePhase() {
  namespace engine = renodx::addons::dlss5::scene_feed::engine;
  Fixture creation(false);
  creation.pass.frame.family = MotionFamily::eCreation;
  creation.resources.globals_valid_bytes = creation.resources.view_valid_bytes = 0;
  auto& read = engine::driver.offset;
  read = +[](uint32_t w, uint32_t h, float& x, float& y) noexcept {
    x = .5f / WIDTH;
    y = .25f / HEIGHT;
    return w == WIDTH * 2 && h == HEIGHT * 2;
  };
  creation.Frame(0);
  Check(!creation.history.Observe(creation.pass, creation.resources).phase_known, "one Creation offset");
  creation.Frame(1);
  const auto phase = creation.history.Observe(creation.pass, creation.resources);
  read = nullptr;
  Check(phase.continuous && phase.phase_known && std::abs(phase.jitter_x - .25f) < 1.e-6f
        && std::abs(phase.jitter_y + .125f) < 1.e-6f && !phase.camera_pair, "Creation clip to active pixels");
  creation.Frame(2);
  Check(!creation.history.Observe(creation.pass, creation.resources).phase_known, "missing Creation offset");

  Fixture dunia(false);
  auto& pass = dunia.pass;
  pass.frame.family = MotionFamily::eDunia;
  pass.shader.globals_registers = 6;
  pass.shader.textures.set(0).set(1).set(2);
  pass.inputs[0].slot = 2;
  pass.inputs[0].format = DXGI_FORMAT_R16G16B16A16_FLOAT;
  pass.inputs[1].slot = 3;
  pass.inputs[3].slot = 4;
  pass.inputs[2].slot = 0;
  pass.inputs[2].format = DXGI_FORMAT_R8G8_UNORM;
  pass.graph.motion_previous = pass.input_count;
  auto& previous = pass.inputs[pass.input_count++];
  previous = pass.inputs[2];
  previous.slot = 1;
  previous.id = 500;
  dunia.resources.globals_size = dunia.resources.globals_valid_bytes = 96;
  for (uint32_t i = 0; i < 5; ++i) {
    dunia.Frame(i);
    std::swap(previous.id, pass.inputs[2].id);
    const bool right = (i & 1) != 0;
    const std::array constants{right ? .75f : .25f, right ? .25f : .75f, right ? 1.f : 0.f};
    std::memcpy(dunia.resources.globals.data() + 80, constants.data(), sizeof(constants));
    if (i == 4) dunia.resources.globals_valid_bytes = 0;
    const auto e = dunia.history.Observe(pass, dunia.resources);
    if (!i) Check(!e.phase_known, "one Dunia sample");
    else Check(e.phase_known && e.continuous && e.jitter_x == (right ? -.25f : .25f)
               && e.previous_jitter_x == -e.jitter_x, "Dunia temporal offset and four-frame recall");
  }
  dunia.Frame(8);
  Check(!dunia.history.Observe(pass, dunia.resources).phase_known, "Dunia history break");
}

void CheckUnrealView() {
  Fixture f;
  f.pass.frame.family = MotionFamily::eUnreal4;
  f.pass.shader.view_registers = 64;
  f.resources.view_size = f.resources.view_bytes = f.resources.view_valid_bytes = 1024;
  std::array<float, 256> values{};
  values[0] = values[5] = values[11] = 1;
  values[14] = .1f;
  std::copy_n(values.begin(), 16, values.begin() + 16);
  values[32] = values[37] = values[42] = values[47] = 1;
  values[44] = .03125f;
  values[60] = WIDTH;
  values[61] = HEIGHT;
  values[62] = 1.f / WIDTH;
  values[63] = 1.f / HEIGHT;
  std::copy_n(values.begin() + 60, 4, values.begin() + 64);
  const auto observe = [&](uint32_t n) {
    f.Frame(n);
    values[8] = values[48] = (n % 2 ? -.5f : .5f) / WIDTH;
    values[9] = values[49] = .25f / HEIGHT;
    std::memcpy(f.resources.view.data(), values.data(), sizeof(values));
    values[50] = values[48];
    values[51] = values[49];
    return f.history.Observe(f.pass, f.resources);
  };
  Check(!observe(0).phase_known, "unconfirmed UE phase");
  const auto e = observe(1);
  Check(e.camera_pair && e.phase_known && std::abs(e.jitter_x + .25f) < 1.e-6f
            && std::abs(e.jitter_y + .125f) < 1.e-6f && e.clip_to_previous[3] == .03125f
            && e.clip_to_previous_full[3] == .03125, "UE projection pair and ClipToPrevClip");
  Check(e.unreal && e.unreal->projection[8] == 0 && e.unreal->projection[9] == 0
            && e.unreal->projection[14] == .1f && e.unreal->clip_to_previous[12] == .03125f,
        "keep the original unjittered row-vector projection and reprojection");
  values[50] = 1;
  const auto conflict = observe(2);
  Check(!conflict.phase_known && !conflict.image_history, "wrong UE previous offset");
  values[60] = WIDTH / 2;
  values[62] = 2.f / WIDTH;
  Check(!observe(3).phase_known, "partial viewport");
  values[60] = WIDTH;
  values[62] = 1.f / WIDTH;
  Check(!observe(4).phase_known, "view must be re-established");
  Check(observe(5).phase_known, "adjacent full view");
  values[47] = 0;
  const auto phase = observe(6);
  Check(phase.phase_known && phase.image_history && !phase.camera_pair && !phase.unreal && phase.jitter_x == .25f,
        "UE projection phase survives an unavailable ClipToPrevClip");
  f.pass.frame.family = MotionFamily::eUnreal5;
  Check(!observe(7).phase_known && !observe(8).phase_known, "UE5 cannot inherit the UE4 layout");
}

void CheckCameraRules() {
  namespace db = renodx::addons::dlss5::scene_feed::database;
  namespace vs = renodx::addons::dlss5::bridge::camera_vs;
  struct Entry {
    db::Reading reading;
    uint64_t layout = 0;
    unsigned queries = 0, located = 0, proven = 0, conflicts = 0;
  };
  static Entry camera, jitter, vertex, unreal, unreal_jitter;
  const auto prior = db::exchange.exchange([](uint32_t, const db::Key* key, db::Evidence event,
                                               const db::Recipe* recipe, db::Reading* out) noexcept {
    const std::string_view name(key->method);
    Entry* entry = nullptr;
    if (name == "camera.pass") entry = &camera;
    if (name == "jitter.pass") entry = &jitter;
    if (name == "camera.vs") entry = &vertex;
    if (name == "camera.unreal") entry = &unreal;
    if (name == "jitter.unreal") entry = &unreal_jitter;
    if (!entry) return;
    if (event == db::Evidence::LOOKUP) {
      ++entry->queries;
      if (entry->layout == key->layout) *out = entry->reading;
    } else if (event == db::Evidence::CONTRADICTION) {
      ++entry->conflicts;
    } else if (event == db::Evidence::LOCATED || event == db::Evidence::PROVEN) {
      entry->layout = key->layout;
      entry->reading.recipe = *recipe;
      if (event == db::Evidence::PROVEN) ++entry->proven;
      else ++entry->located;
    }
  });
  Fixture cold;
  Check(cold.Train().camera_pair && camera.located == 1 && jitter.located == 1 && camera.proven == 1
            && jitter.proven == 1 && camera.queries == 2 && jitter.queries == 2, "natural pass learning");
  camera.reading.state = jitter.reading.state = db::State::LEARNING;
  Fixture learning;
  for (uint32_t i = 0; i < 24; ++i) {
    learning.Frame(i);
    const auto e = learning.history.Observe(learning.pass, learning.resources);
    Check(e.camera_pair == (i == 23), "remembered pairs use the existing short-window refind");
  }
  camera.reading.state = jitter.reading.state = db::State::CONFIRMED;
  Fixture warm;
  warm.pass.shader.generation = 333;
  warm.pass.frame.epoch = 12;
  for (uint32_t i = 50; i < 75; ++i) {
    warm.Frame(i);
    const auto e = warm.history.Observe(warm.pass, warm.resources);
    Check(e.camera_pair == (i != 50) && e.phase_known == (i != 50), "confirmed pair still needs live adjacent images");
    if (i != 50) Check(std::abs(e.jitter_x - DX[i % 8]) < 1.e-5f, "stale saved jitter");
  }
  Check(camera.queries == 5 && jitter.queries == 5 && camera.proven == 3 && jitter.proven == 3,
        "stable pass queried or reported on every frame");
  Fixture late;
  const auto exchange = db::exchange.exchange(nullptr);
  late.Frame(0);
  late.history.Observe(late.pass, late.resources);
  db::exchange.store(exchange);
  late.Frame(1);
  Check(late.history.Observe(late.pass, late.resources).camera_pair && camera.queries == 6 && jitter.queries == 6,
        "late catalog ignored a stable pass layout");
  warm.Frame(85);
  Check(!warm.history.Observe(warm.pass, warm.resources).camera_pair && !camera.conflicts && !jitter.conflicts,
        "a camera cut invalidated a layout");
  warm.Frame(86);
  warm.resources.view.fill(std::byte{});
  const auto missing = warm.history.Observe(warm.pass, warm.resources);
  Check(missing.phase_known && !missing.camera_pair && !camera.conflicts && missing.jitter_x == DX[86 % 8]
            && missing.jitter_y == DY[86 % 8], "missing projection lost independent jitter or its orientation");
  Fixture shifted;
  for (uint32_t i = 0; i < 160; ++i) {
    shifted.Frame(i);
    auto* row = shifted.resources.globals.data();
    std::memcpy(row + 8, row, 8);
    std::memset(row, 0, 8);
    const auto e = shifted.history.Observe(shifted.pass, shifted.resources);
    if (i == 1) Check(e.camera_pair && !e.jitter.found, "a changed jitter pair disabled the confirmed projection");
    if (i == 159) Check(e.camera_pair && e.phase_known && e.jitter.index == 2 && jitter.conflicts == 1
                        && !camera.conflicts, "zeroes at the old offset hid the new jitter location");
  }
  jitter.reading.recipe.words[1] = 0;
  Fixture moved;
  for (uint32_t i = 0; i < 8; ++i) {
    moved.Frame(i, true);
    const auto e = moved.history.Observe(moved.pass, moved.resources);
    if (i == 7) Check(e.camera_pair && camera.conflicts == 1 && jitter.conflicts == 1, "changed matrix order not rediscovered");
  }
  Fixture other(false);
  other.Frame(0);
  other.history.Observe(other.pass, other.resources);
  other.Frame(1);
  Check(!other.history.Observe(other.pass, other.resources).phase_known, "a pixel pass inherited a compute ABI");

  CheckUnrealView();
  Check(unreal.proven == 1 && unreal_jitter.proven == 1, "UE4 projection and jitter positions");
  unreal.reading.state = unreal_jitter.reading.state = db::State::CONFIRMED;
  CheckUnrealView();
  Check(!unreal.conflicts && !unreal_jitter.conflicts, "a partial UE4 view caused a false contradiction");

  constexpr uint32_t slot = 2;
  const auto sample = [&](uint64_t handle, uint32_t start, uint32_t first, bool direct) {
    vs::Observer observer;
    const vs::api::resource cb{handle};
    const vs::api::buffer_range range{cb, start, 256};
    observer.Init(cb, {512, vs::api::memory_heap::gpu_only, vs::api::resource_usage::constant_buffer}, nullptr);
    observer.Bind({.binding = slot, .count = 1, .type = vs::api::descriptor_type::constant_buffer, .descriptors = &range});
    const auto hint = observer.Preferred(slot, {.count = 64, .bytes = 512, .bound = 64}, true);
    Check((hint.slot == slot) == direct && (!direct || hint.offset == 8), "VS range-relative position");
    std::array<float, 128> values{};
    cold.Frame(7);
    std::memcpy(values.data() + start / 4 + first, cold.resources.view.data(), 64);
    for (unsigned i = 0; i < 2; ++i) {
      observer.Update(cb, 0, sizeof(values), values.data());
      vs::Tally tally{};
      observer.Draw(tally, WIDTH, HEIGHT);
      Check(observer.Pick(tally) && observer.Learned().offset == first, "VS matrix not recovered from current binding");
    }
  };
  sample(0x1234, 0, 8, false);
  Check(vertex.located == 1 && vertex.proven == 1, "VS learning receipts");
  vertex.reading.state = db::State::CONFIRMED;
  sample(0x4567, 256, 8, true);
  sample(0x789a, 0, 16, true);
  Check(vertex.conflicts == 1 && vertex.queries == 5, "VS changed position did not reopen discovery");
  vertex.reading.recipe.words[1] = UINT32_MAX;
  sample(0x9abc, 256, 16, false);
  db::exchange.store(prior);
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

void CheckProgramCamera() {
  namespace db = renodx::addons::dlss5::scene_feed::database;
  using enum db::Field;
  using Matrix = std::array<float, 16>;
  constexpr Matrix IDENTITY{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
  const auto binding = [](const char* value, std::initializer_list<uint32_t> words) {
    db::program::Binding result{.state = db::State::CONFIRMED, .slot = *words.begin(), .method = "shader.cbv",
                                .value = value, .count = static_cast<uint32_t>(words.size())};
    std::ranges::copy(words, result.words.begin());
    return result;
  };
  const auto use = [](Fixture* fixture, db::program::Bindings program) {
    auto index = std::make_shared<db::program::Index>();
    const bool compute = fixture->pass.compute;
    index->Add(db::Api::DX11, compute, db::program::Hash::FNV32, 42) = std::move(program);
    db::program::Publish(std::move(index));
    fixture->pass.shader.program = db::program::Identify(db::Api::DX11, compute, nullptr, 0, 0, 42);
  };
  const auto put = [](auto& bytes, size_t offset, const auto& value) {
    Check(offset + sizeof(value) <= bytes.size(), "fixture offset");
    std::memcpy(bytes.data() + offset, &value, sizeof(value));
  };
  const auto close = [](float a, float b) { return std::abs(a - b) < 1.e-6f; };
  {
    Fixture f(false);
    db::program::Bindings program;
    program.Get(JITTER) = binding("ndc-+", {0, 168});
    program.Get(CAMERA) = binding("vp-prev", {0, 0, 288});
    program.Get(DIMENSIONS) = binding("float2", {0, 368});
    program.Get(RESET) = binding("flag", {1, 16});
    use(&f, program);
    f.pass.shader.globals_registers = 32;
    f.resources.globals_bytes = 768;
    f.resources.globals_size = 512;
    f.resources.globals_valid_bytes = sizeof(f.resources.globals);
    auto sample = [&](uint32_t n, float cut, bool corrupt = false) {
      f.Frame(n);
      auto& bytes = f.resources.globals;
      const float x = (n + 1) * .0625f, y = -.125f;
      put(bytes, 368, std::array{float(WIDTH / 2), float(HEIGHT / 2)});
      const internal::PassConstants data(f.pass, f.resources);
      data.ApplyDimensions(program.Get(DIMENSIONS), &f.pass);
      const std::array raw{-4 * x / WIDTH, 4 * y / HEIGHT};
      put(bytes, 168, raw);
      auto current = IDENTITY;
      current[12] = -raw[0];
      current[13] = -raw[1];
      if (corrupt) put(bytes, 168, std::numeric_limits<float>::quiet_NaN());
      auto previous = IDENTITY;
      previous[12] = .0625f;
      put(bytes, 0, current);
      put(bytes, 288, previous);
      put(f.resources.view, 16, cut);
      return f.history.Observe(f.pass, f.resources);
    };
    const auto first = sample(0, 0);
    Check(first.current_phase_known && !first.phase_known && !first.camera_pair && !first.image_history,
          "current-only velocity correction can read the first live phase");
    const auto pair = sample(1, 0);
    Check(pair.phase_known && pair.image_history && pair.camera_pair && !pair.jitter.found && !pair.history_frames
              && close(pair.jitter_x, .125f) && close(pair.jitter_y, -.125f) && close(pair.previous_jitter_x, .0625f)
              && close(pair.clip_to_previous[3], .0625f) && close(pair.clip_to_previous[7], 0)
              && f.pass.graph.part && f.pass.inputs[0].width == WIDTH && f.pass.frame.width == WIDTH * 2,
          "row-vector VP pair removes only current jitter on the live render rectangle");
    const auto cut = sample(2, 1);
    Check(cut.current_phase_known && !cut.image_history && !cut.camera_pair && !cut.phase_known,
          "nonzero float reset invalidates history but not the current observation");
    Check(sample(3, 0).phase_known, "the new image starts a fresh history");
    f.resources.view_valid_bytes = 0;
    Check(sample(4, 0).camera_pair, "missing reset bytes do not invalidate the b0 camera");
    f.pass.shader.globals_registers = 12;
    const auto shorter = sample(5, 0);
    Check(shorter.phase_known && !shorter.camera_pair, "short declaration invalidates only its absent matrix");
    f.pass.shader.globals_registers = 10;
    Check(!sample(6, 0).current_phase_known, "undeclared trailing registers cannot supply a phase");
    f.pass.shader.globals_registers = 32;
    const auto corrupt = sample(7, 0, true);
    Check(!corrupt.current_phase_known && !corrupt.camera_pair && corrupt.image_history,
          "a jittered current VP requires the corresponding live correction");
  }
  {
    Fixture f;
    db::program::Bindings program;
    program.Get(JITTER) = binding("pixels+-", {0, 0});
    use(&f, program);
    SceneCameraEvidence result;
    for (uint32_t n = 0; n < 160; ++n) {
      f.Frame(n);
      result = f.history.Observe(f.pass, f.resources);
      Check(result.current_phase_known && result.phase_known == (n != 0) && !result.jitter.found,
            "a direct phase never needs a periodicity scan");
    }
    Check(result.camera_pair && close(result.clip_to_previous[2], FOCAL / 4),
          "a known phase leaves the independent camera finder available");
    program.Get(JITTER) = binding("pixels-+", {0, 0});
    use(&f, program);
    f.Frame(160);
    result = f.history.Observe(f.pass, f.resources);
    Check(result.current_phase_known && !result.phase_known && result.image_history,
          "a revised phase convention cannot reuse an offset decoded by the previous program");
  }
  {
    Fixture f(false);
    f.resources.view_bytes = f.resources.view_size = 4096;
    f.resources.view_valid_bytes = sizeof(f.resources.view);
    f.pass.shader.view_registers = 256;
    db::program::Bindings program;
    program.Get(JITTER) = binding("ndc+-", {1, 416, 420, 944, 948});
    program.Get(CAMERA) = binding("clip-world-prev", {1, 512, 1232, 1584, 896});
    use(&f, program);
    for (uint32_t n = 0; n < 2; ++n) {
      f.Frame(n);
      auto& bytes = f.resources.view;
      const std::array phase{.5f / WIDTH, -.25f / HEIGHT}, before{-.5f / WIDTH, .125f / HEIGHT};
      put(bytes, 416, phase);
      put(bytes, 944, before);
      auto inverse = IDENTITY;
      inverse[12] = -phase[0];
      inverse[13] = -phase[1];
      auto previous = IDENTITY;
      previous[12] = before[0];
      previous[13] = before[1];
      put(bytes, 512, inverse);
      put(bytes, 1232, previous);
      put(bytes, 1584, std::array{3.f, 1.f, 0.f});
      put(bytes, 896, std::array{2.75f, 1.5f, 0.f});
      const auto result = f.history.Observe(f.pass, f.resources);
      if (n) {
        Check(result.camera_pair && result.phase_known && close(result.previous_jitter_x, -.25f)
                  && close(result.previous_jitter_y, -.0625f) && close(result.clip_to_previous[3], .25f)
                  && close(result.clip_to_previous[7], -.5f), "two jittered translated-world projections");
      }
    }
  }
  {
    Fixture f;
    f.resources.globals_valid_bytes = f.resources.globals_size = 256;
    f.pass.shader.globals_registers = 16;
    db::program::Bindings program;
    program.Get(CAMERA) = binding("inverse-vp", {0, 128});
    program.Get(JITTER) = binding("inverse-vp+-", {0, 192, 128});
    use(&f, program);
    for (uint32_t n = 0; n < 4; ++n) {
      f.Frame(n);
      auto inverse = IDENTITY;
      inverse[3] = n * .125f;
      put(f.resources.globals, 128, inverse);
      inverse[3] -= .5f / WIDTH;
      inverse[7] += .25f / HEIGHT;
      put(f.resources.globals, 192, inverse);
      if (n == 2) f.resources.globals_valid_bytes = 192;
      if (n == 3) {
        program.Get(CAMERA) = binding("vp", {0, 128});
        use(&f, program);
      }
      const auto result = f.history.Observe(f.pass, f.resources);
      if (n == 1) {
        Check(result.phase_known && close(result.jitter_x, .25f) && close(result.jitter_y, .125f)
                  && result.camera_pair && close(result.clip_to_previous[3], .125f), "stable and shifted inverse VPs");
      }
      if (n == 2) Check(result.camera_pair && !result.current_phase_known, "a missing phase leaves the stable VP usable");
      if (n == 3) Check(!result.camera_pair && result.image_history, "a revised camera starts its own history");
    }
  }
  for (const auto* method : {"zero-flag", "counter"}) {
    Fixture f;
    db::program::Bindings program;
    program.Get(CAMERA) = binding("clip-to-prev", {1, 0});
    program.Get(JITTER) = binding("half-pixels+-", {0, 0});
    program.Get(RESET) = binding(method, {0, 8});
    use(&f, program);
    for (uint32_t n = 0; n < 4; ++n) {
      f.Frame(n);
      put(f.resources.globals, 0, std::array{-.5f, .25f});
      put(f.resources.globals, 8, std::array{4u, 5u, 2u, 0u}[n]);
      auto transform = IDENTITY;
      transform[8] = .25f;
      put(f.resources.view, 0, transform);
      const auto result = f.history.Observe(f.pass, f.resources);
      const bool linked = n == 1 || (n == 2 && std::string_view(method) == "zero-flag");
      Check(result.current_phase_known && close(result.jitter_x, -.25f) && close(result.jitter_y, -.125f)
                && result.image_history == linked && result.phase_known == linked && result.camera_pair == linked
                && (!linked || close(result.clip_to_previous[2], .25f)), "reset encoding or clip-to-previous transpose");
    }
  }
  {
    Fixture f(false);
    db::program::Bindings program;
    program.Get(JITTER) = binding("uv+-", {2, 16});
    f.pass.shader.buffers.set(2);
    use(&f, program);
    f.resources.globals_valid_bytes = f.resources.view_valid_bytes = 0;
    f.resources.phase_slot = 2;
    f.resources.phase_spans[0] = {16, 8};
    for (uint32_t n = 0; n < 3; ++n) {
      f.Frame(n);
      put(f.resources.phase_bytes, 0, std::array{.25f / WIDTH, .375f / HEIGHT});
      f.resources.phase_size = (n == 2 ? 0u : 8u);
      const auto result = f.history.Observe(f.pass, f.resources);
      Check(result.current_phase_known == (n < 2) && result.phase_known == (n == 1)
                && (n == 2 || (close(result.jitter_x, .25f) && close(result.jitter_y, -.375f))),
            "a separately bound phase cannot be predicted across a missed write");
    }
  }
  {
    Fixture f(false);
    db::program::Bindings program;
    program.Get(CAMERA) = binding("view-ray-prev-xyw", {0, 432, 480, 1, 0});
    use(&f, program);
    f.pass.shader.globals_registers = 34;
    f.resources.globals_bytes = 1024;
    f.resources.globals_size = 544;
    f.resources.globals_valid_bytes = sizeof(f.resources.globals);
    f.resources.phase_slot = 0;
    f.resources.phase_spans = {{{464, 16}, {480, 32}, {528, 16}}};
    f.resources.phase_size = 64;
    for (uint32_t i = 0; i < 3; ++i) {
      f.Frame(i);
      put(f.resources.globals, 432, std::array{1.f, 0.f, 0.f, 1.f, 0.f, 1.f, 0.f, -2.f});
      put(f.resources.phase_bytes, 0, std::array{0.f, 0.f, 1.f, 0.f});
      put(f.resources.phase_bytes, 16, std::array{1.f, 0.f, 0.f, -.75f, 0.f, 1.f, 0.f, 1.5f});
      put(f.resources.phase_bytes, 48, std::array{0.f, 0.f, -1.f, 0.f});
      put(f.resources.view, 0, std::array{2.f, -2.f, -1.f, 1.f, .25f, i == 2 ? 0.f : .5f});
      const auto result = f.history.Observe(f.pass, f.resources);
      Check(result.camera_pair == (i == 1), "view ray requires a valid depth equation and adjacent images");
      if (i == 1) {
        const auto& coefficients = result.clip_to_previous;
        Check(close(coefficients[0], 1) && close(coefficients[5], 1) && close(coefficients[2], .5f)
                  && close(coefficients[3], -.125f) && close(coefficients[6], -1) && close(coefficients[7], .25f)
                  && result.clip_to_previous_full == std::array<double, 16>{},
              "the view ray uses the previous W row and does not invent a previous Z");
      }
    }
  }
  {
    Fixture f(false);
    f.pass.shader.globals_registers = 6;
    f.resources.globals_size = f.resources.globals_valid_bytes = 96;
    const auto camera = binding("inverse-vp-origin", {0, 16, 80});
    auto relative = IDENTITY;
    relative[3] = 2;
    relative[5] = .5f;
    put(f.resources.globals, 16, relative);
    put(f.resources.globals, 80, std::array{100.f, 200.f, -10.f});
    const internal::PassConstants data(f.pass, f.resources);
    const auto pose = data.RelativeProjection(camera);
    Check(pose && pose.world_to_clip[3] == -102 && pose.world_to_clip[7] == -400
              && pose.world_to_clip[11] == 10, "camera-relative inverse and origin produce an absolute projection");
    put(f.resources.globals, 80, std::numeric_limits<float>::quiet_NaN());
    Check(!data.RelativeProjection(camera), "a missing origin cannot supply an absolute projection");
  }
  {
    Fixture f(false);
    db::program::Bindings program;
    program.Get(JITTER) = binding("pixels--", {5, 112});
    program.Get(RESET) = binding("zero-flag", {5, 64});
    program.Get(DIMENSIONS) = binding("float2", {5, 96});
    program.Get(CAMERA) = binding("vp-prev-column-jittered", {2, 704, 512, 640, 352});
    f.pass.shader.buffers.set(5).set(2);
    use(&f, program);
    f.resources.camera_slot = 2;
    f.resources.camera_spans = {{{704, 64}, {512, 64}, {640, 64}, {352, 12}}};
    f.resources.camera_size = 204;
    f.resources.phase_slot = 5;
    f.resources.phase_spans = {{{112, 8}, {96, 8}, {64, 4}}};
    f.resources.phase_size = 20;
    auto previous = IDENTITY;
    for (uint32_t i = 0; i < 6; ++i) {
      f.Frame(i);
      auto lens = IDENTITY;
      lens[2] = (i % 2 ? .0125f : -.0625f);
      lens[6] = -lens[2];
      auto vp = lens;
      vp[3] = float(i) * .125f;
      put(f.resources.camera_bytes, 0, vp);
      put(f.resources.camera_bytes, 64, previous);
      put(f.resources.camera_bytes, 128, lens);
      put(f.resources.camera_bytes, 192, std::array{0.f, 0.f, i == 3 ? 0.f : 1.f});
      previous = vp;
      put(f.resources.phase_bytes, 16, uint32_t(i != 2));
      put(f.resources.phase_bytes, 8, std::array{320.f, 180.f});
      put(f.resources.phase_bytes, 0, std::array{.25f, -.375f});
      internal::PassConstants(f.pass, f.resources).ApplyDimensions(program.Get(DIMENSIONS), &f.pass);
      const auto result = f.history.Observe(f.pass, f.resources);
      Check(result.current_phase_known && result.jitter_x == -.25f && result.jitter_y == .375f
                && result.image_history == (i != 0 && i != 2) && f.pass.graph.width == 320 && f.pass.graph.height == 180,
            "reset, dimensions and pixel phase share one sparse b5 range");
      Check(result.camera_pair == (i == 1 || i == 5)
                && (!result.camera_pair || (close(result.clip_to_previous[2], 0) && close(result.clip_to_previous[6], 0)
                                            && close(result.clip_to_previous[3], -.125f))),
            "the separate b2 camera removes both projection offsets and skips the menu placeholder");
    }
  }
  {
    Fixture f;
    f.Frame(0);
    internal::PassConstants data(f.pass, f.resources);
    internal::ProgramCamera camera;
    SceneCameraEvidence result;
    put(f.resources.globals, 0, std::array{.25f, -.5f});
    camera.ReadPhase(data, binding("pixels++", {0, 0}), WIDTH, HEIGHT, &result);
    Check(result.current_phase_known && result.jitter_x == .25f && result.jitter_y == -.5f, "raw render pixels");
    result = {};
    put(f.resources.globals, 0, std::array{.25f / WIDTH, .125f / HEIGHT});
    camera.ReadPhase(data, binding("uv++", {0, 0}), WIDTH, HEIGHT, &result);
    Check(result.current_phase_known && close(result.jitter_x, .25f) && close(result.jitter_y, .125f), "positive UV phase");
    put(f.resources.globals, 0, std::array{320u, 180u, 1920u, 1080u});
    data.ApplyDimensions(binding("uint2", {0, 0, 8}), &f.pass);
    Check(f.pass.graph.width == 320 && f.pass.graph.height == 180 && f.pass.graph.part, "uint render pair");
    data.ApplyDimensions(binding("uint2", {0, 8}), &f.pass);
    data.ApplyDimensions(binding("uint2", {0, UINT32_MAX - 3}), &f.pass);
    Check(f.pass.graph.width == 320 && f.pass.graph.height == 180, "overflow and out-of-image dimensions ignored");
    auto hint = binding("pixels++", {0, 0});
    hint.state = db::State::LEARNING;
    result = {};
    camera.ReadPhase(data, hint, WIDTH, HEIGHT, &result);
    camera.ReadPhase(data, binding("pixels++", {0, 12}), WIDTH, HEIGHT, &result);
    camera.ReadPhase(data, binding("unknown++", {0, 0}), WIDTH, HEIGHT, &result);
    Check(!result.current_phase_known, "learning, truncated and unknown readings are not direct evidence");
  }
  db::program::Publish(nullptr);
}
}  // namespace

int main() {
  try {
    CheckFamilyProfiles();
    CheckLearnedMotion();
    CheckMotionRestart();
    CheckRespawn();
    CheckEnginePhase();
    CheckUnrealView();
    CheckShortConstants();
    CheckTransform(true, false);
    CheckTransform(false, true);
    CheckPhaseOnly();
    CheckRefusals();
    CheckHistory();
    CheckCameraRules();
    CheckProgramCamera();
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
