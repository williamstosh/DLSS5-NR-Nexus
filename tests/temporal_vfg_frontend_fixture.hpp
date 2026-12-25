/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include "../temporal_dxgi.hpp"
#include "d3d12_test_gpu.hpp"

namespace temporal_vfg_frontend_test {
namespace dxgi = renodx::addons::dlss5::temporal_dxgi;
namespace backend = renodx::addons::dlss5::temporal_backend;
using d3d12_test::Check;
using Microsoft::WRL::ComPtr;

struct FrontendFixture {
  d3d12_test::Gpu& gpu;
  ComPtr<IDXGISwapChain4> physical;
  std::array<ComPtr<ID3D12Resource>, 2> interpolations;
  ComPtr<ID3D12Resource> pending_base;
  ComPtr<ID3D12Fence> held_generation, next_base_read_fence;
  std::vector<uint8_t> submitted_image, submitted_base, prepared_clean;
  backend::WindowFrameDx12 prepared_frame;
  backend::WindowResult submitted_result = backend::WindowResult::FAILED;
  backend::ApplicationFrameIdentityDxgi last_prepared_identity, last_submitted_identity;
  const ID3D12Resource* last_submitted_base = nullptr;
  uint32_t prepares = 0, generated = 0, accepted_bases = 0, tests = 0, withheld_phases = 0;
  uint64_t last_closed_color_value = 0;
  UINT last_flags = 0, last_sync = 0;
  bool admit_interpolation = false, busy_base_once = false, closure_is_private = false, interpolation_closed = false;
  bool baked_gui = false, separate_gui = false;
  ComPtr<IDXGISwapChain4> application;

  FrontendFixture(d3d12_test::Gpu& gpu, HWND window, const DXGI_SWAP_CHAIN_DESC1& desc, bool baked_gui = false, bool separate_gui = false)
      : gpu(gpu), baked_gui(baked_gui), separate_gui(separate_gui) {
    Check(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&held_generation)) == S_OK,
          "VFG held generation fence");
    const dxgi::CreateFrontendDx12 info{
        .window = {.queue = gpu.queue.Get(), .factory = gpu.factory.Get(), .window = window,
                   .description = &desc, .observer_context = this},
        .functions = {
            .create = +[](const backend::CreateWindowDx12* window, void** owner, IDXGISwapChain4** output) noexcept {
              auto* fixture = static_cast<FrontendFixture*>(window->observer_context);
              ComPtr<IDXGISwapChain1> chain;
              if (FAILED(fixture->gpu.factory->CreateSwapChainForHwnd(window->queue, window->window, window->description,
                        window->fullscreen, nullptr, &chain))
                  || FAILED(chain.As(&fixture->physical))) {
                return backend::WindowResult::FAILED;
              }
              const auto& capability = fixture->baked_gui ? backend::HOST_GUI_BAKED_COLOR_DXGI
                  : fixture->separate_gui ? backend::HOST_GUI_SEPARATE_FP16_DXGI : backend::NVIDIA_VFG_PHYSICAL_OUTPUT;
              const auto& version = fixture->baked_gui ? backend::HOST_GUI_BAKED_COLOR_DXGI_VERSION
                  : fixture->separate_gui ? backend::HOST_GUI_SEPARATE_FP16_DXGI_VERSION : backend::NVIDIA_VFG_PHYSICAL_OUTPUT_VERSION;
              if (FAILED(fixture->physical->SetPrivateData(capability, sizeof(version), &version))) {
                return backend::WindowResult::FAILED;
              }
              *owner = fixture;
              return fixture->physical.CopyTo(output) == S_OK ? backend::WindowResult::READY : backend::WindowResult::FAILED;
            },
            .prepare = +[](void* owner, const backend::WindowFrameDx12* frame,
                           backend::WindowReceiptDx12* receipt) noexcept {
              auto* fixture = static_cast<FrontendFixture*>(owner);
              ++fixture->prepares;
              fixture->pending_base = frame->complete_base;
              fixture->prepared_frame = *frame;
              fixture->interpolation_closed = false;
              *receipt = {.result = frame->enabled ? backend::WindowResult::READY : backend::WindowResult::DISABLED};
              if (frame->ui != nullptr) {
                try {
                  fixture->prepared_clean = fixture->Read(frame->final_color, frame->color_state);
                  receipt->first_read_fence = fixture->gpu.fence.Get();
                  receipt->first_read_value = fixture->gpu.serial;
                  receipt->first_color_read_submitted = true;
                } catch (...) {
                  receipt->result = backend::WindowResult::FAILED;
                }
              }
              return receipt->result;
            },
            .disable = +[](void* owner) noexcept { static_cast<FrontendFixture*>(owner)->pending_base.Reset(); },
            .observe_present = +[](void*, HRESULT) noexcept {},
            .begin_resize = +[](void* owner) noexcept { static_cast<FrontendFixture*>(owner)->pending_base.Reset(); },
            .end_resize = +[](void*, DXGI_COLOR_SPACE_TYPE) noexcept { return backend::WindowResult::READY; },
            .query = +[](void*, backend::WindowStatusDx12* status) noexcept { *status = {}; },
            .destroy = +[](void* owner) noexcept { static_cast<FrontendFixture*>(owner)->physical.Reset(); },
            .present = +[](void* owner, UINT sync, UINT flags, backend::WindowReceiptDx12* receipt) noexcept {
              return static_cast<FrontendFixture*>(owner)->Present(sync, flags, receipt);
            }},
        .callbacks = {
            .prepare = +[](const dxgi::Dx12SourceFrame* source, backend::WindowFrameDx12* frame, void* context) noexcept {
              auto* fixture = static_cast<FrontendFixture*>(context);
              fixture->last_prepared_identity = {source->buffer_generation, source->application_attempt};
              fixture->last_closed_color_value = source->producer_value;
              ComPtr<ID3D12Resource> physical_buffer;
              fixture->closure_is_private = SUCCEEDED(fixture->physical->GetBuffer(
                    fixture->physical->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&physical_buffer)))
                  && source->application_color != physical_buffer.Get() && source->closed_color != physical_buffer.Get()
                  && frame->complete_base == source->closed_color && frame->color_state == D3D12_RESOURCE_STATE_COMMON
                  && frame->producer_fence == source->producer_fence && frame->producer_value == source->producer_value;
              frame->source_epoch = source->buffer_generation;
              frame->source_sequence = source->application_attempt;
              frame->color_version = source->application_attempt;
              frame->enabled = fixture->admit_interpolation;
              return frame->enabled;
            },
            .submitted = +[](const dxgi::Dx12SourceFrame* source, const backend::WindowReceiptDx12* receipt,
                             HRESULT, void* context) noexcept {
              auto* fixture = static_cast<FrontendFixture*>(context);
              fixture->last_submitted_identity = {source->buffer_generation, source->application_attempt};
              fixture->submitted_result = receipt->result;
            }, .context = this}};
    void* owner = nullptr;
    const auto created = (baked_gui || separate_gui ? NexusTemporalCreateFrontendDx12(&info, &owner, &application)
                                    : NexusTemporalCreateNvidiaVfgFrontendDx12(&info, &owner, &application));
    Check(created == backend::WindowResult::READY, "configured DX12 frontend");
  }

  std::vector<uint8_t> Read(ID3D12Resource* resource, D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON) {
    auto transfer = gpu.CreateTextureTransfer(resource);
    gpu.Transition(resource, state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    gpu.RecordTextureReadback(resource, transfer);
    gpu.Transition(resource, D3D12_RESOURCE_STATE_COPY_SOURCE, state);
    gpu.Submit();
    return gpu.ReadTexture(transfer);
  }

  void Upload(ID3D12Resource* resource, const std::vector<uint8_t>& pixels) {
    auto transfer = gpu.CreateTextureTransfer(resource);
    gpu.Transition(resource, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    gpu.UploadTexture(resource, transfer, pixels.data(), pixels.size(), transfer.row_bytes);
    gpu.Transition(resource, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
    gpu.Submit();
  }

  ComPtr<ID3D12Resource> ApplicationBuffer(UINT index) const {
    ComPtr<ID3D12Resource> buffer;
    Check(application->GetBuffer(index, IID_PPV_ARGS(&buffer)) == S_OK, "VFG GetBuffer");
    return buffer;
  }

  backend::ApplicationFrameIdentityDxgi Identity() const {
    backend::ApplicationFrameIdentityDxgi identity;
    UINT size = sizeof(identity);
    Check(application->GetPrivateData(backend::APPLICATION_FRAME_IDENTITY_DXGI, &size, &identity) == S_OK,
          "VFG frontend identity");
    return identity;
  }

  std::vector<uint8_t> CopyToPhysical(ID3D12Resource* source) {
    ComPtr<ID3D12Resource> destination;
    Check(physical->GetBuffer(physical->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&destination)) == S_OK,
          "VFG current physical backbuffer");
    auto transfer = gpu.CreateTextureTransfer(destination.Get());
    gpu.Transition(source, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
    gpu.Transition(destination.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST);
    gpu.list->CopyResource(destination.Get(), source);
    gpu.Transition(source, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
    gpu.Transition(destination.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
    gpu.RecordTextureReadback(destination.Get(), transfer);
    gpu.Transition(destination.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);
    gpu.Submit();
    return gpu.ReadTexture(transfer);
  }

  HRESULT Present(UINT sync, UINT flags, backend::WindowReceiptDx12* receipt) noexcept {
    last_sync = sync;
    last_flags = flags;
    if ((flags & DXGI_PRESENT_TEST) != 0) {
      ++tests;
      return receipt == nullptr ? physical->Present(sync, flags) : E_UNEXPECTED;
    }
    if (receipt == nullptr || pending_base == nullptr) return E_UNEXPECTED;
    try {
      if (prepared_frame.enabled && !interpolation_closed) {
        for (size_t phase = 0; phase < interpolations.size(); ++phase) {
          auto& interpolation = interpolations[phase];
          if (interpolation == nullptr) break;
          if (held_generation->GetCompletedValue() < phase + 1u) {
            ++withheld_phases;
            break;
          }
          submitted_image = CopyToPhysical(interpolation.Get());
          const auto result = physical->Present(0, 0);
          if (result != S_OK) return result;
          ++generated;
        }
      }
      interpolation_closed = true;
      last_submitted_base = pending_base.Get();
      if (std::exchange(busy_base_once, false)) return DXGI_ERROR_WAS_STILL_DRAWING;
      submitted_base = (baked_gui || separate_gui ? Read(pending_base.Get(), D3D12_RESOURCE_STATE_PRESENT)
                                  : CopyToPhysical(pending_base.Get()));
      receipt->first_read_fence = gpu.fence.Get();
      receipt->first_read_value = gpu.serial;
      if (next_base_read_fence != nullptr) {
        // Let the test advance the owner's short-read receipt separately.
        receipt->first_read_fence = next_base_read_fence.Get();
        receipt->first_read_value = 1;
        next_base_read_fence.Reset();
      }
      receipt->first_color_read_submitted = true;
      const auto result = physical->Present(sync, flags);
      if (result != DXGI_ERROR_WAS_STILL_DRAWING) {
        pending_base.Reset();
        interpolations = {};
      }
      if (result == S_OK) ++accepted_bases;
      return result;
    } catch (...) {
      return E_FAIL;
    }
  }
};
}  // namespace temporal_vfg_frontend_test
