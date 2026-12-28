/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#define main RunUpstreamVulkanCameraRoutes
#include "../../third_party/mfg-unlocker/tests/scene_feed/vulkan_camera_routes_tests.cpp"
#undef main

namespace {
void TestObservedDepthCamera() {
  Start("Bridge camera with exact observed depth");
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
  bool recovered = false;
  for (uint32_t index = 104; index < 204; ++index) {
    recovered |= frame(index, Geometry::PRIMARY);
  }
  CHECK(recovered);  // The descriptor and mapped memory metadata survived.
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
