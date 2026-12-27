/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <cstdint>
#include <cstring>
#include <initializer_list>

#include <nvsdk_ngx.h>
#include <nvsdk_ngx_defs_dlssd.h>

#include "render_size.hpp"
#include "sizing_owner.hpp"

namespace renodx::addons::dlss5::sr::native_resolution {

// The SR and Ray Reconstruction callbacks have the same signature. Do
// not intercept an entry point shared by both on this parameter map.
inline void* Callback(const NVSDK_NGX_Parameter* parameters) {
  if (!parameters) return nullptr;
  void* sr = nullptr;
  for (const char* key : {NVSDK_NGX_Parameter_DLSSOptimalSettingsCallback,
                          NVSDK_NGX_EParameter_DLSSOptimalSettingsCallback}) {
    void* address = nullptr;
    if (NVSDK_NGX_FAILED(parameters->Get(key, &address)) || !address) continue;
    if (sr && sr != address) return nullptr;
    sr = address;
  }
  void* rr = nullptr;
  if (NVSDK_NGX_SUCCEED(parameters->Get(NVSDK_NGX_Parameter_DLSSDOptimalSettingsCallback, &rr)) && sr == rr) {
    return nullptr;
  }
  return sr;
}

// NGX has no erase operation for one key. Give this synchronous callback
// the missing input without persisting it or copying the SDK's output map.
class QualityView final : public NVSDK_NGX_Parameter {
 public:
  QualityView(NVSDK_NGX_Parameter& parameters, NVSDK_NGX_PerfQuality_Value mode)
      : parameters_(parameters), mode_(mode) {}

  void Set(const char* key, unsigned long long value) override { Write(key, value); }
  void Set(const char* key, float value) override { Write(key, value); }
  void Set(const char* key, double value) override { Write(key, value); }
  void Set(const char* key, unsigned int value) override { Write(key, value); }
  void Set(const char* key, int value) override { Write(key, value); }
  void Set(const char* key, ID3D11Resource* value) override { Write(key, value); }
  void Set(const char* key, ID3D12Resource* value) override { Write(key, value); }
  void Set(const char* key, void* value) override { Write(key, value); }

  NVSDK_NGX_Result Get(const char* key, unsigned long long* out) const override { return Read(key, out); }
  NVSDK_NGX_Result Get(const char* key, float* out) const override { return Read(key, out); }
  NVSDK_NGX_Result Get(const char* key, double* out) const override { return Read(key, out); }
  NVSDK_NGX_Result Get(const char* key, unsigned int* out) const override { return Read(key, out); }
  NVSDK_NGX_Result Get(const char* key, int* out) const override { return Read(key, out); }
  NVSDK_NGX_Result Get(const char* key, ID3D11Resource** out) const override { return parameters_.Get(key, out); }
  NVSDK_NGX_Result Get(const char* key, ID3D12Resource** out) const override { return parameters_.Get(key, out); }
  NVSDK_NGX_Result Get(const char* key, void** out) const override { return parameters_.Get(key, out); }

  // The view does not own the application's capability map.
  void Reset() override {}

 private:
  static bool Quality(const char* key) {
    return key && (std::strcmp(key, NVSDK_NGX_Parameter_PerfQualityValue) == 0
                   || std::strcmp(key, NVSDK_NGX_EParameter_PerfQualityValue) == 0);
  }

  template <typename T>
  void Write(const char* key, T value) {
    if (!Quality(key)) parameters_.Set(key, value);
  }

  template <typename T>
  NVSDK_NGX_Result Read(const char* key, T* out) const {
    if (!Quality(key)) return parameters_.Get(key, out);
    if (!out) return NVSDK_NGX_Result_FAIL_InvalidParameter;
    *out = static_cast<T>(mode_);
    return NVSDK_NGX_Result_Success;
  }

  NVSDK_NGX_Parameter& parameters_;
  NVSDK_NGX_PerfQuality_Value mode_;
};

// During GetOptimalSettings, Width/Height name the display and OutWidth/
// OutHeight name the recommended input. Their roles reverse at Create.
// Keep the original capability map, including the vendor's dynamic range,
// sharpness and any driver override. The application owns its lifetime.
template <typename Query>
inline NVSDK_NGX_Result GetOptimalSettings(NVSDK_NGX_Parameter* parameters, Query real, uint64_t owner = 0) {
  if (!parameters || !enabled.load()) return real(parameters);

  RenderExtent output{};
  int mode = -1;
  const bool legacy = NVSDK_NGX_FAILED(parameters->Get(NVSDK_NGX_Parameter_Width, &output.width));
  const auto* quality = (legacy ? NVSDK_NGX_EParameter_PerfQualityValue : NVSDK_NGX_Parameter_PerfQualityValue);
  if ((legacy && NVSDK_NGX_FAILED(parameters->Get(NVSDK_NGX_EParameter_Width, &output.width)))
      || NVSDK_NGX_FAILED(parameters->Get(legacy ? NVSDK_NGX_EParameter_Height : NVSDK_NGX_Parameter_Height,
                                         &output.height))
      || !output.width || !output.height) return real(parameters);

  // A driver-defined or mixed-key game mode is not a request for a
  // default. Never synthesize a PerfQualityValue on the application map.
  const auto* alternate = legacy ? NVSDK_NGX_Parameter_PerfQualityValue : NVSDK_NGX_EParameter_PerfQualityValue;
  const bool missing = NVSDK_NGX_FAILED(parameters->Get(quality, &mode));
  if (missing && NVSDK_NGX_SUCCEED(parameters->Get(alternate, &mode))) return real(parameters);
  if (!missing && (mode < 0 || mode > NVSDK_NGX_PerfQuality_Value_DLAA)) return real(parameters);
  const auto raw_mode = static_cast<uint32_t>(mode);
  const auto selection = ResolveRatio(missing ? GameMode::UNKNOWN : GameModeFor(Source::NATIVE, raw_mode), missing);
  const auto result = [&] {
    if (!missing || !selection.native_default) return real(parameters);
    // NGX requires a valid quality even when the game asks for its
    // default. Let this SDK choose the size and bounds for that mode.
    const auto request = selection.requested != GameMode::UNKNOWN ? selection.requested : selection.profile;
    int value = -1;
    if (request <= GameMode::NATIVE_AA) {
      value = static_cast<int>(request);
    } else if (request == GameMode::UNKNOWN && selection.basis_points) {
      const auto size = TargetRenderSize(selection.basis_points, output);
      value = QualityFromDimensions(size.width, size.height, output.width, output.height);
    }
    if (value < 0) return real(parameters);
    QualityView view(*parameters, static_cast<NVSDK_NGX_PerfQuality_Value>(value));
    return real(static_cast<NVSDK_NGX_Parameter*>(&view));
  }();
  if (NVSDK_NGX_FAILED(result)) return result;
  if (missing && (!selection.native_default || NVSDK_NGX_SUCCEED(parameters->Get(quality, &mode))
                  || NVSDK_NGX_SUCCEED(parameters->Get(alternate, &mode)))) return result;
  const auto* width = (legacy ? NVSDK_NGX_EParameter_OutWidth : NVSDK_NGX_Parameter_OutWidth);
  const auto* height = (legacy ? NVSDK_NGX_EParameter_OutHeight : NVSDK_NGX_Parameter_OutHeight);
  RenderExtent original{};
  if (NVSDK_NGX_FAILED(parameters->Get(width, &original.width))
      || NVSDK_NGX_FAILED(parameters->Get(height, &original.height))
      || !original.width || !original.height || original.width > output.width || original.height > output.height) {
    return result;
  }

  // NGX_DLSS_GET_OPTIMAL_SETTINGS initializes every missing bound from
  // the recommendation. Changing it would also change the game's DRS range.
  const auto read_axis = [&](const char* key) {
    uint32_t value = 0;
    return NVSDK_NGX_SUCCEED(parameters->Get(key, &value)) ? value : 0u;
  };
  const RenderExtent minimum{read_axis(NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Min_Render_Width),
                             read_axis(NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Min_Render_Height)};
  const RenderExtent maximum{read_axis(NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Max_Render_Width),
                             read_axis(NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Max_Render_Height)};
  const auto within_bounds = [&](RenderExtent size) {
    return size.width >= minimum.width && size.height >= minimum.height
        && size.width <= maximum.width && size.height <= maximum.height;
  };
  auto returned = original;
  // A supplied default has already been resolved by this SDK. Only
  // an exact percentage may adjust it within the reported bounds.
  const auto points = !missing && selection.WantsModeDefault()
      ? NativeModeRatio(selection.requested) : selection.basis_points;
  const auto target = TargetRenderSize(points, output);
  if (target != original && minimum.width && minimum.height && maximum.width && maximum.height
      && maximum.width <= output.width && maximum.height <= output.height
      && within_bounds(original) && within_bounds(target)) {
    parameters->Set(width, target.width);
    parameters->Set(height, target.height);
    returned = target;
  }
  sizing::Complete(owner, RecordSizeQuery(Source::NATIVE, raw_mode, selection, output, original, returned, minimum, maximum));
  return result;
}

}  // namespace renodx::addons::dlss5::sr::native_resolution
