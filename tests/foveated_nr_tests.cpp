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

void CheckGlobalScaleComposition() {
  const auto uniform = layout::MakeAxis(.5f, .2f, .1f, 1.f);
  const auto full_layout = layout::MakeAxis(.56f, .15f, .11f, .49f);
  const auto crop_layout = layout::MakeAxis(.56f, .15f, .11f, 1.f, .21f, .91f);
  constexpr std::array<uint32_t, 3> global_widths{1715, 1280, 842};
  for (const auto width : global_widths) {
    const auto nonuniform = layout::CompactExtent(width, full_layout);
    const auto crop = layout::CompactExtent(width, crop_layout);
    Check(layout::CompactExtent(width, uniform) == width, "neutral layout preserves the selected global work grid");
    Check(nonuniform < width && crop < width, "both active layouts reduce the already selected grid");
    Check(std::abs(static_cast<float>(nonuniform) / width - full_layout.weighted_extent) < 1.f / width
          && std::abs(static_cast<float>(crop) / width - .7f) < 1.f / width,
          "retains center density across fixed sizes and adaptive tiers, to integer rounding");
  }
  Check(layout::CompactExtent(0, full_layout) == 0, "space layout must not create work without an active global grid");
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

float EncodeSdr(float value) {
  return value < .0031308f ? 12.92f * value : 1.055f * std::pow(value, 1.f / 2.4f) - .055f;
}

float DecodeSdr(float value) {
  return value < .04045f ? value / 12.92f : std::pow((value + .055f) / 1.055f, 2.4f);
}

float SampleBlue(const std::vector<Rgba>& image, UINT width, UINT height, float u, float v) {
  const auto x = std::clamp(u * width - .5f, 0.f, static_cast<float>(width - 1));
  const auto y = std::clamp(v * height - .5f, 0.f, static_cast<float>(height - 1));
  const auto x0 = static_cast<UINT>(x), y0 = static_cast<UINT>(y);
  const auto x1 = std::min(x0 + 1, width - 1), y1 = std::min(y0 + 1, height - 1);
  const auto at = [&](auto sx, auto sy) { return XMConvertHalfToFloat(image[sy * width + sx][2]); };
  return std::lerp(std::lerp(at(x0, y0), at(x1, y0), x - x0),
      std::lerp(at(x0, y1), at(x1, y1), x - x0), y - y0);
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
  const bool static_motion = c.temporal_jitter_delta[0] != 0.0f || c.temporal_jitter_delta[1] != 0.0f;
  std::vector<Mv> vectors(guide_width * guide_height);
  if (!static_motion) {
    for (UINT y = 0; y < guide_height; ++y) {
      for (UINT x = 0; x < guide_width; ++x) {
        vectors[y * guide_width + x] = {XMConvertFloatToHalf(.25f * x - 3.5f),
                                        XMConvertFloatToHalf(2.25f - .25f * y)};
      }
    }
  }
  const auto color_upload = Upload(gpu, color, colors);
  const auto depth_upload = Upload(gpu, depth, z);
  const auto motion_upload = Upload(gpu, motion, vectors);

  const auto work_width = c.work_size[0], work_height = c.work_size[1];
  auto packed_color = MakeUav(gpu, work_width, work_height, RGBA);
  auto packed_depth = MakeUav(gpu, work_width, work_height, DXGI_FORMAT_R32_FLOAT);
  auto packed_motion = MakeUav(gpu, work_width, work_height, DXGI_FORMAT_R16G16_FLOAT);
  auto result = MakeUav(gpu, c.color_view[2], c.color_view[3], RGBA);
  auto edited_result = MakeUav(gpu, c.color_view[2], c.color_view[3], RGBA);
  auto mock_neural = gpu.Texture(work_width, work_height, RGBA);
  std::vector<Rgba> mock_edit(work_width * work_height);
  for (UINT y = 0; y < work_height; ++y) {
    for (UINT x = 0; x < work_width; ++x) {
      const float value = .48f + .17f * (x + .5f) / work_width - .13f * (y + .5f) / work_height;
      mock_edit[y * work_width + x] = {0, 0, XMConvertFloatToHalf(EncodeSdr(value)), 0};
    }
  }
  const auto mock_neural_upload = Upload(gpu, mock_neural, mock_edit);
  Binding write{.inputs = {color, depth, motion}, .outputs = {packed_color, packed_depth, packed_motion}};
  write.Create(gpu);
  Binding restore{.inputs = {color, nullptr, nullptr, packed_color, packed_color}, .outputs = {result}};
  restore.Create(gpu);
  Binding apply{.inputs = {color, nullptr, nullptr, packed_color, mock_neural}, .outputs = {edited_result}};
  apply.Create(gpu);

  pipe.Dispatch(gpu, write, c, false);
  gpu.Transition(packed_color.Get(), UAV, READ);
  pipe.Dispatch(gpu, restore, c, true);
  pipe.Dispatch(gpu, apply, c, true);
  const auto depth_copy = gpu.CreateTextureTransfer(packed_depth.Get());
  const auto motion_copy = gpu.CreateTextureTransfer(packed_motion.Get());
  const auto result_copy = gpu.CreateTextureTransfer(result.Get());
  const auto proxy_copy = gpu.CreateTextureTransfer(packed_color.Get());
  const auto edited_copy = gpu.CreateTextureTransfer(edited_result.Get());
  for (const auto& resource : {packed_depth, packed_motion, result, edited_result}) {
    gpu.Transition(resource.Get(), UAV, D3D12_RESOURCE_STATE_COPY_SOURCE);
  }
  gpu.Transition(packed_color.Get(), READ, D3D12_RESOURCE_STATE_COPY_SOURCE);
  gpu.RecordTextureReadback(packed_depth.Get(), depth_copy);
  gpu.RecordTextureReadback(packed_motion.Get(), motion_copy);
  gpu.RecordTextureReadback(result.Get(), result_copy);
  gpu.RecordTextureReadback(packed_color.Get(), proxy_copy);
  gpu.RecordTextureReadback(edited_result.Get(), edited_copy);
  gpu.Submit();
  Check(gpu.fence->GetCompletedValue() == gpu.serial && SUCCEEDED(gpu.device->GetDeviceRemovedReason()),
        "foveated geometry completion");
  const auto depth_bytes = gpu.ReadTexture(depth_copy);
  const auto motion_bytes = gpu.ReadTexture(motion_copy);
  const auto result_bytes = gpu.ReadTexture(result_copy);
  const auto proxy_bytes = gpu.ReadTexture(proxy_copy);
  const auto edited_bytes = gpu.ReadTexture(edited_copy);
  uint32_t outside_history = 0, distinguishes_guide_views = 0;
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
      const auto mx = c.motion_view[0] + std::min(static_cast<UINT>(u * c.motion_view[2]), c.motion_view[2] - 1u);
      const auto my = c.motion_view[1] + std::min(static_cast<UINT>(v * c.motion_view[3]), c.motion_view[3] - 1u);
      const auto values = vectors[my * guide_width + mx];
      const float previous_x = layout::MapToWork(u + XMConvertHalfToFloat(values[0]) * c.motion_to_uv[0]
          + c.temporal_jitter_delta[0], c.prev_x);
      const float previous_y = layout::MapToWork(v + XMConvertHalfToFloat(values[1]) * c.motion_to_uv[1]
          + c.temporal_jitter_delta[1], c.prev_y);
      const auto actual = ReadPixel<Mv>(motion_bytes, i);
      const float actual_px = px + XMConvertHalfToFloat(actual[0]) / work_width;
      const float actual_py = py + XMConvertHalfToFloat(actual[1]) / work_height;
      Check(std::abs(actual_px - previous_x) < 0.0003f && std::abs(actual_py - previous_y) < 0.0003f,
            "sampled current and previous positions match analytic motion endpoints");
      const auto wrong = vectors[gy * guide_width + gx];
      const float wrong_x = layout::MapToWork(u + XMConvertHalfToFloat(wrong[0]) * c.motion_to_uv[0]
          + c.temporal_jitter_delta[0], c.prev_x);
      const float wrong_y = layout::MapToWork(v + XMConvertHalfToFloat(wrong[1]) * c.motion_to_uv[1]
          + c.temporal_jitter_delta[1], c.prev_y);
      distinguishes_guide_views += std::abs(actual_px - wrong_x) >= .0003f || std::abs(actual_py - wrong_y) >= .0003f;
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
  size_t edited_pixels = 0, feather_pixels = 0;
  const auto CpuFeather = [](float distance, float band) {
    if (band == 0.f) return 1.f;
    const auto p = std::clamp(distance / band, 0.f, 1.f);
    return p * p * (3.f - 2.f * p);
  };
  for (UINT y = 0; y < c.color_view[3]; ++y) {
    for (UINT x = 0; x < c.color_view[2]; ++x) {
      const auto expected = colors[(y + c.color_view[1]) * width + x + c.color_view[0]];
      const size_t index = y * c.color_view[2] + x;
      Check(ReadPixel<Rgba>(result_bytes, index) == expected,
            "identity edit and crop boundaries preserve exact original color and alpha");
      const Rgba edited = ReadPixel<Rgba>(edited_bytes, index);
      const float u = (x + .5f) / c.color_view[2], v = (y + .5f) / c.color_view[3];
      const float xd = std::min(u - c.now_x.support_begin, c.now_x.support_end - u);
      const float yd = std::min(v - c.now_y.support_begin, c.now_y.support_end - v);
      if (xd < 0.f || yd < 0.f) {
        Check(edited == expected, "non-identity edit leaves pixels outside support bit-exact");
        continue;
      }
      const float weight = CpuFeather(xd, c.feather_uv[0]) * CpuFeather(yd, c.feather_uv[1]);
      const float wu = ReferenceIntegral(c.now_x, c.now_x.support_begin, u) / c.now_x.weighted_extent;
      const float wv = ReferenceIntegral(c.now_y, c.now_y.support_begin, v) / c.now_y.weighted_extent;
      const float model = DecodeSdr(SampleBlue(mock_edit, work_width, work_height, wu, wv));
      const float base = XMConvertHalfToFloat(expected[2]);
      const float encoded_base = XMConvertHalfToFloat(XMConvertFloatToHalf(EncodeSdr(base)));
      const float predicted = base * std::lerp(1.f, model / DecodeSdr(encoded_base), weight);
      Check(std::abs(XMConvertHalfToFloat(edited[2]) - predicted) < .0011f && edited[3] == expected[3],
            "visible non-identity edit independently checks inverse sampling, feather and original alpha");
      edited_pixels += std::abs(predicted - base) > .007f;
      feather_pixels += weight > .01f && weight < .99f;
    }
  }
  Check(edited_pixels > width && (c.feather_uv[0] == 0.f || feather_pixels > 0), "non-trivial edit and feather are exercised");
  Check(static_motion || distinguishes_guide_views > work_width * work_height / 2,
        "negative control rejects substituting the depth view for the motion view");
  std::cout << "PASS warp round_trip pixels=" << work_width * work_height
            << " out_of_bounds=" << outside_history << " visible_edit=" << edited_pixels
            << " feather_pixels=" << feather_pixels << " wrong_motion_view_rejected=" << distinguishes_guide_views << '\n';
}

void CheckOverlay(Gpu& gpu, Pipeline& pipeline) {
  constexpr UINT width = 19, height = 15;
  constexpr UINT work_width = 7, work_height = 5;
  constexpr DXGI_FORMAT RGBA = DXGI_FORMAT_R16G16B16A16_FLOAT;
  const auto rgba = [](float value, float alpha) {
    const auto half = XMConvertFloatToHalf(value);
    return Rgba{half, half, half, XMConvertFloatToHalf(alpha)};
  };
  auto color = gpu.Texture(width, height, RGBA), base = gpu.Texture(width, height, RGBA);
  auto proxy = gpu.Texture(work_width, work_height, RGBA), neural = gpu.Texture(work_width, work_height, RGBA);
  auto target = MakeUav(gpu, width, height, RGBA);
  const auto original = rgba(.25f, .62f), underlay = rgba(.425f, .13f), sentinel = rgba(-1.f, -1.f);
  const auto original_transfer = Upload(gpu, color, std::vector<Rgba>(width * height, original));
  const auto lower_transfer = Upload(gpu, base, std::vector<Rgba>(width * height, underlay));
  const auto proxy_transfer = Upload(gpu, proxy, std::vector<Rgba>(work_width * work_height, rgba(EncodeSdr(.25f), 1.f)));
  const auto neural_transfer = Upload(gpu, neural, std::vector<Rgba>(work_width * work_height, rgba(EncodeSdr(.65f), 1.f)));
  auto result = gpu.CreateTextureTransfer(target.Get());
  const std::vector<Rgba> untouched(width * height, sentinel);
  gpu.Transition(target.Get(), UAV, D3D12_RESOURCE_STATE_COPY_DEST);
  gpu.UploadTexture(target.Get(), result, reinterpret_cast<const uint8_t*>(untouched.data()), untouched.size() * sizeof(Rgba), result.row_bytes);
  gpu.Transition(target.Get(), D3D12_RESOURCE_STATE_COPY_DEST, UAV);
  const auto x = layout::MakeAxis(.5f, .2f, .1f, 1.f, .10f, .90f), y = layout::MakeAxis(.5f, .2f, .1f, 1.f, .10f, .90f);
  const Constants c{.color_view = {0, 0, width, height}, .work_size = {work_width, work_height},
      .feather_uv = {2.f / width, 2.f / height}, .now_x = x, .now_y = y, .prev_x = x, .prev_y = y, .resolve_box = {3, 3, 12, 9}};
  Binding patch{.inputs = {color, nullptr, nullptr, proxy, neural, base}, .outputs = {target}};
  patch.Create(gpu);
  pipeline.Dispatch(gpu, patch, c, true);
  gpu.Transition(target.Get(), UAV, D3D12_RESOURCE_STATE_COPY_SOURCE);
  gpu.RecordTextureReadback(target.Get(), result);
  gpu.Submit();
  const auto actual = gpu.ReadTexture(result);
  for (UINT row = 0; row < height; ++row) {
    for (UINT col = 0; col < width; ++col) {
      const auto p = ReadPixel<Rgba>(actual, row * width + col);
      if (col < 3 || col >= 15 || row < 3 || row >= 12) {
        Check(p == sentinel, "ROI halo is never written into its neighboring pixels");
        continue;
      }
      const auto weight = [](uint32_t edge) {
        const float t = std::min(1.f, (.5f + edge) / 2.f);
        return t * t * (3.f - 2.f * t);
      };
      const float w = weight(std::min(col - 3, 14 - col)) * weight(std::min(row - 3, 11 - row));
      const float expected = std::lerp(XMConvertHalfToFloat(underlay[0]), .65f, w);
      Check(p[3] == original[3] && std::abs(XMConvertHalfToFloat(p[0]) - expected) < .0012f,
            "ROI blends two edits derived from original RGB, preserving alpha rather than multiplying the low edit");
    }
  }
  std::cout << "PASS warp ROI low-layer blend and halo write extent\n";
}
}  // namespace

int wmain(int argc, wchar_t** argv) {
  if (argc != 2) return 2;
  try {
    CheckLayout();
    CheckGlobalScaleComposition();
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
    CheckOverlay(gpu, pipe);
    return 0;
  } catch (const std::exception& e) {
    std::cerr << "FAIL " << e.what() << '\n';
    return 1;
  }
}
