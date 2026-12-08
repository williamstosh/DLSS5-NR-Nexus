/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <cstdlib>
#include <string>

#include "foveated_nr_roi_cases.hpp"

namespace foveated_nr_native_cases {
inline std::vector<uint8_t> CaptureDelivery(Gpu& gpu, Source& source) {
  gpu.Transition(source.target.Get(), COPY_IN, COPY_OUT);
  gpu.RecordTextureReadback(source.target.Get(), source.readback);
  gpu.Transition(source.target.Get(), COPY_OUT, COPY_IN);
  Submit(gpu);
  return gpu.ReadTexture(source.readback);
}

inline Json DirectOrigins(Gpu& gpu, Pipeline& pipeline, const GpuMarks& marks) {
  constexpr UINT W = 384, H = 216, WIDE = 403, TALL = 229, X = 7, Y = 5;
  const Rgba sentinel{XMConvertFloatToHalf(-4.f), XMConvertFloatToHalf(-3.f), XMConvertFloatToHalf(-2.f), XMConvertFloatToHalf(-1.f)};
  const Rgba exterior{XMConvertFloatToHalf(.94f), XMConvertFloatToHalf(.02f), XMConvertFloatToHalf(.72f), XMConvertFloatToHalf(.31f)};
  auto compact = gpu.Texture(W, H, RGBA, READ);
  auto surround = gpu.Texture(WIDE, TALL, RGBA, READ);
  auto enlarged_output = MakeUav(gpu, WIDE, TALL, RGBA);
  auto compact_upload = gpu.CreateTextureTransfer(compact.Get());
  auto surround_upload = gpu.CreateTextureTransfer(surround.Get());
  auto large_transfer = gpu.CreateTextureTransfer(enlarged_output.Get());
  std::vector<Rgba> rectangle(W * H), guarded(WIDE * TALL, exterior), large_sentinel(WIDE * TALL, sentinel);
  for (UINT y = 0; y < H; ++y) {
    for (UINT x = 0; x < W; ++x) {
      const Rgba rgb{XMConvertFloatToHalf(.10f + .7f * x / W), XMConvertFloatToHalf(.07f + .5f * y / H),
                     XMConvertFloatToHalf((x / 7 + y / 11) % 2 == 0 ? .31f : .79f), XMConvertFloatToHalf(1.f)};
      rectangle[y * W + x] = rgb;
      guarded[(y + Y) * WIDE + x + X] = rgb;
    }
  }
  Upload(gpu, compact.Get(), compact_upload, rectangle);
  Upload(gpu, surround.Get(), surround_upload, guarded);
  Submit(gpu);
  Source source(gpu, W, H);
  source.Prepare(gpu, 0, false, true);
  std::array<Arm, 3> arms{{{"physical_zero_origin"}, {"nonzero_color_origin"}, {"nonzero_color_and_output_origins"}}};
  std::array<std::vector<uint8_t>, arms.size()> pixels;
  Json report{{"effective_size", {W, H}}, {"backing_size", {WIDE, TALL}}, {"requested_nonzero_origin", {X, Y}},
      {"condition", "same static RGBA16F bytes, same guides, separate histories, sentinel outside requested output"}, {"arms", Json::array()}};
  try {
    for (auto& arm : arms) {
      arm.parameters.work_size = {W, H};
      arm.Create(gpu, source);
    }
    for (size_t i = 0; i < arms.size(); ++i) {
      auto& arm = arms[i];
      auto& slot = arm.feature.slots[0];
      auto* target = (i < 2 ? arm.neural.Get() : enlarged_output.Get());
      auto small_transfer = gpu.CreateTextureTransfer(arm.neural.Get());
      const std::vector<Rgba> small_sentinel(W * H, sentinel);
      for (uint32_t frame = 0; frame < 4; ++frame) {
        Upload(gpu, target, i < 2 ? small_transfer : large_transfer, i < 2 ? small_sentinel : large_sentinel, UAV, UAV);
        const addon::EvaluationContract contract{.motion = source.motion.Get(), .depth = source.depth.Get(),
            .input_width = W, .input_height = H, .output_width = W, .output_height = H, .motion_width = W, .motion_height = H,
            .depth_width = W, .depth_height = H, .create_flags = FLAGS, .motion_scale_x = 1.f, .motion_scale_y = 1.f,
            .has_jitter = true, .frame_reset = frame == 0 ? 1 : 0};
        addon::FinalResources resources{.proxy = (i == 0 ? compact.Get() : surround.Get()), .nr_output = target, .hdr_mode = HDR_PROXY};
        const auto status = [&] {
          const serial::PresentTurn turn(true);
          const renodx::addons::dlss5::DirectCallScope direct;
          Check(turn.owns(), "origin diagnostic owns native turn");
          addon::SetEvaluationParameters(arm.feature, slot, 0, addon::history_reset_epoch.load(), resources, contract, W, H, W, H);
          NVSDK_NGX_Parameter_SetUI(slot.parameters, "DLSSNR.ColorSubrectBaseX", i == 0 ? 0 : X);
          NVSDK_NGX_Parameter_SetUI(slot.parameters, "DLSSNR.ColorSubrectBaseY", i == 0 ? 0 : Y);
          NVSDK_NGX_Parameter_SetUI(slot.parameters, "DLSSNR.OutputSubrectBaseX", i < 2 ? 0 : X);
          NVSDK_NGX_Parameter_SetUI(slot.parameters, "DLSSNR.OutputSubrectBaseY", i < 2 ? 0 : Y);
          submission::TrackUse(gpu.list.Get(), slot.handle);
          marks.Mark(gpu, 0);
          const auto result = addon::core_evaluate_feature(gpu.list.Get(), slot.handle, slot.parameters, nullptr);
          marks.Mark(gpu, 1);
          marks.Resolve(gpu, 2);
          return result;
        }();
        Submit(gpu);
        if (frame == 0) report["arms"].push_back({{"arm", arm.name}, {"samples", Json::array()}});
        const auto ticks = marks.Read(2);
        report["arms"][i]["samples"].push_back({{"frame", frame}, {"result", static_cast<uint32_t>(status)},
            {"accepted", NVSDK_NGX_SUCCEED(status)}, {"evaluate_ms", marks.Ms(ticks, 0, 1)}, {"completed_fence", gpu.serial}});
        if (NVSDK_NGX_FAILED(status)) break;
        gpu.Transition(target, UAV, COPY_OUT);
        gpu.RecordTextureReadback(target, i < 2 ? small_transfer : large_transfer);
        gpu.Transition(target, COPY_OUT, UAV);
        Submit(gpu);
        pixels[i] = gpu.ReadTexture(i < 2 ? small_transfer : large_transfer);
      }
    }
    Check(!pixels[0].empty(), "compact physical control produced output");
    for (size_t i = 0; i < arms.size(); ++i) {
      if (pixels[i].empty()) continue;
      size_t differing = 0, retained = 0, changed_outside = 0;
      const auto bw = (i < 2 ? W : WIDE), bh = (i < 2 ? H : TALL);
      const auto ox = (i < 2 ? 0 : X), oy = (i < 2 ? 0 : Y);
      for (UINT y = 0; y < bh; ++y) {
        for (UINT x = 0; x < bw; ++x) {
          const auto current = Pixel(pixels[i], y * bw + x);
          if (x < ox || y < oy || x >= ox + W || y >= oy + H) { changed_outside += current != sentinel; continue; }
          differing += current != Pixel(pixels[0], (y - oy) * W + x - ox);
          retained += current == sentinel;
        }
      }
      report["arms"][i].update({{"differing_roi_rgba_pixels", differing}, {"unchanged_sentinel_inside", retained},
          {"modified_pixels_outside_destination", changed_outside}});
    }
    Check(report["arms"][0]["unchanged_sentinel_inside"] == 0, "compact physical control writes every pixel");
    for (auto& arm : arms) arm.Release();
  } catch (...) {
    if (!gpu.submission_pending && SUCCEEDED(gpu.device->GetDeviceRemovedReason())) {
      gpu.list->Close();
      submission::OnCommandListReset(gpu.list.Get());
      submission::PruneCompletedGenerations();
      for (auto& arm : arms) arm.Release();
    }
    throw;
  }
  return report;
}

inline int RunBudget(const char* project_id_path, const char* shader_path) {
  constexpr UINT W = 1920, H = 1080, RUN_FRAMES = 14;
  const auto identity = layout::MakeAxis(.5f, .2f, .1f, 1.f);
  const Constants full{.color_view = {0, 0, W, H}, .depth_view = {0, 0, W, H}, .motion_view = {0, 0, W, H},
      .work_size = {W, H}, .motion_to_uv = {1.f / W, 1.f / H}, .now_x = identity, .now_y = identity, .prev_x = identity, .prev_y = identity};
  const Rect center{916, 380, 320, 152};
  Json report{{"schema", "nr-nexus-foveated-budget-native/1"}, {"status", "Running"}, {"frames", Json::array()},
      {"warmup_frames", WARMUP}, {"baseline", "same source, full FP16 single NR model B with independent A/A"},
      {"timing", "same queue: source ready through final writeback, plus Eval-only; area billed from physical input"},
      {"matched_core", center}, {"match", "384x216 physical work grid for same-area ROI/uniform then choose measured total-time neighbor"}};
  const auto save = [&] {
    std::ofstream file("foveated-nr-budget-native.json", std::ios::binary | std::ios::trunc);
    file << report.dump(2) << '\n';
    file.close();
    Check(!file.fail(), "foveated budget evidence saved");
  };
  try {
    Gpu gpu(true, W, H);
    nr_edit_reuse_present_native_cases::Runtime runtime(gpu, project_id_path);
    report["runtime"] = {{"version", addon::direct_runtime_requirements.file_version}, {"sha256", addon::direct_runtime_sha256}};
    ComPtr<IDXGIAdapter3> adapter;
    Check(SUCCEEDED(gpu.factory->EnumAdapterByLuid(gpu.device->GetAdapterLuid(), IID_PPV_ARGS(&adapter))), "budget native adapter");
    DXGI_ADAPTER_DESC desc{};
    LARGE_INTEGER driver{};
    Check(SUCCEEDED(adapter->GetDesc(&desc)) && SUCCEEDED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &driver)), "budget driver identity");
    report["adapter"] = {{"device", std::filesystem::path(desc.Description).string()}, {"driver_raw", driver.QuadPart}};
    addon::stack_passes = 1;
    addon::control_mask_enabled = false;
    addon::look_mode = false;
    addon::use_auto_mask = false;
    Pipeline pipeline(gpu, std::filesystem::path(shader_path));
    GpuMarks marks(gpu, 12);
    Source source(gpu, W, H);
    std::array<Arm, 6> arms{{{"full", full}, {"full_aa", full}, {"uniform_odd_neighbor", full},
                             {"uniform_equal_area", full}, {"uniform_512", full}, {"uniform_768", full}}};
    arms[2].parameters.work_size = {383, 215};
    arms[3].parameters.work_size = {384, 216};
    arms[4].parameters.work_size = {512, 288};
    arms[5].parameters.work_size = {768, 432};
    RoiTrial trial{"roi_equal_area", {center}, 32};
    try {
      report["direct_nonzero_origin_probe"] = DirectOrigins(gpu, pipeline, marks);
      save();
      for (auto& arm : arms) arm.Create(gpu, source);
      trial.Create(gpu, source, full);
      constexpr size_t count = std::tuple_size_v<decltype(arms)> + 1;
      std::array<std::vector<float>, count> history;
      std::vector<float> depths;
      for (UINT f = 0; f < RUN_FRAMES; ++f) {
        source.Prepare(gpu, f, false);
        std::array<std::vector<uint8_t>, count> outputs;
        Json row{{"frame", f}, {"warmup", f < WARMUP}, {"arms", Json::object()}};
        for (size_t k = 0; k < count; ++k) {
          const auto i = (f + k) % count;
          if (i == arms.size()) {
            auto [metrics, pixels] = trial.Execute(gpu, pipeline, source, marks, f);
            outputs[i] = std::move(pixels);
            metrics["order"] = k;
            row["arms"][trial.name] = std::move(metrics);
          } else {
            auto& arm = arms[i];
            const auto result = arm.Record(gpu, pipeline, source, marks);
            Submit(gpu);
            auto stats = marks.FourArmRead();
            stats.update({{"order", k}, {"requested", 1}, {"accepted", NVSDK_NGX_SUCCEED(result)}, {"api_result", static_cast<uint32_t>(result)},
                         {"completion_fence", gpu.serial}, {"submitted_pixels", arm.parameters.work_size[0] * arm.parameters.work_size[1]},
                         {"work_size", arm.parameters.work_size}});
            row["arms"][arm.name] = std::move(stats);
            if (NVSDK_NGX_SUCCEED(result)) outputs[i] = CaptureDelivery(gpu, source);
          }
        }
        report["frames"].push_back(std::move(row));
        Check(!outputs[0].empty(), "budget comparison full control completes");
        for (size_t i = 0; i < count; ++i) {
          if (outputs[i].empty()) continue;
          const bool roi = i == arms.size();
          std::vector<float> next;
          report["frames"].back()["arms"][roi ? trial.name : arms[i].name]["quality"] = RoiMeasure(source, trial,
              outputs[0], outputs[i], history[i], depths, next, roi);
          history[i] = std::move(next);
        }
        depths = source.depths;
      }
      for (auto& arm : arms) arm.Release();
      trial.Release();
      runtime.Shutdown();
    } catch (...) {
      if (!gpu.submission_pending && SUCCEEDED(gpu.device->GetDeviceRemovedReason())) {
        gpu.list->Close();
        submission::OnCommandListReset(gpu.list.Get());
        submission::PruneCompletedGenerations();
        for (auto& arm : arms) arm.Release();
        trial.Release();
        if (runtime.sr_parameters != nullptr) runtime.Shutdown();
      }
      throw;
    }
    report["status"] = "Measured";
    report["clean_gpu_and_sdk_release"] = true;
    save();
    std::cout << "PASS foveated ROI budget native with physical origin sentinel and odd/even controls\n";
    return 0;
  } catch (const std::exception& error) {
    report["status"] = "Failed";
    report["failure"] = error.what();
    save();
    std::cerr << "FAIL foveated budget " << error.what() << '\n';
    return 1;
  }
}

inline int RunPairedBudget(const char* project_id_path, const char* shader_path, bool compose_global) {
  namespace capability = renodx::addons::dlss5::capability;
  constexpr UINT ARM_COUNT = 6, MARKS_PER_ARM = 6;
  const UINT W = (compose_global ? 2560 : 1920), H = (compose_global ? 1440 : 1080);
  const UINT frames_per_replay = (compose_global ? 8 : 12);
  const auto* scale_override = std::getenv("NR_NEXUS_TEST_FOVEATED_GLOBAL_SCALE");
  const float global_scale = (compose_global ? (scale_override != nullptr ? std::stof(scale_override) : .67f) : 1.f);
  const auto global = capability::ResolveWorkingSize({.follow_input = false, .scale = global_scale},
      {.reference_width = W, .reference_height = H, .guide_width = W, .guide_height = H});
  const auto uniform = layout::MakeAxis(.5f, .2f, .1f, 1.f);
  const Constants full{.color_view = {0, 0, W, H}, .depth_view = {0, 0, W, H}, .motion_view = {0, 0, W, H},
      .work_size = {W, H}, .motion_to_uv = {1.f / W, 1.f / H}, .now_x = uniform, .now_y = uniform, .prev_x = uniform, .prev_y = uniform};
  const Rect core{916 * W / 1920, 380 * H / 1080, 320 * W / 1920, 152 * H / 1080};
  const UINT halo = 32 * W / 1920;
  const char* report_file = (compose_global ? "foveated-nr-global-coexist-native.json" : "foveated-nr-budget-paired-native.json");
  Json report{{"schema", (compose_global ? "nr-nexus-foveated-global-coexist/1" : "nr-nexus-foveated-budget-paired/1")},
      {"status", "Running"},
      {"scope", "synthetic FP16 DX12 single color, real NGX Feature 18, Model B request, fixed ROI geometry, Mask off"},
      {"timing", "each frame has one shared submission and fence; start immediate before each arm's pack or base copy; end after delivery copy; no readbacks in the measured batch"},
      {"readback", "collect own full result textures only after all six delivery timestamps"},
      {"stage_extent", {W, H}}, {"core", core}, {"halo", halo}, {"warmup", WARMUP}, {"replays", Json::array()}};
  if (compose_global) {
    report.update({{"requested_global_scale", global_scale}, {"resolved_global_work", {global.width, global.height}},
        {"size_rule", "ResolveWorkingSize once, then integrate spatial density against those dimensions; no second uniform resize or control signal"},
        {"quality_reference", "absolute per-region full NR, plus paired per-region changes relative to global-only NR at identical user scale"}});
  }
  const auto save = [&] {
    std::ofstream file(report_file, std::ios::binary | std::ios::trunc);
    file << report.dump(2) << '\n';
    file.close();
    Check(!file.fail(), "paired foveated budget receipt saved");
  };
  try {
    Check(global.width != 0 && global.height != 0 && global_scale >= .33f && global_scale <= 1.f,
          "paired budget global resolution follows the existing fixed scale contract");
    Gpu gpu(true, W, H);
    nr_edit_reuse_present_native_cases::Runtime runtime(gpu, project_id_path);
    report["nr_runtime"] = {{"version", addon::direct_runtime_requirements.file_version}, {"sha256", addon::direct_runtime_sha256}};
    ComPtr<IDXGIAdapter3> adapter;
    Check(SUCCEEDED(gpu.factory->EnumAdapterByLuid(gpu.device->GetAdapterLuid(), IID_PPV_ARGS(&adapter))), "paired budget native adapter");
    DXGI_ADAPTER_DESC desc{};
    LARGE_INTEGER driver{};
    Check(SUCCEEDED(adapter->GetDesc(&desc)) && SUCCEEDED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &driver)), "paired budget driver identity");
    report["adapter"] = {{"device", std::filesystem::path(desc.Description).string()}, {"driver_raw", driver.QuadPart}};
    addon::stack_passes = 1;
    addon::control_mask_enabled = false;
    addon::look_mode = false;
    addon::use_auto_mask = false;
    Source source(gpu, W, H);
    Pipeline pipeline(gpu, std::filesystem::path(shader_path));
    GpuMarks marks(gpu, ARM_COUNT * MARKS_PER_ARM);
    std::array<Arm, ARM_COUNT - 1> uniform_arms{{{"full", full}, {"full_aa", full}, {"uniform_383", full},
                                                {"uniform_512", full}, {"uniform_768", full}}};
    uniform_arms[2].parameters.work_size = {383, 215};
    uniform_arms[3].parameters.work_size = {512, 288};
    uniform_arms[4].parameters.work_size = {768, 432};
    RoiTrial roi{"roi", {core}, halo};
    if (compose_global) {
      uniform_arms[1].name = "global_uniform";
      uniform_arms[2].name = "global_uniform_aa";
      uniform_arms[1].parameters.work_size = uniform_arms[2].parameters.work_size = {global.width, global.height};
      const auto compose_layout = [&](Arm* arm, const char* name, const layout::FoveatedAxis& x, const layout::FoveatedAxis& y) {
        arm->name = name;
        arm->parameters.now_x = arm->parameters.prev_x = x;
        arm->parameters.now_y = arm->parameters.prev_y = y;
        arm->parameters.work_size = {layout::CompactExtent(global.width, x), layout::CompactExtent(global.height, y)};
      };
      compose_layout(&uniform_arms[3], "global_plus_a_full", layout::MakeAxis(.56f, .15f, .11f, .49f),
                     layout::MakeAxis(.43f, .12f, .11f, .52f));
      compose_layout(&uniform_arms[4], "global_plus_a_crop", layout::MakeAxis(.56f, .15f, .11f, 1.f, .21f, .91f),
                     layout::MakeAxis(.43f, .12f, .11f, 1.f, .08f, .78f));
      uniform_arms[4].parameters.feather_uv = {.035f, .035f};
      roi.name = "global_plus_b_roi";
      roi.global_work = {global.width, global.height};
    }
    try {
      for (auto& arm : uniform_arms) arm.Create(gpu, source);
      roi.Create(gpu, source, full);
      auto& roi_arm = *roi.overlays.front();
      const std::array<Arm*, ARM_COUNT> arms{&uniform_arms[0], &uniform_arms[1], &uniform_arms[2], &uniform_arms[3], &uniform_arms[4], &roi_arm};
      if (compose_global) {
        for (UINT i = 3; i < ARM_COUNT; ++i) {
          const auto size = arms[i]->parameters.work_size;
          Check(size[0] < global.width && size[1] < global.height, "space policy must reduce actual work within the existing cap");
        }
      }
      report["process_local_usage_after_create"] = Vram(adapter.Get());
      std::array<d3d12_test::TextureTransfer, ARM_COUNT> transfers;
      for (UINT i = 0; i < ARM_COUNT; ++i) transfers[i] = gpu.CreateTextureTransfer(arms[i]->final.Get());
      for (UINT replay = 0; replay < 4; ++replay) {
        const bool variant = replay % 2 != 0;
        report["replays"].push_back({{"index", replay}, {"input", variant ? "mixed_frequencies" : "original_harmonic_texture"}, {"frames", Json::array()}});
        auto& replay_row = report["replays"].back();
        std::array<std::vector<float>, ARM_COUNT> previous_errors;
        std::array<std::vector<float>, ARM_COUNT> previous_global_errors;
        std::vector<float> previous_depth;
        for (UINT f = 0; f < frames_per_replay; ++f) {
          source.Prepare(gpu, f, false, false, variant);
          std::array<NVSDK_NGX_Result, ARM_COUNT> accepted{};
          std::array<UINT, ARM_COUNT> starts{};
          for (UINT order = 0; order < ARM_COUNT; ++order) {
            const UINT i = (order + f + 3 * replay) % ARM_COUNT, start = order * MARKS_PER_ARM;
            starts[i] = start;
            auto& arm = *arms[i];
            marks.Mark(gpu, start);
            if (i == ARM_COUNT - 1) CopySurface(gpu, source.color.Get(), READ, roi.composition.Get(), UAV);
            accepted[i] = arm.RecordLayer(gpu, pipeline, source, marks, start + 1);
            CopySurface(gpu, arm.final.Get(), UAV, source.target.Get(), COPY_IN);
            marks.Mark(gpu, start + 5);
          }
          marks.Resolve(gpu, ARM_COUNT * MARKS_PER_ARM);
          for (UINT i = 0; i < ARM_COUNT; ++i) {
            gpu.Transition(arms[i]->final.Get(), UAV, COPY_OUT);
            gpu.RecordTextureReadback(arms[i]->final.Get(), transfers[i]);
            gpu.Transition(arms[i]->final.Get(), COPY_OUT, UAV);
          }
          Submit(gpu);
          const auto ticks = marks.Read(ARM_COUNT * MARKS_PER_ARM);
          const auto reference = gpu.ReadTexture(transfers[0]);
          const auto global_reference = (compose_global ? gpu.ReadTexture(transfers[1]) : std::vector<uint8_t>{});
          Json frame{{"frame", f}, {"warmup", f < WARMUP}, {"completed_fence", gpu.serial}, {"ticks", ticks},
                     {"frequency_hz", marks.frequency}, {"arms", Json::object()}};
          for (UINT i = 0; i < ARM_COUNT; ++i) {
            const auto& arm = *arms[i];
            Check(NVSDK_NGX_SUCCEED(accepted[i]), "budget paired layer accepted in real NGX");
            const auto pixels = (i == 0 ? reference : (compose_global && i == 1 ? global_reference : gpu.ReadTexture(transfers[i])));
            std::vector<float> next_error;
            auto quality = RoiMeasure(source, roi, reference, pixels,
                                      previous_errors[i], previous_depth, next_error, i == ARM_COUNT - 1);
            previous_errors[i] = std::move(next_error);
            const auto roi_index = starts[i];
            auto& arm_row = frame["arms"][i == ARM_COUNT - 1 ? roi.name : arm.name];
            arm_row = {{"order", roi_index / MARKS_PER_ARM},
                {"work_size", arm.parameters.work_size}, {"api_result", static_cast<uint32_t>(accepted[i])},
                {"actual_invocations_completed", 1}, {"gpu_ms", marks.Ms(ticks, roi_index, roi_index + 5)},
                {"evaluate_ms", marks.Ms(ticks, roi_index + 2, roi_index + 3)}, {"quality", std::move(quality)}};
            if (compose_global && i >= 2) {
              std::vector<float> next_global_error;
              arm_row["quality_vs_global_only"] = RoiMeasure(source, roi, global_reference, pixels,
                  previous_global_errors[i], previous_depth, next_global_error, i == ARM_COUNT - 1);
              previous_global_errors[i] = std::move(next_global_error);
            }
          }
          previous_depth = source.depths;
          replay_row["frames"].push_back(std::move(frame));
        }
        save();
      }
      for (auto& arm : uniform_arms) arm.Release();
      roi.Release();
      runtime.Shutdown();
    } catch (...) {
      if (!gpu.submission_pending && SUCCEEDED(gpu.device->GetDeviceRemovedReason())) {
        gpu.list->Close();
        submission::OnCommandListReset(gpu.list.Get());
        submission::PruneCompletedGenerations();
        for (auto& arm : uniform_arms) arm.Release();
        roi.Release();
        if (runtime.sr_parameters != nullptr) runtime.Shutdown();
      }
      throw;
    }
    report["status"] = "Measured";
    report["clean_gpu_and_sdk_release"] = true;
    save();
    std::cout << (compose_global ? "PASS existing global resolution with separate spatial contraction in real NGX\n"
                                 : "PASS foveated ROI budget same-batch comparison, 4 replays / 2 fixed trajectories of scene texture\n");
    return 0;
  } catch (const std::exception& error) {
    report["status"] = "Failed";
    report["failure"] = error.what();
    save();
    std::cerr << "FAIL foveated paired budget " << error.what() << '\n';
    return 1;
  }
}
}  // namespace foveated_nr_native_cases
