/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <reshade.hpp>

#include <array>
#include <cstdio>
#include <memory>

#include "depth_convert_dx11.hpp"
#include "depth_sm4.hpp"
#include "depth_source_dx11.hpp"
#include "launcher.hpp"

namespace renodx::addons::dlss5::bridge {

// Shares the color mailbox's ownership, generation and ready fence. This
// state lives only as long as the corresponding Producer session.
class DepthSend11 {
  struct Plane {
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    uint64_t recipient = 0;
  };

  DepthConvert11 convert_;
  DepthSm4 sm4_;
  depth11::PlaneGeneration generation_;
  std::array<Plane, SLOT_COUNT> planes_;
  DXGI_FORMAT format_ = DXGI_FORMAT_UNKNOWN;
  HRESULT previous_ = S_OK;
  ULONGLONG idle_since_ = 0;
  bool before_clear_ = false;

  HRESULT Allocate(const Channel& channel, Plane& plane, ID3D11Device* device, UINT mode) noexcept {
    const auto& route = channel.session->route;
    HANDLE handle = nullptr;
    auto create = [&](DXGI_FORMAT format) {
      if (route.api == Api::D3D10) {
        return DepthSm4::CreateOutput(device, route.width, route.height, format, &plane.texture, &handle);
      }
      return DepthConvert11::CreateOutput(device, route.width, route.height, format, &plane.texture, &handle);
    };
    auto format = format_ != DXGI_FORMAT_UNKNOWN ? format_ : mode == 2 ? DXGI_FORMAT_R32_FLOAT : DXGI_FORMAT_R16_FLOAT;
    HRESULT hr = create(format);
    if (format_ == DXGI_FORMAT_UNKNOWN && format == DXGI_FORMAT_R16_FLOAT
        && (hr == DXGI_ERROR_UNSUPPORTED || hr == E_INVALIDARG)) {
      format = DXGI_FORMAT_R32_FLOAT;
      hr = create(format);
    }
    if (FAILED(hr)) return hr;
    OwnedHandle local(handle);
    hr = channel.ShareDepth(local.get(), &plane.recipient);
    if (FAILED(hr)) {
      plane.texture.Reset();
      return hr;
    }
    format_ = format;
    return S_OK;
  }

 public:
  HRESULT CheckDx10Samples(ID3D11Device* device, UINT samples) noexcept {
    return sm4_.CheckSamples(device, samples);
  }

  static Microsoft::WRL::ComPtr<ID3D11Texture2D> Capture(reshade::api::command_list* list, ID3D11Texture2D* depth,
                                                        ID3D11Texture2D* reusable) noexcept {
    if (!list) return {};
    auto* immediate = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(list->get_native()));
    return DepthConvert11::SnapshotBeforeClear(immediate, depth, reusable);
  }

  // Drop the private snapshot on sustained inactivity. Keep the three
  // exports until session retirement so toggling SR cannot leak handles.
  void Idle() noexcept {
    if (idle_since_ == UINT64_MAX) return;
    const auto now = GetTickCount64();
    if (!idle_since_) idle_since_ = now;
    if (now - idle_since_ >= 1000) {
      convert_.Reset();
      sm4_.Reset();
      idle_since_ = UINT64_MAX;
    }
  }

  DepthFrame Record(const Channel& channel, uint32_t index, ID3D11Device* device, ID3D11DeviceContext* context,
                    const depth11::Candidate& source, UINT mode, DepthDemand demand) noexcept {
    if (!source || !source.generation || index >= SLOT_COUNT) return {};
    const bool from_dx10 = channel.session->route.api == Api::D3D10;
    if (from_dx10 && source.snapshot) return {};
    idle_since_ = 0;
    if (demand == DepthDemand::FLOAT32 && format_ != DXGI_FORMAT_R32_FLOAT) {
      // The reader can request one precision upgrade per session. Old NT
      // duplicates remain valid in the child through its last in-flight read.
      convert_.Reset();
      sm4_.Reset();
      planes_ = {};
      format_ = DXGI_FORMAT_R32_FLOAT;
    }
    auto& plane = planes_[index];
    const bool first = !plane.texture;
    HRESULT hr = first ? Allocate(channel, plane, device, mode) : S_OK;
    if (SUCCEEDED(hr)) {
      hr = from_dx10
          ? sm4_.Record(context, source.texture.Get(), source.reversed, plane.texture.Get())
          : convert_.Record(context, source.texture.Get(), source.reversed, plane.texture.Get(),
                            source.snapshot, source.min_depth, source.max_depth);
    }
    const auto previous_generation = generation_.epoch;
    if (SUCCEEDED(hr)) generation_.Update(source);
    if (hr != previous_ || ((first || before_clear_ != source.snapshot || previous_generation != generation_.epoch) && SUCCEEDED(hr))) {
      char text[320]{};
      std::snprintf(text, sizeof(text),
                    "NR-BRIDGE SourceDepth%s=%u generation=%llu slot=%u format=%u record_hr=%08lx"
                    " point=%s min_z=%.6g max_z=%.6g source_generation=%llu plane_generation=%llu",
                    from_dx10 ? "DX10" : "DX11", mode, channel.session->route.generation, index, static_cast<UINT>(format_), hr,
                    source.snapshot ? "before_clear" : "at_present", source.min_depth, source.max_depth,
                    source.generation, generation_.epoch);
      reshade::log::message(FAILED(hr) ? reshade::log::level::warning : reshade::log::level::info, text);
    }
    previous_ = hr;
    if (FAILED(hr)) return {};
    before_clear_ = source.snapshot;
    return {.texture = plane.recipient, .resource_generation = generation_.epoch,
            .format = format_, .reversed = source.reversed, .before_clear = source.snapshot};
  }
};

}  // namespace renodx::addons::dlss5::bridge
