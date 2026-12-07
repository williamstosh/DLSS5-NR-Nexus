/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#define DEBUG_LEVEL_0
#include <windows.h>
#include <dlssnr.hpp>
#include "d3d12_test_gpu.hpp"

extern "C" __declspec(dllexport) void ReShadeLogMessage(void*, int, const char* message) {
  std::cout << message << '\n';
}

int main() {
  namespace addon = renodx::addons::dlss5;
  namespace native = addon::internal;
  namespace submission = addon::submission;
  using d3d12_test::Check;
  using d3d12_test::ComPtr;
  using d3d12_test::Gpu;
  try {
    reshade::internal::get_reshade_module_handle(GetModuleHandleW(nullptr));
    renodx::utils::directx::pD3D12SerializeRootSignature = &D3D12SerializeRootSignature;
    Gpu gpu;
    constexpr uint32_t size = native::kMotionRingSize;
    constexpr auto srv_state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    auto target = gpu.Texture();
    auto source = gpu.Texture(8, 8, DXGI_FORMAT_R16G16_FLOAT, D3D12_RESOURCE_STATE_COPY_SOURCE);
    std::array<ComPtr<ID3D12Resource>, size + 1> motion;
    ComPtr<ID3D12CommandAllocator> borrowed_allocator;
    ComPtr<ID3D12GraphicsCommandList> borrowed;
    Check(SUCCEEDED(gpu.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
              IID_PPV_ARGS(&borrowed_allocator))), "borrowed allocator");
    Check(SUCCEEDED(gpu.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
              borrowed_allocator.Get(), nullptr, IID_PPV_ARGS(&borrowed))), "borrowed list");
    submission::SetRecordingOwner(borrowed.Get(), submission::RecordingOwner::kBorrowedGame);
    for (uint32_t i = 0; i <= size; ++i) {
      motion[i] = gpu.Texture(8, 8, DXGI_FORMAT_R16G16_FLOAT, srv_state);
      if (i == size) break;
      native::Transition(borrowed.Get(), motion[i].Get(), srv_state, D3D12_RESOURCE_STATE_COPY_DEST);
      borrowed->CopyResource(motion[i].Get(), source.Get());
      native::Transition(borrowed.Get(), motion[i].Get(), D3D12_RESOURCE_STATE_COPY_DEST, srv_state);
      submission::TrackUse(borrowed.Get(), motion[i].Get(), submission::UseKind::kIndependentGuide);
    }
    const auto submit = [&](ID3D12CommandList* list) {
      const auto pending = submission::BeginSubmission(1, &list);
      gpu.queue->ExecuteCommandLists(1, &list);
      const uint64_t signal = ++gpu.serial;
      const bool signaled = SUCCEEDED(gpu.queue->Signal(gpu.fence.Get(), signal));
      submission::CompleteSubmission(pending, (signaled ? gpu.fence.Get() : nullptr), signal);
      return signaled;
    };
    const auto wait = [&] {
      HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
      Check(event != nullptr, "fence event");
      const auto result = gpu.fence->SetEventOnCompletion(gpu.serial, event);
      const auto wait_result = (SUCCEEDED(result) ? WaitForSingleObject(event, 5000) : WAIT_FAILED);
      CloseHandle(event);
      Check(wait_result == WAIT_OBJECT_0 && gpu.fence->GetCompletedValue() >= gpu.serial, "WARP fence completed");
    };
    Check(SUCCEEDED(borrowed->Close()), "borrowed close");
    submission::ObserveCommandListClose(borrowed.Get());
    Check(submit(borrowed.Get()), "borrowed signal");
    wait();

    static std::atomic_bool displaced_destroyed{false};
    {
      addon::RuntimeLock lock(native::runtime_mutex);
      native::queue_tracking_active = true;
      native::look_mode = false;
      using Mode = addon::look::AccumulationMode;
      using Motion = addon::temporal_backend::MotionSourceDx12;
      Check(native::look_accumulation_mode == static_cast<uint32_t>(Mode::AUTO),
            "the untouched setting preserves the automatic choice");
      native::pass_look_result[0].follow = true;
      for (const auto motion_source : {std::optional{Motion::NATIVE}, std::optional<Motion>{},
                                      std::optional{Motion::UNAVAILABLE}, std::optional{Motion::AMD_ESTIMATED},
                                      std::optional{Motion::NV_ESTIMATED}}) {
        const bool estimated = motion_source == Motion::AMD_ESTIMATED || motion_source == Motion::NV_ESTIMATED;
        const bool bound = native::UsesEstimatedLookMotion(motion_source);
        Check(bound == estimated, "only a bound estimated motion identity suppresses the automatic mode");
        const auto actual = native::LookSettingsSnapshots(true, false, 0, bound);
        const auto expected = (estimated ? Mode::OFF : Mode::OPTICAL_FLOW);
        Check(actual[0].accumulation == expected && actual[1].accumulation == expected,
              "automatic mode uses the actual frame motion source for Pass 1 and followers");
        for (const auto explicit_mode : {Mode::OFF, Mode::OPTICAL_FLOW, Mode::OPTICAL_FLOW_PLUS}) {
          native::look_accumulation_mode = static_cast<uint32_t>(explicit_mode);
          Check(native::LookSettingsSnapshots(true, false, 0, bound)[0].accumulation == explicit_mode,
                "an explicit temporal mode ignores the source-aware default");
        }
        native::look_accumulation_mode = static_cast<uint32_t>(Mode::AUTO);
      }
      native::look_accumulation_mode = 1;
      native::look_accumulation_pre_sr = false;
      native::pass_look_result[0].follow = true;
      Check(native::LookSettingsSnapshots(false)[0].accumulation == Mode::OFF,
            "Render does not inherit a post-SR opt-in");
      auto& second = native::pass_look_result[0];
      second.follow = false;
      second.accumulation_mode = 2;
      second.accumulation_pre_sr = true;
      Check(native::LookSettingsSnapshots(false)[1].accumulation == Mode::OPTICAL_FLOW_PLUS,
            "an independent pass can opt into Render without enabling spatial Look");
      second.follow = true;
      auto settings = native::LookSettingsSnapshots(true);
      const auto wanted = native::LookSurfacesWanted(gpu.device.Get(), settings[0], 8, 8, 8, 8);
      Check(wanted != 0 && settings[0].accumulation == Mode::OPTICAL_FLOW
                && settings[1].accumulation == Mode::OPTICAL_FLOW,
            "post-SR temporal processing requests the production Motion bindings with spatial Look off");
      auto* res = native::EnsureWorkset(gpu.device.Get(), nullptr, target.Get(), 8, 8, 8, 8,
                                       DXGI_FORMAT_R8G8B8A8_UNORM, 0, 2, wanted);
      Check(res != nullptr, "Look workset");
      submission::SetRecordingOwner(gpu.list.Get(), submission::RecordingOwner::kXeFg);
      native::TrackWorksetRecording(gpu.list.Get(), *res);
      native::Transition(gpu.list.Get(), res->proxy, res->proxy_state, srv_state);
      native::Transition(gpu.list.Get(), res->nr_output, res->nr_output_state, srv_state);
      native::Transition(gpu.list.Get(), res->original, res->original_state, srv_state);
      native::Transition(gpu.list.Get(), res->decoded, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, srv_state);
      // Each call keeps its own rejected candidate because this fixture tests
      // real command-list motion leases, not acceptance by a colour consumer.
      std::array<native::NrFeatureSlot, size + 3> passes;
      native::FeatureState owner;
      owner.source_generation = 1;
      const auto* handle = reinterpret_cast<const NVSDK_NGX_Handle*>(&owner);
      const auto run = [&](uint32_t pass, uint32_t index) {
        auto& slot = passes[owner.sr_sequence++];
        const native::EvaluationContract frame{
            .source_handle = handle, .motion = motion[index].Get(),
            .input_width = 8, .input_height = 8, .motion_width = 8, .motion_height = 8, .has_jitter = true};
        native::LookChain chain{.settings = settings, .wanted = wanted};
        native::DescribeLookSource(&chain, &owner, gpu.device.Get(), handle, frame,
            addon::stage_plan::Stage::UPSCALED, nullptr, nullptr, {0, 0, 8, 8}, 0, {}, false);
        Check(native::PrepareLookOrder(&chain, &owner, gpu.device.Get(), gpu.list.Get(), true),
              "fixture supplies an ordered native guide on its owned command list");
        Check(native::RunLookStage(gpu.list.Get(), gpu.device.Get(), *res, slot, pass, chain, frame, 1).shaped,
              "Look compose recorded");
        Check(slot.look_history.state.timeline.published == 0,
              "Compose does not publish when the fixture has no colour consumer");
      };
      for (uint32_t i = 0; i < size; ++i) run(0, i);
      auto* keys = res->look_motion_slots.get();
      Check(keys != nullptr && !submission::ResourceReleasable(&(*keys)[2]), "Look tracks each actual SRV slot");
      run(1, 2);
      Check(native::look_motion_missing_passes.load() == 0, "same texture hits the original slot");
      run(1, size);
      Check(native::look_motion_ring_full.load() == 1 && native::look_motion_missing_passes.load() == 1,
            "true contention counts a missing Motion pass");

      ComPtr<ID3D12Fence> gate;
      Check(SUCCEEDED(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gate))), "gate fence");
      Check(SUCCEEDED(gpu.list->Close()), "Look close");
      submission::ObserveCommandListClose(gpu.list.Get());
      Check(SUCCEEDED(gpu.queue->Wait(gate.Get(), 1)), "hold Look execution");
      const bool signaled = submit(gpu.list.Get());
      const bool discarded = submission::DiscardOwnedRecording(gpu.list.Get(), submission::RecordingOwner::kXeFg);
      native::PruneCompletedSubmissionUses();
      const bool blocked = native::RingSlot(res->motion_views, motion[size].Get(), nullptr, nullptr, nullptr, keys) == size;
      Check(SUCCEEDED(gate->Signal(1)), "unblock Look execution");
      Check(signaled && discarded && blocked, "discarded Look still owns slots through the exact fence");
      wait();
      native::PruneCompletedSubmissionUses();
      auto* displaced = motion[0].Get();
      Check(submission::ResourceReleasable(&(*keys)[0]) && !submission::ResourceReleasable(displaced),
            "completed Look frees slots while the borrowed texture can replay");
      Check(SUCCEEDED(gpu.allocator->Reset()) && SUCCEEDED(gpu.list->Reset(gpu.allocator.Get(), nullptr)), "Look reset");
      submission::OnCommandListReset(gpu.list.Get());

      native::look_accumulation_mode = 2;
      settings = native::LookSettingsSnapshots(true);
      submission::SetRecordingOwner(gpu.list.Get(), submission::RecordingOwner::kXeFg);
      native::TrackWorksetRecording(gpu.list.Get(), *res);
      run(0, size);
      Check(res->motion_views[0] == motion[size].Get() && native::look_motion_ring_recycled.load() == 1
                && native::look_motion_missing_passes.load() == 1,
            "explicit Motion overwrites the available slot and binds the new texture");
      Check(native::retired_look_motion_views.contains(displaced), "displaced texture retains its own reference");
      gpu.Submit();

      native::RetireAllWorksets();
      Check(native::retired_final_resources.size() == 1
                && native::retired_final_resources.back().resources.look_motion_slots.get() == keys,
            "slot keys keep their address as the workset retires");
      native::DrainRetiredResources(false);
      Check(native::retired_final_resources.empty() && native::retired_look_motion_views.size() == size,
            "workset release leaves each replayable texture independently retained");
      displaced->AddRef();
      auto* duplicate_view = displaced;
      native::ReleaseLookMotionView(&duplicate_view);
      Check(duplicate_view == nullptr && native::retired_look_motion_views.size() == size,
            "deferred ownership is deduplicated by texture");
      ComPtr<ID3DDestructionNotifier> notifier;
      UINT callback_id = 0;
      Check(SUCCEEDED(motion[0].As(&notifier))
                && SUCCEEDED(notifier->RegisterDestructionCallback([](void*) { displaced_destroyed = true; },
                    nullptr, &callback_id)), "observe final release of the displaced texture");
      notifier.Reset();
      motion[0].Reset();
      Check(!displaced_destroyed.load(), "the deferred reference keeps the displaced texture alive");
      Check(submit(borrowed.Get()), "replay with old texture retained only by the addon");
      wait();
      Check(SUCCEEDED(borrowed_allocator->Reset()) && SUCCEEDED(borrowed->Reset(borrowed_allocator.Get(), nullptr)),
            "borrowed reset");
      submission::OnCommandListReset(borrowed.Get());
      Check(SUCCEEDED(borrowed->Close()), "close empty borrowed list");
      for (auto& pass : passes) {
        for (auto*& buffer : pass.look_history.buffers) native::ReleaseCom(buffer);
      }
      native::ReleaseCodecPipeline();
      native::workset_free_policy = 1u;
      native::enabled = false;
      native::disable_release_mode = 1u;
    }
    native::RunLifecycleTick(native::SteadyNowNs(), false);
    Check(native::retired_look_motion_views.empty() && displaced_destroyed.load()
              && gpu.device->GetDeviceRemovedReason() == S_OK,
          "normal lifecycle releases the last texture reference while keeping worksets and bypassing NR");
    std::cout << "Look motion ring WARP contract passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
