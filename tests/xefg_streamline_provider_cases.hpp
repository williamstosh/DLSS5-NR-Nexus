/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <array>
#include <bit>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <exception>
#include <iostream>
#include <optional>
#include <semaphore>
#include <thread>
#include <vector>

#include <bridge_params.hpp>
#include <temporal/xefg_streamline_color_tags.hpp>
#include <temporal/xefg_streamline_provider.hpp>

#include "d3d12_test_gpu.hpp"

namespace xefg_streamline_provider_cases {

template <typename Check>
void Run(const Check& check, bool hardware, bool debug_layer) {
  namespace sl_provider = renodx::addons::dlss5::temporal_backend::standalone_xefg::streamline;
  using Microsoft::WRL::ComPtr;
  using sl_provider::PhaseOutput;
  using sl_provider::PhaseRequest;
  using sl_provider::PhaseSource;
  using sl_provider::Provider;
  using sl_provider::ProviderBatch;
  using sl_provider::ProviderReceipt;
  try {
    ComPtr<ID3D12Debug> debug;
    if (debug_layer && SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) {
      debug->EnableDebugLayer();
    }
    d3d12_test::Gpu gpu(hardware);
    ComPtr<ID3D12InfoQueue> info;
    if (debug) {
      d3d12_test::Check(SUCCEEDED(gpu.device.As(&info)), "D3D12 debug queue");
      info->ClearStoredMessages();
    }
    Provider provider;
    d3d12_test::Check(provider.Initialize(gpu.device.Get()), "create DLSS-G disable values");
    auto* const list = gpu.list.Get();
    const auto* handle = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0xB001});
    const auto* other = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0xB002});
    constexpr auto fg = NVSDK_NGX_Feature_FrameGeneration;
    constexpr auto uav = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    constexpr auto input = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    constexpr auto source = D3D12_RESOURCE_STATE_COPY_SOURCE;
    constexpr auto destination = D3D12_RESOURCE_STATE_COPY_DEST;
    constexpr auto format = DXGI_FORMAT_R10G10B10A2_UNORM;
    const auto make_output = [&](uint64_t buffer_bytes = 0) {
      const bool buffer = buffer_bytes != 0;
      constexpr D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
      const D3D12_RESOURCE_DESC desc{
          .Dimension = (buffer ? D3D12_RESOURCE_DIMENSION_BUFFER : D3D12_RESOURCE_DIMENSION_TEXTURE2D),
          .Width = (buffer ? buffer_bytes : 8),
          .Height = (buffer ? 1u : 8u),
          .DepthOrArraySize = 1, .MipLevels = 1,
          .Format = (buffer ? DXGI_FORMAT_UNKNOWN : format),
          .SampleDesc = {1, 0},
          .Layout = (buffer ? D3D12_TEXTURE_LAYOUT_ROW_MAJOR : D3D12_TEXTURE_LAYOUT_UNKNOWN),
          .Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS};
      ComPtr<ID3D12Resource> output;
      d3d12_test::Check(SUCCEEDED(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
            (buffer ? D3D12_RESOURCE_STATE_COMMON : uav), nullptr, IID_PPV_ARGS(&output))), "DLSS-G output");
      return output;
    };
    auto base = gpu.Texture(8, 8, format);
    gpu.Write(base.Get(), 220);
    gpu.Transition(base.Get(), D3D12_RESOURCE_STATE_COMMON, input);
    constexpr std::array<uint8_t, 5> phase_values{40, 100, 160, 73, 193};
    std::array<ComPtr<ID3D12Resource>, phase_values.size()> generated;
    ProviderBatch batch{.sequence = 1, .interpolations = 3, .state = D3D12_RESOURCE_STATE_COMMON};
    for (uint32_t i = 0; i < generated.size(); ++i) {
      generated[i] = gpu.Texture(8, 8, format);
      gpu.Write(generated[i].Get(), phase_values[i]);
      batch.images[i] = generated[i].Get();
    }
    auto output = make_output();
    auto real = make_output();
    auto disable = make_output(8);
    auto flags = gpu.Buffer(4, D3D12_HEAP_TYPE_READBACK);
    const auto output_readback = gpu.CreateTextureTransfer(output.Get());
    const auto real_readback = gpu.CreateTextureTransfer(real.Get());

    renodx::addons::dlss5::bridge::OwnedParameters parameters;
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_Backbuffer, base.Get());
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_OutputInterpolated, output.Get());
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_OutputDisableInterpolation, disable.Get());
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameCount, 3u);
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_BackbufferFrameID, 71ull);
    const auto phase_source = [](auto* acquire) {
      return PhaseSource{.context = acquire, .acquire = [](void* context, const PhaseRequest& request) noexcept {
        return (*static_cast<decltype(acquire)>(context))(request);
      }};
    };
    const auto inspect = [&](uint32_t phase, uint8_t expected, uint32_t expected_disable,
                             ProviderReceipt* async = nullptr, int slot = -1) {
      parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, phase);
      parameters.Set(NVSDK_NGX_DLSSG_Parameter_OutputReal, (phase == 1 ? real.Get() : nullptr));
      // Buffers decay to COMMON at the end of each ExecuteCommandLists.
      gpu.Transition(disable.Get(), D3D12_RESOURCE_STATE_COMMON, destination);
      std::optional<NVSDK_NGX_Result> result;
      if (async != nullptr) {
        std::thread worker([&] { result = Provider::TryEvaluate(list, handle, &parameters, slot); });
        *async = provider.End(2);
        worker.join();
      } else {
        result = Provider::TryEvaluate(list, handle, &parameters, slot);
      }
      d3d12_test::Check(result == NVSDK_NGX_Result_Success, "owned NGX output recorded");
      gpu.Transition(output.Get(), uav, source);
      gpu.RecordTextureReadback(output.Get(), output_readback);
      gpu.Transition(output.Get(), source, uav);
      if (phase == 1) {
        gpu.Transition(real.Get(), uav, source);
        gpu.RecordTextureReadback(real.Get(), real_readback);
        gpu.Transition(real.Get(), source, uav);
      }
      gpu.Transition(disable.Get(), destination, source);
      list->CopyBufferRegion(flags.Get(), 0, disable.Get(), 0, 4);
      gpu.Transition(disable.Get(), source, destination);
      gpu.Submit();
      check(gpu.ReadTexture(output_readback) == std::vector<uint8_t>(8 * 8 * 4, expected),
            "the requested 1-based phase supplies every output pixel");
      if (phase == 1) {
        check(gpu.ReadTexture(real_readback) == std::vector<uint8_t>(8 * 8 * 4, 220),
              "the first evaluation supplies the real backbuffer");
      }
      uint32_t* mapped = nullptr;
      d3d12_test::Check(SUCCEEDED(flags->Map(0, nullptr, reinterpret_cast<void**>(&mapped))), "read disable value");
      const auto observed = *mapped;
      constexpr D3D12_RANGE no_writes{};
      flags->Unmap(0, &no_writes);
      check(observed == expected_disable, "the interpolation advisory reflects actual source availability");
    };

    check(!Provider::OnCreate(list, fg, NVSDK_NGX_Result_Success, other)
              && !Provider::TryEvaluate(list, other, &parameters), "game-owned FG is unaffected");
    d3d12_test::Check(provider.Begin(batch), "bind a complete group");
    check(!provider.Begin(batch) && !Provider::OnCreate(list, fg, NVSDK_NGX_Result_Fail, handle)
              && !Provider::OnCreate(list, NVSDK_NGX_Feature_SuperSampling, NVSDK_NGX_Result_Success, other),
          "nested ownership, failed creates and non-FG features cannot claim a group");
    d3d12_test::Check(Provider::OnCreate(list, fg, NVSDK_NGX_Result_Success, handle), "bind validated feature 11");
    check(!Provider::TryEvaluate(list, other, &parameters) && !Provider::OnRelease(other),
          "a foreign handle stays foreign during a live presentation");
    inspect(1, 40, 0);
    inspect(2, 100, 0);
    inspect(3, 160, 0);
    const auto group = provider.End(4);
    check(group.feature_bound && group.recorded_mask == 7 && group.evaluations == 3
              && !group.incomplete && group.rejected == 0 && group.disabled == 0 && group.base_copies == 1
              && group.sequence == 1 && group.backbuffer_frame_id == 71,
          "the receipt identifies the three generated frames and one real output");
    check(Provider::TryEvaluate(list, handle, &parameters) == NVSDK_NGX_Result_FAIL_InvalidParameter,
          "a late evaluation cannot fall through to NVIDIA generation");
    ++batch.sequence;
    d3d12_test::Check(provider.Begin(batch), "begin a skipped frame");
    const auto skipped = provider.End(1);
    check(skipped.feature_bound && !skipped.incomplete && skipped.evaluations == 0,
          "a base-only SL receipt requires no asynchronous evaluations");
    ++batch.sequence;
    d3d12_test::Check(provider.Begin({.sequence = batch.sequence, .interpolations = 3, .reset = true}),
                     "begin a reset without generated images");
    inspect(1, 220, 1);
    inspect(2, 220, 1);
    inspect(3, 220, 1);
    const auto reset = provider.End(4);
    check(!reset.incomplete && reset.recorded_mask == 0 && reset.disabled == 3,
          "a reset consumes every scheduled callback without reporting generated pixels");

    {
      // Emulate two CUDA outputs with different placements and row strides.
      // Poison the padding and old B output so stale data cannot satisfy inspect.
      std::array layouts{output_readback.footprint, output_readback.footprint};
      layouts[1].Offset = D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT;
      layouts[1].Footprint.RowPitch += D3D12_TEXTURE_DATA_PITCH_ALIGNMENT;
      const auto pack = [&](const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& layout, uint8_t value) {
        const auto pitch = layout.Footprint.RowPitch;
        const auto bytes = layout.Offset + uint64_t{pitch} * (output_readback.rows - 1) + output_readback.row_bytes;
        auto upload = gpu.Buffer(bytes, D3D12_HEAP_TYPE_UPLOAD);
        uint8_t* data = nullptr;
        constexpr D3D12_RANGE no_reads{};
        d3d12_test::Check(SUCCEEDED(upload->Map(0, &no_reads, reinterpret_cast<void**>(&data))), "map packed VFG phase");
        std::memset(data, 0xDB, bytes);
        for (UINT y = 0; y < output_readback.rows; ++y) {
          std::memset(data + layout.Offset + y * pitch, value, output_readback.row_bytes);
        }
        upload->Unmap(0, nullptr);
        auto buffer = make_output(bytes);
        gpu.Retain(upload.Get());
        gpu.Transition(buffer.Get(), D3D12_RESOURCE_STATE_COMMON, destination);
        list->CopyBufferRegion(buffer.Get(), 0, upload.Get(), 0, bytes);
        return buffer;
      };
      const auto first = pack(layouts[0], 67);
      const auto second = pack(layouts[1], 139);
      gpu.Transition(real.Get(), uav, D3D12_RESOURCE_STATE_COMMON);
      gpu.Write(real.Get(), 11);
      gpu.Transition(real.Get(), D3D12_RESOURCE_STATE_COMMON, uav);
      gpu.Submit();  // Buffers decay to COMMON before the provider reads them.

      ProviderBatch packed{.sequence = ++batch.sequence, .interpolations = 2, .images = {first.Get(), second.Get()},
                           .state = D3D12_RESOURCE_STATE_COMMON, .footprints = layouts};
      auto truncated = packed;
      truncated.footprints = packed.footprints.first(1);
      check(!provider.Begin(truncated), "one footprint cannot describe two packed VFG phases");
      parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameCount, 2u);
      d3d12_test::Check(provider.Begin(packed), "bind two packed VFG output buffers");
      inspect(1, 67, 0);
      inspect(2, 139, 0);
      const auto delivered = provider.End(3);
      check(delivered.feature_bound && !delivered.incomplete && delivered.recorded_mask == 3
                && delivered.evaluations == 2 && delivered.base_copies == 1 && !delivered.disabled && !delivered.rejected,
            "both packed phases and the real frame are recorded without disabling interpolation");

      auto packed_phase = [&](const PhaseRequest& request) noexcept -> PhaseOutput {
        if (request.count != 2 || request.index < 1 || request.index > 2 || request.reset) return {};
        return {.image = packed.images[request.index - 1], .footprint = layouts[request.index - 1]};
      };
      d3d12_test::Check(provider.Begin({.sequence = ++batch.sequence, .interpolations = 1,
                                        .phases = phase_source(&packed_phase)}), "bind a dynamic packed source");
      inspect(1, 67, 0);
      inspect(2, 139, 0);
      const auto dynamic_packed = provider.End(3);
      check(dynamic_packed.packed_output && dynamic_packed.rate_changed && dynamic_packed.requested_phases == 2
                && !dynamic_packed.incomplete && dynamic_packed.recorded_mask == 3 && !dynamic_packed.rejected,
            "each dynamic VFG phase supplies its own pitched buffer and placement");

      parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameCount, 1u);
      parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 1u);
      const auto reject_layout = [&](const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& layout, const char* reason) {
        d3d12_test::Check(provider.Begin({.sequence = ++batch.sequence, .interpolations = 1, .images = {first.Get()},
                            .state = D3D12_RESOURCE_STATE_COMMON, .footprints = {&layout, 1}}), "stage malformed layout");
        const auto result = Provider::TryEvaluate(list, handle, &parameters);
        const auto rejected = provider.End(2);
        d3d12_test::Check(result == NVSDK_NGX_Result_FAIL_InvalidParameter && rejected.rejected == 1
                             && !rejected.recorded_mask && !rejected.base_copies, reason);
      };
      auto invalid = layouts[0];
      --invalid.Footprint.RowPitch;
      reject_layout(invalid, "reject unaligned packed row pitch");
      invalid = layouts[0];
      invalid.Offset = D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT;
      reject_layout(invalid, "reject a packed last row outside the source buffer");
      invalid = layouts[0];
      invalid.Footprint.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
      reject_layout(invalid, "reject packed pixels from an incompatible color family");
      parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameCount, 3u);
    }

    {
      parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameCount, 1u);
      ++batch.sequence;
      d3d12_test::Check(provider.Begin(batch), "override an already staged 4x group with 2x");
      inspect(1, 220, 1);
      const auto changed = provider.End(2);
      check(changed.feature_bound && changed.rate_changed && changed.requested_phases == 1
                && !changed.incomplete && changed.disabled == 1 && !changed.recorded_mask && !changed.rejected,
            "the first override supplies B instead of reusing a quarter-phase as the midpoint");

      uint32_t expected_count = 0;
      uint32_t calls = 0;
      uint32_t resets = 0;
      bool decline = false;
      auto acquire = [&](const PhaseRequest& request) noexcept -> PhaseOutput {
        ++calls;
        if (request.list != list || request.base != base.Get() || request.output != output.Get()
            || request.count != expected_count || !request.index || request.index > request.count) return {};
        if (request.reset) {
          ++resets;
          return {};
        }
        if (decline) return {};
        // One texture per sixth of the pair distinguishes the same ordinal at 2x, 6x and 3x.
        const auto sixth = request.index * 6 / (request.count + 1);
        auto* image = generated[sixth - 1].Get();
        if (request.count != 1) return {.image = image};
        // A producer recording directly on SL's list owns the UAV round trip.
        gpu.Transition(image, D3D12_RESOURCE_STATE_COMMON, source);
        gpu.Transition(request.output, uav, destination);
        request.list->CopyResource(request.output, image);
        gpu.Transition(request.output, destination, uav);
        gpu.Transition(image, source, D3D12_RESOURCE_STATE_COMMON);
        return {.image = request.output};
      };
      const auto begin_dynamic = [&](uint32_t count) {
        expected_count = count;
        calls = resets = 0;
        parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameCount, count);
        d3d12_test::Check(provider.Begin({.sequence = ++batch.sequence, .interpolations = 3,
                                          .phases = phase_source(&acquire)}), "stage a source without precomputed images");
      };
      const auto finish_dynamic = [&] {
        const auto receipt = provider.End(expected_count + 1);
        check(receipt.feature_bound && !receipt.incomplete && receipt.rate_changed && !receipt.rejected
                  && !receipt.disabled && receipt.requested_phases == expected_count
                  && receipt.evaluations == expected_count && receipt.recorded_mask == ((1u << expected_count) - 1)
                  && receipt.base_copies == 1 && calls == expected_count && !resets,
              "the same feature records each actual phase exactly once across rate changes");
      };
      begin_dynamic(1);
      inspect(1, 160, 0);
      finish_dynamic();
      begin_dynamic(5);
      for (uint32_t phase : {1u, 3u, 2u, 5u, 4u}) inspect(phase, phase_values[phase - 1], 0);
      finish_dynamic();
      begin_dynamic(2);
      inspect(1, 100, 0);
      inspect(2, 73, 0);
      finish_dynamic();
      // The driver may report fewer physical frames than it requested
      // from NGX. A second callback can already be in flight at End.
      begin_dynamic(2);
      inspect(1, 100, 0);
      std::exception_ptr late_error;
      std::thread late([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        try {
          inspect(2, 73, 0);
        } catch (...) {
          late_error = std::current_exception();
        }
      });
      const auto reduced = provider.End(2);
      late.join();
      if (late_error) std::rethrow_exception(late_error);
      check(reduced.incomplete && reduced.callbacks_retired && reduced.evaluations == 2
                && reduced.requested_phases == 2 && reduced.recorded_mask == 3 && calls == 2,
            "fewer displayed frames wait for every requested phase but do not confirm a complete group");
      begin_dynamic(2);
      inspect(1, 100, 0);
      inspect(2, 73, 0);
      finish_dynamic();

      begin_dynamic(0);
      const auto base_only = provider.End(1);
      check(!base_only.incomplete && !base_only.evaluations && !base_only.requested_phases
                && !base_only.recorded_mask && !calls, "a 1x presentation never enters the model");

      for (bool disabled : {true, false}) {
        begin_dynamic(2);
        decline = !disabled;
        parameters.Set("DLSSG.EnableInterp", disabled ? 0 : 1);
        inspect(1, 220, 1);
        parameters.Set("DLSSG.EnableInterp", 1);
        inspect(2, 220, 1);
        const auto stopped = provider.End(3);
        check(!stopped.incomplete && !stopped.rejected && !stopped.recorded_mask && stopped.disabled == 2
                  && calls == 1 && resets == (disabled ? 1u : 0u),
              "disabled or declined groups update the producer once and suppress remaining model work");
#if defined(NR_NEXUS_DEV_CONTROL)
        check(std::string_view(stopped.disabled_by) == (disabled ? "EnableInterp" : "PhaseUnavailable"),
              "group retains the first disable reason");
#endif
      }
      decline = false;
      parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameCount, 3u);
      ++batch.sequence;
      d3d12_test::Check(provider.Begin(batch), "switch back to staged fixed generation");
      inspect(1, 40, 0);
      inspect(2, 100, 0);
      inspect(3, 160, 0);
      const auto fixed = provider.End(4);
      check(fixed.recorded_mask == 7 && !fixed.incomplete && !fixed.rate_changed && calls == 1,
            "fixed generation after a decline does not retain the previous phase source");

      begin_dynamic(2);
      inspect(1, 100, 0);
      check(Provider::TryEvaluate(list, handle, &parameters) == NVSDK_NGX_Result_FAIL_InvalidParameter,
            "a duplicate phase is rejected before entering the producer again");
      const auto duplicate = provider.End(3);
      check(duplicate.incomplete && duplicate.evaluations == 2 && duplicate.rejected == 1
                && duplicate.recorded_mask == 1 && calls == 1 && !provider.Begin(batch),
            "two evaluations cannot stand in for two distinct phases");
      d3d12_test::Check(Provider::OnRelease(handle), "retire the duplicate callback binding");
      begin_dynamic(2);
      d3d12_test::Check(Provider::OnCreate(list, fg, NVSDK_NGX_Result_Success, handle), "replace the invalid feature");
      inspect(1, 100, 0);
      const auto short_group = provider.End(2);
      check(short_group.incomplete && !short_group.callbacks_retired && short_group.requested_phases == 2 && short_group.evaluations == 1
                && !short_group.rejected && short_group.recorded_mask == 1 && !provider.Begin(batch),
            "a complete mask for the presentation count still fails if NGX requested more phases");
      d3d12_test::Check(Provider::OnRelease(handle), "retire the short group binding");
    }

    for (bool reuse_handle : {false, true}) {
      std::binary_semaphore entered{0}, released{0}, ended{0};
      bool held = false;
      auto delayed = [&](const PhaseRequest&) noexcept -> PhaseOutput {
        entered.release();
        if (released.try_acquire_for(std::chrono::seconds(2))) {
          held = !ended.try_acquire_for(std::chrono::milliseconds(20));
        }
        return {.image = generated[0].Get()};
      };
      parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameCount, 1u);
      parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 1u);
      d3d12_test::Check(provider.Begin({.sequence = ++batch.sequence, .interpolations = 1,
                                        .phases = phase_source(&delayed)})
                           && Provider::OnCreate(list, fg, NVSDK_NGX_Result_Success, handle),
                       "bind a delayed phase source");
      std::optional<NVSDK_NGX_Result> result;
      std::thread worker([&] { result = Provider::TryEvaluate(list, handle, &parameters); });
      const bool active = entered.try_acquire_for(std::chrono::seconds(2));
      const bool detached = Provider::OnRelease(handle);
      // The allocator can reuse a feature's address while its old worker is still returning.
      const bool recreated = reuse_handle && Provider::OnCreate(list, fg, NVSDK_NGX_Result_Success, handle);
      released.release();
      const auto retired = provider.End(2);
      ended.release();
      worker.join();
      check(active && detached && held && recreated == reuse_handle && retired.feature_bound == reuse_handle
                && result == NVSDK_NGX_Result_FAIL_InvalidParameter && retired.rejected == 1
                && !retired.recorded_mask && !retired.base_copies,
            "End retires the old source without admitting its output even if a new feature reused the address");
      if (reuse_handle) {
        d3d12_test::Check(Provider::OnRelease(handle), "retire the replacement feature separately");
      }
      parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameCount, 3u);
    }

    ++batch.sequence;
    d3d12_test::Check(provider.Begin(batch) && Provider::OnCreate(list, fg, NVSDK_NGX_Result_Success, handle),
                     "resume after delayed release");
    parameters.Set("DLSSG.EnableInterp", 0);
    inspect(1, 220, 1);
    parameters.Set("DLSSG.EnableInterp", 1);
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 4u);
    const auto refused = [&] {
      return Provider::TryEvaluate(list, handle, &parameters) == NVSDK_NGX_Result_FAIL_InvalidParameter;
    };
    check(refused(), "reject out-of-range phase");
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 2u);
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameCount, 2u);
    check(refused(), "do not reuse a 4x phase for a 3x request");
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameCount, 3u);
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_OutputInterpolatedSubrectWidth, 5u);
    check(refused(), "do not overwrite pixels outside a cropped extent");
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_OutputInterpolatedSubrectWidth, 0u);
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_BackbufferFrameID, 72ull);
    check(refused(), "do not mix two SDK frame identities");
    const auto refused_group = provider.End(4);
    check(refused_group.incomplete && refused_group.rejected == 4 && refused_group.recorded_mask == 0
              && refused_group.disabled == 1,
          "rejected and paused evaluations are accounted separately");
    check(!provider.Begin(batch) && refused(), "an inconsistent group cannot consume the next source");
    std::thread release([&] { Provider::OnRelease(handle); });
    release.join();
    check(!Provider::TryEvaluate(list, handle, &parameters), "release outside Present retires the feature");

    ++batch.sequence;
    batch.interpolations = 1;
    d3d12_test::Check(provider.Begin(batch) && Provider::OnCreate(list, fg, NVSDK_NGX_Result_Success, handle),
                     "new feature during 2x switch");
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameCount, 1u);
    ProviderReceipt asynchronous;
    inspect(1, 40, 0, &asynchronous);
    check(asynchronous.recorded_mask == 1 && !asynchronous.incomplete && asynchronous.evaluations == 1,
          "a rebuilt 2x feature resumes generation on the SL worker");
    if (debug_layer) {
      ++batch.sequence;
      d3d12_test::Check(provider.Begin(batch), "begin a frame with a missing callback");
      check(provider.End(2).incomplete && !provider.Begin(batch) && refused(),
            "a timed-out feature rejects all later sources until release");
    }
    check(Provider::OnRelease(handle), "shutdown releases the owned feature");
    provider.Close();

    constexpr int CORE_SLOT = 4;
    constexpr int OTHER_SLOT = 5;
    d3d12_test::Check(provider.Initialize(gpu.device.Get()), "recreate a provider for an explicit NGX core slot");
    provider.BindCoreSlot(CORE_SLOT);
    ++batch.sequence;
    d3d12_test::Check(provider.Begin(batch), "stage a group for the selected core");
    check(Provider::Recording(CORE_SLOT, list) && !Provider::Recording(OTHER_SLOT, list)
              && !Provider::Recording(-1, list) && !Provider::Recording(CORE_SLOT, nullptr),
          "only the selected entry point and a command list from the host device can create a feature");
    if (debug_layer && !hardware) {
      // D3D12CreateDevice normally returns a singleton for a given WARP
      // adapter. A private device factory lets us test a second identity.
      const auto get_interface = std::bit_cast<decltype(&D3D12GetInterface)>(
          GetProcAddress(GetModuleHandleW(L"d3d12.dll"), "D3D12GetInterface"));
      ComPtr<ID3D12DeviceFactory> factory;
      if (get_interface && SUCCEEDED(get_interface(CLSID_D3D12DeviceFactory, IID_PPV_ARGS(&factory)))) {
        ComPtr<IDXGIAdapter> warp;
        ComPtr<ID3D12Device4> distinct;
        ComPtr<ID3D12GraphicsCommandList> foreign;
        d3d12_test::Check(SUCCEEDED(gpu.factory->EnumWarpAdapter(IID_PPV_ARGS(&warp)))
                              && SUCCEEDED(factory->SetFlags(D3D12_DEVICE_FACTORY_FLAG_DISALLOW_STORING_NEW_DEVICE_AS_SINGLETON))
                              && SUCCEEDED(factory->CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&distinct)))
                              && SUCCEEDED(distinct->CreateCommandList1(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                               D3D12_COMMAND_LIST_FLAG_NONE, IID_PPV_ARGS(&foreign))),
                         "create a second WARP command list on an independent device");
        check(!Provider::Recording(CORE_SLOT, foreign.Get())
                  && !Provider::OnCreate(foreign.Get(), fg, NVSDK_NGX_Result_Success, handle, CORE_SLOT),
              "the same NGX entry point cannot claim another device on the Present thread");
      } else {
        std::cout << "SKIP independent WARP device identity: D3D12DeviceFactory unavailable\n";
      }
    }
    check(!Provider::OnCreate(list, fg, NVSDK_NGX_Result_Success, handle, OTHER_SLOT)
              && !Provider::OnCreate(list, fg, NVSDK_NGX_Result_Success, handle)
              && Provider::OnCreate(list, fg, NVSDK_NGX_Result_Success, handle, CORE_SLOT),
          "a nested create from a different NGX module cannot claim the host feature");
    check(!Provider::TryEvaluate(list, handle, &parameters, OTHER_SLOT)
              && !Provider::TryEvaluate(list, handle, &parameters)
              && !Provider::OnRelease(handle, OTHER_SLOT) && !Provider::OnRelease(handle),
          "identical handle addresses in other modules cannot record or release the host feature");
    inspect(1, 40, 0, &asynchronous, CORE_SLOT);
    {
      // End has returned, but SL can still send an Evaluate through a different
      // handle or module. Only the host's own tags identify a private request.
      const auto motion = gpu.Texture(1, 1, DXGI_FORMAT_R16G16_FLOAT);
      const auto depth = gpu.Texture(1, 1, DXGI_FORMAT_R32_FLOAT);
      const auto game_motion = gpu.Texture(1, 1, DXGI_FORMAT_R16G16_FLOAT);
      const auto game_depth = gpu.Texture(1, 1, DXGI_FORMAT_R32_FLOAT);
      sl_provider::ColorOnlyTags tags;
      bool native_called = false;
      const auto evaluate = [&](const NVSDK_NGX_Handle* feature, int slot, ID3D12Resource* mv, ID3D12Resource* z) {
        renodx::addons::dlss5::bridge::OwnedParameters inputs;
        inputs.Set(NVSDK_NGX_DLSSG_Parameter_MVecs, mv);
        inputs.Set(NVSDK_NGX_DLSSG_Parameter_Depth, z);
        auto result = Provider::TryEvaluate(list, feature, &inputs, slot, [&] {
          native_called = true;
          return NVSDK_NGX_Result_Success;
        });
        return result ? result : Provider::Unbound(list, &inputs, 8 * sizeof(void*));
      };
      tags.Publish(motion.Get(), depth.Get());
      check(!Provider::Unbound(list, reinterpret_cast<const NVSDK_NGX_Parameter*>(uintptr_t{1}), 8 * sizeof(void*))
                && !Provider::Unbound(nullptr, &parameters, 8 * sizeof(void*)) && !tags.Rejected(),
            "an unreadable foreign parameter block is not inspected for private tags");
      check(!evaluate(other, CORE_SLOT, game_motion.Get(), game_depth.Get()) && !tags.Rejected(),
            "unrelated resources with identical dimensions and formats remain game-owned");
      std::optional<NVSDK_NGX_Result> late;
      std::thread worker([&] { late = evaluate(other, CORE_SLOT, motion.Get(), game_depth.Get()); });
      worker.join();
      check(late == NVSDK_NGX_Result_FAIL_InvalidParameter && !native_called && tags.Rejected(),
            "a late unbound callback with the private motion tag cannot enter native inference");
      tags.Reset();
      check(!evaluate(other, CORE_SLOT, motion.Get(), depth.Get()), "retired tags no longer claim a foreign handle");
      tags.Publish(motion.Get(), depth.Get());
      check(evaluate(handle, OTHER_SLOT, game_motion.Get(), depth.Get()) == NVSDK_NGX_Result_FAIL_InvalidParameter
                && !native_called && tags.Rejected(),
            "the private depth tag blocks native inference through a mismatched NGX module");
      tags.Reset();
      tags.Publish(motion.Get(), depth.Get());
      const bool late_tag = sl_provider::ColorOnlyTags::RejectUnbound([&](auto* original_motion, auto*) {
        tags.Reset();
        tags.Publish(game_motion.Get(), game_depth.Get());
        return original_motion == motion.Get();
      });
      check(late_tag && !tags.Rejected(), "a delayed parameter read cannot reject the next SL host");
    }
    check(!Provider::Recording(CORE_SLOT, list) && asynchronous.feature_bound && !asynchronous.incomplete
              && asynchronous.recorded_mask == 1 && asynchronous.evaluations == 1
              && Provider::OnRelease(handle, CORE_SLOT),
          "the selected module can evaluate asynchronously and release after Present");
    provider.Close();
    d3d12_test::Check(provider.Initialize(gpu.device.Get(), nullptr, true), "create native DLSS-G provider");
    ++batch.sequence;
    d3d12_test::Check(provider.Begin(batch) && Provider::OnCreate(list, fg, NVSDK_NGX_Result_Success, handle),
                      "bind the private native inference list");
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameCount, 2u);
    uint32_t native_calls = 0;
    for (uint32_t phase : {1u, 2u}) {
      parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, phase);
      const auto result = Provider::TryEvaluate(list, handle, &parameters, -1, [&] {
        ++native_calls;
        return NVSDK_NGX_Result_Success;
      });
      check(result == NVSDK_NGX_Result_Success, "native NGX keeps its own rate and inference result");
    }
    const auto native = provider.End(3);
    check(native.feature_bound && native.rate_changed && native.requested_phases == 2 && !native.incomplete
              && native.evaluations == 2 && native_calls == 2 && native.recorded_mask == 3
              && !native.disabled && !native.rejected && !native.base_copies,
          "native DLSS-G counts actual 3x callbacks even when Nexus staged 2x");
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameCount, 1u);
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 1u);
    ++batch.sequence;
    d3d12_test::Check(provider.Begin(batch), "restore native 2x after an override");
    bool called = false;
    const auto mismatched = Provider::TryEvaluate(nullptr, handle, &parameters, -1, [&] {
      called = true;
      return NVSDK_NGX_Result_Success;
    });
    check(!called && mismatched == NVSDK_NGX_Result_FAIL_InvalidParameter,
          "do not call NGX on an unverified recording device");
    const auto failed = Provider::TryEvaluate(list, handle, &parameters, -1, [&] {
      called = true;
      return NVSDK_NGX_Result_FAIL_InvalidParameter;
    });
    check(called && failed == NVSDK_NGX_Result_FAIL_InvalidParameter,
          "propagate NGX result for matching device");
    provider.End(0);
    check(Provider::OnRelease(handle), "release native DLSS-G after a rejected evaluation");
    provider.Close();
    if (hardware) {
      // Use two distinct device faces and emulate the verified identity
      // callback's result for an aliased face without sending foreign GPU work.
      d3d12_test::Gpu alternate;
      static IUnknown* verified_alias = nullptr;
      static IUnknown* canonical_device = nullptr;
      verified_alias = alternate.device.Get();
      canonical_device = gpu.device.Get();
      check(verified_alias != canonical_device, "device identity fixture has distinct interface addresses");
      const auto identity = +[](IUnknown* device) noexcept -> const void* {
        return device == verified_alias ? canonical_device : device;
      };
      d3d12_test::Check(provider.Initialize(gpu.device.Get(), identity, true), "initialize canonical native provider");
      ++batch.sequence;
      auto* alias_list = alternate.list.Get();
      d3d12_test::Check(provider.Begin(batch) && Provider::OnCreate(alias_list, fg, NVSDK_NGX_Result_Success, handle),
                        "bind a recording whose wrapper resolves to the same device");
      bool alias_called = false;
      const auto alias_result = Provider::TryEvaluate(alias_list, handle, &parameters, -1, [&] {
        alias_called = true;
        return NVSDK_NGX_Result_Success;
      });
      check(alias_called && alias_result == NVSDK_NGX_Result_Success, "native Evaluate accepts the same canonical device as Create");
      verified_alias = nullptr;
      bool foreign_called = false;
      const auto foreign_result = Provider::TryEvaluate(alias_list, handle, &parameters, -1, [&] {
        foreign_called = true;
        return NVSDK_NGX_Result_Success;
      });
      check(!foreign_called && foreign_result == NVSDK_NGX_Result_FAIL_InvalidParameter,
            "native Evaluate rejects an unassociated recording device before entering NGX");
      provider.End(0);
      check(Provider::OnRelease(handle), "retire canonical native provider binding");
      provider.Close();
      canonical_device = nullptr;
    }
    if (info) {
      const auto messages = info->GetNumStoredMessages();
      for (UINT64 i = 0; i < messages; ++i) {
        SIZE_T bytes = 0;
        d3d12_test::Check(SUCCEEDED(info->GetMessage(i, nullptr, &bytes)), "debug message size");
        std::vector<uint8_t> buffer(bytes);
        auto* message = reinterpret_cast<D3D12_MESSAGE*>(buffer.data());
        d3d12_test::Check(SUCCEEDED(info->GetMessage(i, message, &bytes)), "debug message");
        std::cerr << message->pDescription << '\n';
      }
      check(messages == 0, "D3D12 reports no unexpected state, copy or lifetime messages");
      std::cout << "XeFG provider D3D12 messages=" << messages << '\n';
    }
  } catch (const std::exception& error) {
    check(false, error.what());
  }
}

}  // namespace xefg_streamline_provider_cases
