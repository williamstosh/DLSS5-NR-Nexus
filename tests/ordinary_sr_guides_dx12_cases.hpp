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

// Streamline owns the lifetime promise. The application only creates and
// clears a DSV. Check the actual float plane on each consumer's own list.
struct PresentDepth {
  ComPtr<ID3D12Resource> image;
  ComPtr<ID3D12DescriptorHeap> views;
  sl::Extent area{};
  d3d12_test::TextureTransfer nr, shared;

  void Clear(Gpu& gpu, UINT width, UINT height, bool deny, bool two_readers = false) {
    area = {.top = 1, .left = 2, .width = width, .height = height};
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC shape{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, .Width = width + 2,
        .Height = height + 1, .DepthOrArraySize = 1, .MipLevels = 1, .Format = DXGI_FORMAT_D32_FLOAT,
        .SampleDesc = {1, 0}, .Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL};
    if (deny) shape.Flags |= D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE;
    const D3D12_DESCRIPTOR_HEAP_DESC dsv{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV, .NumDescriptors = 1};
    Check(SUCCEEDED(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &shape,
              D3D12_RESOURCE_STATE_DEPTH_WRITE, nullptr, IID_PPV_ARGS(&image)))
              && SUCCEEDED(gpu.device->CreateDescriptorHeap(&dsv, IID_PPV_ARGS(&views))), "create through-Present D32");
    const auto handle = views->GetCPUDescriptorHandleForHeapStart();
    gpu.device->CreateDepthStencilView(image.Get(), nullptr, handle);
    gpu.list->ClearDepthStencilView(handle, D3D12_CLEAR_FLAG_DEPTH, .75f, 0, 0, nullptr);
    const D3D12_RECT rect{2, 1, static_cast<LONG>(width + 2), static_cast<LONG>(height + 1)};
    gpu.list->ClearDepthStencilView(handle, D3D12_CLEAR_FLAG_DEPTH, .375f, 0, 1, &rect);
    nr = gpu.CreateTextureTransfer(image.Get());
    if (two_readers) shared = gpu.CreateTextureTransfer(image.Get());
  }

  bool Sample(ID3D12GraphicsCommandList* list, ID3D12Resource* depth, const d3d12_test::TextureTransfer& target) const {
    if (!list || !depth || depth == image.Get()) return false;
    const auto desc = depth->GetDesc();
    if (desc.Format != DXGI_FORMAT_R32_FLOAT || desc.Width != area.width + area.left
        || desc.Height != area.height + area.top || (desc.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE)) return false;
    const D3D12_TEXTURE_COPY_LOCATION from{.pResource = depth, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    D3D12_TEXTURE_COPY_LOCATION to{.pResource = target.readback.Get(),
        .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = target.footprint};
    to.PlacedFootprint.Footprint.Format = desc.Format;
    native::Transition(list, depth, NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
    native::Transition(list, depth, D3D12_RESOURCE_STATE_COPY_SOURCE, NATIVE_INPUT_STATE);
    return true;
  }

  bool SampleNr(Gpu& gpu, const NVSDK_NGX_Parameter* parameters) const {
    return native::GetUInt(parameters, "DLSSNR.DepthSubrectBaseX", 0) == area.left
        && native::GetUInt(parameters, "DLSSNR.DepthSubrectBaseY", 0) == area.top
        && native::GetUInt(parameters, "DLSSNR.DepthSubrectWidth", 0) == area.width
        && native::GetUInt(parameters, "DLSSNR.DepthSubrectHeight", 0) == area.height
        && Sample(gpu.list.Get(), native::GetD3D12Resource(parameters, "DLSSNR.Depth"), nr);
  }

  void Verify(Gpu& gpu) const {
    for (const auto* target : {&nr, &shared}) {
      if (!target->readback) continue;
      const auto bytes = gpu.ReadTexture(*target);
      for (size_t i = 0; i < bytes.size() / sizeof(float); ++i) {
        float value;
        std::memcpy(&value, bytes.data() + i * sizeof(float), sizeof(value));
        const auto pitch = area.width + area.left;
        Check(value == (i / pitch < area.top || i % pitch < area.left ? .75f : .375f),
              "the consumer copied the cleared D32 plane and kept the tagged origin");
      }
    }
    // Resume game rendering in the original DEPTH_WRITE state.
    gpu.list->ClearDepthStencilView(views->GetCPUDescriptorHandleForHeapStart(), D3D12_CLEAR_FLAG_DEPTH, .5f, 0, 0, nullptr);
  }
};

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
  auto other_scene = gpu.Texture(static_cast<uint32_t>(desc.Width), desc.Height, desc.Format, D3D12_RESOURCE_STATE_COPY_SOURCE);
  // Seed unrelated color before observing a live SR capture. It has the same
  // descriptor and runs through the same application queue as the true scene.
  gpu.Transition(other_scene.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
  gpu.Write(other_scene.Get(), 0x35);
  gpu.Transition(other_scene.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
  submit();
  reopen();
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

  struct ColorList final : nr::test::vk::CommandListApiStubs {
    ID3D12GraphicsCommandList* native_list = nullptr;
    reshade::api::device* host_device = nullptr;
    uint64_t get_native() const override { return reinterpret_cast<uintptr_t>(native_list); }
    reshade::api::device* get_device() override { return host_device; }
  } host_list;
  host_list.native_list = gpu.list.Get();
  host_list.host_device = &output.device;
  const D3D12_DESCRIPTOR_HEAP_DESC rtv_desc{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV, .NumDescriptors = 1};
  ComPtr<ID3D12DescriptorHeap> rtv_heap;
  Check(SUCCEEDED(gpu.device->CreateDescriptorHeap(&rtv_desc, IID_PPV_ARGS(&rtv_heap))), "create an actual RTV");
  const auto rtv = rtv_heap->GetCPUDescriptorHandleForHeapStart();
  native::RememberMediaColorDevice(&output.device);
  native::RememberMediaColorList(&host_list);
  const auto forget_views = [&](void*) {
    native::ForgetMediaColorDevice(&output.device);
    output.device.real_rtv = 0;
    output.device.real_target = {};
  };
  const std::unique_ptr<void, decltype(forget_views)> color_registration(&output, forget_views);
  const auto clear_backbuffer = [&](ID3D12GraphicsCommandList* list, ID3D12Resource* back, bool partial) {
    gpu.Transition(back, fixture::PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
    gpu.device->CreateRenderTargetView(back, nullptr, rtv);
    output.device.real_rtv = rtv.ptr;
    output.device.real_target = {reinterpret_cast<uintptr_t>(back)};
    native::RememberMediaColorView(&output.device, output.device.real_target,
                                   reshade::api::resource_usage::render_target, {}, {rtv.ptr});
    const float replacement[]{.95f, .05f, .1f, 1.f};
    const D3D12_RECT partial_rect{0, 0, 1, 1};
    list->ClearRenderTargetView(rtv, replacement, partial ? 1 : 0, partial ? &partial_rect : nullptr);
    gpu.Transition(back, D3D12_RESOURCE_STATE_RENDER_TARGET, fixture::PRESENT);
  };

  enum class SceneCopy {
    SR_CHAIN, OTHER, OTHER_AFTER_TRANSITION, OTHER_AFTER_SR_COPY, REPLACED_SR_CHAIN,
    EARLY_CLEAR, LATE_CLEAR, PARTIAL_CLEAR, NO_COPY,
  };
  const auto compose = [&](SceneCopy scene_copy = SceneCopy::SR_CHAIN) {
    if (scene_copy == SceneCopy::NO_COPY) return;
    auto* const list = gpu.list.Get();
    auto* const back = application_color();
    const bool use_middle = scene_copy == SceneCopy::SR_CHAIN || scene_copy == SceneCopy::REPLACED_SR_CHAIN
        || scene_copy == SceneCopy::EARLY_CLEAR || scene_copy == SceneCopy::LATE_CLEAR
        || scene_copy == SceneCopy::PARTIAL_CLEAR;
    const bool copy_sr = use_middle || scene_copy == SceneCopy::OTHER_AFTER_SR_COPY;
    list->SetPredication(nullptr, 0, D3D12_PREDICATION_OP_EQUAL_ZERO);
    if (scene_copy != SceneCopy::OTHER) {
      gpu.Transition(sr_output, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
      if (copy_sr) {
        list->CopyResource(postprocess.Get(), sr_output);
      }
      gpu.Transition(sr_output, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    }
    if (scene_copy == SceneCopy::REPLACED_SR_CHAIN) list->CopyResource(postprocess.Get(), other_scene.Get());
    if (use_middle) {
      gpu.Transition(postprocess.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
    }
    if (scene_copy == SceneCopy::EARLY_CLEAR) clear_backbuffer(list, back, false);
    gpu.Transition(back, fixture::PRESENT, D3D12_RESOURCE_STATE_COPY_DEST);
    list->CopyResource(back, use_middle ? postprocess.Get() : other_scene.Get());
    gpu.Transition(back, D3D12_RESOURCE_STATE_COPY_DEST, fixture::PRESENT);
    if (scene_copy == SceneCopy::LATE_CLEAR || scene_copy == SceneCopy::PARTIAL_CLEAR) {
      clear_backbuffer(list, back, scene_copy == SceneCopy::PARTIAL_CLEAR);
    }
    if (use_middle) {
      gpu.Transition(postprocess.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
    }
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
  enum class Inputs { PAIR, MOTION, DEPTH, NO_JITTER };
  const auto capture_sr = [&](ID3D12GraphicsCommandList* list, Inputs inputs) {
    if (inputs == Inputs::PAIR || inputs == Inputs::NO_JITTER) {
      evaluate_sr(list, inputs != Inputs::NO_JITTER);
      return;
    }
    // Both game resources still reach the SR substitute. Only one has a
    // known outer read state, so Nexus must leave its sibling untouched.
    native::StreamlineDx12GuideStates states{.list = list};
    const auto known = inputs == Inputs::MOTION ? game_motion : game_depth;
    states.Record(renodx::utils::directx::NativeIdentity(known), NATIVE_INPUT_STATE);
    funnel_accounting_tests::Restore restore;
    restore.Value(&native::streamline_output_context.guide_states);
    native::streamline_output_context.guide_states = &states;
    evaluate_sr(list, true);
  };
  const auto warm = [&](Inputs inputs = Inputs::PAIR) {
    for (uint32_t frame = 0; frame < native::kContractDebounceFrames + 8; ++frame) {
      const auto calls = model_calls;
      const auto captures = native::present_capture_serial;
      capture_sr(gpu.list.Get(), inputs);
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
  const auto check_delivery = [&](bool application_wait, Inputs inputs = Inputs::PAIR, SceneCopy scene_copy = SceneCopy::SR_CHAIN) {
    const bool expect_motion = inputs != Inputs::DEPTH;
    const bool expect_depth = inputs != Inputs::MOTION;
    const auto previous_capture = native::present_capture_serial;
    const auto previous_calls = model_calls;
    const auto previous_writes = native::present_streams.at(&output).nr_presents;
    ++signal_value;
    producer_list->SetPredication(nullptr, 0, D3D12_PREDICATION_OP_EQUAL_ZERO);
    capture_sr(producer_list.Get(), inputs);
    const auto capture = std::ranges::find_if(native::present_guide_sets, [&](const auto& candidate) {
      return candidate.serial > previous_capture && candidate.source_handle == source;
    });
    Check(capture != std::end(native::present_guide_sets) && capture->dx12_guide_read
              && capture->native_motion_source == (expect_motion ? identity(game_motion) : 0)
              && capture->native_depth_source == (expect_depth ? identity(game_depth) : 0)
              && capture->contract.has_jitter == (inputs != Inputs::NO_JITTER),
          "only state-proven game fields enter the private reader after wrapped SR");
    const auto capture_serial = capture->serial;
    const auto reader = capture->dx12_guide_read;
    if (inputs == Inputs::NO_JITTER) {
      // Prove the narrower SDK association separately from the physical
      // two-copy route. No tag binds this viewport to a swapchain.
      namespace options = addon::fg::native_options;
      auto& owner = native::present_streams.at(&output);
      native::StreamlineOutputContext sdk;
      sdk.sr_feature = sl::kFeatureDLSS;
      sdk.viewport = 0;
      sdk.frame = 113;
      sdk.source = capture->sr_source;
      sdk.ordinary_guide_serial = capture_serial;
      capture->ordinary_guide_frame = native::PresentGuideSet::StreamlineFrame{*sdk.viewport, sdk.frame};
      ++sdk.source->resource_generation;
      native::ConfirmOrdinaryGuideFrame12(sdk);
      Check(!capture->ordinary_guide_frame->confirmed, "an older output allocation cannot confirm the evaluation");
      sdk.source = capture->sr_source;
      sdk.source_ambiguous = true;
      native::ConfirmOrdinaryGuideFrame12(sdk);
      Check(!capture->ordinary_guide_frame->confirmed, "an ambiguous outer call cannot confirm a private guide reader");
      sdk.source_ambiguous = false;
      native::ConfirmOrdinaryGuideFrame12(sdk);
      Check(capture->ordinary_guide_frame->confirmed
                && !native::OrdinaryGuideFrameMatches12(*capture, owner, application_color()),
            "success without the current physical Present is not a frame match");
      for (const auto index : {sdk.frame - 1, sdk.frame}) {
        options::frame_source::Activate();
        options::frame_source::MarkerCall marker(sl::PCLMarker::ePresentStart, index);
        marker.Finish(true);
        const options::internal::PresentDecisionScope scope(output.swapchain.Get(), 0);
        Check(native::OrdinaryGuideFrameMatches12(*capture, owner, application_color()) == (index == sdk.frame),
              "SDK scope matches only the actual backbuffer and original SR frame, including viewport zero");
        capture->ordinary_guide_frame->confirmed = false;
        const auto pending = native::OrdinaryGuideFrame12(*capture, owner, application_color());
        Check(pending == (index == sdk.frame ? rate::NativeFrameMatch::NONE : rate::NativeFrameMatch::CONFLICT),
              "a pending public call cannot earn an SDK frame or erase a known marker conflict");
        capture->ordinary_guide_frame->confirmed = true;
        scope.Publish(S_OK, false);
      }
      Check(!native::OrdinaryGuideFrameMatches12(*capture, owner, application_color()),
            "a completed SDK Present never authorizes a later guide read");
      const auto verify_tagged_frame = [&](UINT buffer_index, uint32_t viewport, bool expected, const char* message) {
        auto* const tagged = output.buffers.at(buffer_index).Get();
        sl::Resource color_tag(sl::ResourceType::eTex2d, tagged);
        const sl::ResourceTag tag(&color_tag, sl::kBufferTypeBackbuffer, sl::ResourceLifecycle::eValidUntilPresent);
        options::ObserveBackBufferTags(viewport, &tag, 1, sdk.frame);
        options::frame_source::Activate();
        options::frame_source::MarkerCall marker(sl::PCLMarker::ePresentStart, sdk.frame);
        marker.Finish(true);
        const options::internal::PresentDecisionScope scope(output.swapchain.Get(), 0);
        Check(native::OrdinaryGuideFrameMatches12(*capture, owner, application_color()) == expected, message);
        scope.Publish(S_OK, false);
        rate::ReleaseNativeViewport(viewport);
      };
      const auto active_index = output.get_current_back_buffer_index();
      const auto other_index = static_cast<UINT>((active_index + 1) % output.buffers.size());
      verify_tagged_frame(active_index, *sdk.viewport + 1, false,
                          "a shared FrameToken cannot replace the viewport explicitly tagged for the active buffer");
      verify_tagged_frame(other_index, *sdk.viewport, false,
                          "an explicit tag for a different rotating BB contradicts the matching marker");
      verify_tagged_frame(active_index, *sdk.viewport, true,
                          "the same viewport and FrameToken may tag the active buffer");
      {
        options::frame_source::Activate();
        options::frame_source::MarkerCall marker(sl::PCLMarker::ePresentStart, sdk.frame);
        marker.Finish(true);
        const options::internal::PresentDecisionScope scope(output.swapchain.Get(), 0);
        native::UpdateStreamlineSrViewport(sl::kFeatureDLSS, *sdk.viewport + 1, native::StreamlineSrEvent::RELEASED);
        Check(native::OrdinaryGuideFrameMatches12(*capture, owner, application_color()),
              "freeing another viewport preserves the current frame association");
        native::UpdateStreamlineSrViewport(sl::kFeatureDLSS, *sdk.viewport, native::StreamlineSrEvent::RELEASED);
        Check(!capture->ordinary_guide_frame && !native::OrdinaryGuideFrameMatches12(*capture, owner, application_color()),
              "the released viewport cannot lend its guides even under the original marker");
        scope.Publish(S_OK, false);
      }
      capture->ordinary_guide_frame = native::PresentGuideSet::StreamlineFrame{*sdk.viewport, sdk.frame};
      native::UpdateStreamlineSrViewport(sl::kFeatureDLSS, *sdk.viewport, native::StreamlineSrEvent::DISABLED);
      native::ConfirmOrdinaryGuideFrame12(sdk);
      Check(!capture->ordinary_guide_frame, "a delayed outer success cannot restore a withdrawn pending frame");
      native::UpdateStreamlineSrViewport(sl::kFeatureDLSS, *sdk.viewport, native::StreamlineSrEvent::RELEASED);
      // These checks do not execute the recording with altered metadata.
      const auto flags = capture->contract.create_flags;
      capture->contract.create_flags |= NVSDK_NGX_DLSS_Feature_Flags_MVJittered;
      Check(!capture->NrSnapshots().motion && capture->NrSnapshots().depth,
            "jittered motion without its phase cannot authorize M");
      capture->contract.create_flags = flags;
      const auto depth = std::move(reader->depth);
      Check(capture->depth && capture->NrSnapshots().motion && !capture->NrSnapshots().depth,
            "an original clone cannot stand in for a missing snapshot");
      reader->depth = depth;
      const auto clone = std::move(reader->motion_clone);
      reader->motion_clone = reader->depth_clone;
      Check(!capture->NrSnapshots().motion && capture->NrSnapshots().depth,
            "a snapshot must match the exact current clone");
      reader->motion_clone = clone;
    }
    Check((reader->motion != nullptr) == expect_motion && (reader->depth != nullptr) == expect_depth
              && reader->present_queue.Get() == gpu.queue.Get()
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
    Check(capture->SingleViewPacket() && capture->OrdinaryGuideReader() && capture->NrSnapshots().Any(),
          "a submitted ordinary snapshot proves its own fields without assigning an FG owner");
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
    compose(scene_copy);
    Check(SUCCEEDED(gpu.list->Close()), "close the actual postprocessing and backbuffer Copy recording");
    ID3D12CommandList* application_lists[]{gpu.list.Get()};
    gpu.queue->ExecuteCommandLists(1, application_lists);
    Check(!capture->observes_scene_writes && capture->dx12_ordered_writes.empty()
              && !native::standalone_sr_watch.target,
          "an ordinary SDK snapshot needs no final-color watch, including postprocessing and clears");

    ID3D12Resource* nr_motion = nullptr;
    ID3D12Resource* nr_depth = nullptr;
    model_parameter_observer = [&](const NVSDK_NGX_Handle*, const NVSDK_NGX_Parameter* parameters) {
      nr_motion = native::GetD3D12Resource(parameters, "DLSSNR.MVec");
      nr_depth = native::GetD3D12Resource(parameters, "DLSSNR.Depth");
    };
    present();
    const auto& stream = native::present_streams.at(&output);
    std::cout << "PRESENT_ORDERED_NATIVE application_wait=" << application_wait
              << " scene_copy=" << static_cast<int>(scene_copy) << " discovery=" << scene::Enabled() << " native=" << stream.real_guides
              << " game_m=" << expect_motion << " game_d=" << expect_depth << " jitter=" << capture->contract.has_jitter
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
      Check(plan.native_motion == expect_motion && plan.native_depth == expect_depth && !plan.estimate_motion
                && (!expect_motion || plan.evidence.motion_source == scene::Source::GAME)
                && (!expect_depth || plan.evidence.depth_source == scene::Source::GAME)
                && (inputs == Inputs::PAIR || !plan.reliable_pair)
                && nr.motion == (expect_motion ? scene::Source::GAME : scene::Source::NEUTRAL)
                && nr.depth == (expect_depth ? scene::Source::GAME : scene::Source::PLANE),
            "the receipt distinguishes each game field from its fallback without inventing a verified pair");
      Check(game_fence->GetCompletedValue() < value && reader->private_ordered
                && stream.consumed_serial == capture_serial
                && nr_motion == (expect_motion ? reader->motion.Get() : stream.fixed_guides.motion)
                && nr_depth == (expect_depth ? reader->depth.Get() : stream.fixed_guides.depth)
                && (expect_depth || stream.fixed_guides.depth_source == scene::Source::PLANE),
            "NR binds only the privately ordered snapshots and the missing field's fixed guide in flight");
    } else {
      Check(!plan.native_motion && !plan.native_depth && nr.motion != scene::Source::GAME && nr.depth != scene::Source::GAME,
            "an unordered intermediate cannot advertise native inputs to other consumers");
      Check(!reader->private_ordered && stream.consumed_serial != capture_serial
                && nr_motion != reader->motion.Get() && nr_depth != reader->depth.Get(),
            "a mismatched queue Wait or unrelated final Copy cannot authorize the native guides");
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

  {
    // No wrapped NGX Evaluate has primed this reader. Simulate only the
    // provider return. Its output write, queue, snapshots and NR binding
    // use the same real resources as the following NGX cases.
    namespace activity = addon::sr::provider_activity;
    funnel_accounting_tests::Restore original;
    original.Atomic(&activity::original_reader12);
    original.Atomic(&native::ngx_dlss_evaluate_seen);
    original.Atomic(&native::last_original_guides12);
    // Another list failed to store private data before this provider ran.
    original.Atomic(&addon::submission::list_identity_fallbacks);
    ++addon::submission::list_identity_fallbacks;
    activity::original_reader12 = &native::original_reader12;
    native::ngx_dlss_evaluate_seen = false;
    native::last_original_guides12 = 0;
    scene::SetEnabled(false);
    auto padded_output = gpu.Texture(static_cast<uint32_t>(desc.Width) + 1, desc.Height, desc.Format, NATIVE_INPUT_STATE);
    for (const auto [provider, inputs] : {std::pair{addon::sr::Source::FFX, Inputs::PAIR},
                                         std::pair{addon::sr::Source::XESS, Inputs::PAIR},
                                         std::pair{addon::sr::Source::FFX, Inputs::DEPTH},
                                         std::pair{addon::sr::Source::XESS, Inputs::MOTION}}) {
      const bool expect_motion = inputs != Inputs::DEPTH;
      const bool expect_depth = inputs != Inputs::MOTION;
      const bool cropped_output = inputs != Inputs::PAIR;
      auto* const provider_output = cropped_output ? padded_output.Get() : sr_output;
      const auto returned = cropped_output ? NATIVE_INPUT_STATE : D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
      auto owner = activity::OriginalContext12::Create();
      bool confirmed = false;
      for (uint32_t i = 0; i != native::kContractDebounceFrames + 12; ++i) {
        const auto before = native::present_capture_serial;
        auto* list = gpu.list.Get();
        list->SetPredication(nullptr, 0, D3D12_PREDICATION_OP_EQUAL_ZERO);
        const auto call = activity::BeginOriginal12(owner);
        gpu.Transition(provider_output, returned, D3D12_RESOURCE_STATE_COPY_DEST);
        if (cropped_output) {
          const D3D12_TEXTURE_COPY_LOCATION src{.pResource = other_scene.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
                                               .SubresourceIndex = 0};
          const D3D12_TEXTURE_COPY_LOCATION dst{.pResource = provider_output, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
                                               .SubresourceIndex = 0};
          list->CopyTextureRegion(&dst, 1, 0, 0, &src, nullptr);
        } else {
          list->CopyResource(provider_output, other_scene.Get());
        }
        gpu.Transition(provider_output, D3D12_RESOURCE_STATE_COPY_DEST, returned);
        gpu.Transition(other_scene.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, NATIVE_INPUT_STATE);
        const uint32_t width = static_cast<uint32_t>(desc.Width);
        const addon::sr::FrameDx12 frame{
            .source = provider, .context = 42, .command_list = list,
            .color = {other_scene.Get(), NATIVE_INPUT_STATE}, .motion = {game_motion, NATIVE_INPUT_STATE},
            .depth = {expect_depth ? game_depth : provider_output, NATIVE_INPUT_STATE},
            .output = {provider_output, returned, static_cast<uint32_t>(cropped_output), 0},
            .render_width = width, .render_height = desc.Height, .output_width = width, .output_height = desc.Height,
            .jitter_x = .25f, .jitter_y = -.125f, .mv_scale_x = expect_motion ? -2.f : 0.f,
            .mv_scale_y = 3.f, .depth_inverted = true};
        Check(activity::ObserveOriginal12(frame, call), "successful original SR is observed without a substitute");
        gpu.Transition(other_scene.Get(), NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COPY_SOURCE);
        const auto candidate = std::ranges::find_if(native::present_guide_sets, [&](const auto& capture) {
          return capture.serial > before && capture.provider12.sequence;
        });
        const bool captured = candidate != std::end(native::present_guide_sets);
        if (captured) {
          Check(!candidate->source_handle && candidate->CurrentSrSource() && candidate->contract.sr_binding.source == provider
                    && candidate->contract.source_feature == NVSDK_NGX_Feature_Reserved_Unknown
                    && candidate->contract.motion_scale_x == (expect_motion ? -2.f : 0.f)
                    && candidate->contract.motion_scale_y == 3.f && candidate->contract.jitter_y == -.125f
                    && candidate->output_width == width && candidate->dx12_full_sr_output == !cropped_output
                    && candidate->dx12_guide_read && candidate->NrSnapshots().motion == expect_motion
                    && candidate->NrSnapshots().depth == expect_depth
                    && candidate->native_motion_source == (expect_motion ? identity(game_motion) : 0)
                    && candidate->native_depth_source == (expect_depth ? identity(game_depth) : 0),
                "the provider recording keeps its own identity and exact guide contract");
        }
        const auto packet = captured ? candidate->dx12_guide_read : nullptr;
        const auto serial = captured ? candidate->serial : 0;
        submit();
        const bool expired = confirmed;
        if (expired) {
          owner.reset();
          Check(captured && !candidate->CurrentSrSource(), "destroying the provider invalidates the submitted packet");
        }
        ID3D12Resource* actual_motion = nullptr;
        ID3D12Resource* actual_depth = nullptr;
        model_parameter_observer = [&](const NVSDK_NGX_Handle*, const NVSDK_NGX_Parameter* parameters) {
          actual_motion = native::GetD3D12Resource(parameters, "DLSSNR.MVec");
          actual_depth = native::GetD3D12Resource(parameters, "DLSSNR.Depth");
        };
        present();
        model_parameter_observer = {};
        const auto& stream = native::present_streams.at(&output);
        Check(!native::ngx_dlss_evaluate_seen.load(), "an original FSR/XeSS pass does not impersonate a game DLSS evaluation");
        if (expired) {
          Check(stream.consumed_serial != serial && (!expect_motion || actual_motion != packet->motion.Get())
                    && (!expect_depth || actual_depth != packet->depth.Get()), "an expired SDK context cannot supply a later Present");
        } else if (packet && (expect_motion ? packet->motion && actual_motion == packet->motion.Get()
                                            : actual_motion == stream.fixed_guides.motion)
                   && (expect_depth ? packet->depth && actual_depth == packet->depth.Get()
                                    : actual_depth == stream.fixed_guides.depth)) {
          Check(stream.consumed_serial == serial && packet->forwarded_with_receipt.load()
                    && packet->producer_queue.Get() == gpu.queue.Get(), "original SDK NR uses the current ordered private guides");
          confirmed = true;
        }
        finish();
        swap();
        reopen();
        if (expired) break;
      }
      Check(confirmed && !owner, "an ordinary unprimed reader binds and then retires an original provider");
    }
  }

  for (bool discovery : {true, false}) {
    scene::SetEnabled(discovery);
    warm();
    check_delivery(true);
    check_delivery(false);
    check_delivery(true, Inputs::PAIR, SceneCopy::NO_COPY);
    check_delivery(false, Inputs::PAIR, SceneCopy::NO_COPY);
    check_delivery(true, Inputs::PAIR, SceneCopy::OTHER);
    check_delivery(true, Inputs::PAIR, SceneCopy::OTHER_AFTER_TRANSITION);
    check_delivery(true, Inputs::PAIR, SceneCopy::OTHER_AFTER_SR_COPY);
    check_delivery(true, Inputs::PAIR, SceneCopy::REPLACED_SR_CHAIN);
    check_delivery(true, Inputs::PAIR, SceneCopy::LATE_CLEAR);
    check_delivery(true, Inputs::PAIR, SceneCopy::EARLY_CLEAR);
    check_delivery(true, Inputs::PAIR, SceneCopy::PARTIAL_CLEAR);
  }
  for (const auto inputs : {Inputs::MOTION, Inputs::DEPTH, Inputs::NO_JITTER, Inputs::PAIR}) {
    warm(inputs);
    check_delivery(true, inputs);
    if (inputs == Inputs::DEPTH) check_delivery(false, inputs);
  }
  enum class SameQueueTurn {
    CURRENT, TWO_EVALUATES, OTHER_PROVIDER, OTHER_OUTPUT, SDK_CONFLICT, FULL_CLEAR, UNFORWARDED,
    SDK_NO_MARKER, SDK_WITHDRAWN, SDK_PENDING, BOUND_VIEW, POST_PROCESS, AUTO_TAG, AUTO_TAG_NO_NATIVE,
    SAME_RECORDING, SECOND_OUTPUT, SECOND_VIEW, SDK_PENDING_CONFLICT,
  };
  const auto check_same_queue = [&](SameQueueTurn turn) {
    std::cout << "PRESENT_SAME_QUEUE turn=" << static_cast<unsigned>(turn) << '\n';
    warm();
    auto* const back = application_color();
    Check(SUCCEEDED(back->SetPrivateData(native::kAdaptiveOutputIdentityGuid, 0, nullptr)),
          "ordinary same-queue fixture starts without an adaptive BB generation");
    const auto before = native::present_capture_serial;
    gpu.list->SetPredication(nullptr, 0, D3D12_PREDICATION_OP_EQUAL_ZERO);
    const bool conflict = turn == SameQueueTurn::SECOND_OUTPUT || turn == SameQueueTurn::SECOND_VIEW;
    const auto record = [&](bool second) {
      funnel_accounting_tests::Restore restore;
      if (turn == SameQueueTurn::SECOND_VIEW) {
        auto& sdk = native::streamline_output_context;
        restore.Value(&sdk);
        sdk.sr_feature = sl::kFeatureDLSS;
        sdk.viewport = second ? 84u : 83u;
        sdk.frame = 123;
        sdk.source = rate::SourceIdentity{.handle = reinterpret_cast<uintptr_t>(source),
            .generation = native::features.at(source).source_generation, .device = identity(gpu.device.Get()),
            .resource = identity(sr_output), .resource_generation = native::AdaptiveResourceGeneration(sr_output)};
      }
      evaluate_sr(gpu.list.Get(), true, second && turn == SameQueueTurn::SECOND_OUTPUT);
    };
    record(false);
    if (turn == SameQueueTurn::OTHER_PROVIDER) {
      gpu.Transition(other_scene.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
      gpu.Write(other_scene.Get(), 0x6f);
      gpu.Transition(other_scene.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
      native::ObserveUpstreamDx12({.source = addon::sr::Source::XESS, .context = 1, .command_list = gpu.list.Get(),
          .output = {.resource = other_scene.Get()}, .output_width = static_cast<uint32_t>(desc.Width),
          .output_height = desc.Height});
    }
    auto* candidate = std::ranges::max_element(native::present_guide_sets, {}, &native::PresentGuideSet::serial);
    Check(candidate != std::end(native::present_guide_sets) && candidate->serial > before
              && candidate->source_handle == source && candidate->dx12_guide_read,
          "ordinary SR prepares an exact private packet on the application Direct list");
    auto packet = candidate->dx12_guide_read;
    auto serial = candidate->serial;
    const auto output_owner = candidate->dx12_ordered_sr_output;
    const auto first = packet;
    const auto first_marker = candidate->marker;
    const bool repeat = turn == SameQueueTurn::SAME_RECORDING || conflict;
    if (repeat) {
      record(true);
      const auto last = std::ranges::max_element(native::present_guide_sets, {}, &native::PresentGuideSet::serial);
      Check(last->serial > serial && last->sr_recording == candidate->sr_recording
                && (last->sr_source.resource != candidate->sr_source.resource) == (turn == SameQueueTurn::SECOND_OUTPUT)
                && !addon::submission::ResourceReleasable(first_marker),
            "both game evaluates share a live recording and retain the first clone writes");
      if (conflict) {
        Check(!last->dx12_guide_read, "two different outputs or views cannot share the recording's reader");
      } else {
        Check(last->dx12_guide_read && last->dx12_guide_read != first
                  && last->dx12_guide_read->motion_clone != first->motion_clone
                  && last->dx12_guide_read->depth_clone != first->depth_clone,
              "the second evaluation owns fresh inputs on the same output");
        packet = last->dx12_guide_read;
        serial = last->serial;
      }
    }
    const auto foreign = reinterpret_cast<uintptr_t>(&turn);
    if (turn == SameQueueTurn::OTHER_OUTPUT) {
      const std::array foreign_buffers{identity(other_scene.Get())};
      rate::RegisterPresentOutput(foreign, identity(gpu.device.Get()), foreign, foreign_buffers);
    }
    constexpr uint32_t sdk_viewport = 83;
    const bool auto_tag = turn == SameQueueTurn::AUTO_TAG || turn == SameQueueTurn::AUTO_TAG_NO_NATIVE;
    const bool wrong_view = turn == SameQueueTurn::SDK_CONFLICT || turn == SameQueueTurn::SDK_PENDING_CONFLICT;
    const bool pending = turn == SameQueueTurn::SDK_PENDING || turn == SameQueueTurn::SDK_PENDING_CONFLICT;
    const bool bound = wrong_view || turn == SameQueueTurn::BOUND_VIEW || auto_tag;
    if (auto_tag) {
      native::independent_fg_enabled.store(1);
      rate::BindNativeOutput(output_owner, sdk_viewport, 0, 123,
          {.back_buffer = identity(back), .index = 123, .observed_ns = rate::NowNs()});
      Check(addon::fg::input::route.Automatic() && rate::HasNativeApplicationTags(output_owner)
                && !rate::NativeMode(output_owner), "FG Auto sees the shared tag without any game FG options");
    } else if (bound) {
      rate::BindNativeOutput(output_owner, sdk_viewport);
    }
    if (wrong_view || pending || turn == SameQueueTurn::SDK_NO_MARKER || turn == SameQueueTurn::SDK_WITHDRAWN) {
      candidate->ordinary_streamline_sr = true;
      candidate->ordinary_guide_frame = native::PresentGuideSet::StreamlineFrame{
          wrong_view ? sdk_viewport + 1 : sdk_viewport, 123, !pending};
      if (turn == SameQueueTurn::SDK_WITHDRAWN) native::RetireOrdinaryGuideFrame12(sdk_viewport);
    }
    if (turn == SameQueueTurn::POST_PROCESS) {
      // Once the SDK has supplied M/D the game may freely compose its color.
      // A final clear or later color work does not modify the private guides.
      clear_backbuffer(gpu.list.Get(), back, false);
      gpu.Transition(back, fixture::PRESENT, D3D12_RESOURCE_STATE_COPY_DEST);
      gpu.list->CopyResource(back, other_scene.Get());
      gpu.Transition(back, D3D12_RESOURCE_STATE_COPY_DEST, fixture::PRESENT);
    }
    if (turn == SameQueueTurn::FULL_CLEAR) clear_backbuffer(gpu.list.Get(), back, false);
    const bool submitted = turn != SameQueueTurn::UNFORWARDED;
    if (submitted) {
      submit();
      if (repeat) {
        Check(!first->forwarded_with_receipt.load() && !addon::submission::ResourceReleasable(first_marker),
              "only the last unambiguous reader can run, and the list is still replayable");
      }
      if (!conflict) {
        Check(packet->forwarded_with_receipt.load() && packet->producer_queue.Get() == gpu.queue.Get(),
              "the private read actually follows one application Direct submission");
      }
      if (turn == SameQueueTurn::TWO_EVALUATES) {
        // The game updates the same view again before presenting it.
        reopen();
        gpu.list->SetPredication(nullptr, 0, D3D12_PREDICATION_OP_EQUAL_ZERO);
        capture_sr(gpu.list.Get(), Inputs::PAIR);
        submit();
        const auto last = std::ranges::max_element(native::present_guide_sets, {}, &native::PresentGuideSet::serial);
        Check(last->serial > serial && last->dx12_guide_read && last->dx12_guide_read->forwarded_with_receipt.load(),
              "the second evaluation submitted its own current private inputs");
        packet = last->dx12_guide_read;
        serial = last->serial;
      }
    }
    if (turn == SameQueueTurn::CURRENT) {
      uint64_t generation = 0;
      UINT bytes = sizeof(generation);
      Check(FAILED(back->GetPrivateData(native::kAdaptiveOutputIdentityGuid, &bytes, &generation))
                && candidate->dx12_ordered_writes.empty(),
            "same-queue NR does not need a backbuffer write or an adaptive GUID");
    }
    ID3D12Resource* nr_motion = nullptr;
    ID3D12Resource* nr_depth = nullptr;
    std::optional<native::PresentSrChoice> sr_choice;
    model_parameter_observer = [&](const NVSDK_NGX_Handle*, const NVSDK_NGX_Parameter* parameters) {
      nr_motion = native::GetD3D12Resource(parameters, "DLSSNR.MVec");
      nr_depth = native::GetD3D12Resource(parameters, "DLSSNR.Depth");
      if (turn == SameQueueTurn::CURRENT) {
        sr_choice = native::ChoosePresentSr(native::present_streams.at(&output), false, true, back);
      }
    };
    present();
    const auto& stream = native::present_streams.at(&output);
    if (turn == SameQueueTurn::CURRENT) {
      Check(sr_choice == native::PresentSrChoice::GAME_SR, "the submitted intermediate belongs to this reader");
    } else if (turn == SameQueueTurn::UNFORWARDED) {
      Check(native::ChoosePresentSr(stream, false, true, back) == native::PresentSrChoice::DLAA,
            "an unsubmitted snapshot cannot claim the output");
    }
    if (auto_tag) {
      Check(stream.game_input_probe.binding.output == output_owner && !stream.game_input_probe.observed.BlocksIndependent()
                && (stream.game_input_probe.binding.native_output == 0) == (turn == SameQueueTurn::AUTO_TAG_NO_NATIVE)
                && stream.OrdinarySrReader(), "requested Auto FG leaves the actual ordinary reader in place");
      native::independent_fg_enabled.store(0);
    }
    const bool expected = auto_tag || turn == SameQueueTurn::SAME_RECORDING
        || turn == SameQueueTurn::CURRENT || turn == SameQueueTurn::FULL_CLEAR
        || turn == SameQueueTurn::OTHER_OUTPUT || turn == SameQueueTurn::TWO_EVALUATES
        || turn == SameQueueTurn::SDK_PENDING || turn == SameQueueTurn::SDK_NO_MARKER
        || turn == SameQueueTurn::BOUND_VIEW || turn == SameQueueTurn::POST_PROCESS;
    const auto plan = scene::Read(stream.application_output).plan;
    Check((stream.consumed_serial == serial) == expected
              && (nr_motion == packet->motion.Get()) == expected && (nr_depth == packet->depth.Get()) == expected
              && plan.native_motion == expected && plan.native_depth == expected,
          "ordinary NR binds the current pair from the latest unopposed same-queue SR submission");
#if defined(NR_NEXUS_DEV_CONTROL)
    const auto& edge = stream.present_work.nr_reader;
    Check(edge.single_view_submit == expected && (!expected || (edge.selected == serial && edge.picked
              && edge.forwarded && edge.same_queue && !edge.ordered_scene)),
          "distinguish private same-queue submission from a full copy");
#endif
    if (bound) rate::ReleaseNativeViewport(sdk_viewport);
    if (turn == SameQueueTurn::OTHER_OUTPUT) rate::DestroyPresentOutput(foreign);
    if (!submitted) Check(SUCCEEDED(gpu.list->Close()), "discard the unforwarded application list");
    finish();
    if (expected) {
      nr_motion = nullptr;
      nr_depth = nullptr;
      present();
      Check(nr_motion != packet->motion.Get() && nr_depth != packet->depth.Get(),
            "a repeated application callback cannot borrow the prior same-queue private reader");
      finish();
    }
    model_parameter_observer = {};
    swap();
    reopen();
    if (repeat) {
      const addon::RuntimeLock lock(native::runtime_mutex);
      native::PruneCompletedSubmissionUses();
      Check(addon::submission::ResourceReleasable(first_marker), "retire the superseded clone writes after Reset");
    }
  };
  scene::SetEnabled(false);
  for (const auto turn : {SameQueueTurn::CURRENT, SameQueueTurn::TWO_EVALUATES, SameQueueTurn::OTHER_PROVIDER,
                          SameQueueTurn::OTHER_OUTPUT, SameQueueTurn::SDK_CONFLICT, SameQueueTurn::FULL_CLEAR,
                          SameQueueTurn::UNFORWARDED, SameQueueTurn::SDK_NO_MARKER, SameQueueTurn::SDK_WITHDRAWN,
                          SameQueueTurn::SDK_PENDING, SameQueueTurn::BOUND_VIEW, SameQueueTurn::POST_PROCESS,
                          SameQueueTurn::AUTO_TAG, SameQueueTurn::SAME_RECORDING,
                          SameQueueTurn::SECOND_OUTPUT, SameQueueTurn::SECOND_VIEW, SameQueueTurn::SDK_PENDING_CONFLICT}) {
    check_same_queue(turn);
  }
  // Keep the physical DXGI fixture alive but withhold only the native
  // chain alias from the output registry. Rewarm each actual registration.
  rate::RegisterPresentOutput(window, identity(gpu.device.Get()), 0, output.BackbufferIdentities());
  check_same_queue(SameQueueTurn::AUTO_TAG_NO_NATIVE);
  rate::RegisterPresentOutput(window, identity(gpu.device.Get()), identity(output.swapchain.Get()),
                              output.BackbufferIdentities());
  enum class SlDepth { SNAPSHOT, DIRECT, DSV };
  for (const auto [fields, depth_kind] : {std::pair{Inputs::PAIR, SlDepth::SNAPSHOT}, {Inputs::MOTION, SlDepth::SNAPSHOT},
                                          {Inputs::DEPTH, SlDepth::SNAPSHOT}, {Inputs::MOTION, SlDepth::DIRECT},
                                          {Inputs::MOTION, SlDepth::DSV}}) {
    const bool through = depth_kind != SlDepth::SNAPSHOT;
    // Use the same physical queue and real wrapped SR call, with an independent
    // guide frontend in place of the ordinary NR-only reader.
    namespace backend = addon::temporal_backend;
    warm();
    auto& stream = native::present_streams.at(&output);
    const auto key = stream.application_output;
    stream.RetireDx12GuideFrontend();
    funnel_accounting_tests::Restore shared;
    shared.Atomic(&native::independent_fg_enabled);
    shared.Atomic(&native::temporal_guide_estimation_enabled);
    shared.Value(&stream.temporal_fg_ui.installed_engine);
    shared.Value(&backend::client::modules.current);
    native::independent_fg_enabled.store(1);
    native::temporal_guide_estimation_enabled.store(true);
    stream.temporal_fg_owner = true;
    stream.temporal_frontend = window;
    stream.temporal_fg_ui.installed_engine = addon::ui::independent_fg_panel::Engine::INTEL_XEFG;
    stream.standalone_dx12_queue = gpu.queue;
    stream.standalone_dx12_buffer_generation = key.generation;
    stream.standalone_dx12_guide_frontend =
        std::make_shared<addon::native_guide_queue::GuideFrontend>(window, key.generation, false, true);
    static unsigned records;
    records = 0;
    static ID3D12Resource* normalized_depth;
    shared.Value(&normalized_depth);
    static PresentDepth* sampled_dsv;
    shared.Value(&sampled_dsv);
    PresentDepth dsv;
    ComPtr<ID3D12Resource> normalized;
    if (through) {
      // The companion mock returns the active region on its own half-float
      // plane so FG cannot sample the application image after restoring it.
      const auto shape = game_depth->GetDesc();
      normalized = gpu.Texture(static_cast<UINT>(shape.Width), shape.Height, DXGI_FORMAT_R16_FLOAT,
                               D3D12_RESOURCE_STATE_COPY_DEST);
      if (depth_kind == SlDepth::DSV) {
        dsv.Clear(gpu, static_cast<UINT>(shape.Width), shape.Height, true, true);
        sampled_dsv = &dsv;
      }
      const std::vector<uint16_t> values(shape.Width * shape.Height, sampled_dsv ? 0x3600 : 0x3800);
      auto transfer = gpu.CreateTextureTransfer(normalized.Get());
      gpu.UploadTexture(normalized.Get(), transfer, reinterpret_cast<const uint8_t*>(values.data()),
                        values.size() * sizeof(uint16_t), shape.Width * sizeof(uint16_t));
      gpu.Transition(normalized.Get(), D3D12_RESOURCE_STATE_COPY_DEST, NATIVE_INPUT_STATE);
      normalized_depth = normalized.Get();
    }
    auto companion = std::make_shared<backend::client::Module>();
    companion->create = +[](const backend::CreateDx12*, void** handle) noexcept {
      *handle = &records;
      return backend::Result::READY;
    };
    companion->record_shared_guides = +[](void*, const backend::FrameDx12* frame, backend::AmdFlowRefinement,
        backend::OutputDx12* guides, backend::MotionSourceDx12* origin, backend::AmdFlowReceiptDx12*,
        backend::StandaloneDepthPrefixDx12*, backend::DepthPolicy) noexcept {
      ++records;
      if (!frame->native_motion || !frame->native_depth) return backend::Result::INVALID_INPUT;
      *guides = {.result = backend::Result::READY, .motion = frame->native_motion, .depth = frame->native_depth,
                 .source_generation = frame->source_generation, .source_sequence = frame->source_sequence,
                 .motion_ready = true, .depth_ready = true};
      if (normalized_depth) {
        ComPtr<ID3D12DebugCommandList> debug;
        if (!frame->commands || (SUCCEEDED(frame->commands->QueryInterface(IID_PPV_ARGS(&debug)))
            && !debug->AssertResourceState(frame->native_depth, 0, NATIVE_INPUT_STATE))) return backend::Result::INVALID_INPUT;
        if (sampled_dsv) {
          const auto& area = sampled_dsv->area;
          const float width = static_cast<float>(area.left + area.width);
          const float height = static_cast<float>(area.top + area.height);
          if (frame->depth_view_offset_x != area.left / width || frame->depth_view_offset_y != area.top / height
              || frame->depth_view_scale_x != area.width / width || frame->depth_view_scale_y != area.height / height
              || !sampled_dsv->Sample(frame->commands, frame->native_depth, sampled_dsv->shared)) {
            return backend::Result::INVALID_INPUT;
          }
        }
        guides->depth = normalized_depth;
      }
      *origin = backend::MotionSourceDx12::NATIVE;
      return guides->result;
    };
    companion->commit = +[](void*, const backend::SubmittedDx12*) noexcept {};
    companion->destroy = +[](void*) noexcept {};
    backend::client::modules.current = companion;

    namespace tags = native::ordinary_sl_guides;
    constexpr uint32_t viewport = 195;
    const auto token = static_cast<uint32_t>(stream.application_sequence + 1);
    auto* const back = application_color();
    gpu.list->SetPredication(nullptr, 0, D3D12_PREDICATION_OP_EQUAL_ZERO);
    if (fields != Inputs::PAIR) {
      const bool supply_motion = fields == Inputs::DEPTH;
      sl::Resource image(sl::ResourceType::eTex2d, supply_motion ? game_motion : game_depth);
      image.state = NATIVE_INPUT_STATE;
      const auto shape = (supply_motion ? game_motion : game_depth)->GetDesc();
      const sl::Extent rect{.width = static_cast<uint32_t>(shape.Width), .height = shape.Height};
      const sl::ResourceTag complement(&image, supply_motion ? sl::kBufferTypeMotionVectors : sl::kBufferTypeDepth,
                                       sl::ResourceLifecycle::eOnlyValidNow, &rect);
      if (!through) tags::FinishTag(tags::SaveBeforeTag(viewport, token, &complement, 1, gpu.list.Get()), true);
      // This unrelated view only supplies the role already saved by NGX.
      sl::Resource other(sl::ResourceType::eTex2d, supply_motion ? game_depth : game_motion);
      other.state = NATIVE_INPUT_STATE;
      const auto extent = (supply_motion ? game_depth : game_motion)->GetDesc();
      const sl::Extent region{.width = static_cast<uint32_t>(extent.Width), .height = extent.Height};
      const sl::ResourceTag unused(&other, supply_motion ? sl::kBufferTypeDepth : sl::kBufferTypeMotionVectors,
                                   sl::ResourceLifecycle::eOnlyValidNow, &region);
      tags::FinishTag(tags::SaveBeforeTag(viewport + 1, token, &unused, 1, gpu.list.Get()), true);
    }
    capture_sr(gpu.list.Get(), fields);
    auto* tagged_depth = sampled_dsv ? dsv.image.Get() : game_depth;
    const auto declared = sampled_dsv ? D3D12_RESOURCE_STATE_DEPTH_WRITE : D3D12_RESOURCE_STATE_COPY_SOURCE;
    if (through) {
      if (!sampled_dsv) gpu.Transition(game_depth, NATIVE_INPUT_STATE, declared);
      sl::Resource depth(sl::ResourceType::eTex2d, tagged_depth);
      depth.state = declared;
      const auto size = game_depth->GetDesc();
      const auto rect = sampled_dsv ? dsv.area : sl::Extent{.width = static_cast<UINT>(size.Width), .height = size.Height};
      const sl::ResourceTag tag(&depth, sl::kBufferTypeDepth, sl::eValidUntilPresent, &rect);
      tags::FinishTag(tags::SaveBeforeTag(viewport, token, &tag, 1, nullptr), true);
    }
    submit();
    const auto attempt = native::BeginOrdinaryPresentAttempt(&output.queue, &output);
    const auto now = native::SteadyNowNs();
    Check(attempt && native::AdvanceApplicationInterval(stream, false, now), "begin the shared application interval");
    // This fixture builds the application turn in place of ObserveTemporalApplication.
    // The warm-up edit belongs to the previous application frame.
    stream.temporal_delivery.edited = false;
    stream.temporal_delivery.nr_workload = 0;
    stream.temporal_delivery.nr_used_estimated_guides = false;
    auto frame = stream.temporal_source.pair.current;
    frame.source.sequence = stream.application_sequence;
    frame.time.ticks = now;
    stream.temporal_game_reset = false;
    stream.temporal_source_new = stream.temporal_source.Observe(frame) == addon::temporal_guides::Observation::NEW_FRAME;
    stream.standalone_source = {.frontend = window, .application_color = identity(back), .buffer_generation = key.generation,
        .application_attempt = attempt.serial, .source_epoch = stream.temporal_epoch,
        .source_sequence = stream.application_sequence, .complete_scene = true};
    auto* capture = native::SelectStandaloneNativeGuides(stream, back, gpu.queue.Get(), false);
    Check(!stream.OrdinarySrReader() && stream.temporal_source.pair.continuous && capture && capture->source_handle == source
              && capture->dx12_ordered_sr_output == key && !capture->native_copy_tail.sealed && capture->SingleViewPacket(),
          "the private SR snapshot belongs to the independent reader on this application frame");
    const auto packet = capture->dx12_guide_read;
    std::optional<tags::Receipt> extra;
    if (fields != Inputs::PAIR) {
      if (fields == Inputs::MOTION) {
        tags::ObserveEvaluate({.viewport = viewport, .frame = token, .source = capture->sr_source, .sr_feature = sl::kFeatureDLSS},
                              capture->sr_recording, {true, false}, capture->sr_configuration, true);
      }
      const addon::RuntimeLock lock(native::runtime_mutex);
      extra = tags::ReadMissing(key, gpu.queue.Get(), stream.standalone_source_begin_ns, now, &capture->sr_source,
                                packet->motion != nullptr, packet->depth != nullptr, false);
      Check(extra && extra->evaluated == (fields == Inputs::MOTION)
                && static_cast<bool>(extra->motion.snapshot) == !packet->motion
                && static_cast<bool>(extra->depth.snapshot) == (!packet->depth && !through)
                && (!through || (extra->depth.texture.Get() == tagged_depth && extra->depth.state == declared
                    && extra->depth.identity == identity(tagged_depth))),
            "the submitted SL tag fills only the role not saved by NGX, also without an Evaluate marker");
      Check(!tags::ReadApplicationTags(key, gpu.queue.Get(), stream.standalone_source_begin_ns, now),
            "a complete SL-only read cannot merge different views");
    }
    auto* expected_motion = packet->motion ? packet->motion.Get() : extra->motion.texture.Get();
    auto* expected_depth = packet->depth ? packet->depth.Get() : extra->depth.texture.Get();
    scene::Observe(frame, key.generation,
                   scene::Resolve(frame, {.nr = true, .fg = true, .allow_estimation = true}, {}), now);
    const auto calls = model_calls;
    model_parameter_observer = [&](const NVSDK_NGX_Handle*, const NVSDK_NGX_Parameter* parameters) {
      const bool depth_matches = sampled_dsv ? dsv.SampleNr(gpu, parameters)
          : native::GetD3D12Resource(parameters, "DLSSNR.Depth") == expected_depth;
      std::cout << "PRESENT_SHARED_NR ngx=" << static_cast<unsigned>(fields)
                << " actual_motion=" << (native::GetD3D12Resource(parameters, "DLSSNR.MVec") == expected_motion)
                << " actual_depth=" << depth_matches << std::endl;
      Check((extra || scene::Read(key).plan.estimate_motion)
                && native::GetD3D12Resource(parameters, "DLSSNR.MVec") == expected_motion && depth_matches,
            "the NR model reads the actual private pair before submission confirms its evidence");
    };
    if (fields == Inputs::MOTION) {
      native::RecordStandaloneD3DSource(&output.queue, &output, native::StandaloneSourceTurn::EARLY_GUIDES);
      Check(records == 1 && stream.standalone_guides.HasGuides(stream.temporal_epoch, frame.source.sequence),
            "the early independent reader submits NGX motion with the SDK depth");
    }
    native::RunPresentPath(&output.queue, &output);
    model_parameter_observer = {};
    native::EndOrdinaryPresentAttempt(attempt);
    finish();
    const auto observed = scene::Read(key);
    const auto& nr = observed.consumers[static_cast<size_t>(scene::Consumer::NR)];
    const auto& shared_pair = stream.temporal_delivery;
    auto* shared_depth = through ? normalized_depth : expected_depth;
    std::cout << "PRESENT_SHARED_FG ngx=" << static_cast<unsigned>(fields)
              << " seq=" << frame.source.sequence << " nr=" << model_calls - calls << " records=" << records
              << " pair=" << shared_pair.HasNativePair(stream.temporal_epoch, frame.source.sequence)
              << " inputs=" << (shared_pair.guides.motion == expected_motion) << '/' << (shared_pair.guides.depth == shared_depth)
              << " origins=" << (shared_pair.native_motion_source == identity(game_motion))
              << '/' << (shared_pair.native_depth_source == identity(tagged_depth))
              << " sources=" << static_cast<unsigned>(nr.motion) << '/' << static_cast<unsigned>(nr.depth)
              << " reliable=" << observed.plan.reliable_pair << " flow=" << observed.plan.estimate_motion << std::endl;
    Check(model_calls == calls + 1 && records == 1 && packet->producer_queue.Get() == gpu.queue.Get()
              && stream.temporal_delivery.HasNativePair(stream.temporal_epoch, frame.source.sequence)
              && stream.temporal_delivery.HasGameMotion() && !stream.temporal_delivery.nr_used_estimated_guides
              && stream.temporal_delivery.guides.motion == expected_motion
              && stream.temporal_delivery.guides.depth == shared_depth
              && stream.temporal_delivery.native_motion_source == identity(game_motion)
              && stream.temporal_delivery.native_depth_source == identity(tagged_depth)
              && nr.sequence == frame.source.sequence && nr.motion == scene::Source::GAME && nr.depth == scene::Source::GAME
              && observed.plan.native_motion && observed.plan.native_depth && observed.plan.reliable_pair
              && !observed.plan.estimate_motion && observed.plan.availability == scene::Availability::VALID,
          "shared FG delivery and the NR receipt refine one ordered pair without a second producer");
    if (extra) {
      const auto& snapshot = extra->motion.snapshot ? extra->motion.snapshot : extra->depth.snapshot;
      const auto& delivery = stream.temporal_delivery;
      Check(!capture->standalone_readers.empty()
                && (through ? !snapshot && delivery.depth_tag && delivery.depth_tag->frame == token
                         && delivery.fence && delivery.value && delivery.fence->GetCompletedValue() >= delivery.value
                     : snapshot && snapshot->read.fence == delivery.fence && snapshot->read.value == delivery.value),
            "SL and NGX retain the same submitted guide read");
      const addon::RuntimeLock lock(native::runtime_mutex);
      tags::Retire(viewport);
      tags::Retire(viewport + 1);
    }
    stream.RetireDx12GuideFrontend();
    stream.temporal_fg_owner = false;
    stream.temporal_frontend = 0;
    stream.temporal_delivery = {};
    stream.standalone_submission.RetireCompleted(&stream.standalone_guides);
    stream.temporal_nr_submission.RetireCompleted(&stream.temporal_nr_guides);
    native::standalone_sr_watch.Reset();
    swap();
    reopen();
    if (sampled_dsv) {
      dsv.Verify(gpu);
      submit();
      reopen();
    } else if (through) {
      gpu.Transition(game_depth, declared, NATIVE_INPUT_STATE);
    }
  }
  // Leave a fresh reader armed for the retirement check below.
  warm();

  {
    const addon::RuntimeLock lock(native::runtime_mutex);
    auto& owner = native::present_streams.at(&output);
    Check(owner.OrdinarySrReader() && owner.standalone_dx12_queue && !native::standalone_sr_watch.target,
          "ordinary NR uses the private reader without an FG color watch");
    owner.RetireDx12GuideFrontend();
    Check(!owner.OrdinarySrReader() && !owner.standalone_dx12_queue && !owner.standalone_dx12_buffer_generation
              && !native::standalone_sr_watch.target && !native::standalone_sr_watch.native.load(),
          "retiring the ordinary queue needs no further application callback");
  }
  {
    namespace tags = native::ordinary_sl_guides;
    const uint32_t viewport = 197;
    const fixture::OutputFrameToken token(199);
    const sl::ViewportHandle view(viewport);
    funnel_accounting_tests::Restore hooks;
    hooks.Value(&native::real_streamline_set_tag_for_frame);
    hooks.Value(&native::real_streamline_set_constants);
    native::real_streamline_set_tag_for_frame = +[](const sl::FrameToken&, const sl::ViewportHandle&,
        const sl::ResourceTag*, uint32_t, sl::CommandBuffer*) { return sl::Result::eOk; };
    native::real_streamline_set_constants = +[](const sl::Constants&, const sl::FrameToken&, const sl::ViewportHandle&) {
      return sl::Result::eOk;
    };
    sl::Constants constants;
    constants.motionVectors3D = sl::eFalse;
    constants.cameraMotionIncluded = sl::eTrue;
    constants.motionVectorsJittered = sl::eFalse;
    constants.depthInverted = sl::eTrue;
    constants.reset = sl::eFalse;
    constants.mvecScale = {1.f, 1.f};
    constants.jitterOffset = {0.f, 0.f};
    Check(native::HookedStreamlineSetConstants(constants, token, view) == sl::Result::eOk,
          "ordinary SL constants retain the exact accepted viewport and frame");
    auto ephemeral = gpu.Texture(8, 8, DXGI_FORMAT_R16G16_FLOAT);
    gpu.Write(ephemeral.Get(), 0x31);
    gpu.Transition(ephemeral.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
    gpu.list->SetPredication(nullptr, 0, D3D12_PREDICATION_OP_EQUAL_ZERO);
    sl::Resource motion(sl::ResourceType::eTex2d, ephemeral.Get());
    motion.state = NATIVE_INPUT_STATE;
    const sl::Extent rect{.top = 1, .left = 2, .width = 4, .height = 3};
    const sl::ResourceTag tag(&motion, sl::kBufferTypeMotionVectors, sl::ResourceLifecycle::eOnlyValidNow, &rect);
    const auto owner = rate::MatchPresentOutput(window, identity(application_color()));
    const auto read = [&](uint32_t frame) {
      const addon::RuntimeLock lock(native::runtime_mutex);
      return tags::Read(viewport, frame, owner, gpu.queue.Get());
    };
    Check(native::HookedStreamlineSetTagForFrame(token, view, &tag, 1, gpu.list.Get()) == sl::Result::eOk
              && !read(199), "a saved volatile frame stays unreadable until the application's native submit");
    gpu.Transition(ephemeral.Get(), NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COMMON);
    gpu.Write(ephemeral.Get(), 0x61);
    gpu.Transition(ephemeral.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
    submit();
    const auto saved = read(199);
    Check(saved && saved->motion.snapshot && saved->motion.texture.Get() != ephemeral.Get()
              && saved->motion.x == 2 && saved->motion.y == 1 && saved->motion.width == 4 && saved->motion.height == 3
              && saved->parameters && saved->parameters->inverted && !read(198), "the exact accepted token owns an ordered private snapshot");
    reopen();
    auto pixels = gpu.CreateTextureTransfer(saved->motion.texture.Get());
    gpu.Transition(saved->motion.texture.Get(), NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COPY_SOURCE);
    gpu.RecordTextureReadback(saved->motion.texture.Get(), pixels);
    gpu.Transition(saved->motion.texture.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, NATIVE_INPUT_STATE);
    submit();
    Check(std::ranges::all_of(gpu.ReadTexture(pixels), [](uint8_t byte) { return byte == 0x31; }),
          "the short-lived tag snapshot preserves pre-reuse texture bytes");
    // The short-lived tag and the full pair below have distinct SL frame
    // tokens. Advance the real application window between those inputs.
    present();
    swap();
    reopen();
    hooks.Value(&native::real_streamline_evaluate);
    hooks.Value(&native::real_streamline_set_tag);
    native::real_streamline_set_tag = +[](const sl::ViewportHandle&, const sl::ResourceTag*, uint32_t, sl::CommandBuffer*) {
      return sl::Result::eOk;
    };
    native::real_streamline_evaluate = +[](sl::Feature, const sl::FrameToken&, const sl::BaseStructure**,
        uint32_t, sl::CommandBuffer*) { return sl::Result::eOk; };
    enum class TagTurn { FRAMED, LEGACY_AUTO, INLINE, NATIVE };
    const auto check_present = [&](uint32_t frame, TagTurn turn) {
      const auto begin = native::SteadyNowNs();
      const fixture::OutputFrameToken current(frame);
      auto* back = application_color();
      const auto extent = back->GetDesc();
      const auto width = static_cast<uint32_t>(extent.Width / 2);
      const auto height = extent.Height / 2;
      auto game_m = gpu.Texture(width + 2, height + 1, DXGI_FORMAT_R16G16_FLOAT);
      auto game_d = gpu.Texture(width + 2, height + 1, DXGI_FORMAT_R32_FLOAT);
      gpu.Write(game_m.Get(), 0x31);
      gpu.Write(game_d.Get(), 0x42);
      gpu.Transition(game_m.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
      gpu.Transition(game_d.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
      gpu.list->SetPredication(nullptr, 0, D3D12_PREDICATION_OP_EQUAL_ZERO);
      sl::Resource motion_tag(sl::ResourceType::eTex2d, game_m.Get());
      sl::Resource depth_tag(sl::ResourceType::eTex2d, game_d.Get());
      motion_tag.state = depth_tag.state = NATIVE_INPUT_STATE;
      const sl::Extent tagged_rect{.top = 1, .left = 2, .width = width, .height = height};
      const sl::ResourceTag tagged[]{
          {&motion_tag, sl::kBufferTypeMotionVectors, sl::ResourceLifecycle::eOnlyValidNow, &tagged_rect},
          {&depth_tag, sl::kBufferTypeDepth, sl::ResourceLifecycle::eOnlyValidNow, &tagged_rect}};
      const auto foreign = reinterpret_cast<uintptr_t>(&turn);
      if (turn == TagTurn::LEGACY_AUTO) {
        native::independent_fg_enabled.store(1);
        const std::array foreign_buffers{identity(other_scene.Get())};
        rate::RegisterPresentOutput(foreign, identity(gpu.device.Get()), foreign, foreign_buffers);
        Check(addon::fg::input::route.Automatic() && !addon::fg::input::route.Current()
                  && native::HookedStreamlineSetTag(view, tagged, 2, gpu.list.Get()) == sl::Result::eOk,
              "requested Auto FG and another registered output leave unframed ordinary tags visible");
      } else if (turn == TagTurn::INLINE) {
        Check(native::HookedStreamlineSetConstants(constants, current, view) == sl::Result::eOk,
              "the game supplies an explicit scale for local motion");
        const sl::BaseStructure* inputs[]{&view, &tagged[0], &tagged[1]};
        Check(native::HookedStreamlineEvaluate(sl::kFeatureDLSS, current, inputs, 3, gpu.list.Get()) == sl::Result::eOk,
              "the public Evaluate consumes local tags without an inner NGX call");
      } else {
        funnel_accounting_tests::Restore fg_only;
        if (turn == TagTurn::FRAMED) {
          fg_only.Atomic(&native::enabled);
          fg_only.Atomic(&addon::sr::enabled);
          fg_only.Atomic(&native::independent_fg_enabled);
          fg_only.Atomic(&native::independent_fg_startup_engine);
          native::enabled.store(false);
          addon::sr::enabled.store(false);
          native::independent_fg_enabled.store(1);
          native::independent_fg_startup_engine.store(
              static_cast<uint32_t>(addon::ui::independent_fg_panel::Engine::INTEL_XEFG));
          Check(tags::Wanted(), "standalone XeFG collects ordinary tags without NR or Present SR");
        }
        Check(native::HookedStreamlineSetTagForFrame(current, view, tagged, 2, gpu.list.Get()) == sl::Result::eOk,
              "the public framed tag call needs no other SDK marker or Evaluate");
      }
      std::shared_ptr<const addon::native_guide_queue::GuideReadPacket> native_packet;
      if (turn == TagTurn::NATIVE) {
        const auto& stream = native::present_streams.at(&output);
        const auto previous_serial = native::present_capture_serial;
        capture_sr(gpu.list.Get(), Inputs::PAIR);
        const auto exact = std::ranges::max_element(native::present_guide_sets, {}, &native::PresentGuideSet::serial);
        std::cout << "PRESENT_SL_NGX reader=" << stream.OrdinarySrReader()
                  << " queue=" << (stream.standalone_dx12_queue.Get() == gpu.queue.Get())
                  << " generation=" << stream.standalone_dx12_buffer_generation
                  << " sr_seen=" << native::ngx_dlss_evaluate_seen.load()
                  << " native=" << native::ObservesNativeSrGuides()
                  << " captures=" << native::present_capture_serial - previous_serial
                  << " owner=" << (exact->source_handle == source)
                  << " fields=" << !!exact->motion << !!exact->depth
                  << " read=" << !!exact->dx12_guide_read << '\n';
        Check(exact != std::end(native::present_guide_sets) && exact->source_handle == source && exact->dx12_guide_read,
              "the real NGX producer provided its own private pair");
        native_packet = exact->dx12_guide_read;
        compose();
      }
      submit();
      const auto end = native::SteadyNowNs();
      const auto receipt = [&] {
        const addon::RuntimeLock lock(native::runtime_mutex);
        return tags::ReadApplicationTags(owner, gpu.queue.Get(), begin, end);
      }();
      Check(receipt && receipt->motion.snapshot && receipt->depth.snapshot
                && receipt->key.frame.has_value() == (turn != TagTurn::LEGACY_AUTO),
            "same-turn tags have real private queue receipts with or without a FrameToken");
      addon::temporal_backend::FrameDx12 from_tags;
      native::BindApplicationTagsDx12(from_tags, *receipt, false);
      Check(from_tags.native_motion == receipt->motion.texture.Get() && from_tags.native_depth == receipt->depth.texture.Get()
                && from_tags.motion_to_uv_x == (turn == TagTurn::INLINE ? 1.f : 1.f / width)
                && from_tags.motion_to_uv_y == (turn == TagTurn::INLINE ? 1.f : 1.f / height)
                && from_tags.native_jitter_known == (turn == TagTurn::INLINE)
                && from_tags.native_depth_inverted == (turn == TagTurn::INLINE),
            "the same ordered private tag images reach the temporal reader with or without constants");
      if (turn == TagTurn::LEGACY_AUTO) {
        native::independent_fg_enabled.store(0);
      }
      ID3D12Resource* nr_motion = nullptr;
      ID3D12Resource* nr_depth = nullptr;
      uint32_t motion_width = 0, depth_width = 0;
      float motion_scale = 0.f;
      model_parameter_observer = [&](const NVSDK_NGX_Handle*, const NVSDK_NGX_Parameter* parameters) {
        nr_motion = native::GetD3D12Resource(parameters, "DLSSNR.MVec");
        nr_depth = native::GetD3D12Resource(parameters, "DLSSNR.Depth");
        motion_width = native::GetUInt(parameters, "DLSSNR.MVecSubrectWidth", 0);
        depth_width = native::GetUInt(parameters, "DLSSNR.DepthSubrectWidth", 0);
        motion_scale = native::GetFloat(parameters, "DLSSNR.MVecScaleX");
      };
      present();
      const auto frame_status = scene::Read(native::present_streams.at(&output).application_output);
      const auto& nr = frame_status.consumers[static_cast<size_t>(scene::Consumer::NR)];
      std::cout << "PRESENT_SL_APPLICATION frame=" << frame << " turn=" << static_cast<unsigned>(turn)
                << " interval=" << native::present_streams.at(&output).application_sequence
                << " nr=" << nr.sequence << " inputs=" << static_cast<unsigned>(nr.motion) << '/' << static_cast<unsigned>(nr.depth)
                << " tagged=" << (nr_motion == receipt->motion.texture.Get()) << (nr_depth == receipt->depth.texture.Get())
                << " extent=" << motion_width << '/' << depth_width << " scale=" << motion_scale << '\n';
      Check(nr.sequence == native::present_streams.at(&output).application_sequence
                && nr.motion == scene::Source::GAME && nr.depth == scene::Source::GAME,
            "the ordinary NR receipt reports the guides that actually reached the runtime");
      if (native_packet) {
        Check(nr_motion == native_packet->motion.Get() && nr_depth == native_packet->depth.Get(),
              "SL tags do not replace an already available NGX pair");
      } else {
        Check(nr_motion == receipt->motion.texture.Get() && nr_depth == receipt->depth.texture.Get()
                  && motion_width == width && depth_width == width
                  && motion_scale == (turn == TagTurn::INLINE ? static_cast<float>(width) : 1.f),
              "ordinary NR binds native role extents and scales independently of full-size color");
      }
      model_parameter_observer = {};
      {
        const addon::RuntimeLock lock(native::runtime_mutex);
        Check(!tags::ReadApplicationTags(owner, gpu.queue.Get(), end, native::SteadyNowNs()),
              "a previously accepted frame cannot provide guides to the next application turn");
      }
      if (turn == TagTurn::LEGACY_AUTO) {
        rate::DestroyPresentOutput(foreign);
      }
      finish();
      swap();
      reopen();
    };
    check_present(200, TagTurn::FRAMED);
    check_present(201, TagTurn::LEGACY_AUTO);
    check_present(202, TagTurn::INLINE);
    check_present(203, TagTurn::NATIVE);
    // No list accompanies these tags. The game has already submitted both
    // images, but only the fields valid through Present can be read in place.
    const auto check_direct = [&](uint32_t frame, Inputs fields) {
      const bool use_m = fields != Inputs::DEPTH;
      const bool use_d = fields != Inputs::MOTION;
      const fixture::OutputFrameToken current(frame);
      const auto extent = application_color()->GetDesc();
      const sl::Extent active{.top = 1, .left = 2, .width = static_cast<UINT>(extent.Width / 2), .height = extent.Height / 2};
      auto raw_m = gpu.Texture(active.width + 2, active.height + 1, DXGI_FORMAT_R16G16_TYPELESS);
      auto raw_d = gpu.Texture(active.width + 2, active.height + 1, DXGI_FORMAT_R32_TYPELESS);
      gpu.Write(raw_m.Get(), 0x31);
      gpu.Write(raw_d.Get(), 0x42);
      gpu.Transition(raw_m.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
      gpu.Transition(raw_d.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
      submit();
      sl::Resource vectors(sl::ResourceType::eTex2d, raw_m.Get()), depth(sl::ResourceType::eTex2d, raw_d.Get());
      vectors.state = D3D12_RESOURCE_STATE_COPY_DEST;
      depth.state = D3D12_RESOURCE_STATE_COPY_SOURCE;
      const sl::ResourceTag images[]{
          {&vectors, sl::kBufferTypeMotionVectors, use_m ? sl::eValidUntilPresent : sl::eValidUntilEvaluate, &active},
          {&depth, sl::kBufferTypeDepth, use_d ? sl::eValidUntilPresent : sl::eOnlyValidNow, &active}};
      const auto begin = native::SteadyNowNs();
      Check(native::HookedStreamlineSetTagForFrame(current, view, images, 2, nullptr) == sl::Result::eOk
                && (fields != Inputs::PAIR || native::HookedStreamlineSetTag(view, images, 2, nullptr) == sl::Result::eOk),
            "the accepted framed and legacy calls may name the same two in-place guides");
      {
        const addon::RuntimeLock lock(native::runtime_mutex);
        const auto offered = tags::ReadApplicationTags(owner, gpu.queue.Get(), begin, native::SteadyNowNs());
        Check(offered && offered->key.frame == frame && !offered->motion.snapshot && !offered->depth.snapshot
                  && offered->motion.texture.Get() == (use_m ? raw_m.Get() : nullptr)
                  && offered->depth.texture.Get() == (use_d ? raw_d.Get() : nullptr),
              "without a list neither valid-now nor valid-until-evaluate can survive as a Present input");
      }
      auto m = gpu.CreateTextureTransfer(raw_m.Get());
      auto d = gpu.CreateTextureTransfer(raw_d.Get());
      const auto calls = model_calls;
      model_parameter_observer = [&](const NVSDK_NGX_Handle*, const NVSDK_NGX_Parameter* block) {
        const auto& fixed = native::present_streams.at(&output).fixed_guides;
        auto* mv = native::GetD3D12Resource(block, "DLSSNR.MVec");
        auto* z = native::GetD3D12Resource(block, "DLSSNR.Depth");
        Check(mv == (use_m ? raw_m.Get() : fixed.motion) && z == (use_d ? raw_d.Get() : fixed.depth)
                  && (!use_m || native::GetUInt(block, "DLSSNR.MVecSubrectBaseX", 0) == active.left)
                  && (!use_d || native::GetUInt(block, "DLSSNR.DepthSubrectBaseY", 0) == active.top),
              "NR uses the original subrect and only substitutes the absent field");
        // EvaluatePresentEdit exposes the actual private NR list here.
        const auto sample = [&](ID3D12Resource* image, const auto& transfer) {
          gpu.Transition(image, NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COPY_SOURCE);
          gpu.RecordTextureReadback(image, transfer);
          gpu.Transition(image, D3D12_RESOURCE_STATE_COPY_SOURCE, NATIVE_INPUT_STATE);
        };
        if (use_m) sample(mv, m);
        if (use_d) sample(z, d);
      };
      present();
      model_parameter_observer = {};
      finish();
      const auto& stream = native::present_streams.at(&output);
      const auto observed = scene::Read(stream.application_output);
      const auto& nr = observed.consumers[static_cast<size_t>(scene::Consumer::NR)];
      Check(model_calls == calls + 1 && nr.sequence == stream.application_sequence
                && nr.motion == (use_m ? scene::Source::GAME : scene::Source::NEUTRAL)
                && nr.depth == (use_d ? scene::Source::GAME : scene::Source::PLANE)
                && (!use_m || std::ranges::all_of(gpu.ReadTexture(m), [](auto b) { return b == 0x31; }))
                && (!use_d || std::ranges::all_of(gpu.ReadTexture(d), [](auto b) { return b == 0x42; })),
            "the submitted NR list read the same game bytes identified by its per-field receipt");
      swap();
      reopen();
      // Resume application use from the two distinct states it advertised.
      gpu.Transition(raw_m.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
      gpu.Transition(raw_d.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
      submit();
      reopen();
    };
    check_direct(204, Inputs::PAIR);
    check_direct(205, Inputs::MOTION);
    check_direct(206, Inputs::DEPTH);
    for (bool deny : {false, true}) {
      PresentDepth dsv;
      const auto size = application_color()->GetDesc();
      dsv.Clear(gpu, static_cast<UINT>(size.Width / 2), size.Height / 2, deny);
      submit();
      sl::Resource depth(sl::ResourceType::eTex2d, dsv.image.Get());
      depth.state = D3D12_RESOURCE_STATE_DEPTH_WRITE;
      const sl::ResourceTag tag_d(&depth, sl::kBufferTypeDepth, sl::eValidUntilPresent, &dsv.area);
      const fixture::OutputFrameToken current(deny ? 208 : 207);
      Check(native::HookedStreamlineSetTagForFrame(current, view, &tag_d, 1, nullptr) == sl::Result::eOk,
            "the game tags D32 until Present without lending its list");
      bool sampled = false;
      model_parameter_observer = [&](const NVSDK_NGX_Handle*, const NVSDK_NGX_Parameter* block) {
        sampled = dsv.SampleNr(gpu, block);
      };
      present();
      model_parameter_observer = {};
      finish();
      const auto& stream = native::present_streams.at(&output);
      const auto observed = scene::Read(stream.application_output);
      const auto& nr = observed.consumers[static_cast<size_t>(scene::Consumer::NR)];
      Check(sampled && nr.sequence == stream.application_sequence && nr.depth == scene::Source::GAME
                && nr.motion == scene::Source::NEUTRAL, "ordinary NR reads private R32 from a through-Present D32 tag");
      swap();
      reopen();
      dsv.Verify(gpu);
      submit();
      reopen();
    }
    {
      const auto begin = native::SteadyNowNs();
      const sl::ViewportHandle other_view(viewport + 1);
      const fixture::OutputFrameToken competing(209);
      gpu.list->SetPredication(nullptr, 0, D3D12_PREDICATION_OP_EQUAL_ZERO);
      Check(native::HookedStreamlineSetTagForFrame(competing, view, &tag, 1, gpu.list.Get()) == sl::Result::eOk
                && native::HookedStreamlineSetTagForFrame(competing, other_view, &tag, 1, gpu.list.Get()) == sl::Result::eOk,
            "both public view calls accepted a tag on the actual application list");
      submit();
      {
        const addon::RuntimeLock lock(native::runtime_mutex);
        Check(!tags::ReadApplicationTags(owner, gpu.queue.Get(), begin, native::SteadyNowNs()),
              "tag-based routing cannot arbitrate distinct submitted game views");
        tags::Retire(other_view);
      }
      reopen();
    }
    native::real_streamline_set_tag_for_frame = +[](const sl::FrameToken&, const sl::ViewportHandle&,
        const sl::ResourceTag*, uint32_t, sl::CommandBuffer*) { return sl::Result::eErrorInvalidParameter; };
    Check(native::HookedStreamlineSetTagForFrame(token, view, &tag, 1, gpu.list.Get()) != sl::Result::eOk
              && !read(199), "a rejected replacement cannot publish or resurrect the previous receipt");
    submit();
    reopen();
    {
      const addon::RuntimeLock lock(native::runtime_mutex);
      tags::Retire(viewport);
    }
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
