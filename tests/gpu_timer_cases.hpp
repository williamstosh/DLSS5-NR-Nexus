/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <exception>
#include <iostream>
#include <utility>
#include <vector>

#include "gpu_completion_cases.hpp"

// Included after the native WARP host and GPU-copy model stand-ins.
namespace gpu_timer_cases {
namespace addon = renodx::addons::dlss5;
namespace timers = addon::gpu_timers;
using State = timers::SampleState;

int Run() {
  try {
    gpu_comparison_cases::Run();
    reshade::internal::get_reshade_module_handle(GetModuleHandleW(nullptr));
    ComPtr<ID3D12Debug> debug;
    if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) debug->EnableDebugLayer();
    Gpu gpu;
    timers::comparison_settings = native::comparison_ui::CaptureSettings;
    Check(!timers::ComparisonActive(), "normal timing identity does not require A/B capture");
    std::cout << "TIMER fixed CPU storage: segment=" << sizeof(timers::Segment)
              << " pass=" << sizeof(timers::PassStats) << " snapshot=" << sizeof(timers::Stats)
              << " ring=" << sizeof(timers::internal::segments)
              << " display_windows=" << sizeof(timers::internal::display_windows) << " bytes\n";
    model_gpu = &gpu;
    ComPtr<ID3D12InfoQueue> info;
    gpu.device.As(&info);
    Check(native::InstallQueueCompletionHooks(gpu.queue.Get()), "timer queue hooks");
    Check(native::InstallCommandListStateHooks(gpu.list.Get()), "timer list hooks");

    // Gpu::Submit prunes without preserving timer receipts. Use the production
    // queue hooks, wait on real GPU completion, then close the generation by Reset.
    bool keep_policy = false;
    const auto finish = [&](uint32_t submissions = 1, bool preserve = true, bool poll = true) {
      Check(SUCCEEDED(gpu.list->Close()), "timer close");
      ID3D12CommandList* lists[]{gpu.list.Get()};
      // Replay keeps the recording generation, but D3D12 requires the prior
      // execution to finish first. Zero-submission discard probes still drain.
      for (uint32_t i = 0; i < std::max(1u, submissions); ++i) {
        if (i < submissions) {
          gpu.queue->ExecuteCommandLists(1, lists);
        }
        Check(SUCCEEDED(gpu.queue->Signal(gpu.fence.Get(), ++gpu.serial)), "timer completion signal");
        HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        Check(event != nullptr, "timer completion event");
        const auto signal = gpu.fence->SetEventOnCompletion(gpu.serial, event);
        const auto wait = (SUCCEEDED(signal) ? WaitForSingleObject(event, 10000) : WAIT_FAILED);
        CloseHandle(event);
        Check(wait == WAIT_OBJECT_0, "timer bounded GPU completion");
      }
      if (poll) {
        const auto before_close = timers::published_segments;
        timers::Poll(true, false);
        Check(timers::published_segments == before_close, "GPU complete but replayable generation cannot publish");
      }
      Check(SUCCEEDED(gpu.allocator->Reset()), "timer allocator reset");
      Check(SUCCEEDED(gpu.list->Reset(gpu.allocator.Get(), nullptr)), "timer generation reset");
      if (preserve) {
        if (keep_policy) {
          native::RunLifecycleTick(0, false);
        } else {
          native::DrainRetiredResources(true);
        }
      } else {
        submission::PruneCompletedGenerations();
      }
      if (poll) timers::Poll(true, false);
      gpu.uploads.clear();
    };
    finish();
    gpu_completion_cases::Run(gpu, finish);

    Check(timers::Begin(gpu.list.Get(), gpu.device.Get(), "present", 16, 16, 0, 1, true, true),
          "XeFG diagnostic starts before the private-color staging");
    const auto service_index = timers::internal::current.idx;
    Check(timers::Begin(gpu.list.Get(), gpu.device.Get(), "present", 16, 16, 0, 1, true)
              && timers::internal::current.idx == service_index,
          "XeFG core joins the same segment without overwriting its service start");
    timers::SetPass(0, 0, 2, 16, 16, 16, 16);
    for (const auto slot : {timers::kSlotCopyInEnd, timers::PassEncodeStart(0), timers::PassEncodeEnd(0),
             timers::PassEvalStart(0), timers::PassEvalEnd(0), timers::PassResolveEnd(0),
             timers::kSlotCopyBackEnd}) timers::Mark(gpu.list.Get(), slot);
    timers::End(gpu.list.Get());
    Check(timers::internal::current.active && !timers::internal::segments[service_index].recorded,
          "core End defers query resolve and ownership registration until service writeback");
    timers::End(gpu.list.Get(), true);
    Check(!timers::internal::current.active && timers::internal::segments[service_index].recorded
              && timers::internal::segments[service_index].service_list == nullptr,
          "service End freezes both spans and releases the borrowed command-list identity");
    finish();
    Check(timers::stats.valid && timers::stats.service_total_us >= timers::stats.total_us
              && std::abs(static_cast<int64_t>(timers::stats.service_total_us)
                      - timers::stats.total_us - timers::stats.staging_us - timers::stats.writeback_us) <= 2,
          "single completed Service proof keeps the outer and core GPU intervals consistent");

    Check(timers::Begin(gpu.list.Get(), gpu.device.Get(), "preSR", 16, 16), "start-only timer begin");
    const auto start_only = timers::internal::current.idx;
    timers::End(gpu.list.Get());
    Check(timers::internal::segments[start_only].recorded
              && !submission::ResourceReleasable(&timers::internal::segments[start_only]),
          "maturation exit retains its start-only query slot until the recording closes");
    finish();
    Check(!timers::stage_stats[0].valid && timers::stage_stats[0].state == State::INVALID_TIMESTAMPS,
          "start-only GPU recording retires safely without an invented span");

    const auto record = [&](bool measure = true) {
      Check(timers::Begin(gpu.list.Get(), gpu.device.Get(), "postSR", 16, 16, 0,
                (measure ? 2u : 1u), measure), "timer begin");
      timers::SetPass(0, 0, 1, 16, 16, 16, 16);
      for (const auto slot : {timers::PassEncodeStart(0), timers::PassEncodeEnd(0),
               timers::PassEvalStart(0), timers::PassEvalEnd(0), timers::PassResolveEnd(0),
               timers::kSlotCopyBackEnd}) timers::Mark(gpu.list.Get(), slot);
      timers::End(gpu.list.Get());
    };
    // Production can record the next frame before the lifecycle poll consumes
    // the previous closed recording. A pending newer frame is not a result.
    timers::stage_stats[1] = {};
    record();
    static std::vector<std::pair<timers::Stats, uint64_t>> raw_observations;
    raw_observations.clear();
    const auto previous_observer = timers::raw_observer;
    timers::raw_observer = [](const timers::Stats& sample, uint64_t token) {
      raw_observations.emplace_back(sample, token);
    };
    timers::internal::segments[timers::internal::current.idx].diagnostic_token = 73;
    const auto delayed_sequence = timers::internal::segments[timers::internal::current.idx].sequence;
    const auto delayed_published = timers::published_segments;
    finish(1, true, false);
    record();
    Check(timers::stage_stats[1].state == State::PENDING
              && timers::stage_stats[1].sequence > delayed_sequence,
          "newer recording is pending before older completion is polled");
    timers::Poll(true, false);
    Check(timers::stage_stats[1].valid && timers::stage_stats[1].sequence == delayed_sequence
              && timers::stats.valid && timers::stats.sequence == delayed_sequence
              && timers::published_segments == delayed_published + 1,
          "newer pending recording cannot suppress an older proven GPU measurement");
    Check(raw_observations.size() == 1 && raw_observations[0].second == 73
              && raw_observations[0].first.valid && raw_observations[0].first.samples == 1
              && raw_observations[0].first.sequence == delayed_sequence,
          "raw observer receives the original GPU-complete sample before display averaging");
    timers::Segment old_rejection;
    std::strcpy(old_rejection.path, "postSR");
    old_rejection.diagnostic_token = 74;
    timers::internal::Reject(old_rejection, State::EXPIRED);
    Check(raw_observations.size() == 2 && raw_observations.back().second == 74
              && !raw_observations.back().first.valid && raw_observations.back().first.state == State::EXPIRED,
          "raw observer retains an older rejected recording even when the display has a newer result");
    timers::raw_observer = previous_observer;
    finish(0);
    timers::execution_stats[1] = {};
    record(false);
    const auto completion_sequence = timers::internal::segments[timers::internal::current.idx].sequence;
    finish(1, true, false);
    record(false);
    Check(timers::execution_stats[1].state == State::PENDING
              && timers::execution_stats[1].sequence > completion_sequence,
          "newer completion-only recording is pending before lifecycle poll");
    timers::Poll(true, false);
    Check(timers::execution_stats[1].valid
              && timers::execution_stats[1].sequence == completion_sequence
              && timers::execution_stats[1].total_us == 0
              && timers::published_segments == delayed_published + 1,
          "newer pending recording cannot suppress older completion proof or invent GPU time");
    finish(0);
    record(false);
    const auto old_completion = timers::internal::segments[timers::internal::current.idx];
    finish(1, true, false);
    auto terminal = old_completion;
    terminal.sequence = ++timers::internal::next_sequence;
    timers::internal::Reject(terminal, State::DISCARDED);
    record(false);
    timers::Poll(true, false);
    Check(!timers::execution_stats[1].valid
              && timers::execution_stats[1].state == State::PENDING,
          "new pending completion cannot resurrect a proof older than a terminal result");
    finish(0);
    record();
    timers::Poll(true, false);
    Check(!timers::stats.valid && timers::stats.state == State::PENDING, "unsubmitted recording stays pending");
    finish(0);
    Check(!timers::stats.valid && timers::stats.state == State::DISCARDED, "Reset discards unsubmitted timer");
    record();
    const auto published = timers::published_segments;
    const auto recorded_identity = timers::internal::segments[timers::internal::current.idx].comparison.identity;
    Check(recorded_identity.configuration_generation == native::configuration_generation.load()
              && recorded_identity.settings_hash != 0 && !timers::ComparisonActive(),
          "ordinary timing freezes production settings identity without A/B capture");
    finish(1, true, false);
    Check(timers::published_segments == published, "CPU recording and GPU completion do not publish without Poll");
    timers::Poll(true, false);
    Check(timers::stats.valid && timers::stats.state == State::VALID
              && timers::published_segments == published + 1 && timers::stats.queue == gpu.queue.Get(),
          "closed single real queue submission publishes with its frequency");
    Check(timers::stats.identity == recorded_identity,
          "published ordinary GPU sample retains recording identity");
    Check(timers::stats.recorded_ns > 0 && timers::stats.recorded_ns <= timers::stats.measured_ns,
          "ordinary timing preserves recording age independently of delayed completion");
    Check(timers::stats.passes[1].state == State::NOT_EXECUTED && timers::stats.passes[1].total_us == 0
              && timers::stats.passes[2].total_us == 0 && timers::stats.passes[3].total_us == 0
              && !timers::stats.passes[0].look_measured,
          "unexecuted later passes have no invented GPU time");
    record();
    finish(2);
    Check(!timers::stats.valid && timers::stats.state == State::REPLAYED
              && timers::published_segments == published + 1,
          "two GPU executions of one recorded list reject replay without another model API call");
    record();
    finish(1, false);
    Check(!timers::stats.valid && timers::stats.state == State::PROOF_UNAVAILABLE,
          "completed generation without preserved receipt cannot publish");

    record();
    const auto parked = timers::internal::current.idx;
    const auto parked_sequence = timers::internal::segments[parked].sequence;
    timers::internal::head = parked;
    record();
    Check(timers::internal::current.idx != parked
              && timers::internal::segments[parked].sequence == parked_sequence,
          "bounded slot scan skips a parked recording and uses another free slot");
    finish(0);

    for (uint32_t i = 0; i < timers::kSegmentDepth; ++i) record();
    const auto occupied = timers::internal::head;
    const auto sequence = timers::internal::segments[occupied].sequence;
    for (uint64_t tick = 0; tick < timers::kStaleTicks; ++tick) timers::Poll(true, false);
    Check(timers::stats.state == State::EXPIRED && !timers::stats.valid,
          "unsubmitted samples expire after 64 lifecycle ticks");
    Check(!timers::Begin(gpu.list.Get(), gpu.device.Get(), "postSR", 16, 16)
              && timers::internal::segments[occupied].recorded
              && timers::internal::segments[occupied].sequence == sequence,
          "expired replayable recording still reserves query and readback slots");
    finish();
    Check(timers::published_segments == published + 1 && !timers::internal::segments[occupied].recorded,
          "late actual completion releases expired slots without publishing stale values");
    record();
    finish();
    Check(timers::stats.valid, "closed expired ring is reusable");
    native::enabled.store(true);
    native::hooks_enabled.store(true);
    native::workset_free_policy.store(1);
    keep_policy = true;
    for (uint32_t i = 0; i < timers::kSegmentDepth + 2; ++i) {
      record();
      finish();
      Check(timers::stage_stats[1].valid,
            "Keep policy lifecycle advances timer receipts without draining worksets or exhausting slots");
    }
    keep_policy = false;
    native::workset_free_policy.store(0);
    std::cout << "PASS timer recording proofs: pending, discard, single, replay, missing receipt, expiry and slot retention\n";

    native::enabled.store(true);
    native::hooks_enabled.store(true);
    native::dedupe_mode.store(addon::kDedupePerEvaluate);
    native::stack_passes.store(2);
    native::nr_follow_input_res.store(false);
    native::nr_resolution_scale.store(1.f);
    native::gpu_timers_enabled.store(true);
    native::codec_mode.store(0);
    native::feed_mode.store(0);
    native::look_mode.store(false);
    native::look_accumulation_mode.store(0);
    native::chained_temporal_history.store(true);
    native::transfer_strength.store(1.f);
    native::color_strength.store(1.f);
    native::intensity.store(.5f);
    native::preset.store(1);
    for (uint32_t pass = 0; pass < 3; ++pass) {
      native::pass_follow[pass].store(false);
      native::pass_intensity[pass].store(.75f);
      native::pass_preset[pass].store(2);
      native::pass_stage[pass].store(0);
      native::pass_transfer_strength[pass].store(1.f);
      native::pass_color_strength[pass].store(1.f);
      native::pass_look_result[pass].follow.store(true);
      native::pass_resolution_mode[pass].store(2);
      native::pass_resolution_scale[pass].store(.67f);
    }
    native::direct_api.module = GetModuleHandleW(nullptr);
    native::direct_api.create = stage_execution_cases::Create;
    native::direct_api.evaluate = stage_execution_cases::Evaluate;
    native::direct_api.release = ReleaseModel;
    native::direct_load_state = native::DirectLoadState::Ready;
    native::direct_device = gpu.device.Get();
    native::direct_device->AddRef();
    native::direct_device_native = gpu.device.Get();
    native::direct_runtime_requirements.dual_models = true;
    native::parameter_runtime_ready = true;
    native::core_allocate_parameters = addon::bridge::AllocateOwnedParameters;
    native::core_destroy_parameters = addon::bridge::DestroyOwnedParameters;
    stage_execution_cases::capture_model_output = true;
    const auto texture = [&](DXGI_FORMAT format, bool output) {
      const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
      const D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
          .Width = 16, .Height = 16, .DepthOrArraySize = 1, .MipLevels = 1, .Format = format,
          .SampleDesc = {1, 0}, .Flags = (output ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE)};
      ComPtr<ID3D12Resource> result;
      Check(SUCCEEDED(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
          D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&result))), "timer fixture texture");
      gpu.Write(result.Get(), 96);
      gpu.Transition(result.Get(), D3D12_RESOURCE_STATE_COMMON,
          output ? D3D12_RESOURCE_STATE_UNORDERED_ACCESS : NATIVE_INPUT_STATE);
      return result;
    };
    auto source = texture(DXGI_FORMAT_R8G8B8A8_UNORM, false);
    auto output = texture(DXGI_FORMAT_R8G8B8A8_UNORM, true);
    auto depth = texture(DXGI_FORMAT_R32_FLOAT, false);
    auto motion = texture(DXGI_FORMAT_R16G16_FLOAT, false);
    finish();
    addon::bridge::OwnedParameters parameters;
    parameters.Set(NVSDK_NGX_Parameter_Color, source.Get());
    parameters.Set(NVSDK_NGX_Parameter_Output, output.Get());
    parameters.Set(NVSDK_NGX_Parameter_Depth, depth.Get());
    parameters.Set(NVSDK_NGX_Parameter_MotionVectors, motion.Get());
    parameters.Set(NVSDK_NGX_Parameter_Width, 16u);
    parameters.Set(NVSDK_NGX_Parameter_Height, 16u);
    parameters.Set(NVSDK_NGX_Parameter_OutWidth, 16u);
    parameters.Set(NVSDK_NGX_Parameter_OutHeight, 16u);
    parameters.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width, 16u);
    parameters.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height, 16u);
    parameters.Set(NVSDK_NGX_Parameter_DLSS_Feature_Create_Flags, 0u);
    parameters.Set(NVSDK_NGX_Parameter_MV_Scale_X, 1.f);
    parameters.Set(NVSDK_NGX_Parameter_MV_Scale_Y, 1.f);
    parameters.Set(NVSDK_NGX_Parameter_Reset, 0u);
    const auto* handle = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0x71000});
    native::RegisterCreatedFeatureLocked(handle, native::kFeatureDlss, &parameters);
    for (const bool mixed : {false, true}) {
      native::hook_point.store(mixed ? native::kHookRender : native::kHookUpscaled);
      native::pass_stage[0].store(mixed ? 2u : 0u);
      uint32_t steady = 0;
      for (uint32_t attempt = 0; attempt < native::kContractDebounceFrames + 40 && steady < 2; ++attempt) {
        timers::comparison.Reset();
        timers::comparison_settings = native::comparison_ui::CaptureSettings;
        native::comparison_ui::CaptureSettings(&timers::comparison_capture_settings);
        const auto min_sequence = timers::internal::next_sequence + 1;
        Check(timers::comparison.Start(true, mixed ? 3 : 2, timers::NowNs(), min_sequence),
              "production A/B recording contract starts before actual NR commands");
        stage_execution_cases::evaluations.clear();
        const auto original = stage_execution_cases::Capture(gpu, source.Get(), NATIVE_INPUT_STATE);
        {
          const addon::EvaluateChainScope chain;
          if (mixed) {
            native::PreSrSwap swap;
            native::ProcessInlinePreSR(gpu.list.Get(), handle, &parameters, swap);
            auto* consumed = native::GetD3D12Resource(&parameters, NVSDK_NGX_Parameter_Color);
            const auto state = (swap.result != nullptr ? native::kPreSrReadable : NATIVE_INPUT_STATE);
            gpu.Transition(consumed, state, D3D12_RESOURCE_STATE_COPY_SOURCE);
            gpu.Transition(output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_DEST);
            const D3D12_TEXTURE_COPY_LOCATION from{.pResource = consumed, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
            const D3D12_TEXTURE_COPY_LOCATION to{.pResource = output.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
            gpu.list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
            gpu.Transition(consumed, D3D12_RESOURCE_STATE_COPY_SOURCE, state);
            gpu.Transition(output.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            native::RestorePreSrColor(&parameters, swap);
          }
          native::ProcessInline(gpu.list.Get(), handle, &parameters);
        }
        const auto after = stage_execution_cases::Capture(gpu, source.Get(), NATIVE_INPUT_STATE);
        const auto delivered = stage_execution_cases::Capture(gpu, output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        for (auto& window : timers::internal::display_windows) window.updated_ns = 0;
        finish();
        Check(original.Pixels() == after.Pixels()
                  && native::GetD3D12Resource(&parameters, NVSDK_NGX_Parameter_Color) == source.Get(),
              "production path preserves source bytes and restores SR Color");
        const auto& calls = stage_execution_cases::evaluations;
        if (calls.size() != 2 || calls[0].input.width != 16 || calls[1].input.width != 11) continue;
        uint32_t bound_stages = 0;
        for (const auto& segment : timers::internal::segments) {
          const auto& captured = segment.comparison;
          if (segment.sequence < min_sequence || captured.sequence == 0) continue;
          Check(captured.identity.device_session != 0 && captured.identity.source_generation != 0
                    && captured.identity.configuration_generation == native::configuration_generation.load()
                    && captured.identity.sr_width == 16 && captured.identity.sr_height == 16
                    && captured.identity.out_width == 16 && captured.identity.out_height == 16
                    && captured.pass_count == (mixed ? 1u : 2u),
                "actual recording freezes source, device, configuration, SR/display and group identity");
          bound_stages |= 1u << captured.stage;
        }
        Check(bound_stages == (mixed ? 3u : 2u), "comparison identity preserves actual same/cross-stage grouping");
        for (uint32_t pass = 0; pass < 2; ++pass) {
          const auto& timing = timers::stage_stats[mixed && pass == 0 ? 0 : 1];
          const auto& layer = timing.passes[mixed ? 0 : pass];
          const auto& call = calls[pass];
          Check(timing.valid && layer.state == State::VALID && layer.id == pass
                    && layer.model == stage_execution_cases::presets.at(call.handle)
                    && layer.model == pass + 1 && layer.width == call.input.width
                    && layer.height == call.input.height && layer.output_width == call.output.width
                    && layer.output_height == call.output.height,
                "proven timer snapshot matches actual A1/B2 model parameters and 16/11 GPU extents");
          Check(call.input.Pixels() == call.output.Pixels(), "GPU identity model actually delivers its input");
          if (mixed) Check(timing.passes[1].state == State::NOT_EXECUTED && timing.passes[1].total_us == 0,
              "each separated stage uses local slot zero and keeps its global pass identity");
        }
        const auto pixels = delivered.Pixels();
        const auto samples = std::array{timers::stage_stats[0], timers::stage_stats[1], timers::stage_stats[2]};
        std::array<bool, 3> current{};
        for (size_t stage = 0; stage < samples.size(); ++stage) {
          current[stage] = native::CurrentGpuSample(samples[stage], timers::NowNs());
        }
        const auto total = addon::SummarizeMonitorGpu(native::RequestedStagePlan(), samples, current, {1, 2, 0, 0});
        const uint64_t expected_us = samples[1].total_us + (mixed ? static_cast<uint64_t>(samples[0].total_us) : 0);
        if (!current[1] || (mixed && !current[0])) {
          Check(!total.valid, "a group recorded before the second model's rebuild cannot become current HUD cost");
          continue;
        }
        if (!total.valid) {
          addon::gpu_comparison::Identity live;
          native::comparison_ui::CaptureSettings(&live);
          for (size_t stage = 0; stage < samples.size(); ++stage) {
            const auto& sample = samples[stage];
            std::cout << "HUD_TIMER mixed=" << mixed << " stage=" << stage << " current=" << current[stage]
                      << " missing=" << total.missing_stages << " incompatible=" << total.incompatible
                      << " source=" << sample.identity.source_generation
                      << " epoch=" << sample.identity.stable_epoch << "/" << native::comparison_stable_epochs[stage]
                      << " settings=" << sample.identity.settings_hash << "/" << live.settings_hash
                      << " config=" << sample.identity.configuration_generation << "/" << live.configuration_generation
                      << " age_ns=" << timers::NowNs() - sample.recorded_ns << '\n';
          }
        }
        Check(total.valid && total.reference == mixed
                  && std::abs(total.milliseconds - static_cast<float>(expected_us) / 1000.f) < .001f,
              "actual single/cross-stage GPU recordings produce complete correctly scoped HUD cost");
        Check(delivered.width == 16 && delivered.height == 16
                  && std::any_of(pixels.begin(), pixels.end(), [](uint8_t value) { return value != 0; }),
              "full extent production image reaches GPU readback");
        ++steady;
      }
      Check(steady == 2, "production timer reaches two proven steady samples within bounded warmup");
      std::cout << "PASS production timer " << (mixed ? "Render -> Upscaled" : "Upscaled dual layer")
                << ": A1=16x16 B2=11x11, GPU copy model/readback\n";
    }
    timers::comparison.Reset();
    native::stack_passes = 1;
    native::hook_point = native::kHookRender;
    native::nr_resolution_scale = .67f;
    bool reference_proven = false;
    for (uint32_t attempt = 0; attempt < native::kContractDebounceFrames + 40 && !reference_proven; ++attempt) {
      const auto min_sequence = timers::internal::next_sequence + 1;
      stage_execution_cases::evaluations.clear();
      {
        const addon::EvaluateChainScope chain;
        native::PreSrSwap swap;
        native::ProcessInlinePreSR(gpu.list.Get(), handle, &parameters, swap);
        native::RestorePreSrColor(&parameters, swap);
      }
      for (auto& window : timers::internal::display_windows) window.updated_ns = 0;
      finish();
      const auto& render = timers::stage_stats[0];
      if (stage_execution_cases::evaluations.size() != 1 || render.sequence < min_sequence
          || !native::CurrentGpuSample(render, timers::NowNs())) continue;
      const auto& call = stage_execution_cases::evaluations[0];
      Check(call.input.width == 11 && call.input.height == 11
                && native::last_input_width.load() == 11 && native::last_output_width.load() == 16,
            "actual Render production success stores scaled NR input, not the reference, in last_input_width");
      Check(render.width == 16 && render.height == 16 && render.identity.source_generation != 0
                && render.passes[0].width == 11 && render.passes[0].height == 11,
            "actual Render recording binds unscaled 16x16 Stage reference and scaled 11x11 working input");
      reference_proven = true;
    }
    Check(reference_proven, "scaled Render regression reaches source-bound single-submission GPU completion");
    std::cout << "PASS Render reference regression: actual 16x16 Stage -> 11x11 NR; ordinary sample identity\n";
    native::ForgetSourceHandleLocked(handle);
    finish();
    Check(native::worksets.empty() && !model_released_handles.empty(), "source retirement releases model worksets");
    native::enabled = true;
    native::hook_point = native::kHookUpscaled;
    native::stack_passes = 1;
    native::active_features = 1;
    addon::NrVerdict verdict{.state = addon::NrState::kEngaged, .seen = 100, .eligible = 100,
        .injected = 100, .ratio = 1., .api = "d3d12", .path = "inline"};
    for (const bool measured : {true, false}) {
      native::card_observation.window = {};
      native::card_observation.completions = {};
      native::CollectCardInputs(verdict, timers::NowNs());
      const auto complete_recording = [&] {
        Check(timers::Begin(gpu.list.Get(), gpu.device.Get(), "postSR", 16, 16, 0, 1, measured),
            "batched completion begins on the actual WARP recording");
        auto& segment = timers::internal::segments[timers::internal::current.idx];
        segment.comparison.identity.stable_epoch = native::comparison_stable_epochs[1];
        timers::SetPass(0, 0, 1, 16, 16, 16, 16);
        for (const auto marker : {timers::PassEncodeStart(0), timers::PassEncodeEnd(0),
                 timers::PassEvalStart(0), timers::PassEvalEnd(0), timers::PassResolveEnd(0),
                 timers::kSlotCopyBackEnd}) {
          timers::Mark(gpu.list.Get(), marker);
        }
        timers::End(gpu.list.Get());
        return segment.sequence;
      };
      const auto good = complete_recording();
      finish(1, true, false);
      const auto replayed = complete_recording();
      finish(2, true, false);
      // No UI or collector may consume the valid result between these two
      // terminal records. The production Poll must preserve the completion.
      timers::Poll(true, false);
      const auto& latest = (measured ? timers::stage_stats[1] : timers::execution_stats[1]);
      Check(latest.sequence == replayed && !latest.valid && latest.state == State::REPLAYED,
          "the latest cost/proof result still reports the newer real replay rejection");
      Check(timers::completed_stats[1].valid && timers::completed_stats[1].sequence == good,
          "one Poll retains the earlier complete GPU result before a later rejection overwrites latest");
      const auto inputs = native::CollectCardInputs(verdict, timers::NowNs());
      Check(inputs.recent.has_value() && inputs.recent->gpu_completed,
          "production card consumer sees a completion that was overwritten within the same Poll");
      const auto now = timers::NowNs();
      const addon::stage_plan::Group group{.stage = addon::stage_plan::Stage::UPSCALED, .count = 1};
      Check(native::CurrentCompletedGroup(timers::completed_stats[1], group, now),
          "retained completion remains bound to the actual settings, device and complete group");
      ++native::configuration_generation;
      Check(!native::CurrentCompletedGroup(timers::completed_stats[1], group, timers::NowNs()),
          "configuration changes invalidate producer-retained execution evidence");
    }
    std::cout << "PASS batched Poll completion: measured/completion-only real WARP success then replay, production card consumer\n";
    timers::ReleaseAll();

    // Deterministic timestamp arithmetic uses the real publisher after all GPU
    // slots are retired. No synthetic array is presented as a GPU execution.
    std::array<uint64_t, timers::kSlotsPerEval> timestamps{};
    timers::internal::mapped = timestamps.data();
    timers::internal::frequency = 1'000'000;
    timers::Segment synthetic;
    std::strcpy(synthetic.path, "postSR");
    synthetic.width = synthetic.height = 16;
    synthetic.passes[0] = {.id = 0, .model = 1, .width = 16, .height = 16,
        .output_width = 16, .output_height = 16};
    const auto publish = [&](uint32_t scale) {
      const std::array<std::pair<uint32_t, uint64_t>, 8> values{{
          {timers::kSlotFrameStart, 100}, {timers::PassEncodeStart(0), 110},
          {timers::PassEncodeEnd(0), 120}, {timers::PassEvalStart(0), 120},
          {timers::PassEvalEnd(0), 140}, {timers::PassLookEnd(0), 145},
          {timers::PassResolveEnd(0), 150}, {timers::kSlotCopyBackEnd, 160}}};
      for (const auto& [slot, value] : values) {
        timestamps[slot] = value * scale;
        synthetic.written |= uint64_t{1} << slot;
      }
      synthetic.sequence = ++timers::internal::next_sequence;
      if (timers::ComparisonActive()) synthetic.comparison.sequence = synthetic.sequence;
      return timers::internal::Publish(synthetic, false, gpu.queue.Get());
    };
    Check(publish(1), "synthetic timestamp publisher");
    --synthetic.sequence;
    Check(!timers::internal::Publish(synthetic, false, gpu.queue.Get()),
          "older completion cannot replace a newer published result");
    raw_observations.clear();
    const auto saved_service_observer = timers::raw_observer;
    timers::raw_observer = [](const timers::Stats& sample, uint64_t token) {
      raw_observations.emplace_back(sample, token);
    };
    synthetic.diagnostic_token = 75;
    Check(!timers::internal::Publish(synthetic, false, gpu.queue.Get())
              && raw_observations.size() == 1 && raw_observations[0].second == 75
              && raw_observations[0].first.valid && raw_observations[0].first.sequence == synthetic.sequence,
          "older proven completion reaches the bounded raw collector without replacing newer display state");
    synthetic.diagnostic_token = 0;
    timers::raw_observer = saved_service_observer;
    {
      auto newer = synthetic;
      newer.sequence = ++timers::internal::next_sequence;
      timers::internal::Reject(newer, State::DISCARDED);
      newer.sequence = ++timers::internal::next_sequence;
      timers::internal::Reject(newer, State::PENDING);
      Check(!timers::internal::Publish(synthetic, false, gpu.queue.Get()),
            "new pending recording cannot erase the ordering of a newer terminal result");
      Check(publish(1), "current result restores timestamp fixture after terminal ordering check");
    }
    Check(timers::stats.total_us == 60 && timers::stats.passes[0].total_us == 40
              && timers::stats.passes[0].encode_us == 10 && timers::stats.passes[0].eval_us == 20
              && timers::stats.passes[0].resolve_us == 10 && timers::stats.passes[0].look_us == 5
              && timers::stats.passes[0].look_measured
              && timers::stats.own_us == 40, "look is included in resolve, never added twice");
    synthetic.service_scope = true;
    timestamps[timers::kSlotServiceStart] = 80;
    timestamps[timers::kSlotServiceEnd] = 180;
    synthetic.written |= (uint64_t{1} << timers::kSlotServiceStart) | (uint64_t{1} << timers::kSlotServiceEnd);
    Check(publish(1) && timers::stats.total_us == 60 && timers::stats.service_total_us == 100
              && timers::stats.staging_us == 20 && timers::stats.writeback_us == 20,
          "synthetic Service timestamps preserve core cost and partition the full outer interval");
    synthetic.written &= ~(uint64_t{1} << timers::kSlotServiceEnd);
    Check(!publish(1) && timers::stats.state == State::INVALID_TIMESTAMPS,
          "missing Service end marker cannot publish a partial full-service duration");
    synthetic.service_scope = false;
    synthetic.written &= ~(uint64_t{1} << timers::kSlotServiceStart);
    Check(publish(1) && timers::stats.total_us == 60 && timers::stats.service_total_us == 0,
          "ordinary core timing keeps its old meaning without an active Service scope");
    auto& window = timers::internal::display_windows[1];
    const auto first_display = timers::stage_stats[1].total_us;
    const auto first_sequence = timers::stage_stats[1].sequence;
    const auto first_measured_ns = timers::stage_stats[1].measured_ns;
    window.updated_ns = timers::NowNs() + timers::internal::kDisplayIntervalNs;
    Check(publish(2) && publish(3) && timers::stage_stats[1].total_us == first_display,
          "display remains stable before half-second refresh");
    Check(timers::stage_stats[1].sequence == first_sequence
              && timers::stage_stats[1].measured_ns == first_measured_ns
              && timers::stats.sequence > first_sequence,
          "an unpublished newer sample cannot relabel the displayed average as newly measured");
    window.updated_ns = 0;
    Check(publish(4) && timers::stage_stats[1].samples == 4 && timers::stage_stats[1].total_us == 150
              && timers::stage_stats[1].passes[0].total_us == 100,
          "half-second refresh averages exactly four samples including per-pass fields");
    Check(timers::stage_stats[1].measured_ns == first_measured_ns,
          "a displayed average expires with its oldest contributing measurement");
    window.samples[0].measured_ns = timers::NowNs() - timers::internal::kSampleAgeNs - 1;
    Check(publish(1) && timers::stage_stats[1].samples == 1 && timers::stage_stats[1].total_us == 60,
          "expired contributions cannot be refreshed by a newer matching completion");
    {
      synthetic.color_role = 2;
      synthetic.guide_serial = 123;
      synthetic.pass_count = 1;
      synthetic.sequence = ++timers::internal::next_sequence;
      timers::internal::last_log_ns[2].store(0);
      const auto logs_before = captured_logs.size();
      Check(timers::internal::Publish(synthetic, true, gpu.queue.Get()), "role-labelled timestamp publisher");
      bool role_log = false;
      for (size_t log = logs_before; log < captured_logs.size(); ++log) {
        const auto& text = captured_logs[log].second;
        if (text.find("NR gpu FG frame:") == std::string::npos) continue;
        role_log = text.find("role=hudless guide_serial=123") != std::string::npos
            && text.find("total_us=60 model_us=20 pass1_model_us=20") != std::string::npos
            && text.find("scope=one_color_chain_single_submission") != std::string::npos;
      }
      Check(role_log, "completed GPU diagnostic preserves recorded role, frame serial and per-pass units");
      synthetic.color_role = 0;
      synthetic.guide_serial = 0;
    }
    synthetic.passes[0].model = 2;
    Check(publish(1) && timers::stage_stats[1].samples == 1 && timers::stage_stats[1].total_us == 60,
          "model identity change resets display averaging");
    synthetic.passes[0].width = 11;
    Check(publish(2) && timers::stage_stats[1].samples == 1, "working extent change resets averaging");
    synthetic.passes[0].id = 1;
    Check(publish(1) && timers::stage_stats[1].samples == 1, "global pass identity change resets averaging");
    synthetic.written &= ~(uint64_t{1} << timers::PassLookEnd(0));
    synthetic.sequence = ++timers::internal::next_sequence;
    Check(timers::internal::Publish(synthetic, false, gpu.queue.Get())
              && !timers::stats.passes[0].look_measured && timers::stats.passes[0].look_us == 0
              && timers::stage_stats[1].samples == 1,
          "absent look marker is not executed, and does not mix with measured look samples");
    Check(publish(1) && timers::stats.passes[0].look_measured, "recorded look marker restores measured identity");
    timestamps[timers::PassResolveEnd(0)] = timestamps[timers::PassEvalEnd(0)] - 1;
    synthetic.sequence = ++timers::internal::next_sequence;
    Check(!timers::internal::Publish(synthetic, false, gpu.queue.Get())
              && timers::stats.state == State::INVALID_TIMESTAMPS, "out-of-order timestamps cannot publish");
    Check(publish(1), "synthetic valid sample restored");
    for (const bool baseline : {true, false}) {
      const auto start = timers::NowNs() - 6'000'000'000;
      Check(timers::comparison.Start(baseline, 2, start, timers::internal::next_sequence + 1),
            "raw timer A/B capture starts");
      synthetic.comparison = {.stage = 1, .valid = true, .stable = true, .pass_count = 1};
      synthetic.passes[0].width = synthetic.passes[0].height = (baseline ? 16 : 11);
      synthetic.passes[0].output_width = synthetic.passes[0].output_height = (baseline ? 16 : 11);
      for (uint32_t i = 0; i < addon::gpu_comparison::SAMPLE_COUNT; ++i) {
        synthetic.comparison.recorded_ns = start + addon::gpu_comparison::STABILITY_NS
            + i * addon::gpu_comparison::INTERVAL_NS;
        Check(publish(baseline ? 2 : 1), "raw timer A/B sample publishes");
      }
    }
    Check(timers::comparison_result.reason == addon::gpu_comparison::Reason::NONE
              && timers::comparison_result.stages[1].passes[0].a.median_us == 40
              && timers::comparison_result.stages[1].passes[0].b.median_us == 20
              && timers::comparison_result.stages[1].total.delta_us == -60,
          "A/B uses individual completion data, not the four-sample display average");
    timers::comparison.Reset();
    synthetic.comparison = {};
    timers::stats.measured_ns = timers::NowNs() - timers::internal::kSampleAgeNs - 1;
    timers::stage_stats[1].measured_ns = timers::stats.measured_ns;
    timers::Poll(true, false);
    Check(!timers::stats.valid && !timers::stage_stats[1].valid
              && timers::stage_stats[1].state == State::EXPIRED, "display expires after two seconds");
    native::cost_chain_ms = 8;
    native::nr_cost_gpu_ms.store(8.f);
    native::nr_cost_present_ms.store(8.f);
    native::TickNrCost(timers::NowNs(), 16.0);
    Check(native::cost_chain_ms == 0 && native::nr_cost_gpu_ms.load() == 0.f
              && native::nr_cost_present_ms.load() == 0.f,
          "expired proof clears legacy cost instead of retaining a stale performance reading");
    timers::stage_stats[0].valid = timers::stage_stats[1].valid = true;
    timers::stage_stats[0].measured_ns = timers::stage_stats[1].measured_ns = timers::NowNs();
    native::cost_chain_ms = 8;
    native::nr_cost_gpu_ms.store(8.f);
    native::TickNrCost(timers::NowNs(), 16.0);
    Check(native::cost_chain_ms == 0 && native::nr_cost_gpu_ms.load() == 0.f,
          "multiple stage spans are not published as a frame latency estimate");
    timers::internal::mapped = nullptr;
    timers::ReleaseAll();
    if (info != nullptr) {
      for (UINT64 index = 0; index < info->GetNumStoredMessages(); ++index) {
        SIZE_T bytes = 0;
        info->GetMessage(index, nullptr, &bytes);
        std::vector<uint8_t> storage(bytes);
        auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
        Check(SUCCEEDED(info->GetMessage(index, message, &bytes)), "timer debug message");
        Check(message->Severity != D3D12_MESSAGE_SEVERITY_ERROR
                  && message->Severity != D3D12_MESSAGE_SEVERITY_CORRUPTION, message->pDescription);
      }
    }
    std::cout << "PASS gpu-pass-diagnostics: WARP proof/lifecycle, production passes and deterministic display arithmetic; NVIDIA model substituted\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "FAIL gpu-pass-diagnostics: " << error.what() << '\n';
    return 1;
  }
}
}  // namespace gpu_timer_cases
