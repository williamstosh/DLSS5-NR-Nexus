/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <condition_variable>

// Included by the ordinary Present fixture after the model and host adapters.
namespace ordinary_sr_guides_dx12_cases {
namespace addon = renodx::addons::dlss5;
namespace fixture = nr_edit_reuse_present_cases;
namespace scene = addon::scene_feed;
namespace rate = addon::output_framerate;

void Run(Gpu& gpu, fixture::Swapchain& output, const NVSDK_NGX_Handle* source,
         ID3D12Resource* sr_output, ID3D12Resource* game_motion, ID3D12Resource* game_depth,
         const auto& evaluate_sr, const auto& finish, const auto& submit, const auto& swap, const auto& reopen) {
  const bool initial_discovery = scene::Enabled();
  const auto restore_discovery = [initial_discovery](void*) { scene::SetEnabled(initial_discovery); };
  const std::unique_ptr<void, decltype(restore_discovery)> discovery_guard(&output, restore_discovery);
  funnel_accounting_tests::Restore settings;
  settings.Atomic(&native::independent_fg_enabled);
  settings.Atomic(&native::temporal_guide_estimation_enabled);
  settings.Atomic(&native::nr_foveated_enabled);
  settings.Value(&model_parameter_observer);
  native::independent_fg_enabled.store(0);
  native::temporal_guide_estimation_enabled.store(false);
  native::nr_foveated_enabled.store(false);
  Check(native::NeedsPresentNrGroup() && native::stack_passes.load() == 1
            && !native::EffectiveIndependentFgEnabled(), "ordinary ordered SR guides only request a single NR pass");

  const auto window = reinterpret_cast<uintptr_t>(&output);
  const auto identity = [](IUnknown* object) {
    return reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(object));
  };
  rate::RegisterPresentOutput(window, identity(gpu.device.Get()), identity(output.swapchain.Get()),
                              output.BackbufferIdentities());
  const auto application_color = [&] { return output.buffers.at(output.get_current_back_buffer_index()).Get(); };
  Check(static_cast<bool>(rate::MatchPresentOutput(window, identity(application_color()))),
        "ordinary output uses the real current DXGI buffer");

  const auto desc = sr_output->GetDesc();
  auto postprocess = gpu.Texture(static_cast<uint32_t>(desc.Width), desc.Height, desc.Format,
                                D3D12_RESOURCE_STATE_COPY_DEST);
  const D3D12_COMMAND_QUEUE_DESC queue_desc{.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
  ComPtr<ID3D12CommandQueue> producer_queue;
  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> producer_list;
  ComPtr<ID3D12Fence> game_fence, gate;
  Check(SUCCEEDED(gpu.device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&producer_queue)))
            && SUCCEEDED(gpu.device->CreateCommandAllocator(queue_desc.Type, IID_PPV_ARGS(&allocator)))
            && SUCCEEDED(gpu.device->CreateCommandList(
                0, queue_desc.Type, allocator.Get(), nullptr, IID_PPV_ARGS(&producer_list)))
            && SUCCEEDED(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&game_fence)))
            && SUCCEEDED(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gate))),
        "real independent SR queue, recording and game dependency");
  Check(native::InstallCommandListStateHooks(gpu.list.Get())
            && native::InstallCommandListStateHooks(producer_list.Get())
            && native::InstallMixedPresentCopyHooks(gpu.list.Get())
            && native::InstallPresentSourceHooks(gpu.list.Get()),
        "record game postprocessing through the real list and Copy hooks");

  const auto compose = [&] {
    auto* const list = gpu.list.Get();
    auto* const back = application_color();
    list->SetPredication(nullptr, 0, D3D12_PREDICATION_OP_EQUAL_ZERO);
    gpu.Transition(sr_output, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list->CopyResource(postprocess.Get(), sr_output);
    gpu.Transition(sr_output, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    gpu.Transition(postprocess.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
    gpu.Transition(back, fixture::PRESENT, D3D12_RESOURCE_STATE_COPY_DEST);
    list->CopyResource(back, postprocess.Get());
    gpu.Transition(back, D3D12_RESOURCE_STATE_COPY_DEST, fixture::PRESENT);
    gpu.Transition(postprocess.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
  };
  const auto present = [&] {
    native::present_sdr_white_polled_ns = native::SteadyNowNs();
    // OnPresent creates the ordinary attempt and observes the application
    // frame before calling RunPresentPath, including with discovery disabled.
    native::OnPresent(&output.queue, &output, nullptr, nullptr, 0, nullptr);
    const auto attempt = native::CurrentOrdinaryPresentAttempt(&output);
    const auto& stream = native::present_streams.at(&output);
    Check(static_cast<bool>(attempt) && native::ordinary_present_attempts.at(&output).pre_effects_full_color
              && stream.application_output && stream.application_sequence
              && !stream.temporal_fg_owner && !stream.temporal_provider_consumer && !stream.temporal_frontend,
          "the actual ordinary application owns its attempt without an FG frontend");
    native::OnFinishPresent(&output.queue, &output);
  };
  const auto warm = [&] {
    for (uint32_t frame = 0; frame < native::kContractDebounceFrames + 8; ++frame) {
      const auto calls = model_calls;
      const auto captures = native::present_capture_serial;
      evaluate_sr(gpu.list.Get());
      compose();
      submit();
      present();
      swap();
      reopen();
      // The first native pair changes the NGX creation flags. Prepare that
      // variant before intentionally holding the application's own queue.
      if (model_calls > calls && native::present_capture_serial > captures
          && native::present_streams.at(&output).real_guides) return;
    }
    Check(false, "ordinary Present warms the native guide variant through wrapped NGX");
  };
  const auto wait_cpu = [](ID3D12Fence* fence, uint64_t value) {
    HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    Check(event != nullptr, "create a bounded test-only CPU fence event");
    const auto result = fence->SetEventOnCompletion(value, event);
    const auto status = (SUCCEEDED(result) ? WaitForSingleObject(event, 10000) : WAIT_FAILED);
    CloseHandle(event);
    Check(status == WAIT_OBJECT_0, "complete the producer before the deliberately unrelated queue Wait");
  };

  uint64_t signal_value = 0;
  const auto check_delivery = [&](bool application_wait) {
    const auto previous_capture = native::present_capture_serial;
    const auto previous_calls = model_calls;
    const auto previous_writes = native::present_streams.at(&output).nr_presents;
    ++signal_value;
    producer_list->SetPredication(nullptr, 0, D3D12_PREDICATION_OP_EQUAL_ZERO);
    evaluate_sr(producer_list.Get());
    const auto capture = std::ranges::find_if(native::present_guide_sets, [&](const auto& candidate) {
      return candidate.serial > previous_capture && candidate.source_handle == source;
    });
    Check(capture != std::end(native::present_guide_sets) && capture->native_motion_source == identity(game_motion)
              && capture->native_depth_source == identity(game_depth) && capture->dx12_guide_read,
          "a successful wrapped NGX call captures the original pair and prepares the ordinary private reader");
    const auto capture_serial = capture->serial;
    const auto reader = capture->dx12_guide_read;
    Check(reader->motion && reader->depth && reader->present_queue.Get() == gpu.queue.Get()
              && reader->motion.Get() != game_motion && reader->depth.Get() != game_depth
              && SUCCEEDED(producer_list->Close()), "private guide snapshots belong to this producer recording");
    Check(SUCCEEDED(producer_queue->Wait(gate.Get(), signal_value)), "hold the actual SR queue before its private reader");
    const auto value = signal_value;
    std::mutex gate_mutex;
    std::condition_variable_any gate_changed;
    std::atomic_bool gate_timed_out = false;
    std::jthread watchdog([&](std::stop_token stop) {
      std::unique_lock lock(gate_mutex);
      gate_changed.wait_for(lock, stop, std::chrono::seconds(5), [] { return false; });
      if (!stop.stop_requested()) {
        gate_timed_out.store(true);
        gate->Signal(value);
      }
    });
    const auto release_gate = [&](void*) {
      watchdog.request_stop();
      gate->Signal(value);
    };
    const std::unique_ptr<void, decltype(release_gate)> ensure_release(&output, release_gate);
    ID3D12CommandList* source_lists[]{producer_list.Get()};
    producer_queue->ExecuteCommandLists(1, source_lists);
    Check(reader->forwarded_with_receipt.load() && reader->producer_queue.Get() == producer_queue.Get(),
          "native Execute appends the reader and proves the actual producer queue");
    Check(SUCCEEDED(producer_queue->Signal(game_fence.Get(), value)), "observe the original game queue Signal");

    if (!application_wait) {
      // The GPU work stays legal in the negative case. A host CPU wait is
      // insufficient evidence that the application's queue consumed this scene.
      release_gate(&output);
      wait_cpu(game_fence.Get(), value);
    }
    Check(SUCCEEDED(gpu.queue->Wait(game_fence.Get(), application_wait ? value : value - 1))
              && reader->game_waited.load() == application_wait,
          "only the precise original game Wait gives this reader a queue dependency");
    compose();
    Check(SUCCEEDED(gpu.list->Close()), "close the actual postprocessing and backbuffer Copy recording");
    ID3D12CommandList* application_lists[]{gpu.list.Get()};
    gpu.queue->ExecuteCommandLists(1, application_lists);
    const auto buffer = identity(application_color());
    uint64_t buffer_generation = 0;
    UINT generation_bytes = sizeof(buffer_generation);
    Check(SUCCEEDED(application_color()->GetPrivateData(
                native::kAdaptiveOutputIdentityGuid, &generation_bytes, &buffer_generation))
              && generation_bytes == sizeof(buffer_generation) && buffer_generation,
          "the active backbuffer write carries an observed resource generation");
    Check(capture->HasOrderedScene(buffer, buffer_generation) == application_wait,
          "the healthy submitted Copy closure requires the actual application dependency");

    ID3D12Resource* nr_motion = nullptr;
    ID3D12Resource* nr_depth = nullptr;
    model_parameter_observer = [&](const NVSDK_NGX_Handle*, const NVSDK_NGX_Parameter* parameters) {
      nr_motion = native::GetD3D12Resource(parameters, "DLSSNR.MVec");
      nr_depth = native::GetD3D12Resource(parameters, "DLSSNR.Depth");
    };
    present();
    const auto& stream = native::present_streams.at(&output);
    std::cout << "PRESENT_ORDERED_NATIVE application_wait=" << application_wait
              << " discovery=" << scene::Enabled() << " native=" << stream.real_guides
              << " reader=" << reader->private_ordered << " calls=" << model_calls - previous_calls
              << " written=" << stream.nr_presents - previous_writes << " timed_out=" << gate_timed_out.load() << '\n';
    Check(model_calls == previous_calls + 1 && stream.nr_presents == previous_writes + 1 && nr_motion && nr_depth,
          "the ordinary receiver evaluates exactly one NR pass and records one backbuffer delivery");
    const auto observed = scene::Read(stream.application_output);
    const auto& plan = observed.plan;
    const auto& nr = observed.consumers[static_cast<size_t>(scene::Consumer::NR)];
    Check(observed.frame.source.sequence == stream.application_sequence && nr.sequence == stream.application_sequence,
          "the guide plan and NR receipt belong to the application frame just delivered");
    if (application_wait) {
      Check(plan.native_motion && plan.native_depth && !plan.estimate_motion
                && plan.evidence.motion_source == scene::Source::GAME && plan.evidence.depth_source == scene::Source::GAME
                && nr.motion == scene::Source::GAME && nr.depth == scene::Source::GAME,
            "ordinary native receipt refines both fields without requiring discovery or scheduling estimation");
      Check(game_fence->GetCompletedValue() < value && reader->private_ordered
                && stream.consumed_serial == capture_serial
                && nr_motion == reader->motion.Get() && nr_depth == reader->depth.Get(),
            "NR takes the current privately ordered game pair while the producer is genuinely in flight");
    } else {
      Check(!plan.native_motion && !plan.native_depth && nr.motion != scene::Source::GAME && nr.depth != scene::Source::GAME,
            "an unordered intermediate cannot advertise native inputs to other consumers");
      Check(!reader->private_ordered && stream.consumed_serial != capture_serial
                && nr_motion != reader->motion.Get() && nr_depth != reader->depth.Get(),
            "CPU completion and an unrelated queue Wait cannot authorize the native guides");
    }
    Check(!gate_timed_out.load(), "ordinary Present does not block on the SR producer");
    release_gate(&output);
    model_parameter_observer = {};
    finish();
    wait_cpu(game_fence.Get(), value);
    Check(SUCCEEDED(allocator->Reset()) && SUCCEEDED(producer_list->Reset(allocator.Get(), nullptr)),
          "retire the exact submitted producer generation before the next source frame");
    swap();
    reopen();
  };

  for (bool discovery : {true, false}) {
    scene::SetEnabled(discovery);
    warm();
    check_delivery(true);
    check_delivery(false);
  }
  Check(SUCCEEDED(producer_list->Close()), "retire the unused final producer recording");
  Check(SUCCEEDED(gpu.list->Close()), "retire the unused final application recording");
}

void DirectViews(Gpu& gpu, fixture::Swapchain& output, const addon::bridge::OwnedParameters& base,
                 const NVSDK_NGX_Handle* sr_handle, addon::bridge::OwnedParameters view_b_parameters,
                 const NVSDK_NGX_Handle* view_b_handle, const auto& finish, const auto& submit,
                 const auto& swap, const auto& reopen) {
  const bool discovery = scene::Enabled();
  const auto restore_discovery = [discovery](void*) { scene::SetEnabled(discovery); };
  const std::unique_ptr<void, decltype(restore_discovery)> discovery_guard(&output, restore_discovery);
  const auto key = reinterpret_cast<uintptr_t>(&output);
  const auto back = [&] { return output.buffers.at(output.get_current_back_buffer_index()).Get(); };
  funnel_accounting_tests::Restore settings;
  settings.Atomic(&native::independent_fg_enabled);
  settings.Atomic(&native::temporal_guide_estimation_enabled);
  settings.Atomic(&native::present_frames);
  settings.Value(&model_parameter_observer);
  native::independent_fg_enabled = 0;
  native::temporal_guide_estimation_enabled = false;
  native::present_frames = 0;
  view_b_parameters.Set(NVSDK_NGX_Parameter_Jitter_Offset_X, .25f);
  view_b_parameters.Set(NVSDK_NGX_Parameter_Jitter_Offset_Y, -.25f);

  // A flip-model BB does not expose UAV access in this fixture. Only
  // the SR runtime is substituted. Write the real BB in its own states.
  const auto direct_sr = +[](ID3D12GraphicsCommandList* list, const NVSDK_NGX_Handle*,
                             const NVSDK_NGX_Parameter* params, PFN_NVSDK_NGX_ProgressCallback) {
    auto* input = native::GetD3D12Resource(params, NVSDK_NGX_Parameter_Color);
    auto* target = native::GetD3D12Resource(params, NVSDK_NGX_Parameter_Output);
    native::Transition(list, input, NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COPY_SOURCE);
    native::Transition(list, target, fixture::PRESENT, D3D12_RESOURCE_STATE_COPY_DEST);
    list->CopyResource(target, input);
    native::Transition(list, target, D3D12_RESOURCE_STATE_COPY_DEST, fixture::PRESENT);
    native::Transition(list, input, D3D12_RESOURCE_STATE_COPY_SOURCE, NATIVE_INPUT_STATE);
    return NVSDK_NGX_Result_Success;
  };
  enum class Order { SAME_LIST, OTHER_QUEUE, REPLAY, RECOVERY };
  for (const auto order : {Order::SAME_LIST, Order::OTHER_QUEUE, Order::REPLAY, Order::RECOVERY}) {
    const bool replay = order == Order::REPLAY;
    scene::SetEnabled(order != Order::SAME_LIST);
    const auto previous = native::present_capture_serial;
    const auto calls = model_calls;
    const auto written = native::present_streams.at(&output).nr_presents;
    {
      funnel_accounting_tests::Restore original;
      original.Value(&native::ngx_slot_real[0].evaluate);
      native::ngx_slot_real[0].evaluate = reinterpret_cast<void*>(direct_sr);
      auto direct = base;
      direct.Set(NVSDK_NGX_Parameter_Output, back());
      Check(NVSDK_NGX_SUCCEED(native::HookedEvaluateFeatureSlot<0>(gpu.list.Get(), sr_handle, &direct, nullptr)),
          "registered view A writes the actual rotating BB without a jitter tag");
    }
    // Only the owning queue writes the DXGI BB. The separate queue
    // receives the unrelated view, with its own healthy completion.
    ComPtr<ID3D12CommandQueue> foreign;
    if (order == Order::OTHER_QUEUE) {
      submit();
      reopen();
      const D3D12_COMMAND_QUEUE_DESC desc{};
      Check(SUCCEEDED(gpu.device->CreateCommandQueue(&desc, IID_PPV_ARGS(&foreign))),
          "view B has a separate DIRECT queue");
    }
    Check(NVSDK_NGX_SUCCEED(native::HookedEvaluateFeatureSlot<0>(gpu.list.Get(), view_b_handle,
              &view_b_parameters, nullptr)),
        "view B evaluates successfully into its unrelated offscreen target");
    ID3D12CommandList* batch[]{gpu.list.Get()};
    if (foreign) {
      Check(SUCCEEDED(gpu.list->Close()), "close the independent SR view");
      foreign->ExecuteCommandLists(1, batch);
      ComPtr<ID3D12Fence> done;
      Check(SUCCEEDED(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&done)))
                && SUCCEEDED(foreign->Signal(done.Get(), 1)) && SUCCEEDED(gpu.queue->Wait(done.Get(), 1)),
          "the game orders the independent view before the callback");
      finish();
      Check(done->GetCompletedValue() == 1, "view B really completed on the foreign queue");
    } else {
      submit();
      if (replay) {
        const auto entries = native::queue_submit_entries.load();
        gpu.queue->ExecuteCommandLists(1, batch);
        finish();
        Check(native::queue_submit_entries.load() == entries + 1,
            "the same direct recording was actually executed twice");
      }
    }
    reopen();
    Check(SUCCEEDED(gpu.list->Close()), "retire the direct game producer before Present");
    const auto find_capture = [&](const NVSDK_NGX_Handle* source) {
      const auto it = std::ranges::find_if(native::present_guide_sets, [&](const auto& set) {
        return set.serial > previous && set.source_handle == source;
      });
      Check(it != std::end(native::present_guide_sets) && it->motion && it->depth,
          "each game view publishes its own pair");
      return it;
    };
    const auto* a = find_capture(sr_handle);
    const auto* b = find_capture(view_b_handle);
    Check(a->serial < b->serial && a->dx12_direct_nr_guides && !b->output
              && !a->contract.has_jitter && a->output == rate::MatchPresentOutput(key,
                  reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(back()))),
        "only A is a direct capture while B is newer and unbound");
    bool expected_pair = false;
    model_parameter_observer = [&](const NVSDK_NGX_Handle*, const NVSDK_NGX_Parameter* block) {
      auto* mv = native::GetD3D12Resource(block, "DLSSNR.MVec");
      auto* z = native::GetD3D12Resource(block, "DLSSNR.Depth");
      expected_pair = replay ? mv && z && mv != a->motion && mv != b->motion && z != a->depth && z != b->depth
                             : mv == a->motion && z == a->depth;
    };
    native::OnPresent(&output.queue, &output, nullptr, nullptr, 0, nullptr);
    finish();
    native::OnFinishPresent(&output.queue, &output);
    model_parameter_observer = {};
    const auto& current = native::present_streams.at(&output);
    Check(current.application_output == a->output && current.temporal_source_new && !current.temporal_fg_owner
              && expected_pair && model_calls == calls + 1 && current.nr_presents == written + 1
              && (replay ? !current.real_guides : current.consumed_serial == a->serial)
              && native::PresentRingComplete()
              && current.base_frame_clock.frame.kind == native::present_frame_policy::SourceKind::APPLICATION
              && !current.base_frame_clock.frame.reuse_edits,
        "only the single-submit direct pair can reach NR without claiming an SR-to-BB edit proof");
    if (foreign) addon::ForgetQueueCompletion(foreign.Get());
    swap();
    if (order != Order::RECOVERY) reopen();
  }
  std::cout << "PRESENT_DIRECT_GUIDES newer_offscreen=ignored foreign=completed replay=rejected recovery=bound scene_feed=off,on evidence=WARP+MOCK\n";
}
}  // namespace ordinary_sr_guides_dx12_cases
