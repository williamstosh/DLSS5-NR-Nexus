/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <string_view>

#include <funnel.hpp>
#include <temporal/amd_flow_plan.hpp>
#include <temporal/amd_flow_status.hpp>
#include <temporal/standalone_xefg_camera.hpp>
#include <temporal/standalone_source_frame.hpp>
#include <temporal_guides.hpp>
#include <scene_feed.hpp>
#include <temporal_media.hpp>

#include "standalone_xefg_camera_boundary_cases.hpp"

int main() {
#if defined(NR_NEXUS_DEV_CONTROL)
  std::cout << "Temporal guides fixture mode: DEV\n";
#else
  std::cout << "Temporal guides fixture mode: ordinary\n";
#endif
  namespace temporal = renodx::addons::dlss5::temporal_guides;
  namespace frame_policy = renodx::addons::dlss5::internal::present_frame_policy;
  unsigned checks = 0, failures = 0;
  const auto check = [&](bool result, std::string_view message) {
    ++checks;
    if (!result) {
      ++failures;
      std::cerr << "FAIL temporal guides: " << message << '\n';
    }
  };
  renodx::addons::dlss5::temporal_backend::standalone_xefg_camera::tests::CheckCameraDepthBoundary(check);
  {
    namespace backend = renodx::addons::dlss5::temporal_backend;
    using backend::AmdFlowFallback;
    using backend::AmdFlowRefinement;
    using backend::AmdFlowWriteStatus;
    using backend::MotionSourceDx12;
    const auto prior_failures = failures;
    constexpr backend::AnalysisExtent full{3840, 2160};
    constexpr backend::AnalysisExtent standard{960, 544};
    constexpr auto standard_plan = backend::dx12::PlanAmdFlow(standard, full);
    check(standard_plan.fallback == AmdFlowFallback::NONE && standard_plan.coarsest == 4
              && standard_plan.levels[0].windows == backend::AnalysisExtent{120, 68},
          "4K guides admit the standard analysis grid with one seed per eight analysis pixels");
    constexpr auto half_plan = backend::dx12::PlanAmdFlow({1920, 1080}, full);
    check(half_plan.fallback == AmdFlowFallback::NONE && half_plan.levels[3].extent.height == 135
              && half_plan.levels[4].extent.height == 68,
          "pyramid retains the partial row at half-source 4K");
    constexpr backend::AnalysisExtent custom{2240, 1264};
    constexpr auto custom_plan = backend::dx12::PlanAmdFlow(custom, full);
    constexpr auto small_grid = backend::MotionAnalysisExtent(full.width, full.height, 480);
    constexpr auto aliased_grid = backend::MotionAnalysisExtent(full.width, full.height, 479);
    constexpr auto below_reference = backend::dx12::PlanAmdFlow(small_grid, full);
    check(small_grid == backend::AnalysisExtent{480, 272} && aliased_grid == small_grid
              && below_reference.guide_revisit_limit == 1'310'720
              && backend::dx12::PlanAmdFlow(aliased_grid, full).guide_revisit_limit == below_reference.guide_revisit_limit
              && standard_plan.guide_revisit_limit == 2'097'152
              && half_plan.guide_revisit_limit == standard_plan.guide_revisit_limit
              && custom_plan.guide_revisit_limit == standard_plan.guide_revisit_limit,
          "guide revisits use both axes of the actual aligned grid and stay within the measured ceiling");
    constexpr auto reduced_cap = custom_plan.base_template_comparisons + 24 * backend::dx12::AMD_FLOW_RESTART_COMPARISONS;
    constexpr auto limited_plan = backend::dx12::PlanAmdFlow(custom, full, reduced_cap);
    check(limited_plan.fallback == AmdFlowFallback::NONE && limited_plan.restart_limit == 24
              && limited_plan.base_template_comparisons == custom_plan.base_template_comparisons
              && limited_plan.template_comparisons > reduced_cap,
          "a limit below worst-case work still admits a grid and caps actual restart requests");
    check(backend::dx12::FitsFixedAmdFlowBudget(custom_plan) && !backend::dx12::FitsFixedAmdFlowBudget(limited_plan),
          "the old receipt requires an immediately knowable tier while v2 admits a dynamically limited grid");
    constexpr auto contour_limited = backend::dx12::PlanAmdFlow(custom, full, reduced_cap, 4096);
    constexpr auto partial_tiles = backend::dx12::PlanAmdFlow(standard, {257, 129});
    check(contour_limited.fallback == AmdFlowFallback::NONE && contour_limited.restart_limit == 24
              && contour_limited.guide_tiles == 480 * 270 && contour_limited.contour_pixel_limit == 4096
              && partial_tiles.guide_tiles == 33 * 17 && partial_tiles.contour_pixel_limit == 257 * 129
              && partial_tiles.guide_revisit_limit == 257 * 129,
          "the independent contour limit uses the actual guide area and reserves tiles for partial edges");
    constexpr auto mandatory_only = backend::dx12::PlanAmdFlow(custom, full, custom_plan.base_template_comparisons);
    check(mandatory_only.fallback == AmdFlowFallback::NONE && mandatory_only.restart_limit == 0
              && mandatory_only.levels[0].step == 8,
          "zero restart capacity still preserves the finest search grid when mandatory work fits");
    constexpr auto grid_57 = backend::MotionAnalysisExtentAtScale(full.width, full.height, 57);
    constexpr auto grid_65 = backend::MotionAnalysisExtentAtScale(full.width, full.height, 65);
    constexpr auto grid_66 = backend::MotionAnalysisExtentAtScale(full.width, full.height, 66);
    constexpr auto plan_57 = backend::dx12::PlanAmdFlow(grid_57, full);
    constexpr auto plan_65 = backend::dx12::PlanAmdFlow(grid_65, full);
    constexpr auto plan_66 = backend::dx12::PlanAmdFlow(grid_66, full);
    constexpr auto full_plan = backend::dx12::PlanAmdFlow(full, full);
    check(grid_57 == backend::AnalysisExtent{2192, 1232} && plan_57.levels[0].step == 8
              && backend::dx12::FitsFixedAmdFlowBudget(plan_57),
          "local guide limits below the search cutoff are independent of mandatory search and restart capacity");
    check(grid_65 == backend::AnalysisExtent{2496, 1408} && grid_66 == backend::AnalysisExtent{2536, 1432}
              && plan_65.fallback == AmdFlowFallback::NONE && plan_65.levels[0].step == 8
              && plan_65.base_template_comparisons == 46'617'714 && plan_65.restart_limit == 19'198,
          "the former 4K percentage boundary retains its native analysis and local restart allowance");
    check(plan_66.fallback == AmdFlowFallback::NONE && plan_66.levels[0].step == 12
              && plan_66.levels[0].extent == grid_66 && plan_66.levels[0].windows == backend::AnalysisExtent{212, 120}
              && plan_66.base_template_comparisons == 25'197'390
              && plan_66.flow_cells == backend::AnalysisExtent{317, 179}
              && backend::dx12::FitsFixedAmdFlowBudget(plan_66),
          "sparser independent windows admit 66 percent without changing analysis or the native flow cells");
    check(full_plan.fallback == AmdFlowFallback::NONE && full_plan.levels[0].step == 16
              && full_plan.levels[0].extent == full && full_plan.flow_cells == backend::AnalysisExtent{480, 270}
              && full_plan.base_template_comparisons == 38'343'240 && backend::dx12::FitsFixedAmdFlowBudget(full_plan)
              && full_plan.guide_revisit_limit == plan_65.guide_revisit_limit,
          "4K original-source search stays inside the existing limits at the selected analysis and guide extent");
    constexpr auto small_plan = backend::dx12::PlanAmdFlow({64, 64}, {256, 128});
    check(small_plan.fallback == AmdFlowFallback::NONE && small_plan.coarsest == 1,
          "small grids use the deepest layer with usable search area");
    check(backend::dx12::PlanAmdFlow(full, full, 1).fallback == AmdFlowFallback::WORK_BUDGET
              && backend::dx12::PlanAmdFlow(standard, {4096, 2160}).fallback == AmdFlowFallback::WORK_BUDGET
              && backend::dx12::PlanAmdFlow({32, 32}, {256, 128}).fallback == AmdFlowFallback::UNSUPPORTED_GEOMETRY,
          "insufficient budget for even one window, guide allocation ceiling and unsupported geometry fail independently");
    check(backend::dx12::SupportsAmdFlowCrop({1920, 1080}, full, {3808, 2142})
              && !backend::dx12::SupportsAmdFlowCrop(standard, full, {832, 2142})
              && !backend::dx12::SupportsAmdFlowCrop(standard, full, {3808, 512})
              && backend::dx12::SupportsAmdFlowCrop({256, 128}, {255, 127}, {255, 127}),
          "fractional footprints may clamp to a texture edge, but cannot cross the active crop");
    const backend::FrameDx12 source{.source_generation = 5, .source_sequence = 6,
        .visible_x = 16, .visible_y = 8, .visible_width = 3808, .visible_height = 2142};
    auto receipt = backend::AmdFlowReceiptDx12{.requested = AmdFlowRefinement::HIGH, .actual = AmdFlowRefinement::HIGH,
        .product_id = 19, .source_generation = 5, .source_sequence = 6, .grid = standard};
    auto delivered = backend::OutputDx12{.source_generation = 5, .source_sequence = 6, .motion_ready = true};
    const auto known = backend::ObserveAmdAnalysis(standard, full, source, MotionSourceDx12::AMD_ESTIMATED, delivered, receipt);
    check(known.grid == standard && known.x == 16 && known.height == 2142 && known.refinement.product_id == 19,
          "requested tier follows the matching AMD product and visible area");
    check(backend::ObserveAmdAnalysis(standard, full, source, MotionSourceDx12::NATIVE, delivered, receipt).grid.width == 0
              && backend::ObserveAmdAnalysis(standard, full, source, MotionSourceDx12::NV_ESTIMATED, delivered, receipt).grid.width == 0,
          "native and NVIDIA products do not inherit the AMD receipt");
    receipt.source_sequence -= 1;
    check(backend::ObserveAmdAnalysis(standard, full, source, MotionSourceDx12::AMD_ESTIMATED, delivered, receipt)
              .refinement.product_id == 0,
          "a different source sequence cannot present a stale HQ product as current");
    receipt.source_sequence = 6;
    receipt.write_status = AmdFlowWriteStatus::WARMING;
    delivered.motion_ready = false;
    check(backend::ObserveAmdAnalysis(standard, full, source, MotionSourceDx12::AMD_ESTIMATED, delivered, receipt)
              .refinement.write_status == AmdFlowWriteStatus::WARMING,
          "an exact warm-up receipt identifies the producer without claiming a motion write");
    using backend::AmdFlowCompletionDx12;
    using backend::AmdFlowLocalWorkDx12;
    using backend::dx12::AmdFlowStatusSlot;
    static_assert(backend::ABI_VERSION == 4 && sizeof(backend::AmdFlowReceiptDx12) == 48
                  && sizeof(AmdFlowCompletionDx12) == 20 && sizeof(backend::AmdFlowLocalCompletionV1Dx12) == 80);
    static_assert(AmdFlowStatusSlot::SEARCH_WORK_OFFSET == 256 && AmdFlowStatusSlot::SEARCH_WORK_BYTES == 16
                  && AmdFlowStatusSlot::GUIDE_WORK_OFFSET == 272 && AmdFlowStatusSlot::GUIDE_WORK_BYTES == 40
                  && AmdFlowStatusSlot::READBACK_BYTES == 312);
    const AmdFlowCompletionDx12 provisional{.restart_limit = 8};
    std::array<uint32_t, AmdFlowStatusSlot::READBACK_BYTES / sizeof(uint32_t)> readback{};
    auto* search_work = readback.data() + AmdFlowStatusSlot::SEARCH_WORK_OFFSET / sizeof(uint32_t);
    auto* guide_work = readback.data() + AmdFlowStatusSlot::GUIDE_WORK_OFFSET / sizeof(uint32_t);
    const std::array<uint32_t, 4> search_counts{9, 8, 96, 64};
    const std::array<uint32_t, 10> guide_counts{64, 8, AmdFlowLocalWorkDx12::REVISITS_LIMIT, 7, 48, 7, 7, 3, 4, 1};
    std::copy(search_counts.begin(), search_counts.end(), search_work);
    std::copy(guide_counts.begin(), guide_counts.end(), guide_work);
    AmdFlowLocalWorkDx12 work;
    const auto high = backend::dx12::internal::ResolveAmdFlowCompletion(
        provisional, AmdFlowWriteStatus::WRITTEN, readback.data(), &work);
    check(high.actual == AmdFlowRefinement::HIGH && high.fallback == AmdFlowFallback::NONE
              && high.write_status == AmdFlowWriteStatus::WRITTEN && high.restart_requests == 9 && high.restart_limit == 8
              && work.available && work.restart_admitted == 8 && work.contour_requested_pixels == 96
              && work.contour_admitted_pixels == 64 && work.requested_taps == 64 && work.admitted_taps == 48
              && work.local_flags == AmdFlowLocalWorkDx12::REVISITS_LIMIT && work.applied_revisit_limit == 7
              && work.requested_revisits == 8 && work.admitted_revisits == 7 && work.executed_revisits == 7
              && work.motion_writes == 3 && work.confidence_only_writes == 4 && work.verified_unchanged == 1,
          "the completed tier retains verified writes under simultaneous local limits");
    const auto cut = backend::dx12::internal::ResolveAmdFlowCompletion(
        provisional, AmdFlowWriteStatus::SCENE_CHANGE, readback.data());
    check(cut.actual == AmdFlowRefinement::STANDARD && cut.fallback == AmdFlowFallback::NONE
              && cut.write_status == AmdFlowWriteStatus::SCENE_CHANGE,
          "the protected product keeps its scene-change status separate from local limits");
    guide_work[7] = 0;
    guide_work[2] |= AmdFlowLocalWorkDx12::TAPS_LIMIT;
    const auto confidence_only = backend::dx12::internal::ResolveAmdFlowCompletion(
        provisional, AmdFlowWriteStatus::WRITTEN, readback.data(), &work);
    check(confidence_only.actual == AmdFlowRefinement::HIGH && confidence_only.fallback == AmdFlowFallback::NONE
              && work.motion_writes == 0 && work.confidence_only_writes == 4,
          "verified confidence-only writes remain a local refinement");
    guide_work[8] = 0;
    const auto unchanged = backend::dx12::internal::ResolveAmdFlowCompletion(
        provisional, AmdFlowWriteStatus::WRITTEN, readback.data(), &work);
    check(unchanged.actual == AmdFlowRefinement::STANDARD && unchanged.fallback == AmdFlowFallback::NONE
              && work.available && work.verified_unchanged == 1,
          "same-value checks retain the base tier and carry separate completed work evidence");
    auto completion = backend::dx12::internal::ResolveAmdFlowCompletion(
        {.actual = AmdFlowRefinement::STANDARD, .fallback = AmdFlowFallback::WORK_BUDGET},
        AmdFlowWriteStatus::WRITTEN, readback.data(), &work);
    check(completion.actual == AmdFlowRefinement::STANDARD && completion.fallback == AmdFlowFallback::WORK_BUDGET
              && completion.restart_requests == 0 && !work.available,
          "pre-search rejection never claims local work");
    const auto fixed = backend::dx12::internal::ResolveAmdFlowCompletion(
        {.actual = AmdFlowRefinement::STANDARD, .fallback = AmdFlowFallback::SHADER_UNAVAILABLE},
        AmdFlowWriteStatus::WRITTEN, readback.data());
    check(fixed.actual == AmdFlowRefinement::STANDARD && fixed.fallback == AmdFlowFallback::SHADER_UNAVAILABLE
              && fixed.restart_requests == 0 && fixed.restart_limit == 0,
          "a fixed product retains its recorded tier and ignores dynamic readback words");
    receipt.actual = AmdFlowRefinement::PENDING;
    receipt.write_status = AmdFlowWriteStatus::UNKNOWN;
    backend::CompleteAmdFlowReceipt(&receipt, completion);
    check(receipt.requested == AmdFlowRefinement::HIGH && receipt.actual == AmdFlowRefinement::STANDARD
              && receipt.fallback == AmdFlowFallback::WORK_BUDGET && receipt.write_status == AmdFlowWriteStatus::WRITTEN
              && receipt.product_id == 19 && receipt.source_generation == 5 && receipt.source_sequence == 6
              && receipt.grid == standard,
          "completion updates observed facts and retains the original request and product identity");
    check(!backend::dx12::ReadAmdFlowCompletion(0, &completion)
              && !backend::dx12::ReadAmdFlowCompletion(receipt.product_id, &completion)
              && completion.actual == AmdFlowRefinement::STANDARD && completion.fallback == AmdFlowFallback::WORK_BUDGET
              && completion.write_status == AmdFlowWriteStatus::WRITTEN
              && completion.restart_requests == 0 && completion.restart_limit == 0,
          "unregistered products cannot overwrite the caller's completion");
    receipt.fallback = AmdFlowFallback::ANALYSIS_UNAVAILABLE;
    backend::CompleteAmdFlowReceipt(&receipt, high);
    check(receipt.actual == AmdFlowRefinement::HIGH && receipt.fallback == AmdFlowFallback::ANALYSIS_UNAVAILABLE,
          "GPU completion retains a known client-side fallback to a different analysis grid");
    using backend::AmdFlowCompletionState;
    check(backend::dx12::QueryAmdFlowCompletion(0, &completion) == AmdFlowCompletionState::UNAVAILABLE
              && backend::dx12::QueryAmdFlowCompletion(receipt.product_id, &completion) == AmdFlowCompletionState::UNAVAILABLE
              && backend::dx12::ReadAmdFlowWriteStatus(receipt.product_id) == AmdFlowWriteStatus::UNKNOWN,
          "zero and retired ids are unavailable on v2 and preserve the legacy write status contract");
    receipt.actual = AmdFlowRefinement::PENDING;
    receipt.write_status = AmdFlowWriteStatus::UNKNOWN;
    backend::ApplyAmdFlowObservation(&receipt, AmdFlowCompletionState::PENDING, {});
    check(receipt.actual == AmdFlowRefinement::PENDING && receipt.product_id == 19,
          "an in-flight product retains its pending tier");
    backend::ApplyAmdFlowObservation(&receipt, AmdFlowCompletionState::UNAVAILABLE, {});
    check(receipt.actual == AmdFlowRefinement::UNCONFIRMED && receipt.requested == AmdFlowRefinement::HIGH
              && receipt.fallback == AmdFlowFallback::ANALYSIS_UNAVAILABLE && receipt.product_id == 19
              && receipt.write_status == AmdFlowWriteStatus::UNKNOWN && receipt.grid == standard,
          "lost evidence terminates the pending tier and preserves the last known facts");
    receipt.actual = AmdFlowRefinement::STANDARD;
    receipt.product_id = 0;
    receipt.fallback = AmdFlowFallback::RESOURCES_UNAVAILABLE;
    backend::ApplyAmdFlowObservation(&receipt, AmdFlowCompletionState::UNAVAILABLE, {});
    check(receipt.actual == AmdFlowRefinement::STANDARD && receipt.fallback == AmdFlowFallback::RESOURCES_UNAVAILABLE,
          "a known same-grid fallback stays known when no status could be reserved");
    if (failures == prior_failures) {
      std::cout << "PASS AMD refinement budgets and product attribution\n";
    }
  }
  {
    using renodx::addons::dlss5::temporal_backend::StandaloneSourceFrame;
    const StandaloneSourceFrame observed{.frontend = 11, .application_color = 22,
        .buffer_generation = 3, .application_attempt = 4, .source_epoch = 5, .source_sequence = 6,
        .complete_scene = true};
    check(observed.Matches(11, 22, 3, 4, 5, 6), "current complete source binds the closed application base");
    check(!observed.Matches(11, 22, 3, 5, 5, 6), "missing source callback cannot pair old guides with a new base");
    check(!observed.Matches(11, 23, 3, 4, 5, 6) && !observed.Matches(11, 22, 4, 4, 5, 6),
          "buffer identity and generation cannot borrow another source");
    auto partial = observed;
    partial.complete_scene = false;
    check(!partial.Matches(11, 22, 3, 4, 5, 6), "a closed dirty base does not prove a complete pre-edit scene");
    check(!StandaloneSourceFrame{}.Matches(11, 22, 3, 4, 5, 6), "unobserved sources have no interpolation history");
  }
  {
    namespace camera = renodx::addons::dlss5::temporal_backend::standalone_xefg_camera;
    constexpr uint32_t width = 1664, height = 986;
    const auto make_tracks = [=](double yaw, double old_offset, double now_offset, double old_num, double now_num) {
      std::array<camera::Sample, 180> tracks{};
      constexpr double focal_y = 1.72;
      constexpr double focal_x = focal_y * height / width;
      const double c = std::cos(yaw), s = std::sin(yaw);
      uint32_t random = 50467;
      for (size_t i = 0; i < tracks.size(); ++i) {
        const double u = (static_cast<double>(i % 18) + .5) / 18.;
        const double v = (static_cast<double>(i / 18) + .5) / 10.;
        random = random * 1664525u + 1013904223u;
        const double z = 1. + 3.5 * static_cast<double>(random >> 8) / 16777216.;
        const double x = (2. * u - 1.) * z / focal_x;
        const double y = (1. - 2. * v) * z / focal_y;
        const double old_z = c * z - s * x + .051;
        tracks[i] = {.current_u = static_cast<float>(u), .current_v = static_cast<float>(v),
                     .previous_u = static_cast<float>((1. + focal_x * (c * x + s * z + .07) / old_z) * .5),
                     .previous_v = static_cast<float>((1. - focal_y * (y - .035) / old_z) * .5),
                     .current_depth = static_cast<float>(now_num / z - now_offset),
                     .previous_depth = static_cast<float>(old_num / old_z - old_offset),
                     .confidence = .92f, .visible = 1.f};
      }
      return tracks;
    };
    const auto initial_tracks = make_tracks(.13, .065, .091, .627, .561);
    const auto current_tracks = make_tracks(0., .091, .080, .561, .572);
    const camera::Pair predecessor{.previous = {11, 1}, .current = {11, 2}, .width = width, .height = height, .samples = initial_tracks};
    const camera::Pair current{.previous = {11, 2}, .current = {11, 3}, .width = width, .height = height, .samples = current_tracks};
    camera::Tracker tracker;
    check(tracker.Solve(current).code == camera::ResultCode::UNOBSERVABLE_CALIBRATION,
          "no-turn current fit cannot recover the projection without preceding calibration");
    check(!tracker.RecoverCompletedPredecessor({12, 2}, predecessor, {}),
          "a completed sample from another generation cannot seed the current fit");
    check(tracker.RecoverCompletedPredecessor(current.previous, predecessor, {})
              && tracker.HasAnchor(current.previous, width, height),
          "a completed immediate predecessor can seed projection after its own presentation cutoff");
    const auto fitted = tracker.Solve(current);
    check(fitted && fitted.frame == current.current && !fitted.reset_history
              && fitted.view != fitted.previous_view && fitted.held_out_inliers > 0,
          "recover only calibration and publish a newly fitted current frame");
    const auto missed_tracks = make_tracks(0., .080, .103, .572, .582);
    const auto resumed_tracks = make_tracks(0., .103, .089, .582, .555);
    const camera::Pair missed{.previous = {11, 3}, .current = {11, 4}, .width = width, .height = height, .samples = missed_tracks};
    const camera::Pair resumed{.previous = {11, 4}, .current = {11, 5}, .width = width, .height = height, .samples = resumed_tracks};
    check(tracker.RecoverCompletedPredecessor(resumed.previous, missed, {})
              && tracker.HasAnchor(resumed.previous, width, height),
          "keep verified calibration moving through a late frame that was not published");
    check(!tracker.RecoverCompletedPredecessor(predecessor.current, predecessor, {})
              && tracker.HasAnchor(resumed.previous, width, height),
          "an older completion cannot replace the newer confirmed calibration");
    const auto refitted = tracker.Solve(resumed);
    check(refitted && refitted.frame == resumed.current && refitted.view != refitted.previous_view
              && refitted.held_out_inliers > 0,
          "retain exact history but never publish a previous frame as the current one");
  }
  temporal::Frame first{
      .output = {.swapchain = 7, .device = 5, .generation = 1},
      .source = {.kind = frame_policy::SourceKind::APPLICATION, .source = 7, .generation = 1, .sequence = 1},
      .time = {.ticks = 0, .numerator = 1, .denominator = 1000},
      .region = {.width = 1920, .height = 1080}};
  temporal::Sequence sequence;
  {
    namespace feed = renodx::addons::dlss5::scene_feed;
    using feed::Source;
    const feed::Evidence complete{.motion = true, .depth = true, .jitter = true, .exact_view = true};
    feed::Demand guided{.nr = true, .fg = true, .allow_estimation = true};
    const auto idle = feed::Resolve(first, {.allow_estimation = true}, {});
    check(!idle.estimate_motion && !idle.native_depth && !idle.nr_usable, "color-only FG has no guide work");
    check(!idle.demand.WantsGameMotion() && idle.availability == feed::Availability::UNKNOWN
              && feed::Resolve(first, guided, {}).availability == feed::Availability::INSUFFICIENT,
          "a reader waiting for input is distinct from no observation");
    auto plan = feed::Resolve(first, guided, complete);
    check(plan.native_motion && plan.native_depth && !plan.estimate_motion && plan.reliable_pair,
          "matched native guides suppress redundant flow");
    auto forced = guided;
    forced.prefer_estimated_motion = true;
    plan = feed::Resolve(first, forced, complete);
    check(!plan.native_motion && plan.native_depth && plan.estimate_motion && plan.forced_flow,
          "a flow comparison is local to motion and retains real depth");
    auto nr_only = forced;
    nr_only.fg = false;
    plan = feed::Resolve(first, nr_only, complete);
    check(!plan.native_motion && plan.estimate_motion && plan.nr_usable && plan.forced_flow,
          "the same motion override applies with or without FG");
    nr_only.allow_estimation = false;
    plan = feed::Resolve(first, nr_only, complete);
    check(plan.native_motion && !plan.estimate_motion && !plan.forced_flow,
          "disabling estimation retains the saved preference without suppressing game data");
    plan = feed::Resolve(first, forced, {.depth = true, .depth_source = Source::DISCOVERED});
    check(plan.nr_usable && plan.estimate_motion && plan.native_depth && !plan.reliable_pair,
          "discovered depth is retained for NR and FG when motion needs estimation");
    plan = feed::Resolve(first, {.sr = true, .allow_estimation = true},
                         {.depth = true, .depth_source = Source::DISCOVERED});
    check(plan.native_depth && !plan.estimate_motion, "Present flow is too late for an in-game temporal pass");
    plan = feed::Resolve(first, {.nr = true, .sr = true, .allow_estimation = true},
                         {.depth = true, .depth_source = Source::DISCOVERED});
    check(plan.native_depth && plan.estimate_motion, "Present NR can still request missing motion independently");
    plan = feed::Resolve(first, {.sr = true, .allow_estimation = true, .sr_at_present = true}, complete);
    check(plan.native_motion && plan.native_depth && !plan.estimate_motion, "Present SR uses the available game pair");
    plan = feed::Resolve(first, {.sr = true, .sr_at_present = true}, complete);
    check(plan.native_motion && plan.native_depth && !plan.estimate_motion, "SDK inputs do not require an estimator");
    plan = feed::Resolve(first, {.sr = true, .allow_estimation = true, .sr_at_present = true},
                         {.depth = true, .depth_source = Source::DISCOVERED});
    check(!plan.native_motion && plan.native_depth && plan.estimate_motion, "Present SR estimates only missing M");
    plan = feed::Resolve(first, {.sr = true, .allow_estimation = true, .prefer_estimated_motion = true, .sr_at_present = true},
                         complete);
    check(!plan.native_motion && plan.native_depth && plan.estimate_motion && plan.forced_flow,
          "an explicit DEV comparison keeps real D");
    plan = feed::Resolve(first, {.sr = true, .fg = true, .allow_estimation = true, .sr_at_present = true}, complete);
    check(plan.native_motion && !plan.estimate_motion, "Present SR and FG share native motion");
    auto untrusted = complete;
    untrusted.exact_view = false;
    check(!feed::Resolve(first, guided, untrusted).reliable_pair, "a compatible intermediate is not an FG recommendation");
    untrusted = complete;
    untrusted.motion_source = Source::RECONSTRUCTED;
    plan = feed::Resolve(first, guided, untrusted);
    check(plan.reconstructed_motion && !plan.estimate_motion && !plan.native_motion && !plan.reliable_pair,
          "reconstruction supplies optional guides without a fake native pair");
    auto reset_consumer = first;
    reset_consumer.discontinuity = true;
    plan = feed::Resolve(reset_consumer, guided, untrusted);
    check(plan.reconstructed_motion && plan.native_depth && !plan.estimate_motion && !plan.reliable_pair,
          "resetting a consumer does not replace a current producer's reconstruction with flow");
    plan = feed::Resolve(first, {.nr = true}, untrusted);
    check(plan.nr_usable && plan.reconstructed_motion && !plan.reliable_pair,
          "valid reconstruction can supply NR without becoming native FG evidence");
    plan = feed::Resolve(first, {.nr = true, .allow_estimation = true, .prefer_estimated_motion = true}, untrusted);
    check(!plan.reconstructed_motion && plan.estimate_motion && plan.native_depth, "flow override retains discovered depth");
    auto sample = first;
    for (auto content : {temporal::Content::GENERATED, temporal::Content::REPEATED, temporal::Content::MEDIA}) {
      sample.content = content;
      plan = feed::Resolve(sample, guided, complete);
      const auto expected = content == temporal::Content::MEDIA ? feed::Availability::ABSENT : feed::Availability::UNKNOWN;
      check(!plan.native_motion && !plan.native_depth && !plan.reliable_pair && plan.availability == expected
                && plan.estimate_motion == (content == temporal::Content::MEDIA),
            "generated, repeated and media frames never borrow game guides");
    }
    sample = first;
    guided.sr = true;
    feed::Observe(first, 1, feed::Resolve(first, guided, {}), 1234);
    feed::Refine(first.output, 1, 1, {.motion = true, .jitter = true, .exact_view = true});
    feed::Refine(first.output, 1, 1, {.depth = true, .jitter = true, .exact_view = true});
    check(!feed::Read(first.output).plan.reliable_pair, "two separate readers cannot establish one verified pair");
    auto discovered = complete;
    discovered.depth_source = Source::DISCOVERED;
    discovered.motion_source = Source::DISCOVERED;
    feed::Refine(first.output, 1, 1, discovered);
    check(feed::Read(first.output).plan.reliable_pair, "an intact verified pair outranks two unrelated fragments");
    feed::Refine(first.output, 1, 1, complete);
    feed::Refine(first.output, 1, 1, discovered);
    check(feed::Read(first.output).plan.evidence.motion_source == Source::GAME
              && feed::Read(first.output).plan.evidence.depth_source == Source::GAME,
          "a verified game pair supersedes a discovered pair without mixing readers");
    feed::Record(first.output, 1, 1, feed::Consumer::NR, Source::GAME, Source::GAME);
    feed::Record(first.output, 2, 1, feed::Consumer::NR, Source::AMD, Source::PLANE);
    feed::Record(first.output, 1, 2, feed::Consumer::FG, Source::AMD, Source::PLANE);
    auto read = feed::Read(first.output);
    check(read.consumers[0].motion == Source::GAME && read.consumers[0].count == 1 && !read.consumers[2].count
              && feed::HasReliableNativePair(first.output, 1235) && !feed::HasReliableNativePair(first.output, 300'000'000),
          "observed input is not a receipt and recommendations expire");
    sample.source.sequence = 2;
    feed::Observe(sample, 1, feed::Resolve(sample, guided, {}), 1240);
    feed::Refine(first.output, 1, 1, complete);
    feed::Refine(first.output, 2, 2, complete);
    feed::Observe(first, 1, feed::Resolve(first, guided, complete), 1242);
    check(feed::Read(first.output).plan.availability == feed::Availability::LOST
              && !feed::HasReliableNativePair(first.output, 1243), "loss drops the suggestion and late evidence cannot revive it");
    sample.source.sequence = 3;
    feed::Observe(sample, 1, feed::Resolve(sample, guided, complete), 1250);
    check(feed::HasReliableNativePair(first.output, 1250), "current native inputs recover independently of the selected algorithm");
    feed::Record(first.output, 1, 2, feed::Consumer::GAME_TAA, Source::NONE, Source::NONE);
    check(feed::Read(first.output).LatestGameTaa(), "a delayed game TAA receipt belongs to its own base");
    feed::Record(first.output, 1, 3, feed::Consumer::SR, Source::RECONSTRUCTED, Source::DISCOVERED);
    feed::Record(first.output, 1, 1, feed::Consumer::SR, Source::GAME, Source::GAME);
    read = feed::Read(first.output);
    check(!read.LatestGameTaa() && read.consumers[1].sequence == 3 && read.consumers[1].count == 1,
          "an older writer cannot replace or double count a current SR receipt");
    sample.source.sequence = 4;
    sample.discontinuity = true;
    feed::Observe(sample, 1, feed::Resolve(sample, guided, complete), 1251);
    feed::Record(first.output, 1, 3, feed::Consumer::SR, Source::RECONSTRUCTED, Source::DISCOVERED);
    check(!feed::Read(first.output).consumers[1].count && !feed::Read(first.output).LatestGameTaa(),
          "a cut retires delayed writers even without a swapchain change");
    sample.discontinuity = false;
    for (uint64_t n = 5; n <= 13; ++n) {
      sample.source.sequence = n;
      feed::Observe(sample, 1, feed::Resolve(sample, guided, complete), 1251 + n);
    }
    feed::Record(first.output, 1, 5, feed::Consumer::SR, Source::RECONSTRUCTED, Source::DISCOVERED);
    check(!feed::Read(first.output).consumers[1].count, "reused base slots reject old receipts");
    feed::Record(first.output, 1, 13, feed::Consumer::NR, Source::GAME, Source::GAME);
    check(feed::AvailabilityAt(feed::Read(first.output), 1263) == feed::Availability::UNKNOWN
              && feed::AvailabilityAt(feed::Read(first.output), 1264 + feed::MAX_AGE_NS) == feed::Availability::VALID
              && feed::AvailabilityAt(feed::Read(first.output), 1265 + feed::MAX_AGE_NS) == feed::Availability::LOST,
          "recommendations track clock rollback and temporary loss without rewriting a plan");
    sample.source.sequence = 14;
    feed::Observe(sample, 1, feed::Resolve(sample, guided, complete), 1265 + feed::MAX_AGE_NS);
    feed::Record(first.output, 1, 13, feed::Consumer::SR, Source::GAME, Source::GAME);
    feed::Record(first.output, 1, 13, feed::Consumer::GAME_TAA, Source::NONE, Source::NONE);
    read = feed::Read(first.output);
    check(!read.Recent(feed::Consumer::NR, read.observed_ns) && !read.Recent(feed::Consumer::SR, read.observed_ns)
              && !read.Recent(feed::Consumer::GAME_TAA, read.observed_ns),
          "a newly observed base does not refresh deliveries recorded before or during a pause");
    const auto observe_next = [&](feed::Demand next) {
      ++sample.source.sequence;
      feed::Observe(sample, 1, feed::Resolve(sample, next, complete), 1265 + feed::MAX_AGE_NS + sample.source.sequence);
      return feed::Read(first.output);
    };
    feed::Record(first.output, 1, 14, feed::Consumer::NR, Source::GAME, Source::GAME);
    feed::Record(first.output, 1, 14, feed::Consumer::SR, Source::RECONSTRUCTED, Source::DISCOVERED);
    read = observe_next({.nr = true, .fg = true});
    check(read.Recent(feed::Consumer::NR, read.observed_ns) && !read.Recent(feed::Consumer::SR, read.observed_ns),
          "a disabled reader retires without hiding another reader on the same output");
    feed::Record(first.output, 1, 14, feed::Consumer::GAME_TAA, Source::NONE, Source::NONE);
    read = observe_next(guided);
    check(!read.Recent(feed::Consumer::SR, read.observed_ns) && !read.Recent(feed::Consumer::GAME_TAA, read.observed_ns)
              && read.consumers[1].count == 2,
          "re-enabling SR preserves history without showing late or previous deliveries");
    feed::Record(first.output, 1, 16, feed::Consumer::SR, Source::RECONSTRUCTED, Source::DISCOVERED,
                 {1280, 720, 1920, 1080});
    read = feed::Read(first.output);
    check(read.sr_size.Valid() && !read.sr_size.NativeSize() && read.sr_size.render_width == 1280,
          "an in-game writer provides its own measured input and output");
    guided.sr_at_present = true;
    read = observe_next(guided);
    check(!read.Recent(feed::Consumer::SR, read.observed_ns), "Present cannot claim an earlier in-game SR delivery");
    feed::Record(first.output, 1, 17, feed::Consumer::SR, Source::NVOF, Source::PLANE);
    read = feed::Read(first.output);
    check(read.Recent(feed::Consumer::SR, read.observed_ns) && read.consumers[1].motion == Source::NVOF
              && read.sr_size.NativeSize() && read.sr_size.render_width == sample.region.width,
          "Present becomes current after its own delivery");
    feed::Forget(first.output);
    check(!feed::HasReliableNativePair(first.output, 1265), "retiring a window retires all suggestions");
    renodx::addons::dlss5::temporal_backend::FrameDx12 frame{};
    auto* image = reinterpret_cast<ID3D12Resource*>(uintptr_t{1});
    const feed::Mapping crop{.view = {.x = 32, .y = 4, .width = 960, .height = 540}, .width = 1024, .height = 544};
    check(crop.BindMotion(&frame, image, -960.f, 540.f, false) && frame.motion_to_uv_x == -1.f
              && frame.motion_view_offset_x == .03125f && crop.BindDepth(&frame, image, true) && frame.native_depth_inverted,
          "valid pool subregion and units are independent of the output size");
    frame = {};
    check(!crop.BindMotion(&frame, image, 1.f, 1.f, true)
              && !crop.BindMotion(&frame, image, std::numeric_limits<float>::infinity(), 1.f, false)
              && !feed::Mapping{.view = {.x = UINT32_MAX, .width = 8, .height = 8}, .width = 32, .height = 32}
                      .BindDepth(&frame, image, false)
              && frame.native_motion == nullptr && frame.native_depth == nullptr,
          "missing jitter, invalid scales and overflowing rectangles leave no partial binding");
  }
  check(sequence.Observe(first) == temporal::Observation::NEW_FRAME && !sequence.pair.continuous, "zero timestamp is valid, first frame has no history");
  auto repeated = first;
  repeated.source.pass_begin = 2;
  check(sequence.Observe(repeated) == temporal::Observation::REPEATED && sequence.accepted == 1, "another stage is the same source frame");
  auto second = first;
  second.source.sequence = 2;
  second.time.ticks = 40;
  check(sequence.Observe(second) == temporal::Observation::NEW_FRAME && sequence.pair.continuous, "new application frame advances even when its pixels are identical");
  check(temporal::SourceIntervalMs(sequence.pair) == 0.f, "a Present interval does not supply SDK render time");
  auto generated = second;
  generated.content = temporal::Content::GENERATED;
  generated.source.sequence = 3;
  check(sequence.Observe(generated) == temporal::Observation::GENERATED && sequence.accepted == 2, "generated frame never advances source history");
  check(sequence.Observe(first) == temporal::Observation::STALE && sequence.accepted == 2, "late source cannot rewind history");
  auto slot = temporal::Interpolate(sequence.pair, .5f, .04L, .04L, .045L);
  check(slot && std::abs(slot->display_seconds - .06L) < 1e-8L, "content time maps into bounded delayed output clock");
  check(!temporal::Interpolate(sequence.pair, .5f, 0.L, .04L, .04L), "missed intermediate is not replayed late");
  check(!temporal::Interpolate(sequence.pair, .5f, .04L, .04L, .07L), "late computation does not displace timely base frame");
  {
    namespace feed = renodx::addons::dlss5::scene_feed;
    using feed::Consumer;
    using feed::Source;
    temporal::Signal estimate{.origin = temporal::Origin::ESTIMATED, .frame = second, .region = second.region, .ready = true};
    const auto estimate_source = [&] { return temporal::Current(estimate, second) ? Source::NVOF : Source::NONE; };
    for (auto consumer : {Consumer::NR, Consumer::SR, Consumer::FG}) {
      const auto mixed = feed::Select(consumer, estimate_source(), Source::GAME);
      check(mixed.usable && mixed.motion == Source::NVOF && mixed.depth == Source::GAME,
            "the same valid mixed inputs can supply each guided consumer");
      const auto automatic = feed::Select(consumer, Source::DISCOVERED, Source::GAME);
      check(automatic.usable && automatic.motion == Source::DISCOVERED && automatic.depth == Source::GAME,
            "identified motion and supplied game depth retain distinct provenance");
      const auto forced = feed::Select(consumer, Source::GAME, Source::DISCOVERED, true);
      check(forced.motion == (consumer == Consumer::NR ? Source::NEUTRAL : Source::NONE)
                && forced.depth == Source::DISCOVERED && forced.usable == (consumer == Consumer::NR),
            "a motion override cannot turn a missing estimate into native motion");
      const auto partial = feed::Select(consumer, Source::RECONSTRUCTED, Source::NONE);
      check(partial.motion == Source::RECONSTRUCTED && partial.usable == (consumer == Consumer::NR)
                && partial.depth == (consumer == Consumer::NR ? Source::PLANE : Source::NONE),
            "only NR may fill missing depth without an explicit consumer plane");
    }
    const feed::Evidence depth{.depth = true, .depth_source = Source::DISCOVERED};
    auto plan = feed::Resolve(second, {.nr = true, .sr = true, .fg = true, .allow_estimation = true}, depth);
    check(plan.estimate_motion && plan.native_depth && plan.nr_usable,
          "one estimate and discovered depth serve concurrent readers");
    plan = feed::Resolve(second, {.nr = true, .sr = true, .allow_estimation = true, .sr_at_present = true},
                         {.motion = true, .depth = true});
    check(!plan.estimate_motion && plan.native_depth && plan.native_motion, "Present SR and NR share game motion");
    plan = feed::Resolve(second, {.nr = true, .allow_estimation = true}, depth);
    check(plan.estimate_motion && plan.nr_usable, "turning FG off retains NR estimator demand");
    estimate.frame = first;
    check(feed::Select(Consumer::NR, estimate_source(), Source::NONE).motion == Source::NEUTRAL,
          "an old-frame field cannot be relabelled current");
  }
  const auto scaled = temporal::ScaleMotion({.x = -4.f, .y = 3.f}, 960, 540, 1920, 2160);
  check(scaled.x == -8.f && scaled.y == 12.f, "motion grid displacement scales once independently on each axis");
  const auto nearest = temporal::DeviceDepth(1.f, {}), farthest = temporal::DeviceDepth(0.f, {});
  check(nearest && farthest && *nearest == 1.f && *farthest == 0.f, "synthetic inverted Z preserves near/far order");
  check(!temporal::DeviceDepth(.5f, {.near_plane = 0.f}), "invalid projection has no made-up depth");
  check(!temporal::DeviceDepth(std::numeric_limits<float>::quiet_NaN(), {}), "invalid estimated depth is unavailable");
  auto cut = second;
  cut.source.sequence = 3;
  cut.time.ticks = 80;
  cut.discontinuity = true;
  check(sequence.Observe(cut) == temporal::Observation::NEW_FRAME && !sequence.pair.continuous, "cut shows current base without cross-shot interpolation");
  auto fourth = cut;
  fourth.source.sequence = 4;
  fourth.time.ticks = 120;
  fourth.discontinuity = false;
  check(sequence.Observe(fourth) == temporal::Observation::NEW_FRAME && sequence.pair.continuous, "next valid same-shot pair resumes normally");
  auto media = fourth;
  media.source.generation++;
  media.source.sequence = 1;
  media.time = {.ticks = -40, .numerator = 1, .denominator = 1000, .kind = temporal::ClockKind::MEDIA_PTS, .clock = 19};
  media.content = temporal::Content::MEDIA;
  check(sequence.Observe(media) == temporal::Observation::NEW_FRAME && !sequence.pair.continuous, "seek and source PTS restart independently of backend/display IDs");
  check(temporal::SourceIntervalMs(sequence.pair) == 0.f, "render time is unknown across a source clock change");
  temporal::Sequence source_clock;
  source_clock.Observe(media);
  auto next_media = media;
  next_media.source.sequence++;
  next_media.time.ticks = 0;
  check(source_clock.Observe(next_media) == temporal::Observation::NEW_FRAME
            && temporal::SourceIntervalMs(source_clock.pair) == 40.f,
        "adjacent source timestamps supply the interval in milliseconds");
  auto resize = media;
  resize.source.sequence++;
  resize.time.ticks = 0;
  resize.region = {.x = 32, .y = 16, .width = 1280, .height = 720};
  check(sequence.Observe(resize) == temporal::Observation::NEW_FRAME && !sequence.pair.continuous, "viewport change invalidates incompatible histories");
  namespace media_contract = renodx::addons::dlss5::temporal_media;
  media_contract::PresentationTiming timing;
  media_contract::Resolution playback{
      .frame = media, .metadata = {.public_pts = true}, .associated = true};
  const auto first_due = timing.Map(playback, 100'000, 1'000);
  check(first_due.base_due_qpc == 100'000 && first_due.clock == 0,
        "without a clock only observed relative timing is used");
  playback.frame.time.ticks += 80;
  const auto next_due = timing.Map(playback, 100'096, 1'000);
  check(next_due.base_due_qpc == 100'080 && next_due.clock == 0,
        "a late observation does not drag the relative media target");
  playback.clock = media_contract::ClockSample{.clock = 9, .media_100ns = 0, .rate = 2.f, .rate_known = true, .qpc_ticks = 90'000, .qpc_frequency = 1'000, .running = true};
  const auto clock_due = timing.Map(playback, 100'096, 1'000);
  check(clock_due.base_due_qpc == 90'020 && clock_due.clock == 9,
        "an actual associated clock and rate determine PTS display time");
  playback.metadata.public_pts = false;
  check(timing.Map(playback, 100'000, 1'000).base_due_qpc == 0,
        "a PTS-labelled frame without declared PTS does not supply a deadline");

  media_contract::Registry reader;
  const auto observed_source = reader.Open(20, 0);
  const media_contract::Resource observed_color{.handle = 24};
  reader.SetClock(observed_source, *playback.clock);
  const auto observe_body = [&](int64_t observed_ns, float luminance) {
    media_contract::BodyEvidence body{.valid_mask = UINT64_MAX, .observed_ns = observed_ns};
    body.luminance.fill(luminance);
    check(reader.Decoded(observed_source, observed_color, {.aperture = first.region})
              && reader.ObserveBody(observed_color, body),
          "known no-PTS texture supplies body evidence to the media registry");
    return reader.Resolve(observed_color, first);
  };
  media_contract::PresentationTiming observed_timing;
  temporal::Sequence observed_sequence;
  const auto observed_first = observe_body(1'000'000'000, .25f);
  const auto observed_anchor = observed_timing.Map(observed_first, 100'000, 1'000);
  check(observed_first.associated && observed_first.frame.time.kind == temporal::ClockKind::OBSERVED
            && !observed_first.metadata.public_pts && observed_first.clock
            && observed_sequence.Observe(observed_first.frame) == temporal::Observation::NEW_FRAME
            && !observed_sequence.pair.continuous && observed_anchor.base_due_qpc == 100'000 && observed_anchor.clock == 0,
        "first recognized body anchors the real base attempt without delay, an interpolation pair, or a media clock");
  const auto observed_repeat = observe_body(1'016'000'000, .25f);
  check(observed_repeat.repeated && observed_repeat.metadata.sample != observed_first.metadata.sample
            && observed_sequence.Observe(observed_repeat.frame) == temporal::Observation::REPEATED
            && observed_timing.Map(observed_repeat, 100'016, 1'000).base_due_qpc == observed_anchor.base_due_qpc,
        "a repeated body on a new delivery retains the original timing and history");
  const auto observed_next = observe_body(1'040'000'000, .75f);
  const int64_t early_qpc = 100'015, late_qpc = 100'025;
  const auto early = observed_timing.Map(observed_next, early_qpc, 1'000);
  const auto late = observed_timing.Map(observed_next, late_qpc, 1'000);
  const auto midpoint = (observed_anchor.base_due_qpc + early.base_due_qpc) / 2;
  check(observed_sequence.Observe(observed_next.frame) == temporal::Observation::NEW_FRAME
            && observed_sequence.pair.continuous && early_qpc < midpoint && late_qpc > midpoint
            && early.base_due_qpc == 100'040 && late.base_due_qpc == early.base_due_qpc
            && early.clock == 0 && late.clock == 0,
        "early and late arrivals of the same observed body use one fixed relative target, never a fabricated PTS");
  check(observed_timing.Map(observed_next, 100'055, 1'000).base_due_qpc == 100'040,
        "a body that misses its base target cannot shift that target into the future");
  reader.Reset(20);
  const auto observed_seek = observe_body(2'000'000'000, .50f);
  const auto seek_anchor = observed_timing.Map(observed_seek, 120'000, 1'000);
  check(observed_seek.frame.discontinuity && observed_sequence.Observe(observed_seek.frame) == temporal::Observation::NEW_FRAME
            && !observed_sequence.pair.continuous && seek_anchor.base_due_qpc == 120'000 && seek_anchor.clock == 0,
        "seek establishes an independent observed start at the actual owner time");
  const auto after_seek = observe_body(2'040'000'000, .85f);
  const auto observed_reclocked = observed_timing.Map(after_seek, 240'000, 2'000);
  check(!after_seek.frame.discontinuity && observed_reclocked.base_due_qpc == 240'000 && observed_reclocked.clock == 0,
        "an incompatible performance counter basis cannot reuse the previous observed anchor");
  check(observed_timing.Map(reader.Resolve({.handle = 666}, first), 130'000, 1'000).base_due_qpc == 0,
        "an unassociated application frame cannot invent an observed media timeline");
  const auto reader_source = reader.Open(19, 0);
  const auto delivered = [&](uintptr_t handle, int64_t pts) {
    const media_contract::Resource color{.handle = handle};
    reader.Decoded(reader_source, color, {.time = {.ticks = pts, .numerator = 1, .denominator = 1000},
                                          .aperture = first.region, .public_pts = true});
    return reader.Resolve(color, first);
  };
  temporal::Sequence media_sequence;
  const auto media_first = delivered(21, 0);
  const auto media_repeat = delivered(22, 0);
  const auto media_next = delivered(23, 40);
  check(media_sequence.Observe(media_first.frame) == temporal::Observation::NEW_FRAME
            && media_repeat.metadata.sample != media_first.metadata.sample && media_repeat.repeated
            && temporal::SameContent(media_first.frame, media_repeat.frame)
            && media_sequence.Observe(media_repeat.frame) == temporal::Observation::REPEATED
            && media_sequence.Observe(media_next.frame) == temporal::Observation::NEW_FRAME
            && media_sequence.accepted == 2 && media_sequence.pair.continuous,
        "reissued public media PTS on a different resource preserves sequence and the next pair");
  namespace nexus = renodx::addons::dlss5;
  nexus::FunnelInputs window;
  window.hooks_enabled = window.nr_enabled = window.runtime_available = true;
  window.present_hook = true;
  window.api = nexus::SessionApi::kVulkan;
  window.nr_feature_ready = true;
  window.seen = window.eligible = window.injected = window.submitted_ok = 2;
  const auto presenting = nexus::ComputeNrVerdict(window);
  check(presenting.state == nexus::NrState::kEngaged && std::string_view(presenting.path) == "present",
        "Vulkan window-owned NR reports the actual Present route without a game SR hook");
  window.present_hook = false;
  const auto inline_path = nexus::ComputeNrVerdict(window);
  check(inline_path.state == nexus::NrState::kNotEngaged && std::string_view(inline_path.path) == "inline",
        "ordinary Vulkan inline NR still needs a game producer");
  std::cout << "Temporal guides contracts: " << checks << " checks, " << failures << " failures\n";
  return failures == 0 ? 0 : 1;
}
