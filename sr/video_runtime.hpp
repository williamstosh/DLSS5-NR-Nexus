/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <thread>
#include <type_traits>
#include <utility>

#include "../hdr/truehdr_settings.hpp"
#include "../temporal/native_dlaa_session.hpp"
#include "../temporal_fg_api.hpp"
#include "policy.hpp"
#include "video.hpp"

namespace renodx::addons::dlss5::sr::video {

inline void StartSessionDx12(native_dlaa::SessionDx12* session, ID3D12Device* device,
                             const std::filesystem::path& directory, Api api) {
  // A bridge or Vulkan interop device belongs to Nexus. A native DX12
  // session may instead be borrowed from the game and must stay intact.
  HMODULE core = nullptr;
  if (api == Api::DX12) {
    core = GetModuleHandleW(L"_nvngx.dll");
    if (!core) {
      core = GetModuleHandleW(L"nvngx.dll");
    }
  }
  session->Start({.device = device, .game_core = core, .owns_device_startup = !core,
                  .application_data = directory,
                  .identify_device = temporal_backend::client::NATIVE_DEVICE_IDENTITY,
                  .may_initialize = (api != Api::DX12 ? nullptr : +[] {
                    return !GetModuleHandleW(L"_nvngx.dll") && !GetModuleHandleW(L"nvngx.dll");
                  }),
                  .keep_initialized_device = api == Api::DX11,
                  .initialize_if_missing = true, .owned_log = &sr::ReceiveNgxLog});
}

// One feature per presenting stream. The device session is shared with
// native DLAA / translated SR. The Core owns both parameter and feature
// allocations, including those created by a borrowed game session.
template <NVSDK_NGX_Feature FEATURE>
class VideoFeatureDx12 {
  static_assert(FEATURE == NVSDK_NGX_Feature_Reserved14 || FEATURE == NVSDK_NGX_Feature_Reserved16);
  static constexpr bool TRUE_HDR = FEATURE == NVSDK_NGX_Feature_Reserved14;
  struct SuperResolution {
    uint32_t level;
    float amount;
  };
  using Options = std::conditional_t<TRUE_HDR, hdr::truehdr::Settings, SuperResolution>;
  using Extent = temporal_backend::VideoExtent;
  using Runtime = native_dlaa::RuntimeDx12;
  using Session = native_dlaa::SessionDx12;
  using Status = native_dlaa::Status;
  using Result = native_dlaa::Result;

  VideoFeatureDx12(std::shared_ptr<Session> session, Runtime* runtime)
      : session_(std::move(session)), runtime_(runtime),
        identity_(TRUE_HDR ? runtime->true_hdr_identity : runtime->video_identity) {}

  static std::shared_ptr<VideoFeatureDx12> Launch(const std::shared_ptr<Session>& session, Runtime* runtime,
                                                  Extent input, Extent output_size, DXGI_FORMAT format, Options options) {
    // MakeOutput pins the add-on before any worker can start. The session
    // also retains the borrowed Core until the last feature has retired.
    std::shared_ptr<VideoFeatureDx12> feature(new VideoFeatureDx12(session, runtime), &Retire);
    std::thread worker([feature, input, output_size, format, options] {
      try {
        feature->startup_ = feature->Prepare(input, output_size, format, options, feature);
      } catch (...) {
        feature->startup_ = {.reason = (TRUE_HDR ? "truehdr_preparation_failed" : "vsr_preparation_failed")};
      }
      feature->finished_.store(true, std::memory_order_release);
    });
    worker.detach();
    return feature;
  }

 public:
  VideoFeatureDx12(const VideoFeatureDx12&) = delete;
  VideoFeatureDx12& operator=(const VideoFeatureDx12&) = delete;

  static std::shared_ptr<VideoFeatureDx12> Start(const std::shared_ptr<Session>& session, Runtime* runtime,
                                                 Extent input, Extent output_size, DXGI_FORMAT format, uint32_t level)
      requires (!TRUE_HDR) {
    return Launch(session, runtime, input, output_size, format, {.level = level, .amount = 1.f});
  }

  static std::shared_ptr<VideoFeatureDx12> Start(const std::shared_ptr<Session>& session, Runtime* runtime)
      requires TRUE_HDR {
    // NGX reads the actual equal-size rectangles on each TrueHDR Evaluate.
    // Warm up the kernels without reserving two additional full-size frames.
    constexpr Extent WARMUP{1280, 720};
    return Launch(session, runtime, WARMUP, WARMUP, DXGI_FORMAT_R8G8B8A8_UNORM, {});
  }

  Status Read() const noexcept {
    return finished_.load(std::memory_order_acquire) ? startup_
        : Status{.result = Result::BUSY, .reason = (TRUE_HDR ? "truehdr_preparing" : "vsr_preparing")};
  }

  RuntimeIdentity Identity() const noexcept {
    return finished_.load(std::memory_order_acquire) ? identity_ : RuntimeIdentity{};
  }

  // The frontend owns this list and its descriptor bindings. Input and
  // output are distinct, single-sample colour surfaces, both in COMMON.
  Status Record(ID3D12GraphicsCommandList* list, ID3D12Resource* input, ID3D12Resource* target_color,
                uint32_t level, float amount) noexcept requires (!TRUE_HDR) {
    return Record(list, input, target_color, {.level = level, .amount = amount});
  }

  Status Record(ID3D12GraphicsCommandList* list, ID3D12Resource* input, ID3D12Resource* target_color,
                const Options& options) noexcept {
    const auto ready = Read();
    if (ready.result != Result::READY) return ready;
    if (!list || !input || !target_color || input == target_color || !runtime_->CanRecord(list)) {
      return {.result = Result::INVALID_INPUT, .reason = (TRUE_HDR ? "truehdr_device_mismatch" : "vsr_device_mismatch")};
    }
    if constexpr (TRUE_HDR) {
      if (!options.Valid() || !runtime_->Owns(input) || !runtime_->Owns(target_color)) {
        return {.result = Result::INVALID_INPUT, .reason = "truehdr_invalid_input"};
      }
    }
    const ngx_serial::PresentTurn turn(true, std::chrono::milliseconds::zero());
    if (!turn.owns()) return {.result = Result::BUSY, .reason = "ngx_busy"};
    const DirectCallScope direct;
    return Evaluate(list, input, target_color, options);
  }

 private:
  bool TryRelease() noexcept {
    if (!handle_ && !parameters_) return true;
    const ngx_serial::PresentTurn turn(true, std::chrono::milliseconds::zero());
    if (!turn.owns()) return false;
    const DirectCallScope direct;
    if (handle_) runtime_->api.release(handle_);
    if (parameters_) runtime_->api.destroy_parameters(parameters_);
    return true;
  }

  // The frontend drains all consuming slots before its last Release. A
  // concurrent game call can still own NGX, so defer the whole session
  // lease instead of waiting on a presentation or teardown thread.
  static void Retire(VideoFeatureDx12* feature) noexcept {
    if (feature->TryRelease()) {
      delete feature;
      return;
    }
    try {
      std::thread worker([feature] {
        while (!feature->TryRelease()) std::this_thread::sleep_for(std::chrono::milliseconds(4));
        delete feature;
      });
      worker.detach();
    } catch (...) {
      // Keep the feature and Core alive if no retirement worker can run.
    }
  }

  Status Evaluate(ID3D12GraphicsCommandList* list, ID3D12Resource* input, ID3D12Resource* target_color,
                  const Options& options) noexcept {
    const auto source = input->GetDesc();
    const auto destination = target_color->GetDesc();
    auto& params = *parameters_;
    if constexpr (TRUE_HDR) {
      const auto valid_texture = [](const D3D12_RESOURCE_DESC& desc) {
        return desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && desc.DepthOrArraySize == 1
            && desc.MipLevels == 1 && desc.SampleDesc.Count == 1;
      };
      if (!valid_texture(source) || !valid_texture(destination) || source.Width != destination.Width
          || source.Height != destination.Height || (source.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE)
          || !(destination.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS)
          || (source.Format != DXGI_FORMAT_R8G8B8A8_UNORM && source.Format != DXGI_FORMAT_B8G8R8A8_UNORM
              && source.Format != DXGI_FORMAT_R10G10B10A2_UNORM)
          || (destination.Format != DXGI_FORMAT_R16G16B16A16_FLOAT && destination.Format != DXGI_FORMAT_R10G10B10A2_UNORM)) {
        return {.result = Result::INVALID_INPUT, .reason = "truehdr_color_contract"};
      }
      options.Bind(parameters_, static_cast<uint32_t>(source.Width), source.Height);
    } else {
      const auto [level, amount] = options;
      params.Set(NVSDK_NGX_Parameter_Rect_X, 0u);
      params.Set(NVSDK_NGX_Parameter_Rect_Y, 0u);
      params.Set(NVSDK_NGX_Parameter_Rect_W, static_cast<uint32_t>(source.Width));
      params.Set(NVSDK_NGX_Parameter_Rect_H, source.Height);
      params.Set(NVSDK_NGX_Parameter_OutRect_X, 0u);
      params.Set(NVSDK_NGX_Parameter_OutRect_Y, 0u);
      params.Set(NVSDK_NGX_Parameter_OutRect_W, static_cast<uint32_t>(destination.Width));
      params.Set(NVSDK_NGX_Parameter_OutRect_H, destination.Height);
      params.Set("VSR.QualityLevel", level);
      params.Set("VSR.ModelStrength", amount);
    }
    params.Set(NVSDK_NGX_Parameter_Input1, input);
    params.Set(NVSDK_NGX_Parameter_Output, target_color);

    D3D12_RESOURCE_BARRIER barriers[] = {
        {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
         .Transition = {input, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_COMMON,
                        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE}},
        {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
         .Transition = {target_color, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_COMMON,
                        D3D12_RESOURCE_STATE_UNORDERED_ACCESS}}};
    list->ResourceBarrier(2, barriers);
    const auto result = runtime_->api.evaluate(list, handle_, parameters_, nullptr);
    for (auto& barrier : barriers) std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    list->ResourceBarrier(2, barriers);
    if (NVSDK_NGX_FAILED(result)) {
      return {.sdk = result, .reason = (TRUE_HDR ? "truehdr_evaluate_failed" : "vsr_evaluate_failed")};
    }
    return {.result = Result::READY, .sdk = result};
  }

  // Create and first Evaluate can compile kernels. Warm up on disposable
  // surfaces, never on a game image or while holding the presenting queue.
  Status Prepare(Extent input, Extent output_size, DXGI_FORMAT format, const Options& options,
                 const std::shared_ptr<VideoFeatureDx12>& worker) {
    using Microsoft::WRL::ComPtr;
    auto* device = runtime_->device.Get();
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12Fence> fence;
    ComPtr<ID3D12Resource> source, target;
    constexpr D3D12_COMMAND_QUEUE_DESC direct_queue{.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
    HRESULT hr = device->CreateCommandQueue(&direct_queue, IID_PPV_ARGS(&queue));
    if (SUCCEEDED(hr)) hr = device->CreateCommandAllocator(direct_queue.Type, IID_PPV_ARGS(&allocator));
    if (SUCCEEDED(hr)) hr = device->CreateCommandList(0, direct_queue.Type, allocator.Get(), nullptr, IID_PPV_ARGS(&list));
    if (SUCCEEDED(hr)) hr = device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence));
    if (SUCCEEDED(hr)) hr = temporal_backend::AllocateVideoColor(device, input, format, &source);
    if (SUCCEEDED(hr)) {
      hr = temporal_backend::AllocateVideoColor(device, output_size, TRUE_HDR ? DXGI_FORMAT_R16G16B16A16_FLOAT : format, &target);
    }
    if (FAILED(hr)) return {.hresult = hr, .reason = (TRUE_HDR ? "truehdr_warmup_resources" : "vsr_warmup_resources")};
    // D3D12 can report recording errors only at Close. Keep that HRESULT
    // alongside the actual result of the preceding NGX call.
    const auto submit = [&](const Status& prior, UINT64 value, const char* close_reason, const char* submit_reason) -> Status {
      auto result = list->Close();
      if (FAILED(result)) return {.sdk = prior.sdk, .hresult = result, .reason = close_reason};
      ID3D12CommandList* lists[]{list.Get()};
      queue->ExecuteCommandLists(1, lists);
      result = queue->Signal(fence.Get(), value);
      // Private worker only. Retain the allocator, list, surfaces and feature
      // until actual completion, or actual device removal.
      while (fence->GetCompletedValue() < value && SUCCEEDED(device->GetDeviceRemovedReason())) {
        if (FAILED(result)) result = queue->Signal(fence.Get(), value);
        if (SUCCEEDED(result) && SUCCEEDED(fence->SetEventOnCompletion(value, nullptr))) continue;
        std::this_thread::sleep_for(std::chrono::milliseconds(4));
      }
      result = device->GetDeviceRemovedReason();
      if (FAILED(result) || fence->GetCompletedValue() != value) {
        result = FAILED(result) ? result : DXGI_ERROR_DEVICE_REMOVED;
        return {.sdk = prior.sdk, .hresult = result, .reason = submit_reason};
      }
      return prior;
    };
    Status status;
    for (;;) {
      // The worker is the only remaining owner after a stream closes.
      if (worker.use_count() == 1) return {.reason = (TRUE_HDR ? "truehdr_preparation_cancelled" : "vsr_preparation_cancelled")};
      const ngx_serial::PresentTurn turn(true);
      if (!turn.owns()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(4));
        continue;
      }
      const DirectCallScope direct;
      NgxLoadReport load;
      auto result = runtime_->api.capabilities(&parameters_);
      if (NVSDK_NGX_FAILED(result) || !parameters_) {
        return {.sdk = result, .reason = (TRUE_HDR ? "truehdr_parameters_failed" : "vsr_parameters_failed")};
      }
      parameters_->Set(NVSDK_NGX_Parameter_CreationNodeMask, 1u);
      parameters_->Set(NVSDK_NGX_Parameter_VisibilityNodeMask, 1u);
      if constexpr (TRUE_HDR) {
        size_t scratch = 0;
        result = runtime_->api.scratch_size(NVSDK_NGX_Feature_Reserved14, parameters_, &scratch);
        if (NVSDK_NGX_FAILED(result) || scratch != 0) {
          return {.result = Result::UNSUPPORTED, .sdk = result, .reason = "truehdr_scratch_unavailable"};
        }
        result = runtime_->api.create(list.Get(), NVSDK_NGX_Feature_Reserved14, parameters_, &handle_);
        identity_ = MergeRuntime(identity_, load.true_hdr);
      } else {
        parameters_->Set(NVSDK_NGX_Parameter_Width, input.width);
        parameters_->Set(NVSDK_NGX_Parameter_Height, input.height);
        parameters_->Set(NVSDK_NGX_Parameter_OutWidth, output_size.width);
        parameters_->Set(NVSDK_NGX_Parameter_OutHeight, output_size.height);
        result = runtime_->api.create(list.Get(), NVSDK_NGX_Feature_Reserved16, parameters_, &handle_);
        identity_ = MergeRuntime(identity_, load.video);
      }
      if (NVSDK_NGX_FAILED(result) || !handle_) {
        return {.sdk = result, .reason = (TRUE_HDR ? "truehdr_create_failed" : "vsr_create_failed")};
      }
      if constexpr (TRUE_HDR) {
        status = {.result = Result::READY, .sdk = result};
      } else {
        status = Evaluate(list.Get(), source.Get(), target.Get(), options);
      }
      break;
    }
    if constexpr (TRUE_HDR) {
      // Establish actual GPU completion of feature creation before the first
      // Evaluate on a fresh recording. This also separates the two native
      // Close receipts instead of attributing a deferred recording error to NGX.
      status = submit(status, 1, "truehdr_warmup_create_close", "truehdr_warmup_create_submission");
      if (status.result != Result::READY) return status;
      hr = allocator->Reset();
      if (SUCCEEDED(hr)) hr = list->Reset(allocator.Get(), nullptr);
      if (FAILED(hr)) return {.sdk = status.sdk, .hresult = hr, .reason = "truehdr_warmup_eval_reset"};
      for (;;) {
        if (worker.use_count() == 1) return {.reason = "truehdr_preparation_cancelled"};
        const ngx_serial::PresentTurn turn(true);
        if (!turn.owns()) {
          std::this_thread::sleep_for(std::chrono::milliseconds(4));
          continue;
        }
        const DirectCallScope direct;
        status = Evaluate(list.Get(), source.Get(), target.Get(), options);
        break;
      }
      return submit(status, 2, "truehdr_warmup_eval_close", "truehdr_warmup_eval_submission");
    } else {
      return submit(status, 1, "vsr_warmup_close", "vsr_warmup_submission");
    }
  }

  std::shared_ptr<Session> session_;
  Runtime* runtime_;
  RuntimeIdentity identity_;
  NVSDK_NGX_Handle* handle_ = nullptr;
  NVSDK_NGX_Parameter* parameters_ = nullptr;
  std::atomic_bool finished_{false};
  Status startup_;
};

using FeatureDx12 = VideoFeatureDx12<NVSDK_NGX_Feature_Reserved16>;
using TrueHdrFeatureDx12 = VideoFeatureDx12<NVSDK_NGX_Feature_Reserved14>;

}  // namespace renodx::addons::dlss5::sr::video
