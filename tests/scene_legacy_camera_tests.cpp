/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <array>
#include <cmath>
#include <cstdio>
#include <stdexcept>

#include "../bridge/scene_legacy_camera.hpp"

namespace {
namespace legacy = renodx::addons::dlss5::bridge::legacy;
namespace api = reshade::api;

void Check(bool ok, const char* what) {
  if (!ok) throw std::runtime_error(what);
}

constexpr uint32_t WIDTH = 1920, HEIGHT = 1080;
constexpr legacy::Surface COLOR{.resource = {12}, .id = 17, .width = WIDTH, .height = HEIGHT};
constexpr legacy::Demand CAMERA{.camera = true};

std::array<float, 16> Projection(float x = 0, float y = 0) {
  constexpr float FX = static_cast<float>(HEIGHT) / WIDTH;
  const float u = 2.f * x / WIDTH, v = -2.f * y / HEIGHT;
  return {FX, 0, u, -FX - .5f * u, 0, 1, v, -.5f * v, 0, 0, 0, .125f, 0, 0, 1, -.5f};
}

void MappedOwners11() {
  namespace camera = renodx::addons::dlss5::bridge::camera_vs;
  using Owners = camera::policy::CameraOwners;
  camera::CameraOwners11 schedule;
  camera::Observer reader;
  std::array<float, 128> memory{};
  const auto matrix = Projection();
  std::copy(matrix.begin(), matrix.end(), memory.begin() + 64);
  const api::resource_desc desc(sizeof(memory), api::memory_heap::cpu_to_gpu, api::resource_usage::constant_buffer);
  constexpr api::resource a{0x1000}, b{0x2000}, other{0x3000};
  for (const auto resource : {a, b, other}) reader.Init(resource, desc, nullptr);
  const auto bind = [&](api::resource resource) {
    const api::buffer_range range{resource, 256, 256};
    reader.Bind({.binding = 1, .count = 1, .type = api::descriptor_type::constant_buffer, .descriptors = &range});
  };
  const auto upload = [&](api::resource resource) {
    bind(resource);
    reader.Update(resource, 0, sizeof(memory), memory.data());
    camera::Tally tally;
    reader.Draw(tally, WIDTH, HEIGHT);
    Check(bool(reader.Pick(tally)), "DX11 explicit CPU upload did not supply a camera");
    const auto picked = reader.Selected();
    Check(picked.buffer == resource.handle && picked.bytes == sizeof(memory), "DX11 owner was a slot or bound subrange");
    return picked;
  };
  const auto mapped = [&](api::resource resource, bool map) {
    bind(resource);
    reader.Invalidate(resource, nullptr, map);
    camera::Tally tally;
    bool wanted = false;
    reader.Draw(tally, WIDTH, HEIGHT, [&](uint32_t, const camera::Tally::Run& run) { wanted = schedule.Wants(run); });
    Check(!reader.Pick(tally), "DX11 ignored upload reused stale camera bytes");
    return wanted;
  };
  for (uint32_t i = 0; i < Owners::kLearnFrames; ++i) {
    Check(mapped(other, true), "DX11 narrowed before learning");
    schedule.Frame(upload(i % 2 ? a : b));
  }
  Check(schedule.owners.Alone() && schedule.owners.Count() == 2 && mapped(a, true) && mapped(b, true),
        "DX11 pooled camera owners lost");
  Check(!mapped(other, true) && mapped(other, false), "DX11 ownership filter escaped Map observation");
  Check(upload(other).buffer == other.handle, "DX11 CPU update lost to mapped owners");

  camera::CameraReply11 receipt;
  receipt.Issue();
  const auto stale = receipt;
  receipt.Issue();
  stale.Report(false);
  receipt.Apply(schedule, reader.Selected());
  Check(schedule.owners.Alone() && !schedule.owners.Held(), "DX11 pending or stale reply counted as a camera");
  receipt.Report(true);
  constexpr camera::Observer::Source owner{.buffer = static_cast<uintptr_t>(a.handle), .bytes = sizeof(memory)};
  receipt.Apply(schedule, owner);
  Check(schedule.owners.Held() == 1, "DX11 completed pose did not advance ownership");
  receipt.Issue();
  receipt.Report(false);
  receipt.Apply(schedule, {});
  Check(!schedule.owners.Alone() && mapped(other, true), "DX11 first missed pose did not reopen the pool");
  for (uint32_t i = 1; i < Owners::kTries; ++i) {
    for (uint32_t n = 0; n < Owners::kLearnFrames; ++n) schedule.Frame(owner);
    Check(schedule.owners.Alone(), "DX11 early fallback");
    schedule.Frame({});
  }
  for (uint32_t n = 0; n < Owners::kLearnFrames; ++n) schedule.Frame(owner);
  Check(!schedule.owners.Alone() && mapped(other, true), "DX11 unstable camera pool was restricted again");
  for (uint32_t i = 0; i < camera::CameraOwners11::kSearchFrames; ++i) schedule.Frame({});
  uint32_t visits = 0;
  for (uint32_t i = 0; i < camera::policy::kCameraTurns; ++i) {
    visits += mapped(other, true);
    Check(mapped(other, false), "DX11 sparse search suppressed another GPU source");
    schedule.Frame({});
  }
  Check(visits == 1 && !schedule.bytes, "DX11 missing camera sweep was not one turn per buffer");
  schedule.Frame(upload(b));
  Check(!schedule.turn && !schedule.misses && mapped(other, true), "DX11 recovered camera did not end sparse search");
}

void EngineOffset() {
  legacy::CameraObserver observer;
  const auto offset = +[](uint32_t w, uint32_t h, float& x, float& y) noexcept {
    if (h != HEIGHT) return false;
    x = w == WIDTH ? .5f / WIDTH : 0.f;
    y = w == WIDTH ? .25f / HEIGHT : 0.f;
    return true;
  };
  observer.Begin(api::device_api::d3d10, 1, 1, WIDTH, HEIGHT, CAMERA, offset);
  const auto phase = observer.Finish();
  Check(phase.jitter_known && phase.jitter[0] == .25f / WIDTH && phase.jitter[1] == -.125f / HEIGHT,
        "engine clip phase to source UV");
  observer.Begin(api::device_api::d3d10, 1, 2, WIDTH / 2, HEIGHT, CAMERA, offset);
  const auto zero = observer.Finish();
  Check(zero.jitter_known && zero.jitter[0] == 0.f && zero.jitter[1] == 0.f, "engine reported zero phase");
  observer.Begin(api::device_api::d3d10, 1, 3, WIDTH, HEIGHT / 2, CAMERA, offset);
  Check(!observer.Finish().jitter_known, "engine did not report an offset");
  observer.Begin(api::device_api::d3d10, 1, 4, WIDTH, HEIGHT, CAMERA);
  Check(!observer.Finish().jitter_known, "engine changed");
}

void VertexRegisters() {
  legacy::CameraObserver observer;
  legacy::Draw draw{.colors = {&COLOR, 1}};
  for (uint64_t frame = 1; frame <= 5; ++frame) {
    observer.Begin(api::device_api::d3d9, 1, frame, WIDTH, HEIGHT, CAMERA);
    const float x = frame == 5 ? 0.f : (frame % 2 ? .125f : -.125f);
    const auto rows = Projection(x, x * .5f);
    for (uint32_t i = 0; i != 16; i += 4) {
      observer.Constants(nullptr, api::shader_stage::vertex, {}, 2, i + 8, 4, rows.data() + i);
    }
    observer.Draw(draw);
    const auto pick = observer.Finish();
    Check(pick.camera && std::abs(pick.camera.world_to_clip[2]) < 1.e-7, "D3D9 VS split uploads retain raster jitter");
    Check(pick.jitter_known == (frame >= 4), "camera offset history");
    if (pick.jitter_known) {
      Check(std::abs(pick.jitter[0] * WIDTH - x) < 1.e-5f && std::abs(pick.jitter[1] * HEIGHT - x * .5f) < 1.e-5f,
            "D3D9 camera UV, including a zero phase");
    }
  }
  observer.Begin(api::device_api::d3d9, 1, 6, WIDTH, HEIGHT, {.depth = true});
  observer.Draw(draw);
  Check(!observer.Finish().camera, "depth-only request restarted camera learning");
  observer.Begin(api::device_api::d3d9, 2, 7, WIDTH, HEIGHT, CAMERA);
  observer.Draw(draw);
  Check(!observer.Finish().camera, "register data survived reset");
}

void BufferUploads() {
  legacy::CameraObserver observer;
  observer.Begin(api::device_api::d3d10, 2, 3, WIDTH, HEIGHT, CAMERA);
  constexpr api::resource cb{42};
  std::array<float, 16> memory{};
  const api::resource_desc desc(sizeof(memory), api::memory_heap::cpu_to_gpu, api::resource_usage::constant_buffer);
  observer.Init(nullptr, desc, nullptr, api::resource_usage::general, cb);
  const api::buffer_range range{cb, 0, UINT64_MAX};
  observer.Descriptors(nullptr, api::shader_stage::vertex, {}, 2, {{}, 2, 0, 1, api::descriptor_type::constant_buffer, &range});
  void* data = memory.data();
  observer.Map(nullptr, cb, 0, UINT64_MAX, api::map_access::write_discard, &data);
  memory = Projection();
  observer.Unmap(nullptr, cb);
  memory = {};
  legacy::Draw draw{.colors = {&COLOR, 1}};
  observer.Draw(draw);
  observer.Update(nullptr, memory.data(), cb, 0, sizeof(memory));
  const auto pick = observer.Finish();
  Check(pick.camera && pick.camera.world_to_clip[11] == .125, "D3D10 no-depth view lost before post process");
  observer.Begin(api::device_api::d3d10, 2, 4, WIDTH, HEIGHT, CAMERA);
  memory = Projection();
  observer.Update(nullptr, memory.data(), cb, 0, sizeof(memory));
  observer.Copy(cb);
  observer.Draw(draw);
  Check(!observer.Finish().camera, "overwritten buffer reused");
  observer.Map(nullptr, cb, 0, UINT64_MAX, api::map_access::write_discard, &data);
  observer.Destroy(cb);
  observer.Unmap(nullptr, cb);
  Check(!observer.Finish().camera, "destroyed mapping reused");
}

void GlUniforms() {
  legacy::CameraObserver observer;
  constexpr uint64_t PROGRAM = 72;
  const auto rows = Projection();
  legacy::Draw draw{.pipeline = PROGRAM, .colors = {&COLOR, 1}};
  const auto uniform = [&] {
    observer.Constants(nullptr, api::shader_stage::all, {}, 4, 4, 16, rows.data(), PROGRAM);
    const float scalar = .43f;
    observer.Constants(nullptr, api::shader_stage::all, {}, 4, 8, 1, &scalar, PROGRAM);
  };
  observer.Begin(api::device_api::opengl, 2, 1, WIDTH, HEIGHT, CAMERA);
  uniform();
  observer.Draw(draw);
  const auto gl = observer.Finish();
  Check(gl.camera && gl.camera.world_to_clip[5] == 1. && gl.camera.world_to_clip[10] == .5
      && gl.camera.world_to_clip[11] == -.1875, "default GL clip to original device Z");
  observer.Begin(api::device_api::opengl, 2, 2, WIDTH, HEIGHT, CAMERA);
  draw.clip = []() noexcept { return legacy::Clip{true, true, .25f, .75f}; };
  uniform();
  observer.Draw(draw);
  const auto mapped = observer.Finish();
  Check(mapped.camera && mapped.camera.world_to_clip[5] == -1. && mapped.camera.world_to_clip[10] == .25
      && mapped.camera.world_to_clip[11] == -.0625, "GL clip control and non-default depth range");
  observer.Begin(api::device_api::opengl, 2, 3, WIDTH, HEIGHT, CAMERA);
  uniform();
  draw.pipeline++;
  observer.Draw(draw);
  Check(!observer.Finish().camera, "GL uniform from another program was attached to a draw");
}

void DirectedProjection() {
  constexpr uint64_t PROGRAM = 57;
  legacy::CameraObserver observer;
  legacy::Draw draw{.pipeline = PROGRAM, .viewport = {0, 0, WIDTH, HEIGHT, 0, 1}, .colors = {&COLOR, 1},
                    .program = {.camera = 32}};
  std::array<float, 48> data{};
  const auto decoy = Projection();
  std::copy(decoy.begin(), decoy.end(), data.begin());
  for (const auto type : {api::device_api::opengl, api::device_api::d3d9}) {
    const bool gl = type == api::device_api::opengl;
    for (uint64_t frame = 1; frame <= 4; ++frame) {
      observer.Begin(type, 1, frame, WIDTH, HEIGHT, CAMERA);
      auto actual = Projection(frame % 2 ? .25f : -.25f);
      actual[11] = .25f;
      for (size_t i = 0; i < actual.size(); ++i) {
        data[32 + i] = actual[gl ? i : (i % 4) * 4 + i / 4];
      }
      if (gl) {
        observer.Constants(nullptr, api::shader_stage::all, {}, 4, 0, 48, data.data(), PROGRAM);
      } else {
        observer.Constants(nullptr, api::shader_stage::vertex, {}, 2, 0, 40, data.data());
        observer.Constants(nullptr, api::shader_stage::vertex, {}, 2, 40, 8, data.data() + 40);
      }
      observer.Draw(draw);
      const auto pose = observer.Finish();
      Check(pose.camera && pose.camera.world_to_clip[11] == (gl ? -.125 : .25),
            "directed projection lost its storage order or selected a decoy");
      Check(pose.jitter_known == (frame == 4), "directed projection skipped phase learning");
    }
  }
  observer.Begin(api::device_api::opengl, 1, 5, WIDTH, HEIGHT, CAMERA);
  observer.Constants(nullptr, api::shader_stage::all, {}, 4, 0, 16, decoy.data(), PROGRAM);
  observer.Draw(draw);
  Check(observer.Finish().camera.world_to_clip[11] == -.1875, "short directed uniform blocked ordinary discovery");
  observer.Begin(api::device_api::opengl, 1, 6, WIDTH, HEIGHT, CAMERA);
  observer.Constants(nullptr, api::shader_stage::all, {}, 4, 0, 48, data.data(), PROGRAM + 1);
  observer.Draw(draw);
  Check(!observer.Finish().camera, "directed projection leaked across programs");
  observer.Begin(api::device_api::opengl, 1, 7, WIDTH, HEIGHT, CAMERA);
  observer.Constants(nullptr, api::shader_stage::all, {}, 4, 0, 48, data.data(), PROGRAM);
  observer.ForgetProgram(PROGRAM);
  observer.Draw(draw);
  Check(!observer.Finish().camera, "relinked program kept the previous uniform block");
}

// Same period and source layout as CheckDeferredPhase in scene_fsr2_dx12_tests.
void PixelPhase() {
  legacy::CameraObserver observer;
  const auto jitter = [](uint64_t frame, uint32_t base) {
    return (::scene_feed::live_policy::Halton(static_cast<uint32_t>((frame + 2) % 8 + 1), base) - .5f) * .75f;
  };
  const legacy::Pass pass{.color = COLOR, .pipeline = 45, .layout = 23, .order = 19, .temporal = true};
  legacy::Draw draw{.pipeline = pass.pipeline, .order = pass.order};
  for (uint64_t frame = 1; frame <= 161; ++frame) {
    observer.Begin(api::device_api::d3d9, 1, frame, WIDTH, HEIGHT, {.temporal = true});
    std::array<float, 64> values{};
    values[0] = static_cast<float>(frame);
    values[12] = jitter(frame, 2) / WIDTH;
    values[13] = jitter(frame, 3) / HEIGHT;
    observer.Constants(nullptr, api::shader_stage::pixel, {}, 5, 0, 64, values.data());
    const auto sample = observer.Temporal(draw, pass);
    auto other = pass;
    other.order++;
    values[12] = values[13] = 0.f;
    observer.Constants(nullptr, api::shader_stage::pixel, {}, 5, 0, 64, values.data());
    const auto second = observer.Temporal(draw, other);
    const auto actual = observer.Finish(&pass);
    Check(!second.jitter_known, "intermediate pass got another pass jitter");
    if (frame < 160) continue;
    Check(sample.jitter_known && actual.jitter_known && !actual.camera
              && std::abs(actual.jitter[0] * WIDTH - jitter(frame, 2)) < 1.e-5f
              && std::abs(actual.jitter[1] * HEIGHT - jitter(frame, 3)) < 1.e-5f, "periodic PS jitter without depth");
  }
  observer.Begin(api::device_api::d3d9, 1, 162, WIDTH, HEIGHT, {.temporal = true});
  Check(!observer.Finish(&pass).jitter_known, "old pass receipt supplied today's phase");
}

void DirectedPhase() {
  namespace db = legacy::database;
  static uint64_t selected = 0;
  static uint32_t jitter_requests = 0, region_requests = 0;
  db::exchange.store([](uint32_t, const db::Key* key, db::Evidence evidence,
                        const db::Recipe*, db::Reading* result) noexcept {
    if (evidence != db::Evidence::LOOKUP || key->api != db::Api::DX9EX || key->route != db::Route::PROCESS) return;
    if (key->field == db::Field::DIMENSIONS) ++region_requests;
    if (key->field != db::Field::JITTER) return;
    ++jitter_requests;
    if (!selected) selected = key->layout;
    if (selected == key->layout) {
      result->recipe.Set("pixels");
      result->recipe.words = {0, 12, 8};
      result->recipe.count = 3;
      result->state = db::State::CONFIRMED;
    }
  });
  legacy::CameraObserver observer;
  std::array<float, 64> constants{};
  constants[12] = .25f;
  constants[13] = -.375f;
  for (uint64_t frame = 1; frame <= 3; ++frame) {
    observer.Begin(api::device_api::d3d9, 1, frame, WIDTH, HEIGHT, {.temporal = true, .source_api = db::Api::DX9EX});
    observer.Constants(nullptr, api::shader_stage::pixel, {}, 5, 0, 64, constants.data());
    legacy::Pass pass{.color = COLOR, .pipeline = 123, .layout = 46, .order = 10, .temporal = true};
    if (frame > 1) {
      pass.color.width = 1280;
      pass.color.height = 720;
    }
    const auto sample = observer.Temporal({}, pass);
    Check(sample.jitter_known && std::abs(sample.jitter[0] * pass.color.width - .25f) < 1.e-6f
        && std::abs(sample.jitter[1] * pass.color.height + .375f) < 1.e-6f, "direct phase used stale dimensions");
    ++pass.order;
    Check(!observer.Temporal({}, pass).jitter_known, "another temporal pass inherited a confirmed phase");
  }
  Check(selected && jitter_requests == 2 && region_requests == 2, "legacy lookup was not per binding layout");
  db::exchange.store(nullptr);
}

}  // namespace

int main() try {
  MappedOwners11();
  EngineOffset();
  VertexRegisters();
  BufferUploads();
  GlUniforms();
  DirectedProjection();
  PixelPhase();
  DirectedPhase();
  std::puts("PASS scene-legacy-camera CPU");
  return 0;
} catch (const std::exception& error) {
  std::fprintf(stderr, "FAIL scene-legacy-camera CPU: %s\n", error.what());
  return 1;
}
