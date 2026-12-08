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

#include "../foveated_nr_dx12.hpp"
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
  const auto stock = layout::MakeCenterAxes();
  const auto smallest = layout::MakeCenterAxes({.center_size = layout::kMinCenterSizePercent});
  const auto max_size = layout::RangeFor(layout::kDefaultLayout, &layout::LayoutSettings::center_size).maximum;
  const auto largest = layout::MakeCenterAxes({.center_size = max_size});
  const auto old_y = layout::MakeAxis(.43f, .12f, .11f, .52f);
  const auto old_x = layout::MakeAxis(.56f, .15f, .11f, .49f);
  Check(stock[0].weighted_extent == old_x.weighted_extent && stock[1].weighted_extent == old_y.weighted_extent
            && layout::CompactExtent(2573, stock[0]) == 1799 && layout::CompactExtent(1447, stock[1]) == 996,
        "100 percent preserves the original foveated layout and work grid");
  for (size_t axis = 0; axis < stock.size(); ++axis) {
    Check(smallest[axis].weighted_extent < stock[axis].weighted_extent
            && stock[axis].weighted_extent < largest[axis].weighted_extent && largest[axis].weighted_extent < 1.f
            && largest[axis].core_half + largest[axis].shoulder <= std::min(largest[axis].focus, 1.f - largest[axis].focus) + 1.e-6f,
          "center size reallocates sampling while retaining a valid full-frame map");
    for (const auto selected : {smallest[axis], largest[axis]}) {
      Check(std::abs(layout::MapToSource(.1f, selected) - layout::MapToSource(.9f, selected)) > .5f
                && std::abs(layout::MapToSource(0.f, selected)) < 1.e-6f
                && std::abs(layout::MapToSource(1.f, selected) - 1.f) < 1.e-6f,
            "both adjustable endpoints remain monotone and cover the whole frame");
    }
  }
  const layout::LayoutSettings moved{.center_x = 30, .center_y = 62};
  const auto moved_axes = layout::MakeCenterAxes(moved);
  const auto transition_limits = layout::RangeFor(moved, &layout::LayoutSettings::transition);
  Check(transition_limits.minimum == 0u && transition_limits.maximum == 15u
            && layout::RangeFor(moved, &layout::LayoutSettings::center_size).maximum == 126u
            && layout::CompactExtent(2573, moved_axes[0]) == 1799 && layout::CompactExtent(1447, moved_axes[1]) == 996
            && std::abs(layout::MapToWork(.3f, moved_axes[0]) - layout::MapToWork(.3f, stock[0])) > .1f,
        "an off-center area uses a different mapping at the same compact size and limits its own transition");
  const layout::LayoutSettings hard{.center_x = 16, .center_y = 16, .transition = 0, .outer_density = 40};
  const auto hard_axes = layout::MakeCenterAxes(hard);
  const auto diffuse = layout::MakeCenterAxes({.outer_density = layout::kMaxOuterDensityScalePercent});
  for (size_t axis = 0; axis < stock.size(); ++axis) {
    const auto& selected = hard_axes[axis];
    Check(selected.shoulder == 0.f && selected.outer_density < stock[axis].outer_density
              && std::abs(layout::MapToSource(layout::MapToWork(.75f, selected), selected) - .75f) < 1.e-6f
              && layout::CompactExtent(1920, diffuse[axis]) == 1920,
          "zero transition retains an invertible map while the independent maximum density becomes uniform");
  }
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
void CheckSdrCodec(Gpu& gpu, const std::filesystem::path& reference_shader, UINT width, UINT height) {
  constexpr UINT X = 7, Y = 4;
  const UINT backing_w = width + 2 * X, backing_h = height + 2 * Y;
  constexpr DXGI_FORMAT FORMAT = DXGI_FORMAT_R16G16B16A16_FLOAT;
  const auto x_axis = layout::MakeAxis(.56f, .15f, .11f, .49f);
  const auto y_axis = layout::MakeAxis(.43f, .12f, .11f, .52f);
  const UINT compact_w = layout::CompactExtent((2 * width + 1) / 3, x_axis);
  const UINT compact_h = layout::CompactExtent((2 * height + 1) / 3, y_axis);
  const auto rgba = [](float color, float alpha) {
    const auto half = XMConvertFloatToHalf(color);
    return Rgba{half, half, half, XMConvertFloatToHalf(alpha)};
  };
  const auto decode = [](float t) {
    return t <= .04045f ? t / 12.92f : std::pow((t + .055f) / 1.055f, 2.4f);
  };
  std::vector<Rgba> source(width * height), padded(backing_w * backing_h, rgba(.99f, .90f));
  for (UINT y = 0; y < height; ++y) {
    for (UINT x = 0; x < width; ++x) {
      const float color = ((x + 3 * y) % 5 == 0 ? .12f : .50f) + .005f * x;
      const auto value = rgba(color, .12f + .13f * ((x + y) % 6));
      source[y * width + x] = padded[(y + Y) * backing_w + x + X] = value;
    }
  }
  Pipeline codec(gpu, reference_shader, Pipeline::Program::SdrCodec);
  auto backing = gpu.Texture(backing_w, backing_h, FORMAT);
  auto original = gpu.Texture(width, height, FORMAT);
  auto proxy = MakeUav(gpu, compact_w, compact_h, FORMAT);
  const auto backing_input = Upload(gpu, backing, padded);
  const auto original_input = Upload(gpu, original, source);
  Binding encode{.inputs = {backing}, .outputs = {proxy}};
  encode.Create(gpu);
  SdrCodecConstants state{.size = {compact_w, compact_h}, .source_size = {width, height}, .source_base = {X, Y},
      .proxy_size = {compact_w, compact_h}, .neural_size = {compact_w, compact_h}, .x = x_axis, .y = y_axis};
  codec.Dispatch(gpu, encode, state, false);
  auto packed = gpu.CreateTextureTransfer(proxy.Get());
  gpu.Transition(proxy.Get(), UAV, D3D12_RESOURCE_STATE_COPY_SOURCE);
  gpu.RecordTextureReadback(proxy.Get(), packed);
  gpu.Transition(proxy.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, READ);
  gpu.Submit();
  const auto encoded = gpu.ReadTexture(packed);
  for (UINT y = 0; y < compact_h; ++y) {
    const float top = layout::MapToSource(static_cast<float>(y) / compact_h, y_axis) * height;
    const float bottom = layout::MapToSource(static_cast<float>(y + 1) / compact_h, y_axis) * height;
    for (UINT x = 0; x < compact_w; ++x) {
      const float left = layout::MapToSource(static_cast<float>(x) / compact_w, x_axis) * width;
      const float right = layout::MapToSource(static_cast<float>(x + 1) / compact_w, x_axis) * width;
      double weighted = 0, total = 0;
      for (UINT row = 0; row < height; ++row) {
        const float overlap_h = std::max(0.f, std::min(bottom, row + 1.f) - std::max(top, static_cast<float>(row)));
        if (overlap_h <= 0.f) continue;
        for (UINT col = 0; col < width; ++col) {
          const float overlap_w = std::max(0.f, std::min(right, col + 1.f) - std::max(left, static_cast<float>(col)));
          const float area = overlap_w * overlap_h;
          weighted += area * decode(XMConvertHalfToFloat(source[row * width + col][0]));
          total += area;
        }
      }
      const auto actual = ReadPixel<Rgba>(encoded, y * compact_w + x);
      Check(std::abs(XMConvertHalfToFloat(actual[0]) - EncodeSdr(static_cast<float>(weighted / total))) < .001f
            && actual[3] == XMConvertFloatToHalf(1.f), "real SDR encode inverse-integrates FP16 source with nonzero origin");
    }
  }

  auto result = MakeUav(gpu, width, height, FORMAT);
  Binding neutral{.inputs = {nullptr, proxy, proxy, original}, .outputs = {result}};
  neutral.Create(gpu);
  state.size = {width, height};
  state.source_base = {};
  codec.Dispatch(gpu, neutral, state, true);
  auto delivered = gpu.CreateTextureTransfer(result.Get());
  gpu.Transition(result.Get(), UAV, D3D12_RESOURCE_STATE_COPY_SOURCE);
  gpu.RecordTextureReadback(result.Get(), delivered);
  gpu.Transition(result.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, UAV);
  gpu.Submit();
  const auto identity = gpu.ReadTexture(delivered);
  for (size_t i = 0; i < source.size(); ++i) {
    Check(ReadPixel<Rgba>(identity, i) == source[i], "neutral real SDR codec writes whole original exactly");
  }

  auto model = gpu.Texture(compact_w, compact_h, FORMAT);
  const auto p = rgba(.41f, 1.f);
  auto flat_proxy = gpu.Texture(compact_w, compact_h, FORMAT);
  std::vector<Rgba> edits(compact_w * compact_h);
  for (UINT y = 0; y < compact_h; ++y) {
    for (UINT x = 0; x < compact_w; ++x) {
      edits[y * compact_w + x] = rgba(.34f + .12f * ((x + 2 * y) % 4), 1.f);
    }
  }
  const auto model_input = Upload(gpu, model, edits);
  const auto flat_input = Upload(gpu, flat_proxy, std::vector<Rgba>(edits.size(), p));
  Binding visibly_edited{.inputs = {nullptr, flat_proxy, model, original}, .outputs = {result}};
  visibly_edited.Create(gpu);
  codec.Dispatch(gpu, visibly_edited, state, true);
  gpu.Transition(result.Get(), UAV, D3D12_RESOURCE_STATE_COPY_SOURCE);
  gpu.RecordTextureReadback(result.Get(), delivered);
  gpu.Submit();
  const auto rendered = gpu.ReadTexture(delivered);
  const auto expect = [&](UINT x, UINT y, bool spatial) {
    const float normal_x = (x + .5f) / width, normal_y = (y + .5f) / height;
    const float work_x = (spatial ? layout::MapToWork(normal_x, x_axis) : normal_x) * compact_w - .5f;
    const float work_y = (spatial ? layout::MapToWork(normal_y, y_axis) : normal_y) * compact_h - .5f;
    const int left = static_cast<int>(std::floor(work_x)), top = static_cast<int>(std::floor(work_y));
    const auto sample = [&](int col, int row) {
      col = std::clamp(col, 0, static_cast<int>(compact_w) - 1);
      row = std::clamp(row, 0, static_cast<int>(compact_h) - 1);
      return XMConvertHalfToFloat(edits[row * compact_w + col][0]);
    };
    const float fx = work_x - left, fy = work_y - top;
    const float n = std::lerp(std::lerp(sample(left, top), sample(left + 1, top), fx),
        std::lerp(sample(left, top + 1), sample(left + 1, top + 1), fx), fy);
    const float edited_luminance = decode(XMConvertHalfToFloat(source[y * width + x][0])) * decode(n) / decode(XMConvertHalfToFloat(p[0]));
    return EncodeSdr(std::clamp(edited_luminance, 0.f, 1.f));
  };
  size_t rejects_uniform = 0;
  for (UINT y = 0; y < height; ++y) {
    for (UINT x = 0; x < width; ++x) {
      const auto i = y * width + x;
      const auto pixel = ReadPixel<Rgba>(rendered, i);
      const float actual = XMConvertHalfToFloat(pixel[0]);
      Check(pixel[3] == source[i][3] && std::abs(actual - expect(x, y, true)) < .0015f,
            "real SDR decode maps the edit but preserves the original alpha");
      rejects_uniform += std::abs(actual - expect(x, y, false)) > .015f;
    }
  }
  Check(rejects_uniform > width * height / 4, "real SDR decode rejects accidental uniform sampling");
  std::cout << "PASS warp foveated SDR codec pixels=" << width * height << " compact=" << compact_w << 'x' << compact_h
            << " viewport=" << width << 'x' << height << " wrong_uniform_rejected=" << rejects_uniform << '\n';
}
void CheckGuideRemap(Gpu& gpu, const std::filesystem::path& reference_shader) {
  constexpr UINT W = 17, H = 13, MOTION_W = 27, MOTION_H = 19, DEPTH_W = 31, DEPTH_H = 16;
  constexpr DXGI_FORMAT D = DXGI_FORMAT_R32_FLOAT, M = DXGI_FORMAT_R16G16_FLOAT;
  const layout::GuideConstants layout_pack{
      .work_size = {W, H}, .motion_to_source_uv = {-.033f, .038f},
      .depth_view = {7, 5, 17, 8}, .motion_view = {2, 1, 19, 13},
      .depth_sample_bias_uv = {.036f, -.065f}, .motion_sample_bias_uv = {-.096f, .112f},
      .history_displacement_bias_uv = {.018f, -.021f},
      .x = layout::MakeAxis(.42f, .12f, .13f, .33f),
      .y = layout::MakeAxis(.62f, .18f, .12f, .49f)};
  std::vector<float> depth(DEPTH_W * DEPTH_H);
  std::vector<Mv> motion(MOTION_W * MOTION_H);
  for (UINT y = 0; y < DEPTH_H; ++y) {
    for (UINT x = 0; x < DEPTH_W; ++x) {
      depth[y * DEPTH_W + x] = ((x + 3 * y) % 28) / 32.f;
    }
  }
  for (UINT y = 0; y < MOTION_H; ++y) {
    for (UINT x = 0; x < MOTION_W; ++x) {
      motion[y * MOTION_W + x] = {XMConvertFloatToHalf(static_cast<int>((7 * x + 5 * y) % 11) - 5.f),
          XMConvertFloatToHalf(static_cast<int>((2 * x + 3 * y) % 9) - 4.f)};
    }
  }
  auto native_depth = gpu.Texture(DEPTH_W, DEPTH_H, D), native_motion = gpu.Texture(MOTION_W, MOTION_H, M);
  const auto depth_upload = Upload(gpu, native_depth, depth), motion_upload = Upload(gpu, native_motion, motion);
  ComPtr<ID3DBlob> shader, warnings;
  const auto guide_file = reference_shader.parent_path() / "foveated_nr_guides.cs_5_1.hlsl";
  const auto compiled = D3DCompileFromFile(guide_file.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
      "main", "cs_5_1", D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &shader, &warnings);
  if (warnings) { std::cerr << static_cast<const char*>(warnings->GetBufferPointer()) << '\n'; }
  Check(SUCCEEDED(compiled), "foveated production guide shader");
  layout::GuidePipeline pipeline;
  Check(pipeline.Ensure(gpu.device.Get(), {shader->GetBufferPointer(), shader->GetBufferSize()}, D3D12SerializeRootSignature),
        "foveated production guide pipeline");
  layout::GuideWorkset workset;
  Check(workset.EnsureTextures(gpu.device.Get(), layout_pack.work_size), "foveated guide workset textures");
  const auto* views = workset.Bind(gpu.device.Get(), native_depth.Get(), D, native_motion.Get(), M);
  Check(views != nullptr, "foveated native depth and motion views");
  workset.Record(gpu.list.Get(), pipeline, *views, layout_pack);
  Check(views == workset.Bind(gpu.device.Get(), native_depth.Get(), D, native_motion.Get(), M),
        "same live guides reuse their immutable descriptors");
  auto depth_copy = gpu.CreateTextureTransfer(workset.depth.Get()), motion_copy = gpu.CreateTextureTransfer(workset.motion.Get());
  gpu.Transition(workset.depth.Get(), READ, D3D12_RESOURCE_STATE_COPY_SOURCE);
  gpu.Transition(workset.motion.Get(), READ, D3D12_RESOURCE_STATE_COPY_SOURCE);
  gpu.RecordTextureReadback(workset.depth.Get(), depth_copy);
  gpu.RecordTextureReadback(workset.motion.Get(), motion_copy);
  gpu.Submit();
  const auto actual_depth = gpu.ReadTexture(depth_copy), actual_motion = gpu.ReadTexture(motion_copy);
  const auto sample_index = [](float u, float v, const std::array<UINT, 4>& box, UINT pitch) {
    const UINT x = box[0] + std::min(box[2] - 1, static_cast<UINT>(std::clamp(u, 0.f, 1.f) * box[2]));
    const UINT y = box[1] + std::min(box[3] - 1, static_cast<UINT>(std::clamp(v, 0.f, 1.f) * box[3]));
    return y * pitch + x;
  };
  size_t outside = 0, different_depth_raster = 0, different_motion_raster = 0, different_jitter = 0;
  for (UINT y = 0; y < H; ++y) {
    for (UINT x = 0; x < W; ++x) {
      const auto i = y * W + x;
      const float u = (x + .5f) / W, v = (y + .5f) / H;
      const float sx = layout::MapToSource(u, layout_pack.x), sy = layout::MapToSource(v, layout_pack.y);
      const float dx = sx + layout_pack.depth_sample_bias_uv[0], dy = sy + layout_pack.depth_sample_bias_uv[1];
      const float mx = sx + layout_pack.motion_sample_bias_uv[0], my = sy + layout_pack.motion_sample_bias_uv[1];
      const float depth_value = depth[sample_index(dx, dy, layout_pack.depth_view, DEPTH_W)];
      Check(ReadPixel<float>(actual_depth, i) == depth_value, "production spatial guide samples native depth in its own view/raster");
      different_depth_raster += depth_value != depth[sample_index(sx, sy, layout_pack.depth_view, DEPTH_W)];
      const auto expected = [&](float sample_x, float sample_y, bool history_bias) -> Mv {
        float hx = -2.f, hy = -2.f;
        if (sample_x >= 0.f && sample_x < 1.f && sample_y >= 0.f && sample_y < 1.f) {
          const auto mv = motion[sample_index(sample_x, sample_y, layout_pack.motion_view, MOTION_W)];
          float prior_x = sx + XMConvertHalfToFloat(mv[0]) * layout_pack.motion_to_source_uv[0];
          float prior_y = sy + XMConvertHalfToFloat(mv[1]) * layout_pack.motion_to_source_uv[1];
          if (history_bias) {
            prior_x += layout_pack.history_displacement_bias_uv[0];
            prior_y += layout_pack.history_displacement_bias_uv[1];
          }
          hx = layout::MapToWork(prior_x, layout_pack.x);
          hy = layout::MapToWork(prior_y, layout_pack.y);
        }
        return {XMConvertFloatToHalf((hx - u) * W), XMConvertFloatToHalf((hy - v) * H)};
      };
      const auto measured = ReadPixel<Mv>(actual_motion, i), oracle = expected(mx, my, true);
      for (UINT axis = 0; axis < 2; ++axis) {
        const float received = XMConvertHalfToFloat(measured[axis]), reference = XMConvertHalfToFloat(oracle[axis]);
        // Fixed rejection sentinels are farther away than real vectors and
        // receive a proportionally larger representable step in FP16.
        if (std::abs(received - reference) > std::max(.007f, std::abs(reference) * .001f)) {
          std::cerr << "guide remap mismatch at " << x << ',' << y << " axis=" << axis
                    << " got=" << received << " expected=" << reference << '\n';
          Check(false, "production spatial guide maps the endpoint in signed model-pixel units");
        }
      }
      outside += u + XMConvertHalfToFloat(measured[0]) / W < 0.f || u + XMConvertHalfToFloat(measured[0]) / W > 1.f
          || v + XMConvertHalfToFloat(measured[1]) / H < 0.f || v + XMConvertHalfToFloat(measured[1]) / H > 1.f;
      different_motion_raster += oracle != expected(sx, sy, true);
      different_jitter += oracle != expected(mx, my, false);
    }
  }
  Check(outside > 0 && different_depth_raster > W * H / 3 && different_motion_raster > W * H / 3 && different_jitter > W * H / 3,
        "production spatial guide probe rejects clamped history, same raster, or missing jitter correction");
  std::cout << "PASS warp foveated guides " << W * H << " outside=" << outside
            << " wrong_depth_raster=" << different_depth_raster << " wrong_motion_raster=" << different_motion_raster
            << " omitted_jitter_rejected=" << different_jitter << '\n';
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
    CheckSdrCodec(gpu, std::filesystem::path(argv[1]), 37, 19);
    CheckSdrCodec(gpu, std::filesystem::path(argv[1]), 64, 18);
    CheckGuideRemap(gpu, std::filesystem::path(argv[1]));
    return 0;
  } catch (const std::exception& e) {
    std::cerr << "FAIL " << e.what() << '\n';
    return 1;
  }
}
