/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <reshade.hpp>

#include <array>
#include <cstdio>
#include <memory>
#include <utility>

#include "depth_convert_dx11.hpp"
#include "depth_sm4.hpp"
#include "depth_source_dx11.hpp"
#include "launcher.hpp"
#include "scene_legacy_motion.hpp"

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
  legacy::MotionCopy11 motion_copy_;
  depth11::PlaneGeneration generation_;
  std::array<Plane, SLOT_COUNT> planes_, motion_, coverage_;
  bool normalized_ = false;
  DXGI_FORMAT format_ = DXGI_FORMAT_UNKNOWN;
  HRESULT previous_ = S_OK;
  ULONGLONG idle_since_ = 0;
  bool before_clear_ = false;

  static HRESULT Share(const Channel& channel, Plane& plane, HANDLE handle) noexcept {
    OwnedHandle local(handle);
    const auto hr = channel.ShareDepth(local.get(), &plane.recipient);
    if (FAILED(hr)) plane.texture.Reset();
    return hr;
  }

  // The private decoder has already written motion. Its export needs no UAV
  // format support, conversion shader, or separate completion signal.
  static HRESULT AllocateMotion(const Channel& channel, Plane& plane, ID3D11Device* device, DXGI_FORMAT format) noexcept {
    const auto& route = channel.session->route;
    const D3D11_TEXTURE2D_DESC desc{.Width = route.width, .Height = route.height, .MipLevels = 1, .ArraySize = 1,
        .Format = format, .SampleDesc = {1, 0}, .Usage = D3D11_USAGE_DEFAULT,
        .BindFlags = D3D11_BIND_SHADER_RESOURCE, .MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED};
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    Microsoft::WRL::ComPtr<IDXGIResource1> resource;
    HANDLE handle = nullptr;
    HRESULT hr = device->CreateTexture2D(&desc, nullptr, &texture);
    if (FAILED(hr) || FAILED(hr = texture.As(&resource))
        || FAILED(hr = resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE,
                                                   nullptr, &handle))) return hr;
    plane.texture = std::move(texture);
    return Share(channel, plane, handle);
  }

  HRESULT Allocate(const Channel& channel, Plane& plane, ID3D11Device* device, UINT mode) noexcept {
    const auto& route = channel.session->route;
    HANDLE handle = nullptr;
    auto create = [&](DXGI_FORMAT format) {
      if (route.api != Api::D3D11) {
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
    if (FAILED(hr = Share(channel, plane, handle))) return hr;
    format_ = format;
    return S_OK;
  }

  void UpgradeDepth() noexcept {
    if (format_ == DXGI_FORMAT_R32_FLOAT) return;
    // Old NT duplicates remain valid in the child through the last read.
    convert_.Reset();
    sm4_.Reset();
    planes_ = {};
    format_ = DXGI_FORMAT_R32_FLOAT;
  }

  void UpdateGeneration(const depth11::Candidate& source, bool normalized) noexcept {
    // Scene identities and legacy DSV generations can have the same number.
    // Preserve the plane epoch while forcing a new key on a source switch.
    if (normalized_ != normalized) generation_.resource = 0;
    normalized_ = normalized;
    generation_.Update(source);
  }

  static bool Fits(const Channel& channel, uint32_t index, ID3D11Device* device, ID3D11DeviceContext* context,
                   ID3D11Texture2D* source, DXGI_FORMAT format) noexcept {
    if (!channel.session || index >= SLOT_COUNT || !device || !context || !source
        || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return false;
    const auto& route = channel.session->route;
    D3D11_TEXTURE2D_DESC desc{};
    source->GetDesc(&desc);
    if (desc.Format != format || !desc.Width || !desc.Height || desc.Width > route.width || desc.Height > route.height
        || desc.ArraySize != 1 || desc.MipLevels != 1 || desc.SampleDesc.Count != 1 || desc.SampleDesc.Quality) return false;
    const auto same_device = [device](ID3D11DeviceChild* child) {
      Microsoft::WRL::ComPtr<ID3D11Device> parent;
      child->GetDevice(&parent);
      return parent.Get() == device || renodx::utils::directx::SameNativeObject(device, parent.Get());
    };
    return same_device(source) && same_device(context);
  }

 public:
  // Submit11 reserves the color slot and clears predication before recording.
  // Each copy writes only the active extent at (0,0). The consumer maps that
  // extent independently of the allocation; pixels outside it are undefined.
  uint64_t RecordMotion(const Channel& channel, uint32_t index, ID3D11Device* device, ID3D11DeviceContext* context,
                        ID3D11Texture2D* motion, ID3D11Texture2D* coverage = nullptr, uint64_t* published = nullptr) noexcept {
    const auto copy = [&](Plane& plane, ID3D11Texture2D* source, DXGI_FORMAT format) -> uint64_t {
      if (!plane.texture && FAILED(AllocateMotion(channel, plane, device, format))) return 0;
      context->CopySubresourceRegion(plane.texture.Get(), 0, 0, 0, 0, source, 0, nullptr);
      return plane.recipient;
    };
    if (published) *published = 0;
    if (!Fits(channel, index, device, context, motion, DXGI_FORMAT_R16G16_FLOAT)) return 0;
    const auto result = copy(motion_[index], motion, DXGI_FORMAT_R16G16_FLOAT);
    if (result && published && Fits(channel, index, device, context, coverage, DXGI_FORMAT_R8_UINT)) {
      D3D11_TEXTURE2D_DESC uv{}, mask{};
      motion->GetDesc(&uv);
      coverage->GetDesc(&mask);
      if (uv.Width == mask.Width && uv.Height == mask.Height) {
        *published = copy(coverage_[index], coverage, DXGI_FORMAT_R8_UINT);
      }
    }
    return result;
  }

  DepthFrame RecordNormalized(const Channel& channel, uint32_t index, ID3D11Device* device, ID3D11DeviceContext* context,
                              ID3D11Texture2D* depth, uint64_t source_generation,
                              DXGI_FORMAT format = DXGI_FORMAT_R32_FLOAT) noexcept {
    if (!source_generation || !Fits(channel, index, device, context, depth, format)) return {};
    if (format == DXGI_FORMAT_R32_FLOAT) UpgradeDepth();
    auto& plane = planes_[index];
    if (!plane.texture && FAILED(Allocate(channel, plane, device, format == DXGI_FORMAT_R32_FLOAT ? 2 : 1))) return {};
    if (format_ == format) {
      context->CopySubresourceRegion(plane.texture.Get(), 0, 0, 0, 0, depth, 0, nullptr);
    } else {
      // A full-precision plane may already have replaced a half-precision
      // one while a D3D9Ex color ticket was in flight. D is already reverse Z.
      if (FAILED(sm4_.Record(context, depth, true, plane.texture.Get()))) return {};
    }
    UpdateGeneration({.generation = source_generation}, true);
    return {.texture = plane.recipient, .resource_generation = generation_.epoch, .format = format_, .reversed = 1};
  }

  HRESULT CheckDx10Samples(ID3D11Device* device, UINT samples) noexcept {
    return sm4_.CheckSamples(device, samples);
  }

  static Microsoft::WRL::ComPtr<ID3D11Texture2D> Capture(reshade::api::command_list* list, ID3D11Texture2D* depth,
                                                        ID3D11Texture2D* reusable) noexcept {
    if (!list) return {};
    auto* immediate = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(list->get_native()));
    return DepthConvert11::SnapshotBeforeClear(immediate, depth, reusable);
  }

  static bool Acquire(std::shared_ptr<DepthSend11>& writer) noexcept {
    if (writer) return true;
    try {
      writer = std::make_shared<DepthSend11>();
      return true;
    } catch (const std::bad_alloc&) {
      return false;
    }
  }

  static bool ConvertMotion(std::shared_ptr<DepthSend11>& writer, ID3D11DeviceContext* context,
                            ID3D11Texture2D* texture, const legacy::Image& image, ID3D11Texture2D* target) noexcept {
    return Acquire(writer) && writer->motion_copy_.Record(context, texture, image, target);
  }

  // The source capture already owns the selected subresource and the
  // color relay's completion point. Render the active D into this slot.
  static DepthFrame RecordLegacy(std::shared_ptr<DepthSend11>& writer, const Channel& channel, uint32_t index,
                                 ID3D11Device* device, ID3D11DeviceContext* context, const legacy::Relay11& relay,
                                 DepthDemand demand) noexcept {
    if (!Acquire(writer)) return {};
    const auto& image = relay.fields.depth;
    if (relay.normalized_depth) {
      if (demand == DepthDemand::FLOAT32) writer->UpgradeDepth();
      auto frame = writer->RecordNormalized(channel, index, device, context, relay.depth, image.key, image.format);
      frame.reversed = image.reversed;
      return frame;
    }
    const depth11::Candidate source{
        .texture = relay.depth, .generation = image.key, .reversed = image.reversed};
    return writer->Record(channel, index, device, context, source, demand == DepthDemand::FLOAT32 ? 2 : 1, demand, image);
  }

  // Drop the private snapshot on sustained inactivity. Keep the slot
  // exports until session retirement so toggling SR cannot leak handles.
  void Idle() noexcept {
    if (idle_since_ == UINT64_MAX) return;
    const auto now = GetTickCount64();
    if (!idle_since_) idle_since_ = now;
    if (now - idle_since_ >= 1000) {
      convert_.Reset();
      sm4_.Reset();
      motion_copy_.Reset();
      idle_since_ = UINT64_MAX;
    }
  }

  DepthFrame Record(const Channel& channel, uint32_t index, ID3D11Device* device, ID3D11DeviceContext* context,
                    const depth11::Candidate& source, UINT mode, DepthDemand demand,
                    const legacy::Image& region = {}) noexcept {
    if (!source || !source.generation || index >= SLOT_COUNT) return {};
    const auto api = channel.session->route.api;
    const bool isolated = api != Api::D3D11;
    if (isolated && source.snapshot) return {};
    idle_since_ = 0;
    if (demand == DepthDemand::FLOAT32) UpgradeDepth();
    auto& plane = planes_[index];
    const bool first = !plane.texture;
    HRESULT hr = first ? Allocate(channel, plane, device, mode) : S_OK;
    if (SUCCEEDED(hr)) {
      hr = isolated
          ? sm4_.Record(context, source.texture.Get(), source.reversed, plane.texture.Get(), false,
                        source.min_depth, source.max_depth, region)
          : convert_.Record(context, source.texture.Get(), source.reversed, plane.texture.Get(),
                            source.snapshot, source.min_depth, source.max_depth);
    }
    const auto previous_generation = generation_.epoch;
    if (SUCCEEDED(hr)) UpdateGeneration(source, false);
    if (hr != previous_ || ((first || before_clear_ != source.snapshot || previous_generation != generation_.epoch) && SUCCEEDED(hr))) {
      char text[320]{};
      std::snprintf(text, sizeof(text),
                    "NR-BRIDGE SourceDepth%s=%u generation=%llu slot=%u format=%u record_hr=%08lx"
                    " point=%s min_z=%.6g max_z=%.6g source_generation=%llu plane_generation=%llu",
                    api == Api::D3D10 ? "DX10" : api == Api::D3D9 ? "DX9" : api == Api::OPENGL ? "GL" : "DX11", mode, channel.session->route.generation, index, static_cast<UINT>(format_), hr,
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
