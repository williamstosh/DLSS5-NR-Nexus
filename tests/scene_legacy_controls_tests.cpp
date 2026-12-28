/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <source_location>

#include "bridge/scene_legacy_controls.hpp"

namespace {
namespace nr = renodx::addons::dlss5;
namespace bridge = nr::bridge;
namespace legacy = bridge::legacy;
namespace raster = legacy::raster;
namespace live = ::scene_feed::live_policy;
using Family = nr::scene_feed::engine::Family;

void Check(bool passed, const std::source_location at = std::source_location::current()) {
  if (!passed) {
    std::fprintf(stderr, "Legacy raster control check failed at line %u\n", at.line());
    std::exit(1);
  }
}

void TestSampling() {
  Check(raster::mip::Repeats(raster::GlMaterials::Address(GL_REPEAT)));
  Check(!raster::mip::Repeats(raster::GlMaterials::Address(0x812F)));
  auto output = bridge::ScreenRequest::For(1920, 1080, 6667, true);
  const auto request = [&](bool jitter = false, bool taa = false, bool upscaler = false,
                           Family family = Family::eNone) {
    return raster::Request(output, 1280, 720, family, {}, true, jitter, taa, upscaler);
  };
  nr::scene_feed::render::Planner planner;
  Check(!planner.Next(request()).jitter);
  output.selection |= bridge::ScreenRequest::DELIVERED;
  for (uint32_t i = 0; i < raster::mip::kSettleFrames; ++i) {
    const auto sample = planner.Next(request());
    Check(sample.jitter);
    if (i + 1 == raster::mip::kSettleFrames) Check(sample.bias == -58);
  }
  Check(!planner.Next(request(true)).jitter);
  Check(!planner.Next(request(false, true)).jitter);
  Check(!planner.Next(request(false, false, false, Family::eUnreal)).bias);
  const auto game = planner.Next(request(false, false, true));
  Check(!game.jitter && !game.bias);

  bridge::Session page{};
  page.route.width = 1280;
  page.route.height = 720;
  page.route.generation = 7;
  page.discover_requested = TRUE | bridge::Session::SCREEN;
  page.screen_request = output.Pack();
  legacy::Frame frame{};
  frame.depth = {.handle = 0x1234, .width = 1280, .height = 720};
  legacy::Draw draw{.viewport = {0, 0, 1280, 720}, .depth = {.resource = {0x1234}, .id = 18}};
  Check(raster::Target(frame.depth, draw));
  frame.depth.key = 18;
  frame.depth.x = 1280;
  Check(!raster::Target(frame.depth, draw));
  draw.viewport.x = 1280;
  Check(raster::Target(frame.depth, draw));
  draw.viewport.x += .25f;
  Check(!raster::Target(frame.depth, draw));
  legacy::Controls controls;
  controls.Next(&page, nullptr, frame, false);
  controls.Finish(frame);
  Check(!frame.jitter_known && !frame.raster_shifted);
  page.discover_requested = 0;
  controls.Next(&page, nullptr, frame, false);
  frame.jitter_known = true;
  frame.jitter = {.0001f, .0002f};
  controls.Finish(frame);
  Check(frame.jitter_known && !frame.raster_shifted && frame.jitter[0] == .0001f);

  legacy::Frame measured;
  raster::PublishPhase(measured, {}, true, false);
  Check(measured.jitter_known && measured.raster_shifted && !measured.jitter_declared && !measured.jitter_mixed);
  legacy::Frame partial;
  raster::PublishPhase(partial, {.001f, .002f}, true, true);
  Check(partial.jitter_mixed && !partial.jitter_known && !partial.raster_shifted);
  legacy::Frame declared;
  declared.jitter_known = declared.jitter_declared = declared.reset = true;
  raster::PublishPhase(declared, {.001f, .002f}, true, true);
  Check(declared.jitter_known && declared.jitter[0] == 0.f && declared.jitter[1] == 0.f && declared.jitter_mixed);
  Check(declared.reset && declared.jitter_declared && !declared.raster_shifted);
}

void TestProjection(bool columns, live::CameraForm form) {
  const std::array<float, 16> projection{
    1.f, 0, 0, 0, 0, 16.f / 9.f, 0, 0, 0, 0, 1.01f, -.101f, 0, 0, 1.f, 0};
  std::array<float, 36> data{};
  constexpr uint32_t first = 4;
  const auto offset = first + (form == live::CameraForm::eViewProjection ? 16 : 0);
  if (form != live::CameraForm::eProduct) {
    const auto view = first + (form == live::CameraForm::eProjectionView ? 16 : 0);
    for (unsigned i = 0; i < 4; ++i) data[view + i * 5] = 1.f;
    data[view + (columns ? 12 : 3)] = 2.f;
  }
  for (unsigned i = 0; i < 16; ++i) {
    data[offset + (columns ? (i % 4) * 4 + i / 4 : i)] = projection[i];
  }
  // A bare projection at the origin is deliberately not a scene camera.
  if (form == live::CameraForm::eProduct) data[offset + (columns ? 12 : 3)] = 2.f;
  const auto before = data;
  const bridge::camera_vs::Observer::Layout layout{0, first, form, columns};
  const nr::scene_feed::render::Plan step{.jitter = true, .x = .25f, .y = -.375f};
  Check(raster::Offset(data, layout, 1280, 720, step));
  const auto measured = live::SceneCameraAt(data.data(), UINT(data.size()), first, columns, 1280, 720, form);
  Check(measured.found && std::abs(measured.jitterX - step.x) < 1e-5f && std::abs(measured.jitterY - step.y) < 1e-5f);
  const auto changed = data;
  Check(!raster::Offset(data, layout, 1280, 720, step) && changed == data);
  for (size_t i = 0; i < data.size(); ++i) {
    if (i < offset || i >= offset + 16) Check(data[i] == before[i]);
  }
}
}  // namespace

int main() {
  TestSampling();
  for (auto form : {live::CameraForm::eProduct, live::CameraForm::eProjectionView, live::CameraForm::eViewProjection}) {
    TestProjection(true, form);
    TestProjection(false, form);
  }
  std::puts("CPU PASS legacy raster controls");
}
