/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <d3d11_4.h>
#include <d3d12.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <utility>

#include "../temporal_client.hpp"
#include "native_dlaa_present_dx12.hpp"

namespace renodx::addons::dlss5::native_dlaa {

struct BridgeEndpointDx11 {
  ID3D11DeviceContext4* context = nullptr;
  ID3D12CommandQueue* queue = nullptr;
  ID3D11Fence* input11 = nullptr;
  ID3D12Fence* input12 = nullptr;
  ID3D11Fence* done11 = nullptr;
  ID3D12Fence* done12 = nullptr;
  uint64_t value = 0;
};

struct BridgeInputDx11 {
  BridgeEndpointDx11 bridge;
  ID3D11Texture2D* application_color = nullptr;
  uint32_t subresource = 0;
  bool (*same_device)(ID3D11Device*, ID3D11Device*) noexcept = nullptr;
  // Only scene metadata is taken from this frame. The same typed shared
  // twin is the producer color and the live SDK color target.
  // Optional verified D12 native guides stay owned and ordered by the
  // caller until this transfer's actual D12 completion.
  temporal_backend::FrameDx12 frame;
  temporal_backend::Shader guides_shader;
  temporal_backend::NvofOptionDx12 nvof;
  temporal_backend::AmdAnalysisSettings amd_settings;
  temporal_backend::client::GuideSubmission* submission = nullptr;
  temporal_backend::client::Delivery* delivery = nullptr;
  const temporal_backend::client::SceneEditDx12* edit = nullptr;
  // Set by edit->settle only after a real SDK color submission and its proof.
  const bool* edit_committed = nullptr;
  std::optional<temporal_backend::DepthPolicy> depth_policy;
  bool native_only = false;
  temporal_backend::CompositionSourceDx12 composition;
  uint32_t composition_flags = 0;
  const temporal_backend::client::GuideSubmission::NativeStates* native_states = nullptr;
};

struct BridgeResultDx11 {
  Status status;
  // A successful D11 input signal consumes the preassigned value even when
  // no current color is returned. Only a real D12 queue signal proves done.
  uint64_t consumed_value = 0;
  bool done_queued = false;
  bool guides_submitted = false;
  bool written = false;
};

// One exchange per actual output. The caller holds the existing D11 device
// section, NGX turn and runtime lock in that order, owns the shared fence
// value, and binds the native context/queue and actual pre-reader write right.
// Claim synchronously runs the restricted return callback under actual color authority.
class BridgeDx11 {
 public:
  BridgeDx11() = default;
  BridgeDx11(const BridgeDx11&) = delete;
  BridgeDx11& operator=(const BridgeDx11&) = delete;

  template <typename CreateTwin, typename Claim>
  BridgeResultDx11 Submit(const BridgeInputDx11& input, CreateTwin&& create_twin, Claim&& claim) {
    const auto& endpoint = input.bridge;
    if (endpoint.context == nullptr || endpoint.queue == nullptr || endpoint.input11 == nullptr
        || endpoint.input12 == nullptr || endpoint.done11 == nullptr || endpoint.done12 == nullptr
        || endpoint.input11 == endpoint.done11 || endpoint.input12 == endpoint.done12
        || endpoint.value == 0 || endpoint.value == UINT64_MAX || input.application_color == nullptr
        || input.submission == nullptr || input.delivery == nullptr || input.edit == nullptr
        || input.edit->record == nullptr || input.edit->settle == nullptr || input.edit_committed == nullptr
        || *input.edit_committed || input.frame.source_generation == 0 || input.frame.source_sequence == 0
        || input.frame.media_body.sample != 0 || endpoint.context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE
        || endpoint.queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT) {
      return {.status = {.result = Result::INVALID_INPUT, .reason = "invalid_d3d11_color_exchange"}};
    }
    const auto completed = endpoint.done12->GetCompletedValue();
    if (completed == UINT64_MAX) {
      return {.status = {.result = Result::UNSUPPORTED, .reason = "d3d11_bridge_device_lost"}};
    }
    if (completed >= endpoint.value || (done_.Get() == endpoint.done12 && last_value_ >= endpoint.value)) {
      return {.status = {.result = Result::INVALID_INPUT, .reason = "d3d11_bridge_value_not_fresh"}};
    }
    if (input.frame.source_generation == source_generation_ && input.frame.source_sequence <= source_sequence_) {
      return {.status = {.result = Result::REPEATED, .reason = "d3d11_source_already_submitted"}};
    }

    D3D11_TEXTURE2D_DESC desc;
    input.application_color->GetDesc(&desc);
    const auto format = internal::RawColorFormat(desc.Format);
    if (desc.Usage != D3D11_USAGE_DEFAULT || desc.SampleDesc.Count != 1
        || desc.MipLevels == 0 || desc.ArraySize == 0 || input.subresource / desc.MipLevels >= desc.ArraySize
        || format == DXGI_FORMAT_UNKNOWN) {
      return {.status = {.result = Result::UNSUPPORTED, .reason = "d3d11_source_not_shareable_color"}};
    }
    Microsoft::WRL::ComPtr<ID3D11Device> device11, color_device11;
    endpoint.context->GetDevice(&device11);
    input.application_color->GetDevice(&color_device11);
    // ReShade can return a proxy for a resource's device and the native
    // device for the immediate context. Compare the actual copy owners.
    if (device11 == nullptr || color_device11 == nullptr
        || (input.same_device != nullptr ? !input.same_device(device11.Get(), color_device11.Get())
                                         : device11 != color_device11)) {
      return {.status = {.result = Result::INVALID_INPUT, .reason = "d3d11_source_device_mismatch"}};
    }
    const auto mip = input.subresource % desc.MipLevels;
    const auto width = std::max(1u, desc.Width >> mip);
    const auto height = std::max(1u, desc.Height >> mip);
    auto frame = input.frame;
    const bool full = frame.visible_x == 0 && frame.visible_y == 0
                      && frame.visible_width == 0 && frame.visible_height == 0;
    const auto visible_width = (full ? width : frame.visible_width);
    const auto visible_height = (full ? height : frame.visible_height);
    if (visible_width == 0 || visible_height == 0 || uint64_t(frame.visible_x) + visible_width > width
        || uint64_t(frame.visible_y) + visible_height > height) {
      return {.status = {.result = Result::INVALID_INPUT, .reason = "invalid_d3d11_active_color_region"}};
    }
    const bool same_exchange = context_.Get() == endpoint.context && queue_.Get() == endpoint.queue
                               && done_.Get() == endpoint.done12 && width_ == width && height_ == height
                               && format_ == format;
    // Without an actual D11 Return Wait, the next D11 input may overwrite
    // the twin only after the real D12 point. Never wait on the CPU here.
    if ((!same_exchange || !ordered_return_) && !CanRetire()) {
      return {.status = {.result = Result::BUSY, .reason = "d3d11_color_twin_in_flight"}};
    }
    if (!same_exchange) {
      Destroy();
      const D3D11_TEXTURE2D_DESC shape{.Width = width, .Height = height, .Format = format};
      Microsoft::WRL::ComPtr<ID3D11Texture2D> color11;
      Microsoft::WRL::ComPtr<ID3D12Resource> color12;
      if (FAILED(std::forward<CreateTwin>(create_twin)(shape, format, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE,
                                                       color11.GetAddressOf(), color12.GetAddressOf()))
          || color11 == nullptr || color12 == nullptr) {
        return {.status = {.result = Result::UNSUPPORTED, .reason = "d3d11_color_twin_unavailable"}};
      }
      const auto opened = color12->GetDesc();
      Microsoft::WRL::ComPtr<ID3D12Device> queue_device, color_device;
      if ((opened.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) == 0
          || (opened.Flags & D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS) == 0
          || FAILED(endpoint.queue->GetDevice(IID_PPV_ARGS(&queue_device)))
          || FAILED(color12->GetDevice(IID_PPV_ARGS(&color_device)))
          || queue_device != color_device || opened.Format != format || opened.Width != width || opened.Height != height
          || opened.MipLevels != 1 || opened.DepthOrArraySize != 1 || opened.SampleDesc.Count != 1) {
        return {.status = {.result = Result::UNSUPPORTED, .reason = "d3d11_color_twin_incompatible"}};
      }
      context_ = endpoint.context;
      queue_ = endpoint.queue;
      done_ = endpoint.done12;
      color11_ = std::move(color11);
      color12_ = std::move(color12);
      width_ = width;
      height_ = height;
      format_ = format;
    }

    frame.commands = nullptr;
    frame.color = color12_.Get();
    frame.color_state = D3D12_RESOURCE_STATE_COMMON;

    const D3D11_BOX active{.left = frame.visible_x, .top = frame.visible_y, .front = 0, .right = frame.visible_x + visible_width, .bottom = frame.visible_y + visible_height, .back = 1};
    // The estimator can sample near the active edge. Give it the current
    // source subresource; only the return is restricted to the active ROI.
    const auto copy = [&](ID3D11Resource* destination, UINT destination_index, UINT x, UINT y,
                          ID3D11Resource* source, UINT source_index, const D3D11_BOX* box) {
      Microsoft::WRL::ComPtr<ID3D11Predicate> predicate;
      BOOL predicate_value = FALSE;
      endpoint.context->GetPredication(&predicate, &predicate_value);
      if (predicate != nullptr) {
        endpoint.context->SetPredication(nullptr, FALSE);
      }
      endpoint.context->CopySubresourceRegion(destination, destination_index, x, y, 0, source, source_index, box);
      if (predicate != nullptr) {
        endpoint.context->SetPredication(predicate.Get(), predicate_value);
      }
    };
    copy(color11_.Get(), 0, 0, 0, input.application_color, input.subresource, nullptr);
    if (FAILED(endpoint.context->Signal(endpoint.input11, endpoint.value))) {
      return {.status = {.result = Result::FAILED, .reason = "d3d11_input_signal_failed"}};
    }
    endpoint.context->Flush();
    last_value_ = endpoint.value;
    ordered_return_ = false;
    BridgeResultDx11 result{.consumed_value = endpoint.value};
    try {
      result.guides_submitted = input.submission->Submit(endpoint.queue, frame, input.guides_shader, input.delivery,
          endpoint.input12, endpoint.value, nullptr, input.nvof, nullptr, input.edit, input.amd_settings,
          nullptr, nullptr, false, false, input.depth_policy, false, false, input.native_only,
          input.native_states, nullptr, false, {}, false, nullptr, {}, input.composition, input.composition_flags);
    } catch (...) {
      // The D11 write already exists. Retire its true input fence before
      // reusing the twin even when preparation or its split NVOF copy fails.
    }
    // A successful producer already queued the input dependency on this
    // queue. If it declined, the tail still needs to order the posted input
    // and any earlier split-copy work. Only the queue may signal done.
    if ((!result.guides_submitted && FAILED(endpoint.queue->Wait(endpoint.input12, endpoint.value)))
        || FAILED(endpoint.queue->Signal(endpoint.done12, endpoint.value))) {
      result.status = {.result = Result::FAILED, .reason = "d3d11_bridge_completion_unconfirmed"};
      return result;
    }
    result.done_queued = true;
    if (!result.guides_submitted) {
      result.status = {.result = Result::FAILED, .reason = "d3d11_guide_submission_unconfirmed"};
      return result;
    }
    source_generation_ = frame.source_generation;
    source_sequence_ = frame.source_sequence;
    if (!*input.edit_committed) {
      result.status = {.result = Result::BUSY, .reason = "d3d11_no_current_dlaa_color"};
      return result;
    }

    bool handoff_attempted = false;
    std::forward<Claim>(claim)([&]() noexcept {
      if (handoff_attempted) return false;
      handoff_attempted = true;
      if (endpoint.done12->GetCompletedValue() == UINT64_MAX
          || FAILED(endpoint.context->Wait(endpoint.done11, endpoint.value))) return false;
      copy(input.application_color, input.subresource, active.left, active.top, color11_.Get(), 0, (full ? nullptr : &active));
      result.written = ordered_return_ = true;
      return true;
    });
    result.status = (result.written
                         ? Status{.result = Result::READY, .sdk = NVSDK_NGX_Result_Success}
                         : Status{.result = (handoff_attempted ? Result::FAILED : Result::UNSUPPORTED),
                                  .reason = (handoff_attempted ? "d3d11_return_wait_failed" : "d3d11_color_write_revoked")});
    return result;
  }

  bool CanRetire() const {
    // D11 commands themselves retain their resource references. D12
    // does not: this twin must survive every work item on its borrowed queue.
    return last_value_ == 0 || done_->GetCompletedValue() >= last_value_;
  }

  // Use the existing output retirement owner, which retries off the render
  // thread. A failed but possibly issued call retains the real fence lease.
  bool Destroy() {
    if (!CanRetire()) return false;
    context_.Reset();
    queue_.Reset();
    done_.Reset();
    color11_.Reset();
    color12_.Reset();
    width_ = height_ = 0;
    format_ = DXGI_FORMAT_UNKNOWN;
    source_generation_ = source_sequence_ = last_value_ = 0;
    ordered_return_ = false;
    return true;
  }

 private:
  Microsoft::WRL::ComPtr<ID3D11DeviceContext4> context_;
  Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue_;
  Microsoft::WRL::ComPtr<ID3D12Fence> done_;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> color11_;
  Microsoft::WRL::ComPtr<ID3D12Resource> color12_;
  uint32_t width_ = 0, height_ = 0;
  DXGI_FORMAT format_ = DXGI_FORMAT_UNKNOWN;
  uint64_t source_generation_ = 0, source_sequence_ = 0, last_value_ = 0;
  bool ordered_return_ = false;
};

}  // namespace renodx::addons::dlss5::native_dlaa
