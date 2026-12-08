/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#if defined(NR_NEXUS_TEST_NATIVE_NGX)
#include <bit>
#include <fstream>

#include "foveated_nr_budget_cases.hpp"

namespace foveated_nr_native_cases {
namespace host_cost {
namespace api = renodx::addons::dlss5;
namespace native = renodx::addons::dlss5::internal;

constexpr auto SDR = DXGI_FORMAT_R8G8B8A8_UNORM;
constexpr auto GUIDE = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

template <typename Pixel>
void UploadPacked(Gpu& gpu, ID3D12Resource* texture, D3D12_RESOURCE_STATES state,
                  const std::vector<Pixel>& pixels) {
  const auto desc = texture->GetDesc();
  Check(pixels.size() == desc.Width * desc.Height, "host-cost upload size");
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
  uint64_t bytes = 0;
  gpu.device->GetCopyableFootprints(&desc, 0, 1, 0, &footprint, nullptr, nullptr, &bytes);
  auto upload = gpu.Buffer(bytes, D3D12_HEAP_TYPE_UPLOAD);
  uint8_t* map = nullptr;
  Check(SUCCEEDED(upload->Map(0, nullptr, reinterpret_cast<void**>(&map))), "host-cost upload map");
  const size_t pitch = desc.Width * sizeof(Pixel);
  for (UINT y = 0; y < desc.Height; ++y) {
    std::memcpy(map + footprint.Offset + static_cast<size_t>(y) * footprint.Footprint.RowPitch,
                pixels.data() + static_cast<size_t>(y) * desc.Width, pitch);
  }
  upload->Unmap(0, nullptr);
  gpu.Transition(texture, state, COPY_IN);
  const D3D12_TEXTURE_COPY_LOCATION from{.pResource = upload.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
      .PlacedFootprint = footprint};
  const D3D12_TEXTURE_COPY_LOCATION to{.pResource = texture, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
  gpu.list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
  gpu.Transition(texture, COPY_IN, state);
  gpu.Retain(upload.Get());
}

struct ArmState {
  const char* name = nullptr;
  bool spatial = false;
  ComPtr<ID3D12Resource> output;
  api::bridge::OwnedParameters parameters;
  const NVSDK_NGX_Handle* source = nullptr;
};

struct EvaluateTiming {
  Gpu* gpu;
  const GpuMarks* marks;
  UINT first;
  native::DirectEvaluateFn real;
  uint32_t calls = 0;
  NVSDK_NGX_Result result = NVSDK_NGX_Result_FAIL_UnableToInitializeFeature;
  int64_t cpu_ns = 0;

  inline static EvaluateTiming* current = nullptr;
  static NVSDK_NGX_Result NVSDK_CONV Dispatch(ID3D12GraphicsCommandList* list, const NVSDK_NGX_Handle* handle,
                                             const NVSDK_NGX_Parameter* params,
                                             PFN_NVSDK_NGX_ProgressCallback callback) {
    auto& timing = *current;
    Check(list == timing.gpu->list.Get() && timing.calls++ == 0, "one actual vendor Evaluate inside one arm");
    timing.marks->Mark(*timing.gpu, timing.first + 1);
    const auto start = native::SteadyNowNs();
    timing.result = timing.real(list, handle, params, callback);
    timing.cpu_ns = native::SteadyNowNs() - start;
    timing.marks->Mark(*timing.gpu, timing.first + 2);
    return timing.result;
  }

  struct Scope {
    native::NrFeatureSlot& slot;
    native::DirectEvaluateFn original;
    const NVSDK_NGX_Handle* original_handle;
    Scope(native::NrFeatureSlot& slot, EvaluateTiming& timing)
        : slot(slot), original(slot.evaluate_feature), original_handle(slot.handle) {
      Check(current == nullptr && timing.real != nullptr, "saved real NGX provider");
      current = &timing;
      slot.evaluate_feature = Dispatch;
    }
    ~Scope() {
      if (slot.handle == original_handle) slot.evaluate_feature = original;
      current = nullptr;
    }
  };
};

inline Json CompareSdr(const std::vector<uint8_t>& baseline, const std::vector<uint8_t>& other, UINT width, UINT height) {
  Check(baseline.size() == static_cast<uint64_t>(width) * height * 4 && other.size() == baseline.size(),
        "host-cost readback dimensions");
  std::array<double, 2> square{};
  std::array<uint64_t, 2> count{};
  uint64_t alpha_mismatches = 0;
  for (UINT y = 0; y < height; ++y) {
    for (UINT x = 0; x < width; ++x) {
      const auto i = (static_cast<size_t>(y) * width + x) * 4;
      const auto in_center = x * 100 >= width * 41 && x * 100 < width * 71
          && y * 100 >= height * 31 && y * 100 < height * 55;
      const auto group = (in_center ? 0u : 1u);
      const double delta = (0.2126 * (other[i] - baseline[i]) + 0.7152 * (other[i + 1] - baseline[i + 1])
                            + 0.0722 * (other[i + 2] - baseline[i + 2])) / 255.;
      square[group] += delta * delta;
      ++count[group];
      alpha_mismatches += other[i + 3] != baseline[i + 3];
    }
  }
  return {{"center_rmse", std::sqrt(square[0] / count[0])}, {"periphery_rmse", std::sqrt(square[1] / count[1])},
          {"alpha_mismatched_pixels", alpha_mismatches}};
}

using LinearPixel = std::array<uint16_t, 4>;

inline Json CompareRelativeV6(const std::vector<uint8_t>& baseline, const std::vector<uint8_t>& other,
                              const std::vector<LinearPixel>& source, UINT width, UINT height) {
  Check(source.size() == static_cast<size_t>(width) * height
      && baseline.size() == source.size() * sizeof(LinearPixel) && other.size() == baseline.size(),
        "relative V6 readback dimensions");
  std::array<double, 2> square{};
  std::array<uint64_t, 2> count{};
  uint64_t alpha_mismatches = 0, baseline_edits = 0, other_edits = 0;
  for (UINT y = 0; y < height; ++y) {
    for (UINT x = 0; x < width; ++x) {
      const size_t i = static_cast<size_t>(y) * width + x;
      LinearPixel a{}, b{};
      std::memcpy(a.data(), baseline.data() + i * sizeof(LinearPixel), sizeof(a));
      std::memcpy(b.data(), other.data() + i * sizeof(LinearPixel), sizeof(b));
      double delta = 0.;
      constexpr double weights[] = {.2126, .7152, .0722};
      for (size_t channel = 0; channel < 3; ++channel) {
        const float v0 = XMConvertHalfToFloat(a[channel]), v1 = XMConvertHalfToFloat(b[channel]);
        Check(std::isfinite(v0) && std::isfinite(v1), "relative V6 delivers finite final light");
        delta += weights[channel] * (v1 - v0);
      }
      const auto center = x * 100 >= width * 41 && x * 100 < width * 71
          && y * 100 >= height * 31 && y * 100 < height * 55;
      const auto group = center ? 0u : 1u;
      square[group] += delta * delta;
      ++count[group];
      alpha_mismatches += a[3] != source[i][3] || b[3] != source[i][3];
      baseline_edits += std::memcmp(a.data(), source[i].data(), 3 * sizeof(uint16_t)) != 0;
      other_edits += std::memcmp(b.data(), source[i].data(), 3 * sizeof(uint16_t)) != 0;
    }
  }
  Check(alpha_mismatches == 0 && baseline_edits != 0 && other_edits != 0,
        "relative V6 vendor edit reaches the final output and retains native alpha");
  return {{"center_rmse", std::sqrt(square[0] / count[0])}, {"periphery_rmse", std::sqrt(square[1] / count[1])},
          {"alpha_mismatched_pixels", alpha_mismatches}, {"ordinary_edited_pixels", baseline_edits},
          {"comparison_edited_pixels", other_edits}};
}

inline int Run(const char* project_id_path, bool relative_v6) {
  constexpr UINT W = 2560, H = 1440, GW = 1280, GH = 720, ARM_COUNT = 3;
  constexpr float SCALE = .67f;
  constexpr UINT WARM = 8, REWARM = 4, REPLAYS = 4, FRAMES = 8;
  const auto color_format = (relative_v6 ? DXGI_FORMAT_R16G16B16A16_FLOAT : SDR);
  Json report{{"schema", "nr-nexus-foveated-host-cost/1"}, {"status", "Running"},
      {"scope", relative_v6 ? "Production native DX12 Upscaled relative linear FP16 V6 Display Feed v1, one pass, synthetic SR scene, true vendor Feature 18"
                            : "Production native DX12 Upscaled SDR 1 Pass, same mocked successful SR scene, real vendor Feature 18"},
      {"timing", "the same native queue, GPU stamps after synthetic source copy, around vendor Evaluate and after production writeback; CPU and readback recorded separately"},
      {"sampling", "four reset-history replays inside one hardware process; frames within one replay are not independent repetitions"},
      {"output", {W, H}}, {"native_guides", {GW, GH}}, {"global_scale", SCALE}, {"frames", Json::array()}};
  const auto save = [&] {
    std::ofstream file("foveated-nr-host-cost-native.json", std::ios::binary | std::ios::trunc);
    file << report.dump(2) << '\n';
    file.close();
    Check(!file.fail(), "host cost report saved");
  };
  try {
    Gpu gpu(true, W, H);
    nr_edit_reuse_present_native_cases::Runtime runtime(gpu, project_id_path);
    bool runtime_closed = false;
    bool hooks_ready = false;
    const auto cleanup = [&](bool abandon) {
      if (runtime_closed || gpu.submission_pending || FAILED(gpu.device->GetDeviceRemovedReason())) return;
      if (abandon && hooks_ready) {
        // Discard a partial recording; never submit it just to get a receipt.
        gpu.list->Close();
        Check(SUCCEEDED(gpu.allocator->Reset()) && SUCCEEDED(gpu.list->Reset(gpu.allocator.Get(), nullptr)),
              "discard partial host-cost recording");
      }
      native::nr_foveated_enabled = false;
      native::ReleaseFeatureStates();
      native::RetireAllWorksets();
      native::DrainRetiredResources(true);
      runtime.report = {{"scope", relative_v6 ? "production relative linear V6 stage cost" : "production native SDR stage cost"}};
      runtime_closed = true;
      runtime.Shutdown();
    };
    try {
      report["runtime"] = {{"version", native::direct_runtime_requirements.file_version},
                          {"sha256", native::direct_runtime_sha256}};
      ComPtr<IDXGIAdapter3> adapter;
      Check(SUCCEEDED(gpu.factory->EnumAdapterByLuid(gpu.device->GetAdapterLuid(), IID_PPV_ARGS(&adapter))),
            "host-cost native adapter identity");
      DXGI_ADAPTER_DESC desc{};
      LARGE_INTEGER driver{};
      Check(SUCCEEDED(adapter->GetDesc(&desc)) &&
            SUCCEEDED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &driver)), "host-cost native driver identity");
      report["adapter"] = {{"device", std::filesystem::path(desc.Description).string()}, {"driver_raw", driver.QuadPart}};

      native::enabled = true;
      native::hooks_enabled = true;
      native::dedupe_mode = renodx::addons::dlss5::kDedupePerEvaluate;
      native::hook_point = native::kHookUpscaled;
      native::stack_passes = 1;
      native::nr_follow_input_res = false;
      native::nr_resolution_scale = SCALE;
      native::nr_adaptive_enabled = false;
      native::edit_reuse_enabled = false;
      native::control_mask_enabled = false;
      native::codec_mode = (relative_v6 ? 2u : 0u);
      if (relative_v6) {
        native::linear_unit_nits = 0.f;
        native::source_encoding = 0u;
        native::display_pedestal = 0u;
        native::feed_mode = 0u;
      }
      native::look_mode = false;
      native::look_upsample = api::look::kUpsampleClassic;
      native::look_accumulation_mode = static_cast<uint32_t>(api::look::AccumulationMode::OPTICAL_FLOW);
      native::chained_temporal_history = true;
      native::preset = 2;
      native::use_auto_mask = false;
      native::motion_scale_x_multiplier.store(1.f);
      native::motion_scale_y_multiplier.store(1.f);
      native::transfer_strength.store(1.f);
      native::color_strength.store(1.f);
      // Exact stamps below enclose the production stage and the SDK call, not an overlapping profiler segment.
      native::gpu_timers_enabled = false;
      hooks_ready = native::InstallQueueCompletionHooks(gpu.queue.Get()) &&
          native::InstallCommandListStateHooks(gpu.list.Get());
      Check(hooks_ready, "native host's completion and recording hooks");
      const auto submit = [&] {
        gpu.Submit(Gpu::SubmissionOwner::NATIVE_HOOK, native::PollBorrowedLookDeliveries);
        native::DrainRetiredResources(true);
      };

      auto native_color = gpu.Texture(GW, GH, color_format, GUIDE);
      auto seed = gpu.Texture(W, H, color_format, COPY_OUT);
      auto depth = gpu.Texture(GW, GH, DXGI_FORMAT_R32_FLOAT, GUIDE);
      auto motion = gpu.Texture(GW, GH, DXGI_FORMAT_R16G16_FLOAT, GUIDE);
      if (relative_v6) {
        const LinearPixel initial{XMConvertFloatToHalf(.31f), XMConvertFloatToHalf(.42f),
            XMConvertFloatToHalf(.61f), XMConvertFloatToHalf(.5f)};
        UploadPacked(gpu, native_color.Get(), GUIDE, std::vector<LinearPixel>(GW * GH, initial));
      } else {
        UploadPacked(gpu, native_color.Get(), GUIDE, std::vector<uint32_t>(GW * GH, 0xff786355));
      }
      UploadPacked(gpu, depth.Get(), GUIDE, std::vector<uint32_t>(GW * GH, std::bit_cast<uint32_t>(.52f)));
      UploadPacked(gpu, motion.Get(), GUIDE, std::vector<uint32_t>(GW * GH, 0x00003c00u));  // +1 render pixel x
      submit();

      std::array<ArmState, ARM_COUNT> arms;
      constexpr std::array<const char*, ARM_COUNT> names{"cap", "cap_aa", "cap_plus_spatial"};
      for (UINT i = 0; i < ARM_COUNT; ++i) {
        auto& arm = arms[i];
        arm.name = names[i];
        arm.spatial = (i == 2);
        arm.source = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0x1FE70} + i);
        arm.output = MakeUav(gpu, W, H, color_format);
        auto& p = arm.parameters;
        p.Set(NVSDK_NGX_Parameter_Color, native_color.Get());
        p.Set(NVSDK_NGX_Parameter_Output, arm.output.Get());
        p.Set(NVSDK_NGX_Parameter_Depth, depth.Get());
        p.Set(NVSDK_NGX_Parameter_MotionVectors, motion.Get());
        p.Set(NVSDK_NGX_Parameter_Width, GW);
        p.Set(NVSDK_NGX_Parameter_Height, GH);
        p.Set(NVSDK_NGX_Parameter_OutWidth, W);
        p.Set(NVSDK_NGX_Parameter_OutHeight, H);
        p.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width, GW);
        p.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height, GH);
        p.Set(NVSDK_NGX_Parameter_DLSS_Feature_Create_Flags, static_cast<uint32_t>(
            NVSDK_NGX_DLSS_Feature_Flags_MVLowRes
            | (relative_v6 ? NVSDK_NGX_DLSS_Feature_Flags_IsHDR | NVSDK_NGX_DLSS_Feature_Flags_AutoExposure : 0)));
        p.Set(NVSDK_NGX_Parameter_MV_Scale_X, 1.f);
        p.Set(NVSDK_NGX_Parameter_MV_Scale_Y, 1.f);
        p.Set(NVSDK_NGX_Parameter_Reset, 0u);
        native::RegisterCreatedFeatureLocked(arm.source, native::kFeatureDlss, &p);
      }

      const auto global = renodx::addons::dlss5::capability::ResolveWorkingSize(
          {.follow_input = false, .scale = SCALE},
          {.reference_width = W, .reference_height = H, .guide_width = GW, .guide_height = GH});
      const UINT global_w = global.width, global_h = global.height;
      const auto compact = native::FoveatedWorkSize(
          {.width = global_w, .height = global_h}, api::foveated_nr::MakeCenterAxes());
      Check(compact.width < global_w && compact.height < global_h, "nontrivial compact production layout");
      report["resolved_global"] = {global_w, global_h};
      report["compact"] = {compact.width, compact.height};

      std::vector<uint32_t> image(relative_v6 ? 0u : static_cast<size_t>(W) * H);
      std::vector<LinearPixel> linear_image(relative_v6 ? static_cast<size_t>(W) * H : 0u);
      const auto seed_frame = [&](UINT seq, bool detail) {
        ++native::present_generation;
        for (UINT y = 0; y < H; ++y) {
          for (UINT x = 0; x < W; ++x) {
            const auto v = x + 2 * seq;  // translation exactly matches native motion
            const auto l = (detail ? ((v / 5 + y / 7) & 1) * 94 : ((v / 37 + y / 33) & 1) * 52);
            const auto index = static_cast<size_t>(y) * W + x;
            if (relative_v6) {
              linear_image[index] = {XMConvertFloatToHalf((static_cast<int>(v % 83) - 13) * .008f),
                  XMConvertFloatToHalf(.018f * (l + y % 32)), XMConvertFloatToHalf((v / 16 + y / 5 + l) % 137 * .025f),
                  XMConvertFloatToHalf(.32f + (y % 59) * .009f)};
            } else {
              image[index] = 0xff000000u | (80 + (v * 3 + y) % 88)
                  | ((63 + l + y % 32) << 8) | ((52 + (v / 16 + y / 5 + l) % 137) << 16);
            }
          }
        }
        if (relative_v6) {
          UploadPacked(gpu, seed.Get(), COPY_OUT, linear_image);
        } else {
          UploadPacked(gpu, seed.Get(), COPY_OUT, image);
        }
      };
      const auto stage = [&](ArmState& arm, UINT seq, const GpuMarks* marks, UINT first) -> Json {
        if (const auto feature = native::features.find(arm.source); feature != native::features.end()) {
          ++feature->second.sr_sequence;
        }
        native::nr_foveated_enabled = arm.spatial;
        arm.parameters.Set(NVSDK_NGX_Parameter_Jitter_Offset_X, ((seq & 1u) ? .25f : -.25f));
        arm.parameters.Set(NVSDK_NGX_Parameter_Jitter_Offset_Y, ((seq & 2u) ? .25f : -.25f));
        gpu.Transition(arm.output.Get(), UAV, COPY_IN);
        gpu.list->CopyResource(arm.output.Get(), seed.Get());
        gpu.Transition(arm.output.Get(), COPY_IN, UAV);
        const auto record = [&] {
          const api::EvaluateChainScope chain;
          return native::ProcessInline(gpu.list.Get(), arm.source, &arm.parameters, nullptr, nullptr, nullptr, false
  #if defined(NR_NEXUS_DEV_CONTROL)
              , false
  #endif
              , nullptr, true);
        };
        if (marks == nullptr) {
          record();
          return {};
        }

        auto& slot = native::features.at(arm.source).slots[0];
        slot.look_history.state.Poll();
        Check(!slot.look_history.state.pending, "the previous frame's history settled before this frame");
        const auto history_before = slot.look_history.state.timeline.published;
        const auto pending_before = native::pending_look_deliveries.size();
        EvaluateTiming eval{&gpu, marks, first, (slot.evaluate_feature != nullptr ? slot.evaluate_feature
            : (slot.via_core ? native::core_evaluate_feature : native::direct_api.evaluate))};
        EvaluateTiming::Scope probe(slot, eval);
        const auto before = native::SteadyNowNs();
        marks->Mark(gpu, first);
        const auto accepted = record();
        marks->Mark(gpu, first + 3);
        const auto record_end = native::SteadyNowNs();
        const auto& applied = native::stage_telemetry[1];
        const auto expect_width = (arm.spatial ? compact.width : global_w);
        const auto expect_height = (arm.spatial ? compact.height : global_h);
        Check(accepted && eval.calls == 1 && NVSDK_NGX_SUCCEED(eval.result) && !slot.model_reset
            && slot.nr_hdr_mode == (relative_v6 ? 1u : 0u)
            && slot.spatial_model == arm.spatial && applied.requested_work_width == global_w
            && applied.requested_work_height == global_h && applied.work_width == expect_width
            && applied.work_height == expect_height, "each measured arm completed its actual stable Feature 18 dimensions");
        const auto source_sequence = native::features.at(arm.source).sr_sequence;
        Check(native::pending_look_deliveries.size() == pending_before + 1 && slot.look_history.state.pending,
              "the active arm records its own history and borrowed native Look delivery");
        const auto& delivery = native::pending_look_deliveries.back();
        const auto [list, generation] = submission::RecordingIdentity(gpu.list.Get());
        Check(delivery.result != nullptr && delivery.recording != nullptr
            && delivery.result->frame.source.source == reinterpret_cast<uintptr_t>(arm.source)
            && delivery.result->frame.source.sequence == source_sequence
            && delivery.recording->list == list && delivery.recording->generation == generation,
            "same source frame and actual native recording own the measured Look result");
        return {{"cpu_record_ns", record_end - before}, {"cpu_evaluate_ns", eval.cpu_ns},
                {"source_sequence", source_sequence}, {"history_before", history_before},
                {"recording_list", list}, {"recording_generation", generation},
                {"result", static_cast<uint32_t>(eval.result)}, {"work", {expect_width, expect_height}}};
      };

      for (UINT f = 0; f < WARM; ++f) {
        seed_frame(f, false);
        for (auto& arm : arms) {
          stage(arm, f, nullptr, 0);
        }
        submit();
      }

      GpuMarks marks(gpu, 4 * ARM_COUNT);
      // The extra two samples use disjoint arm positions. With 32 frames,
      // counts are 5/6 per order and 10/11 per arm position.
      constexpr std::array<std::array<UINT, ARM_COUNT>, 6> permutations{{
          {0, 1, 2}, {1, 2, 0}, {2, 0, 1}, {0, 2, 1}, {2, 1, 0}, {1, 0, 2}}};
      report["order_condition"] = "all six orders; 5 or 6 samples each, 10 or 11 per arm position";
      std::array<d3d12_test::TextureTransfer, ARM_COUNT> readbacks;
      for (UINT i = 0; i < ARM_COUNT; ++i) readbacks[i] = gpu.CreateTextureTransfer(arms[i].output.Get());
      for (UINT replay = 0; replay < REPLAYS; ++replay) {
        const UINT replay_start = WARM + replay * (FRAMES + REWARM);
        for (UINT warm = 0; warm < REWARM; ++warm) {
          const UINT seq = replay_start + warm;
          seed_frame(seq, (replay & 1u) != 0);
          for (auto& arm : arms) {
            arm.parameters.Set(NVSDK_NGX_Parameter_Reset, (warm == 0 ? 1u : 0u));
            stage(arm, seq, nullptr, 0);
          }
          submit();
        }
        for (UINT f = 0; f < FRAMES; ++f) {
          const UINT seq = replay_start + REWARM + f;
          seed_frame(seq, (replay & 1u) != 0);
          std::array<UINT, ARM_COUNT> first{};
          Json row{{"replay", replay}, {"frame", f}, {"order", Json::array()}, {"arms", Json::object()}};
          const UINT order_frame = (replay >= 2 ? FRAMES - 1 - f : f);
          const auto& order_indices = permutations[(replay * FRAMES + order_frame) % permutations.size()];
          for (UINT order = 0; order < ARM_COUNT; ++order) {
            const UINT i = order_indices[order];
            first[i] = order * 4;
            row["order"].push_back(arms[i].name);
            row["arms"][arms[i].name] = stage(arms[i], seq, &marks, first[i]);
          }
          marks.Resolve(gpu, 4 * ARM_COUNT);
          const bool sample_picture = f + 1 == FRAMES;
          if (sample_picture) {
            for (UINT i = 0; i < ARM_COUNT; ++i) {
              gpu.Transition(arms[i].output.Get(), UAV, COPY_OUT);
              gpu.RecordTextureReadback(arms[i].output.Get(), readbacks[i]);
              gpu.Transition(arms[i].output.Get(), COPY_OUT, UAV);
            }
          }
          submit();
          const auto completed_fence = gpu.fence->GetCompletedValue();
          Check(completed_fence != UINT64_MAX && completed_fence >= gpu.serial
              && native::pending_look_deliveries.empty(), "all borrowed results resolve at the real native fence");
          row["submitted_fence"] = gpu.serial;
          row["completed_fence"] = completed_fence;
          const auto ticks = marks.Read(4 * ARM_COUNT);
          row["ticks"] = ticks;
          row["frequency_hz"] = marks.frequency;
          for (UINT i = 0; i < ARM_COUNT; ++i) {
            auto& stats = row["arms"][arms[i].name];
            auto& owner = native::features.at(arms[i].source);
            auto& history = owner.slots[0].look_history;
            history.state.Poll();
            const auto published = history.state.timeline.published;
            Check(owner.sr_sequence == stats["source_sequence"].get<uint64_t>()
                && history.width == stats["work"][0].get<UINT>() && history.height == stats["work"][1].get<UINT>()
                && published > stats["history_before"].get<uint64_t>() && !history.state.pending,
                "each measured arm publishes its completed same-frame default Look history");
            stats["history_published"] = published;
            stats["gpu_total_ms"] = marks.Ms(ticks, first[i], first[i] + 3);
            stats["gpu_evaluate_ms"] = marks.Ms(ticks, first[i] + 1, first[i] + 2);
          }
          if (sample_picture) {
            const auto reference = gpu.ReadTexture(readbacks[0]);
            const auto control = gpu.ReadTexture(readbacks[1]);
            const auto spatial = gpu.ReadTexture(readbacks[2]);
            if (relative_v6) {
              row["aa_quality"] = CompareRelativeV6(reference, control, linear_image, W, H);
              row["spatial_quality_vs_same_cap"] = CompareRelativeV6(reference, spatial, linear_image, W, H);
            } else {
              row["aa_quality"] = CompareSdr(reference, control, W, H);
              row["spatial_quality_vs_same_cap"] = CompareSdr(reference, spatial, W, H);
            }
          }
          report["frames"].push_back(std::move(row));
        }
        save();
      }
      for (const auto& arm : arms) {
        const auto& slot = native::features.at(arm.source).slots[0];
        Check(slot.look_history.state.timeline.published != 0, "real host also publishes temporal Look history");
      }
      cleanup(false);
      report["status"] = "Passed";
      save();
      std::cout << (relative_v6 ? "PASS foveated-nr-host-cost-v6-relative-native" : "PASS foveated-nr-host-cost-native")
                << " evidence=NATIVE_GPU+NATIVE_NGX replays=4 frames=32 order=six_balanced per_frame_look=delivered production_stage=1\n";
      return 0;
    } catch (...) {
      try {
        cleanup(true);
      } catch (const std::exception& cleanup_error) {
        report["cleanup_failure"] = cleanup_error.what();
      }
      throw;
    }
  } catch (const std::exception& error) {
    report["status"] = "Failed";
    report["failure"] = error.what();
    save();
    std::cerr << "FAIL foveated-nr-host-cost-native " << error.what() << '\n';
    return 1;
  }
}
}  // namespace host_cost
}  // namespace foveated_nr_native_cases
#endif
