/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#include <DirectXPackedVector.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <vector>

#include "foveated_nr_gpu.hpp"

namespace {
using namespace foveated_nr_gpu;
using DirectX::PackedVector::XMConvertFloatToHalf;
using DirectX::PackedVector::XMConvertHalfToFloat;
using Rgba = std::array<uint16_t, 4>;
using Mv = std::array<uint16_t, 2>;
constexpr auto READ = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
constexpr auto UAV = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

float ReferenceIntegral(const layout::FoveatedAxis& axis, float a, float b) {
  constexpr uint32_t STEPS = 8192;
  const double step = static_cast<double>(b - a) / STEPS;
  double area = 0.0;
  for (uint32_t n = 0; n < STEPS; ++n) {
    const double p = a + (n + 0.5) * step;
    const double t = std::clamp((std::abs(p - axis.focus) - axis.core_half) / axis.shoulder, 0.0, 1.0);
    area += (1.0 - (1.0 - axis.outer_density) * t) * step;
  }
  return static_cast<float>(area);
}

void CheckLayout() {
  for (const auto& axis : {layout::MakeAxis(0.5f, 0.16f, 0.13f, 1.0f),
                           layout::MakeAxis(0.33f, 0.16f, 0.13f, 0.42f),
                           layout::MakeAxis(0.73f, 0.08f, 0.12f, 0.28f, 0.2f, 0.87f)}) {
    const auto weight = ReferenceIntegral(axis, axis.support_begin, axis.support_end);
    float previous = -2.0f;
    for (uint32_t i = 0; i <= 160; ++i) {
      const float work = static_cast<float>(i) / 128.0f - 0.125f;
      const float source = layout::MapToSource(work, axis);
      const float mapped = layout::MapToWork(source, axis);
      const float expected = ReferenceIntegral(axis, axis.support_begin, source) / weight;
      Check(source > previous && std::abs(mapped - work) < 1e-6f && std::abs(mapped - expected) < 2e-6f,
            "independent integral and inverse, including extrapolated history");
      previous = source;
    }
  }
}

template<class Pixel>
auto Upload(Gpu& gpu, const ComPtr<ID3D12Resource>& texture, const std::vector<Pixel>& pixels) {
  auto transfer = gpu.CreateTextureTransfer(texture.Get());
  gpu.Transition(texture.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
  gpu.UploadTexture(texture.Get(), transfer, reinterpret_cast<const uint8_t*>(pixels.data()),
      pixels.size() * sizeof(Pixel), transfer.row_bytes);
  gpu.Transition(texture.Get(), D3D12_RESOURCE_STATE_COPY_DEST, READ);
  return transfer;
}

template<class Pixel>
Pixel ReadPixel(const std::vector<uint8_t>& bytes, size_t i) {
  Pixel value{};
  std::memcpy(&value, bytes.data() + i * sizeof(Pixel), sizeof(Pixel));
  return value;
}

void CheckGpu(Gpu& gpu, Pipeline& pipe, const Constants& c) {
  constexpr UINT width = 47, height = 35;
  constexpr UINT guide_width = 31, guide_height = 21;
  constexpr DXGI_FORMAT RGBA = DXGI_FORMAT_R16G16B16A16_FLOAT;
  auto color = gpu.Texture(width, height, RGBA);
  auto depth = gpu.Texture(guide_width, guide_height, DXGI_FORMAT_R32_FLOAT);
  auto motion = gpu.Texture(guide_width, guide_height, DXGI_FORMAT_R16G16_FLOAT);
  std::vector<Rgba> colors(width * height);
  for (UINT y = 0; y < height; ++y) {
    for (UINT x = 0; x < width; ++x) {
      const bool outside = x < c.color_view[0] || x >= c.color_view[0] + c.color_view[2]
          || y < c.color_view[1] || y >= c.color_view[1] + c.color_view[3];
      const float value = (outside ? 1.f : ((x + y) % 2 == 0 ? 0.09f : 0.65f));
      colors[y * width + x] = {XMConvertFloatToHalf(value), XMConvertFloatToHalf(x == 21 ? 0.65f : 0.15f),
                              XMConvertFloatToHalf(0.4f), XMConvertFloatToHalf(0.3f + 0.4f * y / height)};
    }
  }
  std::vector<float> z(guide_width * guide_height);
  for (UINT y = 0; y < guide_height; ++y) {
    for (UINT x = 0; x < guide_width; ++x) {
      z[y * guide_width + x] = (x >= guide_width / 2 ? 0.65f : 0.25f);
    }
  }
  const std::array<float, 2> motion_pixels{-3.0f, 1.5f};
  const bool static_motion = c.temporal_jitter_delta[0] != 0.0f || c.temporal_jitter_delta[1] != 0.0f;
  const Mv values{XMConvertFloatToHalf(static_motion ? 0.0f : motion_pixels[0]),
                  XMConvertFloatToHalf(static_motion ? 0.0f : motion_pixels[1])};
  const std::vector<Mv> vectors(guide_width * guide_height, values);
  const auto color_upload = Upload(gpu, color, colors);
  const auto depth_upload = Upload(gpu, depth, z);
  const auto motion_upload = Upload(gpu, motion, vectors);

  const auto work_width = c.work_size[0], work_height = c.work_size[1];
  auto packed_color = MakeUav(gpu, work_width, work_height, RGBA);
  auto packed_depth = MakeUav(gpu, work_width, work_height, DXGI_FORMAT_R32_FLOAT);
  auto packed_motion = MakeUav(gpu, work_width, work_height, DXGI_FORMAT_R16G16_FLOAT);
  auto result = MakeUav(gpu, c.color_view[2], c.color_view[3], RGBA);
  Binding write{.inputs = {color, depth, motion}, .outputs = {packed_color, packed_depth, packed_motion}};
  write.Create(gpu);
  Binding restore{.inputs = {color, nullptr, nullptr, packed_color, packed_color}, .outputs = {result}};
  restore.Create(gpu);

  pipe.Dispatch(gpu, write, c, false);
  gpu.Transition(packed_color.Get(), UAV, READ);
  pipe.Dispatch(gpu, restore, c, true);
  const auto depth_copy = gpu.CreateTextureTransfer(packed_depth.Get());
  const auto motion_copy = gpu.CreateTextureTransfer(packed_motion.Get());
  const auto result_copy = gpu.CreateTextureTransfer(result.Get());
  const auto proxy_copy = gpu.CreateTextureTransfer(packed_color.Get());
  for (const auto& resource : {packed_depth, packed_motion, result}) {
    gpu.Transition(resource.Get(), UAV, D3D12_RESOURCE_STATE_COPY_SOURCE);
  }
  gpu.Transition(packed_color.Get(), READ, D3D12_RESOURCE_STATE_COPY_SOURCE);
  gpu.RecordTextureReadback(packed_depth.Get(), depth_copy);
  gpu.RecordTextureReadback(packed_motion.Get(), motion_copy);
  gpu.RecordTextureReadback(result.Get(), result_copy);
  gpu.RecordTextureReadback(packed_color.Get(), proxy_copy);
  gpu.Submit();
  Check(gpu.fence->GetCompletedValue() == gpu.serial && SUCCEEDED(gpu.device->GetDeviceRemovedReason()),
        "foveated geometry completion");
  const auto depth_bytes = gpu.ReadTexture(depth_copy);
  const auto motion_bytes = gpu.ReadTexture(motion_copy);
  const auto result_bytes = gpu.ReadTexture(result_copy);
  const auto proxy_bytes = gpu.ReadTexture(proxy_copy);
  uint32_t outside_history = 0;
  for (UINT y = 0; y < work_height; ++y) {
    for (UINT x = 0; x < work_width; ++x) {
      const size_t i = static_cast<size_t>(y) * work_width + x;
      const float px = (static_cast<float>(x) + 0.5f) / work_width;
      const float py = (static_cast<float>(y) + 0.5f) / work_height;
      const float u = layout::MapToSource(px, c.now_x);
      const float v = layout::MapToSource(py, c.now_y);
      const auto gx = c.depth_view[0] + std::min(static_cast<UINT>(u * c.depth_view[2]), c.depth_view[2] - 1u);
      const auto gy = c.depth_view[1] + std::min(static_cast<UINT>(v * c.depth_view[3]), c.depth_view[3] - 1u);
      Check(ReadPixel<float>(depth_bytes, i) == z[gy * guide_width + gx], "nearest source-domain depth step");
      const float previous_x = layout::MapToWork(u + XMConvertHalfToFloat(values[0]) * c.motion_to_uv[0]
          + c.temporal_jitter_delta[0], c.prev_x);
      const float previous_y = layout::MapToWork(v + XMConvertHalfToFloat(values[1]) * c.motion_to_uv[1]
          + c.temporal_jitter_delta[1], c.prev_y);
      const auto actual = ReadPixel<Mv>(motion_bytes, i);
      const float actual_px = px + XMConvertHalfToFloat(actual[0]) / work_width;
      const float actual_py = py + XMConvertHalfToFloat(actual[1]) / work_height;
      Check(std::abs(actual_px - previous_x) < 0.0003f && std::abs(actual_py - previous_y) < 0.0003f,
            "sampled current and previous positions match analytic motion endpoints");
      if (previous_x < -0.001f || previous_x > 1.001f || previous_y < -0.001f || previous_y > 1.001f) {
        Check(actual_px < 0.0f || actual_px > 1.0f || actual_py < 0.0f || actual_py > 1.0f,
              "invalid previous endpoints not clamped into visible history");
        ++outside_history;
      }
      const auto proxy_color = ReadPixel<Rgba>(proxy_bytes, i);
      Check(XMConvertHalfToFloat(proxy_color[0]) < 0.84f
            && std::abs(XMConvertHalfToFloat(proxy_color[2]) - 0.66519f) < 0.0006f,
            "checker/line pack remains inside shifted color view, preserves constant channel");
    }
  }
  for (UINT y = 0; y < c.color_view[3]; ++y) {
    for (UINT x = 0; x < c.color_view[2]; ++x) {
      const auto expected = colors[(y + c.color_view[1]) * width + x + c.color_view[0]];
      Check(ReadPixel<Rgba>(result_bytes, y * c.color_view[2] + x) == expected,
            "identity edit and crop boundaries preserve exact original color and alpha");
    }
  }
  std::cout << "PASS warp round_trip pixels=" << work_width * work_height
            << " out_of_bounds=" << outside_history << '\n';
}
}  // namespace

int wmain(int argc, wchar_t** argv) {
  if (argc != 2) return 2;
  try {
    CheckLayout();
    std::cout << "PASS cpu weighted_density_integral\n";
    Gpu gpu(false);
    Pipeline pipe(gpu, std::filesystem::path(argv[1]));
    const auto uniform = layout::MakeAxis(0.5f, 0.18f, 0.13f, 1.0f);
    Constants c{
        .color_view = {3, 4, 41, 27},
        .depth_view = {1, 2, 29, 17},
        .motion_view = {2, 1, 27, 19},
        .work_size = {41, 27},
        .motion_to_uv = {1.0f / 41.0f, 1.0f / 27.0f},
        .now_x = uniform, .now_y = uniform, .prev_x = uniform, .prev_y = uniform,
    };
    CheckGpu(gpu, pipe, c);
    c.work_size = {25, 17};
    c.now_x = layout::MakeAxis(0.37f, 0.17f, 0.15f, 0.35f);
    c.now_y = layout::MakeAxis(0.63f, 0.12f, 0.2f, 0.43f);
    c.prev_x = c.now_x;
    c.prev_y = c.now_y;
    CheckGpu(gpu, pipe, c);
    c.temporal_jitter_delta = {0.7f / 41.0f, -0.5f / 27.0f};
    CheckGpu(gpu, pipe, c);
    c.temporal_jitter_delta = {-0.7f / 41.0f, 0.5f / 27.0f};
    CheckGpu(gpu, pipe, c);
    c.now_x = layout::MakeAxis(0.42f, 0.16f, 0.1f, 0.5f, 0.1f, 0.79f);
    c.prev_x = layout::MakeAxis(0.36f, 0.16f, 0.1f, 0.5f, 0.04f, 0.73f);
    c.feather_uv = {0.05f, 0.f};
    CheckGpu(gpu, pipe, c);
    return 0;
  } catch (const std::exception& e) {
    std::cerr << "FAIL " << e.what() << '\n';
    return 1;
  }
}