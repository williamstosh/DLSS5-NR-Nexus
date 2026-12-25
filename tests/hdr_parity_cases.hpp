/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <DirectXPackedVector.h>

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>

#include "d3d12_test_gpu.hpp"

namespace hdr_parity_cases {

inline void Run(d3d12_test::Gpu* gpu) {
  namespace addon = renodx::addons::dlss5;
  namespace backend = addon::temporal_backend;
  namespace hdr = addon::hdr;
  namespace hdr_output = addon::internal::hdr_output;
  using d3d12_test::Check;
  using DirectX::PackedVector::XMConvertHalfToFloat;
  using Microsoft::WRL::ComPtr;

  Check(!hdr::Requested() && !addon::sr::video::Requested(), "HDR and VSR start disabled");
  hdr::backend = UINT32_MAX;
  Check(!hdr::Requested() && hdr::ReadSettings().backend == hdr::Backend::OFF, "unknown HDR backend fails closed");
  hdr::backend = static_cast<uint32_t>(hdr::Backend::TRUEHDR);
  hdr::peak_nits = 4000;
  Check(hdr::Requested() && hdr::ReadSettings().peak_nits == 2000, "TrueHDR model limits apply at consumption");
  hdr::peak_nits = 1000;
  hdr::paper_white_nits = 203;
  hdr::hud_protection = 0;
  Check(backend::SupportsHdrSource(DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709)
            && !backend::SupportsHdrSource(DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P709),
        "SDR RGB is eligible, YCbCr is not a supported RGB surface");

  auto source = gpu->Texture();
  auto upload = gpu->CreateTextureTransfer(source.Get());
  std::array<uint32_t, 64> white;
  white.fill(0xffffffffu);
  gpu->Transition(source.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
  gpu->UploadTexture(source.Get(), upload, reinterpret_cast<const uint8_t*>(white.data()), sizeof(white), upload.row_bytes);
  gpu->Transition(source.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);

  for (const bool pq : {true, false}) {
    const backend::HdrTargetDx12 target{
        .format = (pq ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_R16G16B16A16_FLOAT),
        .color_space = (pq ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 : DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709)};
    Check(backend::SupportsHdrSource(target.color_space), "native HDR sources must bypass expansion");
    const auto encoding = (pq ? 1u : 2u);
    // No bridge session is installed on the WARP device. This exercises
    // the production unavailable-model path without starting NGX.
    addon::internal::hdr_output::Output output(gpu->device.Get(), addon::sr::Api::DX11, target, encoding);
    ComPtr<ID3D12Resource> color;
    Check(backend::AllocateVideoColor(gpu->device.Get(), {8, 8}, target.format, &color,
                                      D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) == S_OK, "HDR render target");
    backend::VideoFrameDx12 frame{.queue = gpu->queue.Get(), .commands = gpu->list.Get(),
                                  .input = source.Get(), .output = color.Get(), .buffer_generation = 1};
    auto readback = gpu->CreateTextureTransfer(color.Get());
    const auto render = [&](hdr::Backend requested, hdr::State state, uint32_t mode) {
      hdr::backend = static_cast<uint32_t>(requested);
      ++frame.application_attempt;
      backend::HdrEdit edit;
      Check(output.Record(frame, &edit) == S_OK && edit.reset && edit.peak_nits == 1000.f,
            "changing the HDR transform signals an FG discontinuity");
      gpu->Transition(frame.output, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
      gpu->RecordTextureReadback(frame.output, readback);
      gpu->Transition(frame.output, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
      gpu->Submit();
      const auto prior = hdr::Snapshot();
      output.Submitted(gpu->fence.Get(), gpu->serial);
      output.Presented(DXGI_ERROR_WAS_STILL_DRAWING);
      Check(hdr::Snapshot().shader_mode == prior.shader_mode && hdr::Snapshot().accepted == prior.accepted,
            "retry must not publish the new HDR frame");
      output.Presented(S_OK);
      output.Presented(S_OK);
      const auto status = hdr::Snapshot();
      Check(status.state == state && status.shader_mode == mode && status.accepted == 1 && status.output == encoding
                && status.backend == (mode == 7 ? 0u : mode), "only accepted HDR output is reported once");
      return gpu->ReadTexture(readback);
    };
    const auto reference = render(hdr::Backend::OFF, hdr::State::OFF, 0);
    const auto boost = render(hdr::Backend::RENOFX, hdr::State::ACTIVE, 1);
    const auto hans = render(hdr::Backend::HANS, hdr::State::ACTIVE, 2);
    Check(hdr::Snapshot().scratch_bytes > 0, "HAnS performs local analysis");
    const auto code = [&](const auto& bytes) {
      uint16_t first;
      std::memcpy(&first, bytes.data(), sizeof(first));
      return static_cast<uint16_t>(pq ? (first & 1023u) : first);
    };
    if (pq) {
      Check(code(reference) >= 593 && code(reference) <= 595 && code(boost) >= 768 && code(boost) <= 770,
            "203 and 1000 nit PQ white codes");
    } else {
      Check(std::abs(XMConvertHalfToFloat(code(reference)) * 80.f - 203.f) < 1.f
                && std::abs(XMConvertHalfToFloat(code(boost)) * 80.f - 1000.f) < 2.f, "linear scRGB nits");
    }
    Check(code(reference) < code(hans) && code(hans) < code(boost), "HAnS protects broad white areas");
    Check(render(hdr::Backend::TRUEHDR, hdr::State::FALLBACK, 1) == boost,
          "unavailable TrueHDR uses the same RenoFX image");
    auto native = gpu->Texture(8, 8, target.format);
    backend::CopyVideoColor(gpu->list.Get(), color.Get(), native.Get());
    frame.input = native.Get();
    frame.color_space = target.color_space;
    Check(render(hdr::Backend::RENOFX, hdr::State::NATIVE, 7) == boost, "native HDR survives unchanged");
    hdr_output::ObserveUnwrappedGameSource(3, 2, reshade::api::color_space::hdr10_pq,
                                           DXGI_FORMAT_R10G10B10A2_UNORM, 3840, 2160);
    Check(hdr::Snapshot().accepted == 1 && hdr::Snapshot().output == encoding,
          "passive source cannot replace a real conversion owner or receipt");
    output.RetireBuffers();
    std::cout << "NR_RELEASE_PARITY sdr-hdr " << (pq ? "pq" : "scrgb") << " reference=" << code(reference)
              << " boost=" << code(boost) << " hans=" << code(hans) << " fallback=boost native=exact retry=once\n";
  }
  Check(hdr::Snapshot().state == hdr::State::NOT_ATTACHED, "retired output cannot leave stale HDR status");
  hdr::backend = static_cast<uint32_t>(hdr::Backend::TRUEHDR);
  hdr_output::ObserveUnwrappedGameSource(1, 1, reshade::api::color_space::hdr10_pq,
                                         DXGI_FORMAT_R10G10B10A2_UNORM, 3840, 2160);
  auto observed = hdr::Snapshot();
  Check(observed.state == hdr::State::NATIVE && observed.output == 1 && observed.accepted == 0
            && observed.backend == 0 && observed.width == 3840,
        "declared native game PQ is pass-through, never a conversion receipt");
  hdr_output::ObserveUnwrappedGameSource(1, 1, reshade::api::color_space::srgb,
                                         DXGI_FORMAT_R10G10B10A2_UNORM, 3840, 2160);
  Check(hdr::Snapshot().state == hdr::State::NOT_ATTACHED && hdr::Snapshot().output == 0,
        "RGB10 alone does not establish HDR; game SDR remains unconverted");
  hdr_output::ObserveUnwrappedGameSource(2, 3, reshade::api::color_space::scrgb,
                                         DXGI_FORMAT_R16G16B16A16_FLOAT, 1920, 1080);
  hdr_output::ForgetUnwrappedGameSource(1);
  Check(hdr::Snapshot().state == hdr::State::NATIVE && hdr::Snapshot().output == 2,
        "destroying another swapchain preserves the current declared native source");
  hdr_output::ObserveUnwrappedGameSource(2, 4, reshade::api::color_space::hdr10_pq,
                                         DXGI_FORMAT_R8G8B8A8_UNORM, 1920, 1080);
  Check(hdr::Snapshot().state == hdr::State::NOT_ATTACHED && hdr::Snapshot().output == 0,
        "incompatible PQ declaration does not establish an HDR surface");
  hdr_output::ForgetUnwrappedGameSource(2);
  Check(hdr::Snapshot().state == hdr::State::NOT_ATTACHED && hdr::Snapshot().width == 0,
        "destroying the observed native swapchain clears its status");
}

}  // namespace hdr_parity_cases
