/* Copyright (c) 2026 Michael Robles. SPDX-License-Identifier: MIT
 * Adapted from MFG-Unlocker tests/scene_feed/live_compose_warp_test.cpp.
 * Exercise the producer and its actual field contract on the Nexus WARP queue. */
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <DirectXPackedVector.h>
#include <cstdio>

#include "d3d12_test_gpu.hpp"
#include "../temporal/scene_composer_dx12.cpp"

namespace {

namespace backend = renodx::addons::dlss5::temporal_backend;
using d3d12_test::Check;
using d3d12_test::Gpu;
using d3d12_test::TextureTransfer;

constexpr UINT kWidth = 512, kHeight = 384;
constexpr int kMoveX = 6, kMoveY = -4;
constexpr int kMoves[] = {0, 4, 12};
constexpr auto kRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

uint8_t Shade(int x, int y) noexcept {
  const uint32_t column = uint32_t(x + (1 << 20)) / 10, row = uint32_t(y + (1 << 20)) / 10;
  uint32_t hash = (column * 0x9E3779B1u) ^ (row * 0x85EBCA77u);
  hash ^= hash >> 15;
  hash *= 0x2C1B3C6Du;
  hash ^= hash >> 12;
  hash *= 0x297A2D39u;
  hash ^= hash >> 15;
  return uint8_t(24u + hash % 208u);
}

uint16_t UnrealStored(float ndc) noexcept {
  return uint16_t(32767 + std::lround(ndc * (0.499f * 0.5f) * 65535.0f));
}

template <typename T>
void Upload(Gpu& gpu, ID3D12Resource* image, TextureTransfer& transfer, const std::vector<T>& pixels) {
  gpu.Transition(image, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
  gpu.UploadTexture(image, transfer, reinterpret_cast<const uint8_t*>(pixels.data()), pixels.size() * sizeof(T), kWidth * sizeof(T));
  gpu.Transition(image, D3D12_RESOURCE_STATE_COPY_DEST, kRead);
}

void CheckMotion(const std::vector<uint8_t>& values, UINT x, UINT y, float vx, float vy) {
  using namespace DirectX::PackedVector;
  HALF pair[2]{};
  std::memcpy(pair, values.data() + (y * kWidth + x) * sizeof(pair), sizeof(pair));
  const float dx = XMConvertHalfToFloat(pair[0]), dy = XMConvertHalfToFloat(pair[1]);
  if (!(std::abs(dx - vx) < 0.1f && std::abs(dy - vy) < 0.1f)) {
    std::fprintf(stderr, "motion %u,%u actual %.4f,%.4f expected %.4f,%.4f\n", x, y, dx, dy, vx, vy);
    throw std::runtime_error("wrong current-to-previous motion");
  }
}

void Compose() {
  Gpu gpu;
  backend::dx12::SceneComposer producer;
  auto image = gpu.Texture(kWidth, kHeight);
  auto depth = gpu.Texture(kWidth, kHeight, DXGI_FORMAT_R16_FLOAT);
  auto velocity = gpu.Texture(kWidth, kHeight, DXGI_FORMAT_R16G16_UNORM);
  auto color_transfer = gpu.CreateTextureTransfer(image.Get());
  auto depth_transfer = gpu.CreateTextureTransfer(depth.Get());
  auto velocity_transfer = gpu.CreateTextureTransfer(velocity.Get());
  std::vector<uint32_t> color(kWidth * kHeight);
  std::vector<uint16_t> z(color.size());
  std::vector<uint32_t> vectors(color.size());
  for (UINT y = 0; y < kHeight; ++y) {
    for (UINT x = 0; x < kWidth; ++x) {
      z[y * kWidth + x] = DirectX::PackedVector::XMConvertFloatToHalf(
          0.25f + 0.5f * float((x * 7u + y * 13u) % 1024u) / 1024.f);
      // The active vectors use half the allocation width. A stationary
      // game vector in the middle must survive conflicting picture motion.
      if (x == kWidth / 4) {
        vectors[y * kWidth + x] = 0x7FFF7FFFu;
      } else if (x >= kWidth / 8 && x < kWidth / 2) {
        vectors[y * kWidth + x] = UnrealStored(kMoveX / (0.5f * kWidth))
            | (uint32_t(UnrealStored(-kMoveY / (0.5f * kHeight))) << 16);
      }
    }
  }
  Upload(gpu, depth.Get(), depth_transfer, z);
  Upload(gpu, velocity.Get(), velocity_transfer, vectors);

  backend::SceneMotionDx12 scene{
      .camera = {1.f, 0.f, 0.f, -2.f * kMoveX / kWidth, 0.f, 1.f, 0.f, 2.f * kMoveY / kHeight, 0.f, 0.f, 0.f},
      .velocity_format = DXGI_FORMAT_R16G16_UNORM};
  uint64_t sequence = 0;
  const auto record = [&](int step, bool bands, uint64_t generation, bool reset, bool sparse, bool verify, bool with_depth = false, bool audited = false) {
    for (UINT y = 0; y < kHeight; ++y) {
      for (UINT x = 0; x < kWidth; ++x) {
        const int dx = bands ? kMoves[y / (kHeight / 3)] : kMoveX;
        const int dy = bands ? 0 : kMoveY;
        color[y * kWidth + x] = 0xFF000000u | (uint32_t(Shade(int(x) - dx * step, int(y) - dy * step)) * 0x010101u);
      }
    }
    Upload(gpu, image.Get(), color_transfer, color);
    backend::FrameDx12 frame{.commands = gpu.list.Get(), .color = image.Get(), .color_state = kRead,
        .source_generation = 1, .source_sequence = ++sequence, .reset = reset,
        .native_motion = sparse ? velocity.Get() : nullptr, .native_depth = sparse || with_depth ? depth.Get() : nullptr,
        .motion_view_scale_x = sparse ? 0.5f : 1.f};
    backend::SceneCompositionDx12 result;
    if (sparse) {
      Check(!producer.Record(gpu.device.Get(), frame, nullptr, generation, &result) && !result.Bind(frame),
            "ordinary native motion must bypass composition");
    }
    const auto reading = ::scene_feed::live_policy::DecodeOf(
        {::scene_feed::live_policy::Bias::eUnreal, ::scene_feed::live_policy::Units::eNdc, -1, 1}, kWidth / 2, kHeight);
    const backend::SparseMotionDx12 packed{velocity.Get(), scene.velocity_format, kWidth / 2, kHeight,
        reading.biasX, reading.biasY, reading.scaleX, reading.scaleY, reading.curve, reading.flipped};
    if (audited) {
      auto missing_depth = frame;
      missing_depth.native_depth = nullptr;
      Check(!producer.Record(gpu.device.Get(), missing_depth, nullptr, generation, &result, &packed)
          && !result.Bind(missing_depth) && missing_depth.native_motion == frame.native_motion, "keep sparse M without depth");
    }
    Check(producer.Record(gpu.device.Get(), frame, sparse && !audited ? &scene : nullptr, generation, &result,
                          audited ? &packed : nullptr), "record composition");
    const bool bound = result.Bind(frame);
    if (step == 0) Check(!bound, "stale picture history");
    if (step == 1 && !sparse) {
      Check(bound && frame.native_depth == (with_depth ? depth.Get() : nullptr), "first picture pair precedes any CPU fit");
    }
    TextureTransfer readback{};
    if (verify) {
      Check(bound && frame.native_motion == result.motion && frame.native_depth == (sparse ? depth.Get() : nullptr),
            "motion and depth ownership");
      Check(result.width == kWidth && result.height == kHeight && !frame.motion_includes_jitter
          && frame.motion_to_uv_x == 1.f / kWidth && frame.motion_to_uv_y == 1.f / kHeight, "motion view mapping");
      Check(sparse ? result.filled : (bands ? result.layered : result.fitted), "picture, layer or fill delivery");
      readback = gpu.CreateTextureTransfer(result.motion);
      gpu.Transition(result.motion, kRead, D3D12_RESOURCE_STATE_COPY_SOURCE);
      gpu.RecordTextureReadback(result.motion, readback);
      gpu.Transition(result.motion, D3D12_RESOURCE_STATE_COPY_SOURCE, kRead);
    }
    gpu.Transition(image.Get(), kRead, D3D12_RESOURCE_STATE_COMMON);
    gpu.Submit();
    producer.Submitted(gpu.queue.Get());
    if (verify) {
      Check(producer.IsPictureInput(frame) == !sparse, "motion ownership across capture and guide lists");
      ++frame.source_sequence;
      Check(!producer.IsPictureInput(frame), "a previous picture cannot change the next frame's normalization");
    }
    gpu.Submit();  // Include the composer's marker in the fixture's completion.
    if (verify) {
      const auto bytes = gpu.ReadTexture(readback);
      for (UINT y : {64u, 192u, 320u}) {
        for (UINT x : {64u, 256u, 448u}) {
          if (sparse && x == kWidth / 2) CheckMotion(bytes, x, y, 0.f, 0.f);
          else CheckMotion(bytes, x, y, bands ? -float(kMoves[y / (kHeight / 3)]) : -float(kMoveX), bands ? 0.f : -float(kMoveY));
        }
      }
    }
  };
  for (int step = 0; step < 4; ++step) record(step, false, 1, step == 0, false, step == 3);
  for (int step = 0; step < 4; ++step) record(step, true, 2, false, false, step == 3);
  record(0, false, 2, true, false, false, true);
  record(1, false, 2, false, false, false, true);
  record(2, false, 2, false, true, true);
  record(3, false, 2, false, true, true, true, true);
}

}  // namespace

int main() try {
  Compose();
  std::puts("NR_RELEASE_PARITY scene-composition-dx12 motion picture=1 layers=3 sparse=1 native=1 reset=1");
#if defined(NR_NEXUS_DEV_CONTROL)
  std::puts("PASS scene-composition-dx12 dev=1");
#else
  std::puts("PASS scene-composition-dx12 dev=0");
#endif
  return 0;
} catch (const std::exception& error) {
  std::fprintf(stderr, "FAIL scene-composition-dx12 WARP: %s\n", error.what());
  return 1;
}
