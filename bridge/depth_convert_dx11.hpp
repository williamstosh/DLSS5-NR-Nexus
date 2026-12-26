/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <windows.h>
#include <d3d11_4.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <array>
#include <cmath>
#include <utility>

#include <embed/bridge_depth.h>
#include <embed/bridge_sr_depth.h>
#include <embed/bridge_sr_range.h>
#include <utils/directx.hpp>

#include "capture.hpp"

namespace renodx::addons::dlss5::bridge {

// One instance per source session. The producer reserves the output slot and
// signals its existing color fence after Record, on the same immediate context.
class DepthConvert11 {
  template <typename T>
  using ComPtr = Microsoft::WRL::ComPtr<T>;
  static constexpr UINT OUTPUT_BIND = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
  static constexpr UINT OUTPUT_MISC = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED;
  static constexpr UINT PROTECTED_FLAGS = D3D11_RESOURCE_MISC_RESTRICTED_CONTENT | D3D11_RESOURCE_MISC_HW_PROTECTED
      | D3D11_RESOURCE_MISC_RESTRICT_SHARED_RESOURCE | D3D11_RESOURCE_MISC_RESTRICT_SHARED_RESOURCE_DRIVER;
  static constexpr UINT SNAPSHOT_BIND = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_DEPTH_STENCIL;

  static bool Copyable(const D3D11_TEXTURE2D_DESC& source) noexcept {
    return (source.BindFlags & D3D11_BIND_DEPTH_STENCIL) && source.Usage == D3D11_USAGE_DEFAULT
        && source.SampleDesc.Count == 1 && !source.SampleDesc.Quality && source.MipLevels == 1 && source.ArraySize == 1
        && !(source.MiscFlags & PROTECTED_FLAGS);
  }

  static bool SameDevice(ID3D11Device* device, ID3D11Device* other) noexcept {
    return device && other && (device == other || renodx::utils::directx::SameNativeObject(device, other));
  }

  static bool OutputFormat(DXGI_FORMAT format) noexcept {
    return format == DXGI_FORMAT_R16_FLOAT || format == DXGI_FORMAT_R32_FLOAT;
  }

 public:
  // On success the caller owns the texture reference and the NT handle.
  static HRESULT CreateOutput(ID3D11Device* device, UINT width, UINT height, DXGI_FORMAT format,
                              ID3D11Texture2D** texture, HANDLE* handle) noexcept {
    if (texture) *texture = nullptr;
    if (handle) *handle = nullptr;
    if (!device || !texture || !handle) return E_POINTER;
    if (!width || !height || width > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION
        || height > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION || !OutputFormat(format)) return E_INVALIDARG;
    if (device->GetFeatureLevel() < D3D_FEATURE_LEVEL_11_0) return DXGI_ERROR_UNSUPPORTED;
    D3D11_FEATURE_DATA_FORMAT_SUPPORT2 support{format};
    if (SUCCEEDED(device->CheckFeatureSupport(D3D11_FEATURE_FORMAT_SUPPORT2, &support, sizeof(support)))
        && !(support.OutFormatSupport2 & D3D11_FORMAT_SUPPORT2_UAV_TYPED_STORE)) return DXGI_ERROR_UNSUPPORTED;

    const D3D11_TEXTURE2D_DESC desc{
        .Width = width, .Height = height, .MipLevels = 1, .ArraySize = 1, .Format = format,
        .SampleDesc = {1, 0}, .Usage = D3D11_USAGE_DEFAULT, .BindFlags = OUTPUT_BIND, .MiscFlags = OUTPUT_MISC};
    ComPtr<ID3D11Texture2D> created;
    ComPtr<IDXGIResource1> resource;
    HRESULT hr = device->CreateTexture2D(&desc, nullptr, &created);
    if (FAILED(hr) || FAILED(hr = created.As(&resource))) return hr;
    hr = resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, handle);
    if (FAILED(hr)) return hr;
    *texture = created.Detach();
    return S_OK;
  }

  void Reset() noexcept { *this = {}; }

  // Called from the immediate context's pre-clear event. This is the same
  // private copy normally made at Present, moved before contents are lost.
  static ComPtr<ID3D11Texture2D> SnapshotBeforeClear(ID3D11DeviceContext* immediate, ID3D11Texture2D* depth,
                                                   ID3D11Texture2D* reusable) noexcept {
    if (!immediate || !depth || immediate->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return {};
    D3D11_TEXTURE2D_DESC desc{};
    depth->GetDesc(&desc);
    if (!Copyable(desc) || desc.Format != DXGI_FORMAT_R24G8_TYPELESS) return {};
    ComPtr<ID3D11Device> device, parent;
    immediate->GetDevice(&device);
    depth->GetDevice(&parent);
    if (!SameDevice(device.Get(), parent.Get())) return {};
    ComPtr<ID3D11Texture2D> snapshot;
    if (reusable) {
      D3D11_TEXTURE2D_DESC prior{};
      reusable->GetDesc(&prior);
      ComPtr<ID3D11Device> other;
      reusable->GetDevice(&other);
      if (depth == reusable || !Copyable(prior) || prior.Width != desc.Width || prior.Height != desc.Height
          || prior.Format != desc.Format || prior.MiscFlags || prior.BindFlags != SNAPSHOT_BIND
          || !SameDevice(device.Get(), other.Get())) return {};
      snapshot = reusable;
    } else {
      desc.BindFlags = SNAPSHOT_BIND;
      desc.MiscFlags = 0;
      desc.CPUAccessFlags = 0;
      if (FAILED(device->CreateTexture2D(&desc, nullptr, &snapshot))) return {};
    }
    ComPtr<ID3D11Predicate> predicate;
    BOOL expected = FALSE;
    immediate->GetPredication(&predicate, &expected);
    if (predicate) immediate->SetPredication(nullptr, FALSE);
    immediate->CopySubresourceRegion(snapshot.Get(), 0, 0, 0, 0, depth, 0, nullptr);
    if (predicate) immediate->SetPredication(predicate.Get(), expected);
    return snapshot;
  }

  // The source is borrowed only while recording. Only the private snapshot
  // and views of the producer's own slots survive the call.
  HRESULT Record(ID3D11DeviceContext* immediate, ID3D11Texture2D* depth, bool reversed, ID3D11Texture2D* shared,
                 bool snapshot = false, float min_depth = 0.f, float max_depth = 1.f) noexcept {
    if (!immediate || !depth || !shared) return E_POINTER;
    if (immediate->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE
        || !(min_depth >= 0 && min_depth < max_depth && max_depth <= 1)) return E_INVALIDARG;
    const bool ranged = min_depth != 0.f || max_depth != 1.f;
    D3D11_TEXTURE2D_DESC source{}, output{};
    depth->GetDesc(&source);
    shared->GetDesc(&output);
    if (!Copyable(source) || source.Width != output.Width || source.Height != output.Height
        || (snapshot && (source.BindFlags != SNAPSHOT_BIND || source.MiscFlags || source.Format != DXGI_FORMAT_R24G8_TYPELESS))
        || !OutputFormat(output.Format) || output.BindFlags != OUTPUT_BIND || output.MiscFlags != OUTPUT_MISC
        || output.Usage != D3D11_USAGE_DEFAULT || output.SampleDesc.Count != 1 || output.SampleDesc.Quality
        || output.ArraySize != 1 || output.MipLevels != 1) return E_INVALIDARG;

    ComPtr<ID3D11Device> device, source_device, output_device;
    immediate->GetDevice(&device);
    depth->GetDevice(&source_device);
    shared->GetDevice(&output_device);
    if (!SameDevice(device.Get(), source_device.Get()) || !SameDevice(device.Get(), output_device.Get())) return E_INVALIDARG;
    if (device_.Get() != device.Get()) {
      Reset();
      device_ = device;
    }
    HRESULT hr = PrepareSnapshot(source, snapshot ? depth : nullptr);
    if (FAILED(hr)) return hr;
    auto& shader = ranged ? range_ : reversed ? reverse_ : forward_;
    if (!shader) {
      const auto bytes = ranged ? __bridge_sr_range : reversed ? __bridge_depth : __bridge_sr_depth;
      hr = device->CreateComputeShader(bytes.data(), bytes.size(), nullptr, &shader);
      if (FAILED(hr)) return hr;
    }
    ID3D11UnorderedAccessView* uav = nullptr;
    hr = OutputView(shared, &uav);
    if (FAILED(hr)) return hr;
    // As in StandaloneDepthDx11, copy a complete subresource even if its
    // DSV is still bound. Private views cannot displace any OM bindings.
    ComPtr<ID3D11Predicate> predicate;
    BOOL expected = FALSE;
    immediate->GetPredication(&predicate, &expected);
    if (predicate) immediate->SetPredication(nullptr, FALSE);
    // UpdateSubresource also obeys a game's active occlusion predicate.
    if (ranged && FAILED(hr = PrepareRange(immediate, reversed, min_depth, max_depth))) {
      if (predicate) immediate->SetPredication(predicate.Get(), expected);
      return hr;
    }
    if (!snapshot) immediate->CopySubresourceRegion(snapshot_.Get(), 0, 0, 0, 0, depth, 0, nullptr);
    ComPtr<ID3D11Buffer> saved_buffer;
    ComPtr<ID3D11DeviceContext1> offsets;
    UINT first = 0, length = 0;
    if (ranged) {
      if (offsets_ && SUCCEEDED(immediate->QueryInterface(IID_PPV_ARGS(&offsets)))) {
        offsets->CSGetConstantBuffers1(0, 1, &saved_buffer, &first, &length);
      } else {
        immediate->CSGetConstantBuffers(0, 1, &saved_buffer);
      }
      immediate->CSSetConstantBuffers(0, 1, constants_.GetAddressOf());
    }
    ComPtr<ID3D11ComputeShader> saved_shader;
    ComPtr<ID3D11ShaderResourceView> saved_srv;
    ComPtr<ID3D11UnorderedAccessView> saved_uav;
    std::array<ID3D11ClassInstance*, D3D11_SHADER_MAX_INTERFACES> instances{};
    UINT count = static_cast<UINT>(instances.size());
    immediate->CSGetShader(&saved_shader, instances.data(), &count);
    immediate->CSGetShaderResources(0, 1, &saved_srv);
    immediate->CSGetUnorderedAccessViews(0, 1, &saved_uav);
    immediate->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
    immediate->CSSetShaderResources(0, 1, srv_.GetAddressOf());
    immediate->CSSetShader(shader.Get(), nullptr, 0);
    immediate->Dispatch((source.Width + 7) / 8, (source.Height + 7) / 8, 1);
    constexpr UINT KEEP_COUNTER = static_cast<UINT>(-1);
    immediate->CSSetUnorderedAccessViews(0, 1, saved_uav.GetAddressOf(), &KEEP_COUNTER);
    immediate->CSSetShaderResources(0, 1, saved_srv.GetAddressOf());
    if (ranged) {
      if (offsets && saved_buffer) offsets->CSSetConstantBuffers1(0, 1, saved_buffer.GetAddressOf(), &first, &length);
      else immediate->CSSetConstantBuffers(0, 1, saved_buffer.GetAddressOf());
    }
    immediate->CSSetShader(saved_shader.Get(), instances.data(), count);
    for (UINT i = 0; i < count; ++i) {
      if (instances[i]) instances[i]->Release();
    }
    if (predicate) immediate->SetPredication(predicate.Get(), expected);
    return S_OK;
  }

 private:
  HRESULT PrepareRange(ID3D11DeviceContext* context, bool reversed, float low, float high) noexcept {
    const float scale = (reversed ? 1.f : -1.f) / (high - low);
    if (!std::isfinite(scale)) return E_INVALIDARG;
    const std::array<float, 4> next{reversed ? low : high, scale};
    if (!constants_) {
      const D3D11_BUFFER_DESC desc{.ByteWidth = sizeof(next), .Usage = D3D11_USAGE_DEFAULT,
                                   .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
      const D3D11_SUBRESOURCE_DATA initial{.pSysMem = next.data()};
      const HRESULT hr = device_->CreateBuffer(&desc, &initial, &constants_);
      if (FAILED(hr)) return hr;
      D3D11_FEATURE_DATA_D3D11_OPTIONS options{};
      offsets_ = SUCCEEDED(device_->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS, &options, sizeof(options)))
          && options.ConstantBufferOffsetting;
    } else if (next != range_values_) {
      context->UpdateSubresource(constants_.Get(), 0, nullptr, next.data(), 0, 0);
    }
    range_values_ = next;
    return S_OK;
  }

  HRESULT PrepareSnapshot(const D3D11_TEXTURE2D_DESC& source, ID3D11Texture2D* captured) noexcept {
    DXGI_FORMAT stage, plane;
    switch (source.Format) {
      case DXGI_FORMAT_D16_UNORM:
      case DXGI_FORMAT_R16_TYPELESS:
        stage = DXGI_FORMAT_R16_TYPELESS;
        plane = DXGI_FORMAT_R16_UNORM;
        break;
      case DXGI_FORMAT_D24_UNORM_S8_UINT:
      case DXGI_FORMAT_R24G8_TYPELESS:
        stage = DXGI_FORMAT_R24G8_TYPELESS;
        plane = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
        break;
      case DXGI_FORMAT_D32_FLOAT:
      case DXGI_FORMAT_R32_TYPELESS:
        stage = DXGI_FORMAT_R32_TYPELESS;
        plane = DXGI_FORMAT_R32_FLOAT;
        break;
      case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
      case DXGI_FORMAT_R32G8X24_TYPELESS:
        stage = DXGI_FORMAT_R32G8X24_TYPELESS;
        plane = DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
        break;
      default: return DXGI_ERROR_UNSUPPORTED;
    }
    if (snapshot_ && (!captured || captured == snapshot_.Get())
        && width_ == source.Width && height_ == source.Height && format_ == stage) return S_OK;

    // All reads finish on this same ordered context before the next overwrite.
    // The consumer never opens the snapshot, so no per-slot copy is needed.
    srv_.Reset();
    snapshot_.Reset();
    const D3D11_TEXTURE2D_DESC desc{
        .Width = source.Width, .Height = source.Height, .MipLevels = 1, .ArraySize = 1, .Format = stage,
        .SampleDesc = {1, 0}, .Usage = D3D11_USAGE_DEFAULT,
        .BindFlags = SNAPSHOT_BIND};
    const D3D11_SHADER_RESOURCE_VIEW_DESC view{
        .Format = plane, .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D, .Texture2D = {.MipLevels = 1}};
    if (captured) {
      snapshot_ = captured;
    } else {
      const HRESULT hr = device_->CreateTexture2D(&desc, nullptr, &snapshot_);
      if (FAILED(hr)) return hr;
    }
    const HRESULT hr = device_->CreateShaderResourceView(snapshot_.Get(), &view, &srv_);
    if (FAILED(hr)) {
      snapshot_.Reset();
      return hr;
    }
    width_ = source.Width;
    height_ = source.Height;
    format_ = stage;
    return S_OK;
  }

  HRESULT OutputView(ID3D11Texture2D* texture, ID3D11UnorderedAccessView** view) noexcept {
    for (const auto& slot : slots_) {
      if (slot.texture == texture) {
        *view = slot.uav.Get();
        return S_OK;
      }
    }
    ComPtr<ID3D11UnorderedAccessView> created;
    const HRESULT hr = device_->CreateUnorderedAccessView(texture, nullptr, &created);
    if (FAILED(hr)) return hr;
    *view = created.Get();
    slots_[next_] = {texture, std::move(created)};
    next_ = (next_ + 1) % SLOT_COUNT;
    return S_OK;
  }

  ComPtr<ID3D11Device> device_;
  ComPtr<ID3D11Texture2D> snapshot_;
  ComPtr<ID3D11ShaderResourceView> srv_;
  ComPtr<ID3D11ComputeShader> forward_, reverse_, range_;
  ComPtr<ID3D11Buffer> constants_;
  std::array<float, 4> range_values_{};
  bool offsets_ = false;
  UINT width_ = 0, height_ = 0;
  DXGI_FORMAT format_ = DXGI_FORMAT_UNKNOWN;
  struct Slot {
    ID3D11Texture2D* texture = nullptr;  // Kept alive by the UAV.
    ComPtr<ID3D11UnorderedAccessView> uav;
  };
  std::array<Slot, SLOT_COUNT> slots_{};
  UINT next_ = 0;
};

}  // namespace renodx::addons::dlss5::bridge
