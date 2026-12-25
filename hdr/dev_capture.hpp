/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

// Included inside the same internal namespace as the DEV video pair worker.
#if defined(NR_NEXUS_DEV_CONTROL)
namespace video_capture {

struct HdrFrame {
  hdr::Status model;
  temporal_backend::HdrTargetDx12 target;
  std::optional<DXGI_COLOR_SPACE_TYPE> confirmed_external_space;
};

inline nlohmann::json HdrModel(const hdr::Status& model) {
  using hdr::State;
  const char* state = "unknown";
  switch (model.state) {
    case State::NOT_ATTACHED: state = "not_attached"; break;
    case State::PRESERVED: state = "preserved"; break;
    case State::NO_HDR_DISPLAY: state = "no_hdr_display"; break;
    case State::NATIVE: state = "native"; break;
    case State::EXTERNAL: state = "external"; break;
    case State::PREPARING: state = "preparing"; break;
    case State::ACTIVE: state = "active"; break;
    case State::FALLBACK: state = "fallback"; break;
    case State::FAILED: state = "failed"; break;
    case State::OFF: state = "off"; break;
  }
  return {{"state", state}, {"reason", model.reason}, {"backend", model.backend}, {"shader_mode", model.shader_mode},
          {"requested_output", model.requested_output}, {"output", model.output},
          {"internal_encoding", model.internal_encoding}, {"internal_format", model.internal_format}, {"output_format", model.output_format},
          {"input_encoding", model.input_encoding}, {"input_format", model.input_format}, {"input_color_space", model.input_color_space},
          {"input_sdr_transfer", model.input_sdr_transfer},
          {"present_evidence", model.ordinal_receipt ? "dxgi_ordinal" : "hresult"},
          {"peak_nits", model.peak_nits}, {"paper_white_nits", model.paper_white_nits},
          {"peak_source", static_cast<unsigned>(model.peak_source)},
          {"display_monitor", model.display.monitor}, {"display_hdr_active", model.display.hdr_active},
          {"display_peak_nits", model.display.peak_nits}, {"display_fullscreen_nits", model.display.fullscreen_nits},
          {"display_minimum_nits", model.display.minimum_nits}, {"display_sdr_white_nits", model.display.sdr_white_nits},
          {"display_advanced_profile_scope", static_cast<unsigned>(model.display.advanced_profile)},
          {"sdk_result", model.sdk_result ? nlohmann::json(model.sdk_result) : nlohmann::json(nullptr)},
          {"d3d12_hresult", model.d3d12_hresult ? nlohmann::json(model.d3d12_hresult) : nlohmann::json(nullptr)}};
}

// Run only on the worker after the exact producer fence has completed.
// Use linear Y for luminance. A peak component and an out-of-gamut count
// describe different properties and are reported separately from Y.
inline nlohmann::json MeasureHdrPlane(const void* pixels, const D3D12_SUBRESOURCE_FOOTPRINT& shape,
                                      DXGI_COLOR_SPACE_TYPE space, uint32_t reference_white, bool external_pq = false,
                                      uint32_t sdr_transfer = 0) {
  const bool rgba10 = shape.Format == DXGI_FORMAT_R10G10B10A2_UNORM;
  const bool bgra = shape.Format == DXGI_FORMAT_B8G8R8A8_UNORM || shape.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
  const bool rgba = shape.Format == DXGI_FORMAT_R8G8B8A8_UNORM || shape.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
  const bool fp16 = shape.Format == DXGI_FORMAT_R16G16B16A16_FLOAT;
  const bool pq = (rgba10 || (external_pq && (rgba || bgra || fp16))) && space == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
  const bool linear = shape.Format == DXGI_FORMAT_R16G16B16A16_FLOAT && space == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
  const bool sdr = (rgba || bgra || rgba10 || (fp16 && sdr_transfer)) && space == DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
  if ((!pq && !linear && !sdr) || !pixels || !shape.Width || !shape.Height || !reference_white
      || shape.RowPitch < uint64_t(shape.Width) * (fp16 ? 8u : 4u)) return nullptr;
  const auto sdr_nits = [&](float code) {
    code = std::clamp(code, 0.f, 1.f);
    return reference_white * (sdr_transfer == 2 ? code : sdr_transfer == 3 ? std::pow(code, 2.2f)
        : sdr_transfer == 4 ? std::pow(code, 2.4f)
        : code <= 0.04045f ? code / 12.92f : std::pow((code + 0.055f) / 1.055f, 2.4f));
  };

  std::array<float, 1024> nits{};
  if (!fp16) {
    const auto max_code = (rgba10 ? 1023u : 255u);
    for (uint32_t i = 0; i <= max_code; ++i) {
      const float code = float(i) / max_code;
      if (pq) {
        nits[i] = screenshot::internal::PqToNits(code);
      } else {
        // SDR has no absolute mastering white. Use the same sRGB EOTF and
        // explicit paper white as the conversion pass, not the panel setting.
        nits[i] = sdr_nits(code);
      }
    }
  }
  uint64_t valid = 0, near_black = 0, highlights = 0, outside_709 = 0, outside_2020 = 0;
  double total = 0;
  float minimum = (std::numeric_limits<float>::max)(), peak = -minimum, max_rgb = -minimum;
  for (uint32_t row = 0; row < shape.Height; ++row) {
    const auto* source = static_cast<const uint8_t*>(pixels) + size_t(row) * shape.RowPitch;
    for (uint32_t x = 0; x < shape.Width; ++x) {
      float r, g, b;
      if (fp16) {
        uint16_t sample[4];
        std::memcpy(sample, source + 8ull * x, sizeof(sample));
        if ((sample[0] & 0x7c00) == 0x7c00 || (sample[1] & 0x7c00) == 0x7c00 || (sample[2] & 0x7c00) == 0x7c00) continue;
        const auto decode = [&](uint16_t code) {
          const auto value = screenshot::internal::HalfToFloat(code);
          return pq ? screenshot::internal::PqToNits(value) : linear ? 80.f * value : sdr_nits(value);
        };
        r = decode(sample[0]);
        g = decode(sample[1]);
        b = decode(sample[2]);
      } else if (rgba10) {
        uint32_t sample;
        std::memcpy(&sample, source + 4ull * x, sizeof(sample));
        r = nits[sample & 1023];
        g = nits[(sample >> 10) & 1023];
        b = nits[(sample >> 20) & 1023];
      } else {
        const auto* sample = source + 4ull * x;
        r = nits[sample[bgra ? 2 : 0]];
        g = nits[sample[1]];
        b = nits[sample[bgra ? 0 : 2]];
      }
      // Both paths use the same BT.2020 component metric, including legal
      // negative scRGB values that encode colors beyond the BT.709 triangle.
      const float y = (pq ? 0.2627f * r + 0.6780f * g + 0.0593f * b : 0.2126f * r + 0.7152f * g + 0.0722f * b);
      float wide_r = r, wide_g = g, wide_b = b;
      if (pq) {
        r = 1.6604910f * wide_r - 0.5876411f * wide_g - 0.0728499f * wide_b;
        g = -0.1245505f * wide_r + 1.1328999f * wide_g - 0.0083494f * wide_b;
        b = -0.0181508f * wide_r - 0.1005789f * wide_g + 1.1187297f * wide_b;
      } else {
        wide_r = 0.6274040f * r + 0.3292820f * g + 0.0433136f * b;
        wide_g = 0.0690970f * r + 0.9195400f * g + 0.0113612f * b;
        wide_b = 0.0163916f * r + 0.0880132f * g + 0.8955950f * b;
      }
      const float brightest = (std::max)({wide_r, wide_g, wide_b});
      // Keep code-rounding noise around the primaries out of the counts.
      const float tolerance = (std::max)(0.005f, 0.005f * brightest);
      outside_709 += (std::min)({r, g, b}) < -tolerance;
      outside_2020 += (std::min)({wide_r, wide_g, wide_b}) < -tolerance;
      minimum = (std::min)(minimum, y);
      peak = (std::max)(peak, y);
      max_rgb = (std::max)(max_rgb, brightest);
      near_black += y < 0.01f;
      highlights += y > reference_white;
      total += y;
      ++valid;
    }
  }
  nlohmann::json result{{"encoding", pq ? "pq_bt2020" : linear ? "scrgb_bt709_80" : sdr_transfer == 2 ? "linear_bt709_reference"
                          : sdr_transfer == 3 ? "gamma22_bt709_reference" : sdr_transfer == 4 ? "bt1886_bt709_reference"
                          : "srgb_bt709_reference"},
                        {"reference_white_nits", reference_white}, {"valid_pixels", valid},
                        {"nonfinite_pixels", uint64_t(shape.Width) * shape.Height - valid},
                        {"below_0_01_nits", near_black}, {"above_reference", highlights},
                        {"outside_bt709", outside_709}, {"outside_bt2020", outside_2020}};
  if (valid) {
    result.update({{"min_y_nits", minimum}, {"peak_y_nits", peak}, {"mean_y_nits", total / valid},
                   {"peak_bt2020_channel_nits", max_rgb}});
  }
  return result;
}

inline nlohmann::json HdrPlaneMeasurement(const void* pixels, const D3D12_SUBRESOURCE_FOOTPRINT& shape,
                                          DXGI_COLOR_SPACE_TYPE declared_space, uint32_t reference_white,
                                          std::optional<DXGI_COLOR_SPACE_TYPE> confirmed_external_space = {},
                                          uint32_t confirmed_sdr_transfer = 0) {
  // The legacy color_space reports the application declaration (input)
  // or physical target (output). Decode using the confirmed content domain.
  const auto space = confirmed_external_space.value_or(declared_space);
  return {{"color_space", static_cast<uint32_t>(declared_space)},
          {"content_color_space", static_cast<uint32_t>(space)},
          {"content_color_space_source", confirmed_external_space ? "external_effect" : "declared"},
          {"stats", MeasureHdrPlane(pixels, shape, space, reference_white,
                                    confirmed_external_space == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020,
                                    confirmed_sdr_transfer)}};
}

}  // namespace video_capture
#endif
