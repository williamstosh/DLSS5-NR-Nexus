/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <cstdint>
#include <exception>
#include <optional>
#include <shared_mutex>
#include <span>
#include <vector>

#include "../temporal/standalone_vfg_window.hpp"
#include "../temporal/xefg_streamline_output.hpp"
#include "../temporal_fg_api.hpp"
#include "d3d12_test_gpu.hpp"

namespace standalone_vfg_window_cases {
namespace sl_fg = renodx::addons::dlss5::temporal_backend::standalone_xefg::streamline;

inline std::vector<uint8_t> ReadTexture(d3d12_test::Gpu* gpu, ID3D12Resource* resource) {
  auto transfer = gpu->CreateTextureTransfer(resource);
  gpu->Transition(resource, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
  gpu->RecordTextureReadback(resource, transfer);
  gpu->Transition(resource, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
  gpu->Submit();
  return gpu->ReadTexture(transfer);
}

// Inspect both the packed model output and composited texture contracts before
// returning the input fence, and let the existing DXGI observer capture B.
struct StreamlineSession final : sl_fg::Session {
  using DynamicOptions = renodx::addons::dlss5::temporal_backend::dlss_mfg::DynamicOptions;

  explicit StreamlineSession(d3d12_test::Gpu* device) : gpu(device) {}

  HRESULT Create(IDXGIFactory2*, IUnknown*, HWND, const DXGI_SWAP_CHAIN_DESC1*,
                 const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*, IDXGIOutput*, IDXGISwapChain1**) noexcept override {
    return E_NOTIMPL;
  }

  bool Supports(const DXGI_SWAP_CHAIN_DESC1& description, DXGI_COLOR_SPACE_TYPE color_space,
                uint32_t interpolations) const noexcept override {
    return supported && description.Width == surface.Width && description.Height == surface.Height
        && description.Format == surface.Format && color_space == space && interpolations != 0 && interpolations <= 3;
  }

  HRESULT Close() noexcept override {
    ++closes;
    return sl_fg::Session::Close();
  }

  uint32_t EarlyMultiplier(uint64_t epoch, uint64_t sequence, uint32_t configured_multiplier,
                           DynamicOptions dynamic) noexcept override {
    early_options = dynamic;
    if (epoch != source.buffer_generation || sequence != source.application_attempt || configured_multiplier != 3) return 0;
    return early;
  }

  HRESULT Present(IDXGISwapChain4* chain, UINT interval, UINT flags, const sl_fg::Inputs* inputs,
                  std::span<ID3D12Resource* const> images, sl_fg::Submission* submission) noexcept override {
    *submission = {};
    ++calls;
    try {
      using d3d12_test::Check;
      phases.clear();
      phase_images.clear();
      if (!supported || disabled_retry) {
        Check(inputs == nullptr && images.empty() && (held_input == nullptr || held_input->GetCompletedValue() == 1),
              "VFG Streamline retires any previous input before submitting an untagged B");
        return chain->Present(interval, flags);
      }
      Check(inputs != nullptr, "VFG Streamline carries the source identity even on a base-only submission");
      if (switch_at_present) {
        live_options = *switch_at_present;
        switch_at_present.reset();
      }
      const auto frame = FrameForPresent(inputs);
      submitted_options = frame.dynamic;
      Check(frame.present_id != 0 && frame.present_id != last_present_id
                && frame.source_epoch == source.buffer_generation && frame.source_sequence == source.application_attempt
                && frame.color_version == source.application_attempt && frame.color_space == space,
            "VFG Streamline delivers the current application's epoch, attempt, color and output space");
      last_present_id = frame.present_id;
      Check(frame.color_only && frame.motion.texture == nullptr && frame.depth.texture == nullptr
                && frame.hudless.texture == nullptr && frame.ui.texture == nullptr
                && inputs->guides[0] == nullptr && inputs->guides[1] == nullptr,
            "VFG Streamline receives color without auxiliary guides");
      const bool deferred = inputs->phases.acquire != nullptr;
      Check(frame.enabled == (deferred || !images.empty()) && frame.base.texture != nullptr
                && frame.base.state == D3D12_RESOURCE_STATE_COMMON,
            "VFG Streamline offers a source or a complete group with a readable base");
      base = ReadTexture(gpu, frame.base.texture);
      const bool dynamic_request = frame.dynamic.enabled || external_dynamic;
      if (deferred) {
        Check(images.empty() && inputs->footprints.empty() && worker != nullptr
                  && (dynamic_request ? frame.interpolations == 2 : frame.interpolations + 1 == fixed_rate),
              "the model's early decision neither sets SL's configured rate nor publishes speculative images");
        std::shared_lock lock(worker->mutex);
        if (resume_fixed != nullptr) {
          Check(!frame.dynamic.enabled && !worker->jobs.empty() && !worker->jobs.back()->on_demand
                    && worker->jobs.back()->multiplier == frame.interpolations + 1,
                "VFG queued the fixed group before entering the first post-1x Present");
          auto* gate = std::exchange(resume_fixed, nullptr);
          if (!reset) {
            gate->store(0);
            worker->wake.notify_all();
          }
        } else if (!dynamic_request) {
          Check(!buffers.empty() && (worker->jobs.empty() || (!worker->jobs.back()->on_demand
                    && worker->jobs.back()->multiplier == frame.interpolations + 1)),
                "a fixed packed group must already be running at its configured rate");
          ++prequeued;
        } else if (early <= 1) {
          Check(!worker->jobs.empty() && worker->jobs.back()->WaitingForRequest()
                    && !worker->jobs.back()->finished.load() && worker->jobs.back()->ready_phases.load() == 0,
                "VFG keeps unknown and 1x intervals idle until an actual Evaluate");
        } else if (!worker->jobs.empty()) {
          Check(!worker->jobs.back()->WaitingForRequest() && worker->jobs.back()->multiplier == early,
                "VFG queues only the rate observed for this source before Evaluate");
        }
      } else {
        Check(frame.interpolations == images.size() && (buffers.empty() ? inputs->footprints.empty()
                  : inputs->footprints.size() == images.size() && images.size() <= buffers.size()),
              "VFG Streamline identifies packed inputs only for complete direct groups");
      }
      const auto count = (deferred && dynamic_request ? requested : frame.interpolations);
      if (deferred) {
        submission->provider.requested_phases = count;
        submission->host.dynamic = frame.dynamic;
      }
      for (uint32_t i = 0; i < count; ++i) {
        sl_fg::PhaseOutput provided;
        if (deferred) {
          ++submission->provider.evaluations;
          provided = inputs->phases.acquire(inputs->phases.context,
              {.base = frame.base.texture, .count = count, .index = i + 1, .reset = reset});
          if (provided.image == nullptr) break;
          Check(!reset && provided.state == D3D12_RESOURCE_STATE_COMMON
                    && provided.footprint.has_value() == !buffers.empty(),
                "VFG returns the requested CUDA phase or a separately composed texture");
        }
        auto* image = (deferred ? provided.image : images[i]);
        Check(image != nullptr && image != frame.base.texture, "VFG Streamline separates generated images from B");
        if (buffers.empty()) {
          phase_images.emplace_back(image);
          phases.push_back(ReadTexture(gpu, image));
          continue;
        }
        Check(i < buffers.size(), "VFG provider requested a test phase beyond the supplied bank");
        const auto& location = (deferred ? *provided.footprint : inputs->footprints[i]);
        const auto& layout = location.Footprint;
        auto transfer = gpu->CreateTextureTransfer(frame.base.texture);
        Check(image == buffers[i].buffer.Get() && image->GetDesc().Dimension == D3D12_RESOURCE_DIMENSION_BUFFER
                  && location.Offset == buffers[i].footprint.Offset && layout.Format == surface.Format
                  && layout.Width == surface.Width && layout.Height == surface.Height && layout.Depth == 1
                  && layout.RowPitch == transfer.footprint.Footprint.RowPitch && layout.RowPitch > transfer.row_bytes
                  && location.Offset + transfer.allocation_bytes <= image->GetDesc().Width,
              "VFG Streamline passes each original model buffer with its padded layout in phase order");
        gpu->Retain(transfer.readback.Get());
        gpu->Transition(image, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
        gpu->list->CopyBufferRegion(transfer.readback.Get(), 0, image, location.Offset, transfer.allocation_bytes);
        gpu->Transition(image, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
        gpu->Submit();
        phases.push_back(gpu->ReadTexture(transfer));
      }
      const auto result = chain->Present(interval, flags);
      auto& receipt = submission->host;
      receipt.enabled = frame.enabled;
      receipt.reflex_limit_us = reflex_limit_us;
      receipt.state_valid = result == S_OK;
      receipt.presented = (result == S_OK ? count + 1 : 0);
      receipt.input_fence = held_input != nullptr ? held_input : gpu->fence;
      receipt.input_value = held_input != nullptr ? 1 : gpu->serial;
      if (refuse_rate && frame.enabled && result == S_OK) {
        receipt = {.presented = 1, .tagged = true, .state_valid = true, .result = sl::Result::eErrorInvalidParameter,
                   .activation_result = sl::Result::eErrorInvalidParameter, .stage = "slDLSSGSetOptions"};
        CompleteProvider(true, true, {}, receipt, result, frame.interpolations);
        return result;
      }
      // Host success without provider confirmation must not count as delivered I.
      submission->interpolated = result == S_OK && frame.enabled && confirm && count != 0 && phases.size() == count;
      return result;
    } catch (...) {
      error = std::current_exception();
      return E_FAIL;
    }
  }

  d3d12_test::Gpu* gpu;
  renodx::addons::dlss5::temporal_backend::standalone_vfg::Worker* worker = nullptr;
  renodx::addons::dlss5::temporal_backend::ApplicationFrameIdentityDxgi source;
  std::span<const renodx::addons::dlss5::temporal_backend::standalone_vfg::SharedImage> buffers;
  D3D12_RESOURCE_DESC surface{};
  DXGI_COLOR_SPACE_TYPE space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
  uint32_t calls = 0, last_present_id = 0, closes = 0;
  uint32_t requested = 0, early = 0, option_reads = 0;
  DynamicOptions live_options{}, early_options{}, submitted_options{};
  std::optional<DynamicOptions> switch_at_present;
  std::atomic_uint32_t* resume_fixed = nullptr;
  bool external_dynamic = false;
  uint32_t prequeued = 0, fixed_rate = 3, reflex_limit_us = 0;
  bool reset = false;
  bool confirm = true, refuse_rate = false, supported = true, disabled_retry = false;
  Microsoft::WRL::ComPtr<ID3D12Fence> held_input;
  std::vector<uint8_t> base;
  std::vector<std::vector<uint8_t>> phases;
  std::vector<Microsoft::WRL::ComPtr<ID3D12Resource>> phase_images;
  std::exception_ptr error;
};
}  // namespace standalone_vfg_window_cases
