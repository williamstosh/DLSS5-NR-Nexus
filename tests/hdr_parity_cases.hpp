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
  using DirectX::PackedVector::XMConvertFloatToHalf;
  using Microsoft::WRL::ComPtr;

  using hdr::Encoding;
  using hdr::OutputPolicy;
  // Same-preimage HDR copies retain the real GUI blend domain; encoding
  // conversions, enhancement, unknown source domain and failed Record do not.
  constexpr auto pq = DXGI_FORMAT_R10G10B10A2_UNORM;
  constexpr auto sc = DXGI_FORMAT_R16G16B16A16_FLOAT;
  constexpr auto pqs = DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
  constexpr auto scs = DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
  constexpr auto sdrs = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
  static_assert(backend::HdrPreservesHostGui(true, 7, pq, pq, pqs, pqs, pqs));
  static_assert(backend::HdrPreservesHostGui(true, 7, sc, sc, scs, scs, scs));
  static_assert(!backend::HdrPreservesHostGui(true, 6, sc, pq, scs, scs, pqs));
  static_assert(!backend::HdrPreservesHostGui(true, 7, pq, pq, pqs, sdrs, pqs));
  static_assert(!backend::HdrPreservesHostGui(true, 1, pq, pq, pqs, pqs, pqs));
  static_assert(!backend::HdrPreservesHostGui(false, 7, pq, pq, pqs, pqs, pqs));

  Check(hdr::SelectOutputEncoding(OutputPolicy::EITHER, true, true) == Encoding::HDR10
      && hdr::SelectOutputEncoding(OutputPolicy::EITHER, false, true) == Encoding::SCRGB
      && hdr::SelectOutputEncoding(OutputPolicy::EITHER, false, false) == Encoding::UNKNOWN
      && hdr::SelectOutputEncoding(OutputPolicy::PQ_REQUIRED, false, true) == Encoding::UNKNOWN
      && hdr::SelectOutputEncoding(OutputPolicy::SCRGB_REQUIRED, true, false) == Encoding::UNKNOWN
      && hdr::SelectOutputEncoding(OutputPolicy::SCRGB_REQUIRED, true, true) == Encoding::SCRGB,
      "negotiate only the real downstream encoding; no legacy player preference");
  Check(hdr_output::NativeEncoding(DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709) == Encoding::UNKNOWN
      && hdr_output::NativeEncoding(DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020) == Encoding::UNKNOWN
      && hdr_output::NativeEncoding(DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709) == Encoding::SCRGB,
      "native HDR requires compatible color-space declaration, not bit depth alone");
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
    const auto negotiated = hdr::SelectOutputEncoding(pq ? hdr::OutputPolicy::PQ_REQUIRED : hdr::OutputPolicy::SCRGB_REQUIRED, true, true);
    Check(static_cast<uint32_t>(negotiated) == encoding && hdr_output::TargetFor(negotiated).format == target.format,
          "consumer contract selects the actual GPU target");
    // No bridge session is installed on the WARP device. This exercises
    // the production unavailable-model path without starting NGX.
    addon::internal::hdr_output::Output output(gpu->device.Get(), addon::sr::Api::DX11, hdr_output::TargetFor(negotiated));
    Check(hdr_output::MayRetryLinear(OutputPolicy::EITHER, &output, backend::WindowResult::HDR_FORMAT_UNSUPPORTED) == pq
        && !hdr_output::MayRetryLinear(OutputPolicy::EITHER, &output, backend::WindowResult::INVALID_INPUT)
        && !hdr_output::MayRetryLinear(OutputPolicy::EITHER, &output, backend::WindowResult::FAILED)
        && !hdr_output::MayRetryLinear(OutputPolicy::PQ_REQUIRED, &output, backend::WindowResult::HDR_FORMAT_UNSUPPORTED),
        "only observed HDR format refusal permits another supported encoding");
    ComPtr<ID3D12Resource> color;
    Check(backend::AllocateVideoColor(gpu->device.Get(), {8, 8}, target.format, &color,
                                      D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) == S_OK, "HDR render target");
    backend::VideoFrameDx12 frame{.queue = gpu->queue.Get(), .commands = gpu->list.Get(),
                                  .input = source.Get(), .output = color.Get(), .buffer_generation = 1};
    auto readback = gpu->CreateTextureTransfer(color.Get());
    const auto render = [&](hdr::Backend requested, hdr::State state, uint32_t mode, bool effect_sdr = false) {
      hdr::backend = static_cast<uint32_t>(requested);
      ++frame.application_attempt;
      backend::HdrEdit edit;
      Check(output.Record(frame, &edit) == S_OK && edit.reset && edit.peak_nits == 1000.f,
            "changing the HDR transform signals an FG discontinuity");
      Check(edit.gui_identity == (mode == 7), "real HDR output reports only exact same-domain GUI identity");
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
      const auto handoff_encoding = mode == 5 ? 1u : mode == 6 ? 2u : encoding;
      const auto handoff_format = hdr_output::TargetFor(static_cast<Encoding>(handoff_encoding)).format;
      Check(status.state == state && status.shader_mode == mode && status.accepted == 1 && status.output == encoding
                && status.backend == (mode > 3 ? 0u : mode) && status.internal_encoding == handoff_encoding
                && status.internal_format == handoff_format && status.output_format == target.format
                && status.input_encoding == (mode <= 3 ? static_cast<uint32_t>(Encoding::SDR) : handoff_encoding)
                && status.input_format == frame.input->GetDesc().Format
                && status.input_color_space == static_cast<uint32_t>(effect_sdr ? DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709 : frame.color_space),
            "only accepted input, HDR output and its actual handoff are reported once");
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
    Check(render(hdr::Backend::RENOFX, (pq ? hdr::State::NATIVE : hdr::State::PRESERVED), 7) == boost, "native HDR survives unchanged");
    // A genuine differently encoded HDR source must retain its linear/PQ
    // handoff, with exactly the required transport conversion at the target.
    const auto other = hdr_output::TargetFor(pq ? Encoding::SCRGB : Encoding::HDR10);
    auto other_texture = gpu->Texture(8, 8, other.format);
    auto other_upload = gpu->CreateTextureTransfer(other_texture.Get());
    gpu->Transition(other_texture.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    if (pq) {
      const uint64_t h = XMConvertFloatToHalf(12.5f);
      std::array<uint64_t, 64> gray;
      gray.fill(h | h << 16 | h << 32 | uint64_t{XMConvertFloatToHalf(1.f)} << 48);
      gpu->UploadTexture(other_texture.Get(), other_upload, reinterpret_cast<const uint8_t*>(gray.data()), sizeof(gray), other_upload.row_bytes);
    } else {
      const uint32_t q = 769u;
      std::array<uint32_t, 64> gray;
      gray.fill(q | q << 10 | q << 20 | 3u << 30);
      gpu->UploadTexture(other_texture.Get(), other_upload, reinterpret_cast<const uint8_t*>(gray.data()), sizeof(gray), other_upload.row_bytes);
    }
    gpu->Transition(other_texture.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
    frame.input = other_texture.Get();
    frame.color_space = other.color_space;
    const auto transported = render(hdr::Backend::HANS, (pq ? hdr::State::PRESERVED : hdr::State::NATIVE), pq ? 6u : 5u);
    if (pq) {
      Check(code(transported) >= 768 && code(transported) <= 770, "linear HDR handoff is encoded to PQ without tone expansion");
      hdr::backend = static_cast<uint32_t>(hdr::Backend::OFF);
      const auto observers = hdr::external::attached_outputs.load();
      const auto transport = [&](DXGI_FORMAT format, DXGI_COLOR_SPACE_TYPE space, bool reserve) {
        return hdr_output::MakeOutput(gpu->queue.Get(), addon::sr::Api::DX11, HWND_MESSAGE, format, space,
                                      OutputPolicy::PQ_REQUIRED, nullptr, false, reserve);
      };
      Check(!transport(target.format, pqs, false) && !transport(DXGI_FORMAT_R8G8B8A8_UNORM, sdrs, false)
                && !transport(sc, sdrs, false),
            "matching PQ, SDR and an unconfirmed float source do not start FG conversion");
      auto dormant = transport(DXGI_FORMAT_R8G8B8A8_UNORM, sdrs, true);
      Check(dormant && hdr::external::attached_outputs.load() == observers,
            "standby FP16 conversion does not observe effects on a directly compatible surface");
      auto active = transport(sc, scs, false);
      Check(active && active->Target().format == target.format && active->Target().color_space == pqs
                && hdr::external::attached_outputs.load() == observers + 1,
            "the private FG target can negotiate PQ with SDR enhancement switched off");
      backend::HdrEdit edit;
      Check(active->Record(frame, &edit) == S_OK && edit.reset && !edit.gui_identity,
            "a real FP16 source records the required FG transport");
      gpu->Transition(frame.output, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
      gpu->RecordTextureReadback(frame.output, readback);
      gpu->Transition(frame.output, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
      gpu->Submit();
      active->Submitted(gpu->fence.Get(), gpu->serial);
      active->Presented(S_OK);
      const auto receipt = hdr::Snapshot();
      Check(gpu->ReadTexture(readback) == transported && receipt.backend == 0 && receipt.shader_mode == 6
                && receipt.input_format == static_cast<uint32_t>(sc)
                && receipt.output_format == static_cast<uint32_t>(target.format) && receipt.accepted == 1,
            "FP16 highlights survive the actual FG writer without an SDR conversion or model invocation");
      active->RetireBuffers();
      Check(hdr::external::attached_outputs.load() == observers, "the transport releases its effect observations");
    } else {
      Check(std::abs(XMConvertHalfToFloat(code(transported)) * 80.f - 1000.f) < 10.f, "PQ HDR handoff is decoded to FP16 without tone expansion");
    }
    // FP16 can carry normalized SDR rather than absolute scRGB. A completed
    // effect receipt identifies the real transfer independently of the carrier.
    auto upgraded = gpu->Texture(8, 8, DXGI_FORMAT_R16G16B16A16_FLOAT);
    auto upgraded_upload = gpu->CreateTextureTransfer(upgraded.Get());
    const uint64_t m = XMConvertFloatToHalf(.5f);
    std::array<uint64_t, 64> midgray;
    midgray.fill(m | m << 16 | m << 32 | uint64_t{XMConvertFloatToHalf(1.f)} << 48);
    gpu->Transition(upgraded.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    gpu->UploadTexture(upgraded.Get(), upgraded_upload, reinterpret_cast<const uint8_t*>(midgray.data()), sizeof(midgray), upgraded_upload.row_bytes);
    gpu->Transition(upgraded.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
    frame.input = upgraded.Get();
    frame.application_color = upgraded.Get();
    frame.color_space = DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
    namespace ext = addon::hdr::external;
    const auto receipt = [&](ext::Encoding encoding) {
      ext::observations.frames.emplace(reinterpret_cast<reshade::api::effect_runtime*>(&frame),
          ext::Receipt{.source = {nullptr, reinterpret_cast<uint64_t>(frame.application_color)}, .encoding = encoding, .complete = true});
    };
    const auto absolute_nits = [&](const auto& image) {
      const auto sample = code(image);
      if (!pq) return XMConvertHalfToFloat(sample) * 80.f;
      const auto k = std::pow(sample / 1023.f, 1.f / 78.84375f);
      return 10000.f * std::pow((std::max)(k - .8359375f, 0.f) / (18.8515625f - 18.6875f * k), 1.f / .1593017578125f);
    };
    const ext::Encoding transfers[]{ext::Encoding::SDR, ext::Encoding::LINEAR_SDR, ext::Encoding::GAMMA22, ext::Encoding::BT1886};
    const float expected[]{203.f * .21404114f, 101.5f, 203.f * std::pow(.5f, 2.2f), 203.f * std::pow(.5f, 2.4f)};
    for (uint32_t i = 0; i < std::size(transfers); ++i) {
      receipt(transfers[i]);
      const auto image = render(hdr::Backend::OFF, hdr::State::OFF, 0, true);
      Check(std::abs(absolute_nits(image) - expected[i]) < 1.2f && hdr::Snapshot().input_sdr_transfer == i + 1,
            "explicit final FP16 SDR transfer maps its own half code to the correct paper white");
    }
    hdr::PassDx12 canonical;
    ComPtr<ID3D12Resource> model_texture;
    Check(backend::AllocateVideoColor(gpu->device.Get(), {8, 8}, DXGI_FORMAT_R10G10B10A2_UNORM, &model_texture,
                                      D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) == S_OK, "TrueHDR canonical SDR target");
    auto model_frame = frame;
    model_frame.output = model_texture.Get();
    auto model_readback = gpu->CreateTextureTransfer(model_texture.Get());
    Check(canonical.Record(model_frame, {.mode = 8, .output = 1, .flags = 1}) == S_OK,
          "TrueHDR normalizes FP16 relative SDR into a real encoded RGB10 resource");
    gpu->Transition(model_texture.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
    gpu->RecordTextureReadback(model_texture.Get(), model_readback);
    gpu->Transition(model_texture.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
    gpu->Submit();
    const auto model_bytes = gpu->ReadTexture(model_readback);
    uint32_t model_sample = 0;
    std::memcpy(&model_sample, model_bytes.data(), sizeof(model_sample));
    Check((model_sample & 1023u) >= 751 && (model_sample & 1023u) <= 753,
          "0.5 linear SDR encodes to sRGB 752/1023, not PQ or linear code 512");
    receipt(ext::Encoding::LINEAR_SDR);
    const auto hans_float = render(hdr::Backend::HANS, hdr::State::ACTIVE, 2, true);
    receipt(ext::Encoding::LINEAR_SDR);
    const auto truehdr_float = render(hdr::Backend::TRUEHDR, hdr::State::FALLBACK, 1, true);
    Check(absolute_nits(hans_float) > 101.5f && absolute_nits(truehdr_float) > 101.5f,
          "known linear SDR reaches HAnS; unavailable TrueHDR SDK on WARP uses a transfer-correct fallback");
    frame.application_color = nullptr;
    hdr_output::ObserveUnwrappedGameSource(3, 2, reshade::api::color_space::hdr10_pq,
                                           DXGI_FORMAT_R10G10B10A2_UNORM, 3840, 2160);
    Check(hdr::Snapshot().accepted == 1 && hdr::Snapshot().output == encoding,
          "passive source cannot replace a real conversion owner or receipt");
    frame.input = source.Get();
    frame.color_space = DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
    backend::HdrEdit rejected;
    Check(output.Record(frame, &rejected) == DXGI_ERROR_UNSUPPORTED && hdr::Snapshot().accepted == 0
        && hdr::Snapshot().internal_encoding == 0 && hdr::Snapshot().input_encoding == 0
        && hdr::Snapshot().input_format == source->GetDesc().Format
        && hdr::Snapshot().input_color_space == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709,
        "unconfirmed scRGB on SDR bytes reports the real format and declared space, not HDR");
    output.RetireBuffers();
    Check(hdr::Snapshot().input_format == 0 && hdr::Snapshot().input_encoding == 0
        && hdr::Snapshot().input_color_space == UINT32_MAX && hdr::Snapshot().internal_format == 0,
        "retiring the buffer clears diagnostics without leaving a stale accepted image");
    std::cout << "NR_RELEASE_PARITY sdr-hdr " << (pq ? "pq" : "scrgb") << " reference=" << code(reference)
              << " boost=" << code(boost) << " hans=" << code(hans) << " fallback=boost native=exact retry=once\n";
  }
  Check(hdr::Snapshot().state == hdr::State::NOT_ATTACHED, "retired output cannot leave stale HDR status");
  hdr::backend = static_cast<uint32_t>(hdr::Backend::TRUEHDR);
  hdr_output::ObserveUnwrappedGameSource(1, 1, reshade::api::color_space::hdr10_pq,
                                         DXGI_FORMAT_R10G10B10A2_UNORM, 3840, 2160);
  auto observed = hdr::Snapshot();
  Check(observed.state == hdr::State::NATIVE && observed.output == 1 && observed.accepted == 0
            && observed.backend == 0 && observed.width == 3840 && observed.input_encoding == 1
            && observed.input_format == DXGI_FORMAT_R10G10B10A2_UNORM && observed.input_color_space == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
            && observed.internal_encoding == 0 && observed.output_format == DXGI_FORMAT_R10G10B10A2_UNORM,
        "declared native game PQ is pass-through, never a conversion receipt");
  hdr_output::ObserveUnwrappedGameSource(1, 1, reshade::api::color_space::srgb,
                                         DXGI_FORMAT_R10G10B10A2_UNORM, 3840, 2160);
  Check(hdr::Snapshot().state == hdr::State::NOT_ATTACHED && hdr::Snapshot().output == 0
      && hdr::Snapshot().input_encoding == 3 && hdr::Snapshot().input_format == DXGI_FORMAT_R10G10B10A2_UNORM,
        "RGB10 alone does not establish HDR; game SDR remains unconverted");
  hdr_output::ObserveUnwrappedGameSource(1, 1, reshade::api::color_space::srgb,
                                         DXGI_FORMAT_R8G8B8A8_TYPELESS, 3840, 2160);
  Check(hdr::Snapshot().input_encoding == 3 && hdr::Snapshot().input_format == DXGI_FORMAT_R8G8B8A8_TYPELESS
      && hdr::Snapshot().input_color_space == DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709 && hdr::Snapshot().output == 0,
        "actual SDR typeless resource is not renamed to a guessed typed format");
  hdr_output::ObserveUnwrappedGameSource(2, 3, reshade::api::color_space::scrgb,
                                         DXGI_FORMAT_R16G16B16A16_FLOAT, 1920, 1080);
  hdr_output::ForgetUnwrappedGameSource(1);
  Check(hdr::Snapshot().state == hdr::State::PRESERVED && hdr::Snapshot().output == 2
      && hdr::Snapshot().input_encoding == 2 && hdr::Snapshot().input_format == DXGI_FORMAT_R16G16B16A16_FLOAT
      && hdr::Snapshot().internal_encoding == 0,
        "destroying another swapchain preserves the current declared native source");
  hdr_output::ObserveUnwrappedGameSource(2, 4, reshade::api::color_space::hdr10_pq,
                                         DXGI_FORMAT_R8G8B8A8_UNORM, 1920, 1080);
  Check(hdr::Snapshot().state == hdr::State::NOT_ATTACHED && hdr::Snapshot().output == 0
      && hdr::Snapshot().input_encoding == 0 && hdr::Snapshot().input_format == DXGI_FORMAT_R8G8B8A8_UNORM
      && hdr::Snapshot().input_color_space == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020,
        "incompatible PQ declaration does not establish an HDR surface");
  hdr_output::ForgetUnwrappedGameSource(2);
  Check(hdr::Snapshot().state == hdr::State::NOT_ATTACHED && hdr::Snapshot().width == 0
      && hdr::Snapshot().input_format == 0 && hdr::Snapshot().input_color_space == UINT32_MAX,
        "destroying the observed native swapchain clears its status");
  hdr_output::Declined(hdr::State::NO_HDR_DISPLAY, "windows_hdr_inactive");
  hdr_output::ObserveUnwrappedGameSource(4, 1, reshade::api::color_space::srgb,
                                         DXGI_FORMAT_R8G8B8A8_UNORM, 3840, 2160);
  Check(hdr::Snapshot().state == hdr::State::NO_HDR_DISPLAY && hdr::Snapshot().input_encoding == 3
      && hdr::Snapshot().output == 0, "observed SDR enriches diagnostics without erasing startup refusal");
  hdr_output::ForgetUnwrappedGameSource(4);
}

}  // namespace hdr_parity_cases
