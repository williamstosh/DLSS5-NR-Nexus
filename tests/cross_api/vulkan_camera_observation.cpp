/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#define main RunUpstreamVulkanCameraRoutes
#include "../../third_party/mfg-unlocker/tests/scene_feed/vulkan_camera_routes_tests.cpp"
#undef main

#include "../../temporal/scene_rule.hpp"

namespace {
namespace rules = renodx::addons::dlss5::scene_feed::database;
rules::Recipe camera_recipe{};
uint64_t camera_layout = 0;
unsigned lookups = 0, located = 0, contradictions = 0;
void __stdcall CameraRule(uint32_t size, const rules::Key* key, rules::Evidence evidence,
                          const rules::Recipe* recipe, rules::Reading* reading) noexcept {
  CHECK(size == sizeof(rules::Reading) && key->api == rules::Api::VULKAN && key->field == rules::Field::CAMERA);
  CHECK(key->layout && std::strcmp(key->method, "vk.camera.block") == 0);
  if (evidence == rules::Evidence::LOOKUP) {
    ++lookups;
    if (key->layout == camera_layout) {
      reading->state = rules::State::CONFIRMED;
      reading->recipe = camera_recipe;
    }
  } else if (evidence == rules::Evidence::LOCATED) {
    ++located;
    camera_recipe = *recipe;
    camera_layout = key->layout;
  } else {
    CHECK(evidence == rules::Evidence::CONTRADICTION);
    ++contradictions;
  }
}

void TestObservedDepthCamera() {
  Start("Bridge camera with exact observed depth");
  rules::exchange.store(CameraRule);
  camera::PresentObserved(truth::kWidth, truth::kHeight, VK_NULL_HANDLE);
  CHECK(camera::Owns(kDevice) && camera::Watching());

  truth::Camera current, previous;
  uint64_t serial = 10000;
  enum class Geometry { PRIMARY, MULTI_PASS, WRONG_DEPTH, WRONG_PASS, MIXED };
  const auto frame = [&](uint32_t index, Geometry geometry) {
    previous = current;
    current = truth::Step(previous, index);
    current.jitterX = 0.5f;
    current.jitterY = 0.0f;
    constexpr auto block_bytes = static_cast<uint32_t>(sizeof(truth::Block));
    const auto block = truth::GBufferBlock(current, previous);
    auto other = current;
    other.yaw += 0.8;
    other.eye[0] += 23.0;
    const auto conflict = truth::GBufferBlock(other, other);
    Write(Set(1), 4, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, kRing, Slice(block.data(), block_bytes), block_bytes);
    Write(Set(2), 4, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, kRing, Slice(conflict.data(), block_bytes), block_bytes);
    Begin(kCommands);
    if (geometry == Geometry::WRONG_DEPTH || geometry == Geometry::WRONG_PASS) {
      camera::PassBegins(kCommands, geometry == Geometry::WRONG_DEPTH ? kShadow : kDepth, truth::kWidth, truth::kHeight);
      Bind(kCommands, 1, Set(2));
      camera::Drawn(kCommands, 100);
      camera::PassEnds(kCommands);
    }
    if (geometry == Geometry::MULTI_PASS) {
      for (unsigned pass = 0; pass < 7; ++pass) {
        Pass(kCommands);
        Bind(kCommands, 1, Set(1));
        camera::Drawn(kCommands, 100);
        camera::PassEnds(kCommands);
      }
    }
    Pass(kCommands);
    if (geometry == Geometry::PRIMARY || geometry == Geometry::MULTI_PASS || geometry == Geometry::MIXED) {
      Bind(kCommands, 1, Set(1));
      camera::Drawn(kCommands, 100);
      if (geometry == Geometry::MIXED) {
        Bind(kCommands, 1, Set(2));
        camera::Drawn(kCommands, 100);
      }
    }
    camera::PassEnds(kCommands);
    camera::Called(kCommands, ++serial,
        {.depth = kDepth, .width = truth::kWidth, .height = truth::kHeight, .exact_depth = true});
    camera::Submitted(&kCommands, 1);
    camera::Frame answer;
    const bool found = camera::Of(serial, answer);
    if (found) {
      double expected[16];
      truth::Matrix(current, true, false, false, expected);
      CHECK(answer.placed && !answer.proven);
      CHECK(std::fabs(answer.viewProjection[0] - expected[0]) < 0.002);
      CHECK(std::fabs(answer.viewProjection[3] - expected[3]) < 0.05);
    }
    camera::PresentObserved(truth::kWidth, truth::kHeight, kDepth);
    return found;
  };
  uint32_t first = 100;
  for (uint32_t index = 0; index < 100; ++index) {
    if (frame(index, Geometry::PRIMARY)) first = (std::min)(first, index);
  }
  CHECK(first < 100);  // Never waits for the SDK-absence timeout.
  CHECK(lookups == 1 && located == 1 && camera_recipe.count == 14 && camera_recipe.words[1] == 1 && camera_recipe.words[2] == 4);
  CHECK(!frame(100, Geometry::WRONG_DEPTH));
  CHECK(!frame(101, Geometry::WRONG_PASS));
  CHECK(!frame(102, Geometry::MIXED));
  CHECK(frame(103, Geometry::MULTI_PASS));
  camera::ResetObservation();
  camera::Frame gone;
  CHECK(camera::Owns(kDevice) && !camera::Watching() && !camera::Of(serial, gone));
  camera::PresentObserved(truth::kWidth, truth::kHeight, VK_NULL_HANDLE);
  camera::Submitted(&kCommands, 1);
  CHECK(!camera::Of(serial, gone));
  uint32_t recovery = 204;
  for (uint32_t index = 104; index < 204; ++index) {
    if (frame(index, Geometry::PRIMARY)) recovery = (std::min)(recovery, index);
  }
  CHECK(recovery < 112 && lookups == 2 && located == 1);  // No second 60-frame search.
  CHECK(!frame(204, Geometry::MIXED));
  CHECK(contradictions == 1);
  camera::ResetObservation();
  camera::PresentObserved(truth::kWidth, truth::kHeight, VK_NULL_HANDLE);
  camera_recipe.words[6] = UINT32_MAX;  // Invalid offset cannot enlarge or wrap a read.
  recovery = 305;
  for (uint32_t index = 205; index < 305; ++index) {
    if (frame(index, Geometry::PRIMARY)) recovery = (std::min)(recovery, index);
  }
  CHECK(recovery >= 265 && recovery < 305 && lookups == 3 && located == 2);
  rules::exchange.store(nullptr);
  camera::Close(kDevice);
}
}  // namespace

int main(int argc, char** argv) {
  if (const int upstream = RunUpstreamVulkanCameraRoutes(argc, argv)) return upstream;
  TestObservedDepthCamera();
  if (gFailures) return 1;
  std::puts("PASS Vulkan Bridge camera exact depth, conflicts, and observation reset");
  return 0;
}
