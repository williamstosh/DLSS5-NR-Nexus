/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

// The source SR and models are substitutes; resource transitions, codecs,
// Look, native queue delivery, and every output/history readback are real.
namespace look_chain_exit_cases {
namespace addon = renodx::addons::dlss5;
using stage_execution_cases::Capture;
using same_stage_resolution_cases::evaluations;

int Run() {
  try {
    reshade::internal::get_reshade_module_handle(GetModuleHandleW(nullptr));
    Check(renodx::utils::directx::Initialize(), "initialize D3D12 entry points for Look chain");
    ComPtr<ID3D12Debug> debug;
    if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) debug->EnableDebugLayer();
    Gpu gpu(false);
    model_gpu = &gpu;
    ComPtr<ID3D12InfoQueue> info;
    gpu.device.As(&info);

    native::enabled = true;
    native::hooks_enabled = true;
    native::dedupe_mode = addon::kDedupePerEvaluate;
    native::hook_point = native::kHookUpscaled;
    native::stack_passes = 2;
    native::preset = 1;
    native::pass_stage[0] = 0;
    native::pass_follow[0] = false;
    native::pass_preset[0] = 2;
    native::nr_follow_input_res = false;
    native::nr_resolution_scale = 1.f;
    native::pass_resolution_mode[0] = 0;
    native::chained_temporal_history = true;
    native::edit_reuse_enabled = false;
    native::codec_mode = 0;
    native::look_upsample = addon::look::kUpsampleClassic;
    native::look_mode = false;
    native::look_accumulation_ms = 80.f;
    native::pass_look_result[0].follow = true;
    native::color_strength = 1.f;
    native::pass_color_strength[0] = 1.f;
    native::gpu_timers_enabled = false;

    native::direct_api.module = GetModuleHandleW(nullptr);
    native::direct_api.create = stage_execution_cases::Create;
    native::direct_api.evaluate = same_stage_resolution_cases::Evaluate;
    native::direct_api.release = ReleaseModel;
    native::direct_load_state = native::DirectLoadState::Ready;
    native::direct_device = gpu.device.Get();
    native::direct_device->AddRef();
    native::direct_device_native = gpu.device.Get();
    native::direct_runtime_requirements.dual_models = true;
    native::parameter_runtime_ready = true;
    native::core_allocate_parameters = addon::bridge::AllocateOwnedParameters;
    native::core_destroy_parameters = addon::bridge::DestroyOwnedParameters;
    native::ngx_slot_real[0].evaluate = reinterpret_cast<void*>(nr_edit_reuse_gpu_cases::CopySr);
    native::ngx_slot_real[0].evaluate_c = reinterpret_cast<void*>(nr_edit_reuse_gpu_cases::MirrorSr);
    Check(native::InstallQueueCompletionHooks(gpu.queue.Get()), "Look chain queue hooks");
    Check(native::InstallCommandListStateHooks(gpu.list.Get()), "Look chain list hooks");

    constexpr uint32_t extent = 16;
    constexpr auto rgba8 = DXGI_FORMAT_R8G8B8A8_UNORM;
    constexpr auto uav = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    const auto make = [&](DXGI_FORMAT format, D3D12_RESOURCE_STATES state) {
      const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
      const D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
          .Width = extent, .Height = extent, .DepthOrArraySize = 1, .MipLevels = 1, .Format = format,
          .SampleDesc = {1, 0}, .Flags = (state == uav ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS
                                                     : D3D12_RESOURCE_FLAG_NONE)};
      ComPtr<ID3D12Resource> result;
      Check(SUCCEEDED(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr,
                                                        IID_PPV_ARGS(&result))),
            "Look chain texture");
      return result;
    };
    auto source = make(rgba8, NATIVE_INPUT_STATE);
    auto output = make(rgba8, uav);
    auto motion = make(DXGI_FORMAT_R32G32_FLOAT, D3D12_RESOURCE_STATE_COMMON);
    auto depth = make(DXGI_FORMAT_R32_FLOAT, D3D12_RESOURCE_STATE_COMMON);

    std::array<uint8_t, extent * extent * 4> clean{};
    for (uint32_t i = 0; i < extent * extent; ++i) {
      clean[i * 4] = clean[i * 4 + 1] = clean[i * 4 + 2] = 96;
      clean[i * 4 + 3] = static_cast<uint8_t>((17u + i * 29u) & 255u);
    }
    auto clean_upload = gpu.CreateTextureTransfer(source.Get());
    gpu.Transition(source.Get(), NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COPY_DEST);
    gpu.UploadTexture(source.Get(), clean_upload, clean.data(), clean.size(), extent * 4);
    gpu.Transition(source.Get(), D3D12_RESOURCE_STATE_COPY_DEST, NATIVE_INPUT_STATE);
    // A real, fixed nonzero current-to-previous motion; the varying alpha makes
    // borrowing a previous displayed color rather than just its RGB detectable.
    std::array<float, extent * extent * 2> motion_values{};
    std::array<float, extent * extent> depth_values;
    depth_values.fill(.5f);
    for (uint32_t i = 0; i < extent * extent; ++i) motion_values[i * 2] = -.25f;
    auto motion_upload = gpu.CreateTextureTransfer(motion.Get());
    auto depth_upload = gpu.CreateTextureTransfer(depth.Get());
    gpu.Transition(motion.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    gpu.Transition(depth.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    gpu.UploadTexture(motion.Get(), motion_upload, reinterpret_cast<const uint8_t*>(motion_values.data()),
                      sizeof(motion_values), extent * 8);
    gpu.UploadTexture(depth.Get(), depth_upload, reinterpret_cast<const uint8_t*>(depth_values.data()),
                      sizeof(depth_values), extent * 4);
    gpu.Transition(motion.Get(), D3D12_RESOURCE_STATE_COPY_DEST, NATIVE_INPUT_STATE);
    gpu.Transition(depth.Get(), D3D12_RESOURCE_STATE_COPY_DEST, NATIVE_INPUT_STATE);
    gpu.Submit(Gpu::SubmissionOwner::NATIVE_HOOK);

    addon::bridge::OwnedParameters parameters;
    parameters.Set(NVSDK_NGX_Parameter_Color, source.Get());
    parameters.Set(NVSDK_NGX_Parameter_Output, output.Get());
    parameters.Set(NVSDK_NGX_Parameter_MotionVectors, motion.Get());
    parameters.Set(NVSDK_NGX_Parameter_Depth, depth.Get());
    parameters.Set(NVSDK_NGX_Parameter_Width, extent);
    parameters.Set(NVSDK_NGX_Parameter_Height, extent);
    parameters.Set(NVSDK_NGX_Parameter_OutWidth, extent);
    parameters.Set(NVSDK_NGX_Parameter_OutHeight, extent);
    parameters.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width, extent);
    parameters.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height, extent);
    parameters.Set(NVSDK_NGX_Parameter_DLSS_Feature_Create_Flags, 0u);
    parameters.Set(NVSDK_NGX_Parameter_MV_Scale_X, 1.f);
    parameters.Set(NVSDK_NGX_Parameter_MV_Scale_Y, 1.f);
    parameters.Set(NVSDK_NGX_Parameter_Jitter_Offset_X, 0.f);
    parameters.Set(NVSDK_NGX_Parameter_Jitter_Offset_Y, 0.f);

    struct Frame {
      std::vector<uint8_t> color;
      std::array<float, 2> model_input{};
      std::array<float, 2> model_output{};
      uint32_t calls = 0;
      uint64_t look_dispatches = 0;
      uint64_t source_sequence = 0;
      uint64_t observation_sequence = 0;
      int64_t observation_ns = 0;
      uint32_t histories = 0;
      uint32_t center_history_flags = 0;
    };

    constexpr uint32_t center = 8 * extent + 8;
    constexpr int64_t first_ns = 10'000'000'000;
    constexpr int64_t step_ns = 16'000'000;
    const auto half_red = [](const stage_execution_cases::Snapshot& snapshot) {
      const auto bytes = snapshot.Pixels();
      uint16_t bits = 0;
      std::memcpy(&bits, bytes.data() + center * 8, sizeof(bits));
      return DirectX::PackedVector::XMConvertHalfToFloat(bits);
    };
    const auto to_half = [](uint8_t v) {
      return DirectX::PackedVector::XMConvertFloatToHalf(static_cast<float>(v) / 255.f);
    };
    uint32_t owner_number = 0;
    const auto arm = [&](bool endpoint, uint32_t mode, uint32_t tail_grid = 16u) {
      native::pass_resolution_mode[0] = (tail_grid == extent ? 0u : 2u);
      native::pass_resolution_scale[0] = static_cast<float>(tail_grid) / extent;
      native::look_chain_exit_experiment = endpoint;
      native::look_accumulation_mode = mode;
      const auto* owner = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0xE4200} + owner_number++);
      native::RegisterCreatedFeatureLocked(owner, native::kFeatureDlss, &parameters);
      native::created_feature_ids[owner] = native::kFeatureDlss;

      const auto record = [&](int64_t time, uint8_t first, uint8_t tail, bool reset, bool fail_tail, bool mirror) {
        native::look_chain_test_clock_ns = time;
        parameters.Set(NVSDK_NGX_Parameter_Reset, reset ? 1u : 0u);
        same_stage_resolution_cases::stamps = {to_half(first), to_half(tail)};
        evaluations.clear();
        const auto calls0 = model_calls;
        const auto dispatches0 = native::look_stability_passes.load();
        fail_call = (fail_tail ? calls0 + 2 : 0u);
        gpu.list->ClearState(nullptr);
        const auto evaluate = (mirror
            ? native::HookedEvaluateFeatureCSlot<0>(gpu.list.Get(), owner, &parameters, nullptr)
            : native::HookedEvaluateFeatureSlot<0>(gpu.list.Get(), owner, &parameters, nullptr));
        fail_call = 0;
        Check(NVSDK_NGX_SUCCEED(evaluate), "original SR succeeds independently of NR");
        auto final = Capture(gpu, output.Get(), uav);
        gpu.Submit(Gpu::SubmissionOwner::NATIVE_HOOK, +[] {
          native::PollBorrowedLookDeliveries();
          for (auto& [_, owner] : native::features) {
            for (auto& slot : owner.slots) slot.look_history.state.Poll();
          }
        });

        Frame result{.color = final.Pixels(), .calls = model_calls - calls0,
                     .look_dispatches = native::look_stability_passes.load() - dispatches0};
        for (size_t pass = 0; pass < evaluations.size(); ++pass) {
          const auto& invocation = evaluations[pass];
          const uint32_t grid = (pass == 0 ? extent : tail_grid);
          Check(invocation.preset == pass + 1 && invocation.input.width == grid && invocation.input.height == grid,
                "Look chain preserves the actual two model presets and their resolved working grids");
          result.model_input[pass] = half_red(invocation.input);
          if (!fail_tail || pass == 0) result.model_output[pass] = half_red(invocation.output);
        }
        const auto& stored = native::features.at(owner);
        result.source_sequence = stored.sr_sequence;
        for (const auto& slot : stored.slots) {
          const auto& timeline = slot.look_history.state.timeline;
          if (timeline.published == 0) continue;
          Check(timeline.layout.chain_passes == (endpoint ? 2u : 0u), "history records the actual placement");
          if (endpoint) {
            Check(slot.look_history.width == extent && slot.look_history.height == extent,
                  "chain endpoint maintains the actual output grid even when models differ");
          }
          ++result.histories;
          result.observation_sequence = std::max(result.observation_sequence, timeline.observation.source.sequence);
          result.observation_ns = std::max(result.observation_ns, timeline.observation.time.ticks);
        }
        if (endpoint && mode != 0 && time == first_ns + 2 * step_ns) {
          const auto& history = stored.slots[1].look_history;
          Check(history.state.timeline.published != 0, "the canceling frame has a delivered endpoint history");
          auto* words = history.buffers[history.state.timeline.written];
          auto readback = gpu.Buffer(sizeof(uint32_t), D3D12_HEAP_TYPE_READBACK);
          gpu.Transition(words, uav, D3D12_RESOURCE_STATE_COPY_SOURCE);
          gpu.list->CopyBufferRegion(readback.Get(), 0, words, center * 12u + 8u, sizeof(uint32_t));
          gpu.Transition(words, D3D12_RESOURCE_STATE_COPY_SOURCE, uav);
          gpu.Submit(Gpu::SubmissionOwner::NATIVE_HOOK);
          void* mapped = nullptr;
          Check(SUCCEEDED(readback->Map(0, nullptr, &mapped)), "map packed terminal guide validity");
          std::memcpy(&result.center_history_flags, mapped, sizeof(uint32_t));
          const D3D12_RANGE no_writes{0, 0};
          readback->Unmap(0, &no_writes);
        }
        for (uint32_t i = 0; i < extent * extent; ++i) {
          Check(result.color[i * 4 + 3] == clean[i * 4 + 3], "Look chain preserves every delivered alpha byte");
        }
        native::DrainRetiredResources(true);
        return result;
      };

      bool ready = false;
      for (uint32_t k = 0; k < native::kContractDebounceFrames + 16u; ++k) {
        const auto prewarm = record(first_ns - (32 - static_cast<int64_t>(k)) * step_ns, 156, 111, true, false, false);
        if (prewarm.calls == 2) {
          ready = true;
          break;
        }
      }
      Check(ready, "Look chain both model slots mature before counting observations");
      // A resetting frame gives a genuine cold history. Tail model output of
      // 96 equals U despite the nonzero spatial output of the first layer.
      std::array<Frame, 7> frames;
      frames[0] = record(first_ns + 0 * step_ns, 156, 111, true, false, false);
      frames[1] = record(first_ns + 1 * step_ns, 152, 108, false, false, true);
      frames[2] = record(first_ns + 2 * step_ns, 148, 96, false, false, false);
      frames[3] = record(first_ns + 3 * step_ns, 146, 98, false, false, false);
      frames[4] = record(first_ns + 4 * step_ns, 146, 90, false, false, false);
      frames[5] = record(first_ns + 5 * step_ns, 142, 90, false, false, false);
      frames[6] = record(first_ns + 6 * step_ns, 145, 105, false, true, false);

      for (size_t index = 0; index < frames.size(); ++index) {
        const auto& result = frames[index];
        Check(result.calls == 2, "each measured frame invokes both models, including the failing tail");
        if (index != 0) {
          Check(result.source_sequence == frames[index - 1].source_sequence + 1,
                "native C/C++ mirror routes exactly one base frame and never repeats observations");
        }
        std::cout << "LOOK_CHAIN placement=" << (endpoint ? "tail" : "pass") << " mode=" << mode
                  << " index=" << index << " source=" << result.source_sequence
                  << " evals=" << result.calls << " histories=" << result.histories
                  << " look_dispatches=" << result.look_dispatches << " observed_ns=" << result.observation_ns
                  << " X=96"
                  << " P1=" << result.model_input[0] << " N1=" << result.model_output[0]
                  << " P2=" << result.model_input[1] << " N2=" << result.model_output[1]
                  << " final=" << static_cast<uint32_t>(result.color[center * 4]) << '\n';
      }
      Check(frames[6].observation_ns != first_ns + 6 * step_ns,
            "tail Evaluate failure cannot publish complete Look history");
      Check(std::equal(frames[6].color.begin(), frames[6].color.end(), clean.begin()),
            "failed tail Evaluate preserves the original SR RGBA");
      Check(frames[2].model_input[1] > frames[2].model_input[0] + .1f,
            "cancellation still executes a substantially positive first edit and opposite tail");
      native::ForgetSourceHandleLocked(owner);
      native::DrainRetiredResources(true);
      return frames;
    };

    const auto off = arm(false, 0);
    const auto a = arm(false, 1);
    const auto b = arm(true, 1);
    const auto a_plus = arm(false, 2);
    const auto b_plus = arm(true, 2);

    Check(a[0].color == off[0].color && b[0].color == off[0].color,
          "ordinary with cold history delivers the exact same spatial RGBA");
    Check(off[2].color == b[2].color && off[2].color[center * 4] == 96,
          "warm endpoint resolves opposite edits to exact SDR original instead of replaying an old edit");
    Check(a[2].color != b[2].color && a[2].model_input[1] != b[2].model_input[1],
          "A's first-layer history changes the actual second model input; B does not stabilize the intermediate color");
    Check(b_plus[2].color == off[2].color && b_plus[3].color[center * 4] < off[3].color[center * 4]
              && b_plus[4].color[center * 4] < 96,
          "plus clears exactly-zero SDR history then attenuates a weak edit and responds in the opposite direction");
    Check(a_plus[1].model_input[1] != b_plus[1].model_input[1],
          "plus uses distinct intermediate versus terminal amplitude and support");
    for (const auto* canceled : {&b[2], &b_plus[2]}) {
      Check((canceled->center_history_flags & (3u << 30)) == (1u << 30),
            "cancellation retains the SDR input guide and invalidates the physical saved edit");
    }
    Check(b[5].model_input[1] != b[4].model_input[1] && off[5].color == off[4].color,
          "first-only change reaches the real tail model while the deterministic spatial final color stays fixed");
    for (uint32_t index = 0; index < 6; ++index) {
      const int64_t expected = first_ns + index * step_ns;
      Check(a[index].histories == 2 && a[index].observation_ns == expected,
            "A publishes one ordered observation per Pass at the recorded source time");
      Check(b[index].histories == 1 && b[index].observation_ns == expected,
            "B publishes precisely one ordered history per complete base frame at the same source time");
      Check(a_plus[index].histories == 2 && b_plus[index].histories == 1,
            "plus maintains the same A/B publication topology");
    }
    const auto scaled_a = arm(false, 1, 12);
    const auto scaled_b = arm(true, 1, 12);
    Check(scaled_a[1].histories == 2 && scaled_b[1].histories == 1,
          "a legal 16x16 and 12x12 model pair uses a single 16x16 exit in the chain arm");
    native::look_chain_exit_experiment = false;
    native::look_chain_test_clock_ns = 0;
    native::ngx_slot_real[0].evaluate = nullptr;
    native::ngx_slot_real[0].evaluate_c = nullptr;
    native::FlushRetiredResources();
    native::direct_device->Release();
    native::direct_device = nullptr;
    model_gpu = nullptr;
    if (info != nullptr) {
      for (UINT64 i = 0; i < info->GetNumStoredMessages(); ++i) {
        SIZE_T bytes = 0;
        info->GetMessage(i, nullptr, &bytes);
        std::vector<uint8_t> storage(bytes);
        auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
        Check(SUCCEEDED(info->GetMessage(i, message, &bytes)), "read Look chain D3D12 diagnostic");
        Check(message->Severity != D3D12_MESSAGE_SEVERITY_CORRUPTION
                  && message->Severity != D3D12_MESSAGE_SEVERITY_ERROR, message->pDescription);
      }
    }
    std::cout << "PASS look-chain-exit evidence=WARP+MOCK two-actual-evaluates two-vs-one-history "
                 "fixed-source-clock cancellation exact-alpha rejected-tail\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "FAIL look-chain-exit: " << error.what() << '\n';
    return 1;
  }
}

}  // namespace look_chain_exit_cases
