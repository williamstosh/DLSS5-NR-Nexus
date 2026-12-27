/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <cstdio>

#include "../../bridge_params.hpp"
#include "../../sr/video.hpp"
#include "../../temporal/native_dlaa_present_dx12.hpp"
#include "parity_receipt.hpp"

namespace {
namespace addon = renodx::addons::dlss5;
namespace dlss = addon::native_dlaa;
namespace video = addon::sr::video;

static_assert(video::SelectPresentSr(true, true, false));
static_assert(!video::SelectPresentSr(false, true, false));
static_assert(!video::SelectPresentSr(true, false, false));
static_assert(!video::SelectPresentSr(true, true, true));
static_assert(video::CanUpscale(1152, 648, 1920, 1080));
static_assert(!video::CanUpscale(1152, 648, 1152, 648));
static_assert(!video::CanUpscale(1152, 648, 1920, 640));
static_assert(!video::CanUpscale(0, 648, 1920, 1080));
static_assert(video::CanPresentSr(1152, 648, 1920, 1080, false));
static_assert(video::CanPresentSr(1152, 648, 1152, 648, true));
static_assert(!video::CanPresentSr(1152, 648, 1152, 648, false));
static_assert(!video::CanPresentSr(1152, 648, 1152, 1080, true));
static_assert(!video::CanPresentSr(1152, 648, 1024, 576, true));
static_assert(!video::CanPresentSr(0, 648, 0, 648, true));
static_assert(!video::CanPresentSr(0, 0, 1920, 1080, true));

int Read(const NVSDK_NGX_Parameter* parameters, const char* key) {
  int value = -1;
  return NVSDK_NGX_SUCCEED(parameters->Get(key, &value)) ? value : -1;
}

unsigned int probes = 0;
NVSDK_NGX_Result NVSDK_CONV ResizedScratch(NVSDK_NGX_Feature feature, const NVSDK_NGX_Parameter* parameters, size_t* bytes) {
  const auto flags = Read(parameters, NVSDK_NGX_Parameter_DLSS_Feature_Create_Flags);
  if (feature != NVSDK_NGX_Feature_SuperSampling || Read(parameters, NVSDK_NGX_Parameter_OutWidth) != 1600
      || Read(parameters, NVSDK_NGX_Parameter_OutHeight) != 900
      || Read(parameters, NVSDK_NGX_Parameter_PerfQualityValue) != NVSDK_NGX_PerfQuality_Value_MaxQuality
      || flags != (NVSDK_NGX_DLSS_Feature_Flags_MVLowRes | NVSDK_NGX_DLSS_Feature_Flags_DepthInverted)) {
    return NVSDK_NGX_Result_FAIL_InvalidParameter;
  }
  *bytes = 0;
  return NVSDK_NGX_Result_Success;
}

NVSDK_NGX_Result NVSDK_CONV Evaluate(ID3D12GraphicsCommandList*, const NVSDK_NGX_Handle*,
                                    const NVSDK_NGX_Parameter* parameters, PFN_NVSDK_NGX_ProgressCallback) {
  const auto matches = [&](const char* key, float expected) {
    float value = 0.f;
    return NVSDK_NGX_SUCCEED(parameters->Get(key, &value)) && value == expected;
  };
  return matches(NVSDK_NGX_Parameter_MV_Scale_X, 1152.f) && matches(NVSDK_NGX_Parameter_MV_Scale_Y, 648.f)
      && matches(NVSDK_NGX_Parameter_Jitter_Offset_X, 0.f) && matches(NVSDK_NGX_Parameter_Jitter_Offset_Y, 0.f)
      && matches(NVSDK_NGX_Parameter_Sharpness, 0.f) && Read(parameters, NVSDK_NGX_Parameter_Reset) == 1
      && Read(parameters, NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width) == 1152
      && Read(parameters, NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height) == 648
      ? NVSDK_NGX_Result_Success : NVSDK_NGX_Result_FAIL_InvalidParameter;
}

NVSDK_NGX_Result NVSDK_CONV Scratch(NVSDK_NGX_Feature feature, const NVSDK_NGX_Parameter* parameters, size_t* bytes) {
  const bool upscale = ++probes == 1;
  if (feature != NVSDK_NGX_Feature_SuperSampling || Read(parameters, NVSDK_NGX_Parameter_Width) != 1152
      || Read(parameters, NVSDK_NGX_Parameter_Height) != 648
      || Read(parameters, NVSDK_NGX_Parameter_OutWidth) != (upscale ? 1920 : 1152)
      || Read(parameters, NVSDK_NGX_Parameter_OutHeight) != (upscale ? 1080 : 648)
      || Read(parameters, NVSDK_NGX_Parameter_PerfQualityValue)
          != (upscale ? NVSDK_NGX_PerfQuality_Value_Balanced : NVSDK_NGX_PerfQuality_Value_DLAA)
      || Read(parameters, upscale ? NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Balanced
                                 : NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_DLAA) != (upscale ? 11 : 13)) {
    return NVSDK_NGX_Result_FAIL_InvalidParameter;
  }
  *bytes = 0;
  return NVSDK_NGX_Result_Success;
}
}  // namespace

int main() {
  dlss::RuntimeDx12 runtime{.api = {.allocate = addon::bridge::AllocateOwnedParameters,
      .destroy_parameters = addon::bridge::DestroyOwnedParameters, .scratch_size = Scratch}};
  dlss::ContextDx12* context = nullptr;
  constexpr addon::sr::Settings recommended{.enabled = true, .preset = addon::sr::RECOMMENDED_PRESET};
  constexpr auto carrier = addon::sr::ResolveSettings(recommended, addon::sr::GameMode::UNKNOWN, {1152, 648}, {1920, 1080});
  dlss::ConfigurationDx12 config{.width = 1152, .height = 648, .hdr = false, .motion_low_resolution = true,
      .auto_exposure = false, .upscale = dlss::PresentDx12::OutputTarget(1152, 648, 1920, 1080, carrier.preset)};
  if (dlss::ContextDx12::Create(&runtime, config, &context).result != dlss::Result::READY || !context
      || context->configuration != config || runtime.outputs != 1) return 1;
  // A resize can prepare the new feature while the old output is retiring.
  // The two parameter maps must remain independent on their shared runtime.
  auto resized = config;
  resized.upscale = {1600, 900, 11};
  dlss::ContextDx12* next = nullptr;
  runtime.api.scratch_size = ResizedScratch;
  runtime.api.evaluate = Evaluate;
  if (dlss::ContextDx12::Create(&runtime, resized, &next).result != dlss::Result::READY || !next
      || runtime.outputs != 2 || context->runtime != next->runtime || context->parameters == next->parameters
      || Read(context->parameters, NVSDK_NGX_Parameter_OutWidth) != 1920) return 7;
  if (!dlss::ContextDx12::Destroy(&context).RetirementComplete() || context || runtime.outputs != 1) return 2;
  if (NVSDK_NGX_FAILED(next->EvaluateFeature({.motion_scale_x = 1152.f, .motion_scale_y = 648.f}, 1152, 648, true))
      || !dlss::ContextDx12::Destroy(&next).RetirementComplete() || next || runtime.outputs) return 8;
  runtime.api.scratch_size = Scratch;
  std::puts("PASS case=carrier-present-sr-resize evidence=MOCK contexts=2 quality=2 jitter=0 sharpness=0 retired=2");
  for (const dlss::UpscaleDx12 invalid : {dlss::UpscaleDx12{1152, 648}, {1152, 1080}, {1920, 0}, {1920, 1080, 8},
                                          {0, 0, 8}, {1920, 1080, 100}, {0, 0, 100}}) {
    config.upscale = invalid;
    if (dlss::ContextDx12::Create(&runtime, config, &context).result != dlss::Result::INVALID_INPUT
        || context || probes != 1 || runtime.outputs) return 3;
  }
  config.upscale = dlss::PresentDx12::OutputTarget(1152, 648, 1152, 648, 13);
  if (dlss::ContextDx12::Create(&runtime, config, &context).result != dlss::Result::READY || !context) return 4;
  if (!dlss::ContextDx12::Destroy(&context).RetirementComplete() || runtime.outputs || probes != 2) return 5;
  const video::CarrierFrame base{1, 2, 3, 4};
  video::Observation sample{.state = video::State::ACTIVE, .input_width = 1152, .input_height = 648,
      .output_width = 1920, .output_height = 1080, .accepted = 4, .carrier = base, .accepted_ns = 500};
  if (!sample.CurrentCarrier(base, 500, 100) || !sample.CurrentCarrier({1, 2, 3, 5}, 505, 100)
      || sample.CurrentCarrier({9, 2, 3, 4}, 500, 100) || sample.CurrentCarrier({1, 9, 3, 4}, 500, 100)
      || sample.CurrentCarrier({1, 2, 9, 4}, 500, 100) || sample.CurrentCarrier({1, 2, 3, 2}, 500, 100)
      || sample.CurrentCarrier(base, 601, 100) || sample.CurrentCarrier({}, 500, 100)) return 10;
  sample.output_height = sample.input_height;
  if (sample.CurrentCarrier(base, 500, 100)) return 11;
  sample.output_width = sample.input_width;
  if (!sample.CurrentCarrier(base, 500, 100)) return 14;
  sample.input_width = 0;
  if (sample.CurrentCarrier(base, 500, 100)) return 15;
  sample.input_width = 1152;
  sample.output_width = 1920;
  sample.output_height = 1080;
  sample.accepted_ns = 0;
  if (sample.CurrentCarrier(base, 500, 100)) return 12;
  sample.accepted_ns = 500;
  sample.state = video::State::FAILED;
  if (sample.CurrentCarrier(base, 500, 100)) return 13;
  video::present_sr.latest = {.state = video::State::ACTIVE, .accepted = 4};
  if (video::SnapshotPresentSr().accepted != 4 || video::Snapshot().state != video::State::NOT_ATTACHED
      || video::Snapshot().accepted || video::Requested()) return 6;
  std::puts("NR_RELEASE_PARITY carrier-present-sr admission carrier=required sizes=upscale_or_native unknown=refused vsr=exclusive");
  std::printf("NR_RELEASE_PARITY carrier-present-sr scratch input=1152x648 upscale=1920x1080 preset=11 "
              "dlaa=1:1 invalid=refused probes=%u remaining=%u\n", probes, static_cast<unsigned>(runtime.outputs));
  std::printf("NR_RELEASE_PARITY carrier-present-sr isolation present=%llu vsr=%llu\n",
              static_cast<unsigned long long>(video::SnapshotPresentSr().accepted),
              static_cast<unsigned long long>(video::Snapshot().accepted));
  nr::test::cross_api::Receipt("carrier-present-sr");
  std::puts("PASS case=carrier-present-sr evidence=MOCK scratch=1152x648->1920x1080 preset=11 dlaa=1:1");
  return 0;
}
