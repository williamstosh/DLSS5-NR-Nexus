/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <memory>

#include "foveated_nr_native_cases.hpp"

namespace foveated_nr_native_cases {
using Rect = std::array<UINT, 4>;

inline Rect Halo(Rect core, UINT halo, UINT width, UINT height) {
  const auto x = core[0] - std::min(core[0], halo), y = core[1] - std::min(core[1], halo);
  return {x, y, std::min(core[0] + core[2] + halo, width) - x, std::min(core[1] + core[3] + halo, height) - y};
}

inline bool Inside(const Rect& rect, UINT x, UINT y) {
  return x >= rect[0] && x < rect[0] + rect[2] && y >= rect[1] && y < rect[1] + rect[3];
}

inline bool Overlaps(const Rect& a, const Rect& b) {
  return a[0] < b[0] + b[2] && b[0] < a[0] + a[2] && a[1] < b[1] + b[3] && b[1] < a[1] + a[3];
}

inline void CopySurface(Gpu& gpu, ID3D12Resource* before, D3D12_RESOURCE_STATES before_state,
                        ID3D12Resource* target, D3D12_RESOURCE_STATES target_state) {
  gpu.Retain(before);
  gpu.Retain(target);
  if (before_state != COPY_OUT) gpu.Transition(before, before_state, COPY_OUT);
  if (target_state != COPY_IN) gpu.Transition(target, target_state, COPY_IN);
  gpu.list->CopyResource(target, before);
  if (before_state != COPY_OUT) gpu.Transition(before, COPY_OUT, before_state);
  if (target_state != COPY_IN) gpu.Transition(target, COPY_IN, target_state);
}

struct RoiTrial {
  const char* name;
  std::vector<Rect> core;
  UINT halo;
  bool low_layer = false;
  bool moves = false;
  bool reset_moving = false;
  std::array<UINT, 2> global_work{};
  std::unique_ptr<Arm> base;
  std::vector<std::unique_ptr<Arm>> overlays;
  ComPtr<ID3D12Resource> composition;

  void Position(Source& source, UINT frame, bool initial) {
    // The same physical workset follows the rectangle. Its endpoints must be
    // mapped relative to the last real position even for a static scene at MV 0.
    const int phase = static_cast<int>(frame % 6);
    const int shift = (!moves ? 0 : (phase < 3 ? phase : 6 - phase) * 40);
    for (size_t i = 0; i < overlays.size(); ++i) {
      Rect write = core[i];
      write[0] += shift;
      Rect read = Halo(write, halo, source.width, source.height);
      auto& c = overlays[i]->parameters;
      const auto now_x = layout::MakeAxis(.5f, .2f, .1f, 1.f, static_cast<float>(read[0]) / source.width,
                                static_cast<float>(read[0] + read[2]) / source.width);
      const auto now_y = layout::MakeAxis(.5f, .2f, .1f, 1.f, static_cast<float>(read[1]) / source.height,
                                static_cast<float>(read[1] + read[3]) / source.height);
      const std::array<UINT, 2> resolved_extent{
          (global_work[0] != 0 ? layout::CompactExtent(global_work[0], now_x) : read[2]),
          (global_work[1] != 0 ? layout::CompactExtent(global_work[1], now_y) : read[3]),
      };
      if (!initial) {
        Check(resolved_extent == c.work_size, "moving ROI preserves its physical extent");
      }
      c.prev_x = (initial ? now_x : c.now_x);
      c.prev_y = (initial ? now_y : c.now_y);
      c.now_x = now_x;
      c.now_y = now_y;
      c.work_size = resolved_extent;
      if (reset_moving && (c.prev_x.support_begin != c.now_x.support_begin || c.prev_y.support_begin != c.now_y.support_begin)) {
        overlays[i]->feature.slots[0].pending_reset = true;
        overlays[i]->feature.slots[0].pending_reset_reasons = addon::kResetSourceChange;
      }
      c.resolve_box = write;
    }
  }

  void Create(Gpu& gpu, Source& source, const Constants& full) {
    for (size_t i = 0; i < core.size(); ++i) {
      for (size_t j = 0; j < i; ++j) Check(!Overlaps(core[i], core[j]), "ROI core ownership must be disjoint");
    }
    if (low_layer) {
      base = std::make_unique<Arm>();
      base->name = "low_full_view";
      base->parameters = full;
      base->parameters.work_size = {960, 540};
      base->Create(gpu, source);
    }
    composition = MakeUav(gpu, source.width, source.height, RGBA);
    for (size_t i = 0; i < core.size(); ++i) {
      auto& roi = overlays.emplace_back(std::make_unique<Arm>());
      roi->name = "core_roi";
      roi->parameters = full;
      roi->parameters.feather_uv = {8.f / source.width, 8.f / source.height};
    }
    Position(source, 0, true);
    for (auto& roi : overlays) roi->Create(gpu, source, composition, low_layer ? base->final : source.color);
  }

  void Release() {
    for (auto& box : overlays) box->Release();
    if (base) base->Release();
  }

  std::pair<Json, std::vector<uint8_t>> Execute(Gpu& gpu, Pipeline& pipeline, Source& source, const GpuMarks& marks, UINT frame) {
    Position(source, frame, false);
    marks.Mark(gpu, 0);
    UINT next = 1;
    Json layers = Json::array();
    const auto run = [&](Arm& arm) {
      const auto result = arm.RecordLayer(gpu, pipeline, source, marks, next);
      const auto& c = arm.parameters;
      layers.push_back({{"start_index", next}, {"name", arm.name}, {"work_size", c.work_size}, {"write_rect", c.resolve_box},
          {"read_domain", {c.now_x.support_begin, c.now_y.support_begin, c.now_x.support_end, c.now_y.support_end}},
          {"previous_read_domain", {c.prev_x.support_begin, c.prev_y.support_begin, c.prev_x.support_end, c.prev_y.support_end}},
          {"reset", arm.feature.slots[0].model_reset}, {"api_result", static_cast<uint32_t>(result)},
          {"accepted", NVSDK_NGX_SUCCEED(result)}});
      next += 4;
    };
    if (base) run(*base);
    const UINT base_copy_start = next;
    marks.Mark(gpu, next++);
    CopySurface(gpu, (base ? base->final.Get() : source.color.Get()), (base ? UAV : READ), composition.Get(), UAV);
    if (base) gpu.Transition(base->final.Get(), UAV, READ);
    marks.Mark(gpu, next++);
    for (auto& arm : overlays) run(*arm);
    if (base) gpu.Transition(base->final.Get(), READ, UAV);
    marks.Mark(gpu, next++);
    CopySurface(gpu, composition.Get(), UAV, source.target.Get(), COPY_IN);
    marks.Mark(gpu, next++);
    marks.Resolve(gpu, next);
    Submit(gpu);
    const auto ticks = marks.Read(next);
    bool accepted = true;
    uint64_t total_pixels = 0;
    for (auto& layer : layers) {
      const auto i = layer.at("start_index").get<size_t>();
      const auto size = layer.at("work_size").get<std::array<uint32_t, 2>>();
      total_pixels += static_cast<uint64_t>(size[0]) * size[1];
      layer.update({{"pack_and_guides_ms", marks.Ms(ticks, i, i + 1)}, {"evaluate_ms", marks.Ms(ticks, i + 1, i + 2)},
                    {"resolve_ms", marks.Ms(ticks, i + 2, i + 3)}, {"completion_fence", gpu.serial}});
      accepted &= layer.at("accepted").get<bool>();
    }
    Json metrics{{"frequency_hz", marks.frequency}, {"ticks", ticks}, {"layers", layers}, {"accepted", accepted},
        {"calls", layers.size()}, {"submitted_pixels", total_pixels}, {"total_ms", marks.Ms(ticks, 0, next - 1)},
        {"base_copy_ms", marks.Ms(ticks, base_copy_start, base_copy_start + 1)}, {"writeback_ms", marks.Ms(ticks, next - 2, next - 1)}};
    if (!accepted) return {std::move(metrics), {}};
    gpu.Transition(source.target.Get(), COPY_IN, COPY_OUT);
    gpu.RecordTextureReadback(source.target.Get(), source.readback);
    gpu.Transition(source.target.Get(), COPY_OUT, COPY_IN);
    Submit(gpu);
    return {std::move(metrics), gpu.ReadTexture(source.readback)};
  }
};

inline Json RoiMeasure(const Source& source, const RoiTrial& trial, const std::vector<uint8_t>& full,
                       const std::vector<uint8_t>& result, const std::vector<float>& previous_error,
                       const std::vector<float>& previous_depth, std::vector<float>& next_error, bool preserve_exterior = true) {
  next_error.resize(source.colors.size());
  std::array<RegionError, 7> regions{};
  size_t crop_edits = 0;
  for (UINT y = 0; y < source.height; ++y) {
    for (UINT x = 0; x < source.width; ++x) {
      const auto index = static_cast<size_t>(y) * source.width + x;
      const auto actual = Pixel(result, index);
      Check(actual[3] == source.colors[index][3], "ROI delivery preserves alpha");
      const float difference = Luma(actual) - Luma(Pixel(full, index));
      next_error[index] = difference;
      const auto owner = std::find_if(trial.overlays.begin(), trial.overlays.end(), [&](const auto& layer) {
        return Inside(layer->parameters.resolve_box, x, y);
      });
      if (preserve_exterior && !trial.base && owner == trial.overlays.end()) crop_edits += actual != source.colors[index];
      if ((x % 4 != 0) || (y % 4 != 0)) continue;
      const int px = static_cast<int>(x) + static_cast<int>(XMConvertHalfToFloat(source.vectors[index][0]));
      const int py = static_cast<int>(y) + static_cast<int>(XMConvertHalfToFloat(source.vectors[index][1]));
      const bool usable = !source.new_scene && !previous_error.empty() && !previous_depth.empty();
      const bool in_bounds = px >= 0 && py >= 0 && px < static_cast<int>(source.width) && py < static_cast<int>(source.height);
      const size_t prior = in_bounds ? static_cast<size_t>(py) * source.width + px : 0;
      const bool valid_history = usable && in_bounds && previous_depth[prior] == source.depths[index];
      const auto add = [&](RegionError& region) {
        ++region.samples;
        region.luma_squared += difference * difference;
        region.max_abs = std::max(region.max_abs, std::abs(difference));
        if (valid_history) {
          const float dt = difference - previous_error[prior];
          ++region.temporal_samples;
          region.temporal_squared += dt * dt;
        } else if (usable) {
          ++region.disoccluded;
          region.disoccluded_squared += difference * difference;
        }
      };
      add(regions[0]);
      if (owner == trial.overlays.end()) { add(regions[6]); continue; }
      const auto& box = (*owner)->parameters.resolve_box;
      const auto boundary = std::min({x - box[0], y - box[1], box[0] + box[2] - 1 - x, box[1] + box[3] - 1 - y});
      add(regions[1]);
      add(regions[boundary < 4 ? 2 : boundary < 16 ? 3 : boundary < 32 ? 4 : 5]);
    }
  }
  Check(crop_edits == 0, "ROI-only exterior preserves the original frame");
  return {{"full", regions[0].Finish()}, {"core", regions[1].Finish()}, {"ring_0_3", regions[2].Finish()},
      {"ring_4_15", regions[3].Finish()}, {"ring_16_31", regions[4].Finish()}, {"interior_32_plus", regions[5].Finish()},
      {"periphery", regions[6].Finish()}, {"exterior_edited_pixels_without_base", crop_edits}};
}

inline int RunRoi(const char* project_id_path, const char* shader_path) {
  constexpr UINT W = 1920, H = 1080, ROUND_FRAMES = 12;
  const auto uniform = layout::MakeAxis(.5f, .2f, .1f, 1.f);
  const Constants full{.color_view = {0, 0, W, H}, .depth_view = {0, 0, W, H}, .motion_view = {0, 0, W, H},
      .work_size = {W, H}, .motion_to_uv = {1.f / W, 1.f / H}, .now_x = uniform, .now_y = uniform, .prev_x = uniform, .prev_y = uniform};
  const Rect core{946, 368, 256, 192};
  const Rect s1{888, 368, 128, 192}, s2{1132, 368, 128, 192};
  const std::vector<Rect> tiles{{946, 368, 128, 96}, {1074, 368, 128, 96}, {946, 464, 128, 96}, {1074, 464, 128, 96}};
  Json report{{"schema", "nr-nexus-foveated-roi-native/1"}, {"status", "Running"}, {"evidence", "NATIVE_GPU+NATIVE_NGX"},
      {"source_size", {W, H}}, {"workload", "real GPU Feature 18, synthetic unit SDR RGBA16F, same source/NR B request, Mask off"},
      {"geometry", "source-space expansion and disjoint 8px tapered core; padded scratch has zero texture origin; all model calls are separate"},
      {"quality", "paired full-frame NR target; original or low underlay, linear edit not applied twice; 4x4 spatial stride"},
      {"timing", "single direct queue full service from source ready to delivery CopyResource, packing/evaluating/composing also separate"},
      {"groups", Json::array()}};
  const auto save = [&] {
    std::ofstream file("foveated-nr-roi-native.json", std::ios::binary | std::ios::trunc);
    file << report.dump(2) << '\n';
    file.close();
    Check(!file.fail(), "foveated ROI evidence saved");
  };
  try {
    Gpu gpu(true, W, H);
    nr_edit_reuse_present_native_cases::Runtime runtime(gpu, project_id_path);
    report["runtime"] = {{"version", addon::direct_runtime_requirements.file_version}, {"sha256", addon::direct_runtime_sha256},
                        {"model_requested", MODEL}, {"internal_model", "unknown"}};
    ComPtr<IDXGIAdapter3> adapter;
    Check(SUCCEEDED(gpu.factory->EnumAdapterByLuid(gpu.device->GetAdapterLuid(), IID_PPV_ARGS(&adapter))), "foveated ROI adapter");
    DXGI_ADAPTER_DESC desc{};
    LARGE_INTEGER driver{};
    Check(SUCCEEDED(adapter->GetDesc(&desc)) && SUCCEEDED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &driver)), "ROI driver identity");
    report["adapter"] = {{"device", std::filesystem::path(desc.Description).string()}, {"driver_raw", driver.QuadPart}};
    report["process_pre_surface"] = Vram(adapter.Get());
    addon::stack_passes = 1;
    addon::control_mask_enabled = false;
    addon::look_mode = false;
    addon::use_auto_mask = false;
    Source source(gpu, W, H);
    Pipeline pipeline(gpu, std::filesystem::path(shader_path));
    GpuMarks marks(gpu, 25);
    Arm reference{"full", full};
    std::vector<RoiTrial> trials;
    const auto capture_full = [&] {
      const auto result = reference.Record(gpu, pipeline, source, marks);
      Submit(gpu);
      const auto elapsed = marks.FourArmRead();
      Check(NVSDK_NGX_SUCCEED(result), "ROI full reference accepts real Evaluate");
      gpu.Transition(source.target.Get(), COPY_IN, COPY_OUT);
      gpu.RecordTextureReadback(source.target.Get(), source.readback);
      gpu.Transition(source.target.Get(), COPY_OUT, COPY_IN);
      Submit(gpu);
      return std::pair{elapsed, gpu.ReadTexture(source.readback)};
    };
    try {
      reference.Create(gpu, source);
      for (const bool moving_window : {false, true}) {
        if (moving_window) {
          trials.push_back({"moving_roi_reproject_map", {core}, 32, false, true, false});
          trials.push_back({"moving_roi_reset_handle_history", {core}, 32, false, true, true});
          trials.push_back({"fixed_roi_static_scene", {core}, 32});
        } else {
          for (const auto& [name, halo] : std::array<std::pair<const char*, UINT>, 4>{{{"halo0", 0}, {"halo16", 16}, {"halo32", 32}, {"halo64", 64}}}) {
            trials.push_back({name, {core}, halo});
          }
          trials.push_back({"low_full_plus_roi", {core}, 32, true});
          trials.push_back({"two_disjoint_equal_core_area", {s1, s2}, 32});
          trials.push_back({"four_tiles_equal_core_area", tiles, 32});
          trials.push_back({"one_merged_disjoint_bounding_rect", {{s1[0], s1[1], s2[0] + s2[2] - s1[0], s1[3]}}, 32});
        }
        const auto started = addon::SteadyNowNs();
        report["groups"].push_back({{"condition", moving_window ? "stationary_scene_zero_MV_shifting_window" : "same_sequence_motion_and_disocclusion"},
            {"frames", Json::array()}, {"trials", Json::array()}, {"initial_process_vram", Vram(adapter.Get())}, {"warmup_frames", 4}});
        auto& group = report["groups"].back();
        for (auto& trial : trials) {
          trial.Create(gpu, source, full);
          uint64_t own_bytes = static_cast<uint64_t>(W) * H * 8;
          for (const auto& layer : trial.overlays) own_bytes += static_cast<uint64_t>(layer->parameters.work_size[0]) * layer->parameters.work_size[1] * 24;
          if (trial.base) own_bytes += 960ull * 540 * 24 + static_cast<uint64_t>(W) * H * 8;
          group["trials"].push_back({{"trial", trial.name}, {"core", trial.core}, {"halo", trial.halo}, {"low_full_view", trial.low_layer},
              {"box_motion", trial.moves}, {"box_motion_reset", trial.reset_moving}, {"owned_logical_texture_bytes", own_bytes},
              {"total_features", trial.overlays.size() + (trial.base ? 1 : 0)}, {"process_local_vram_after_this_creation", Vram(adapter.Get())}});
        }
        group["create_all_wall_ms"] = (addon::SteadyNowNs() - started) / 1e6;
        std::vector<std::vector<float>> previous_error(trials.size());
        std::vector<float> previous_depth;
        for (UINT frame = 0; frame < ROUND_FRAMES; ++frame) {
          source.Prepare(gpu, frame, false, moving_window);
          auto [gold, reference_pixels] = capture_full();
          Json row{{"frame", frame}, {"warmup", frame < 4}, {"source_camera", source.now.camera}, {"source_object", source.now.object},
                   {"full_reference", gold}, {"arms", Json::object()}};
          for (size_t order = 0; order < trials.size(); ++order) {
            const auto index = (frame + order) % trials.size();
            auto& trial = trials[index];
            auto [metrics, pixels] = trial.Execute(gpu, pipeline, source, marks, frame);
            metrics["order"] = order;
            if (!metrics["accepted"].get<bool>()) {
              row["arms"][trial.name] = std::move(metrics);
              group["frames"].push_back(std::move(row));
              Check(false, "native ROI layer rejected");
            }
            std::vector<float> next_error;
            metrics["quality"] = RoiMeasure(source, trial, reference_pixels, pixels, previous_error[index], previous_depth, next_error);
            previous_error[index] = std::move(next_error);
            row["arms"][trial.name] = std::move(metrics);
          }
          group["frames"].push_back(std::move(row));
          previous_depth = source.depths;
        }
        group["measured_process_vram"] = Vram(adapter.Get());
        for (auto& trial : trials) trial.Release();
        trials.clear();
        save();
      }
      reference.Release();
      runtime.Shutdown();
    } catch (...) {
      if (!gpu.submission_pending && SUCCEEDED(gpu.device->GetDeviceRemovedReason())) {
        gpu.list->Close();
        submission::OnCommandListReset(gpu.list.Get());
        submission::PruneCompletedGenerations();
        for (auto& trial : trials) trial.Release();
        reference.Release();
        if (runtime.sr_parameters != nullptr) runtime.Shutdown();
      }
      throw;
    }
    report["clean_gpu_and_sdk_release"] = true;
    report["status"] = "Measured";
    save();
    std::cout << "PASS foveated ROI NATIVE_GPU+NATIVE_NGX halo=0,16,32,64 placements=4 moving-window=3\n";
    return 0;
  } catch (const std::exception& error) {
    report["status"] = "Failed";
    report["failure"] = error.what();
    save();
    std::cerr << "FAIL foveated ROI " << error.what() << '\n';
    return 1;
  }
}
}  // namespace foveated_nr_native_cases
