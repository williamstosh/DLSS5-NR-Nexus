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

#include <embed/bridge_depth_sm4_ms.h>
#include <embed/bridge_depth_sm4_ps.h>
#include <embed/bridge_depth_sm4_vs.h>
#include <utils/directx.hpp>

#include "capture.hpp"
#include "scene_legacy_types.hpp"

namespace renodx::addons::dlss5::bridge {

namespace sm4 {
// Owned by a single device generation. Sample counts are distinct bits.
struct SampleSupport {
  UINT supported = 0, unsupported = 0;

  static HRESULT Probe(const auto& device, UINT samples) noexcept {
    const auto level = device->GetFeatureLevel();
    if (samples == 1) return level >= D3D_FEATURE_LEVEL_10_0 ? S_OK : DXGI_ERROR_UNSUPPORTED;
    if (level < D3D_FEATURE_LEVEL_10_1) return DXGI_ERROR_UNSUPPORTED;
    UINT support = 0, levels = 0;
    auto hr = device->CheckFormatSupport(DXGI_FORMAT_R24_UNORM_X8_TYPELESS, &support);
    if (FAILED(hr)) return hr;
    if (!(support & D3D11_FORMAT_SUPPORT_MULTISAMPLE_LOAD)) return DXGI_ERROR_UNSUPPORTED;
    hr = device->CheckMultisampleQualityLevels(DXGI_FORMAT_D24_UNORM_S8_UINT, samples, &levels);
    if (FAILED(hr)) return hr;
    return levels ? S_OK : DXGI_ERROR_UNSUPPORTED;
  }

  HRESULT Check(const auto& device, UINT samples) noexcept {
    if (samples != 1 && samples != 2 && samples != 4 && samples != 8) return DXGI_ERROR_UNSUPPORTED;
    if (supported & samples) return S_OK;
    if (unsupported & samples) return DXGI_ERROR_UNSUPPORTED;
    const auto hr = Probe(device, samples);
    if (hr == S_OK) supported |= samples;
    if (hr == DXGI_ERROR_UNSUPPORTED) unsupported |= samples;
    return hr;
  }
};

struct PrivateIdle {
  ULONGLONG since = UINT64_MAX;
  bool Expired(ULONGLONG now) noexcept {
    if (since == UINT64_MAX) since = now;
    return now - since >= 1000;
  }
};
}  // namespace sm4

// Only for Dx10Source's isolated D3D11 context state. The caller restores
// the game state and signals the color slot's fence after this draw.
class DepthSm4 {
  template <typename T>
  using ComPtr = Microsoft::WRL::ComPtr<T>;
  static constexpr UINT OUTPUT_BIND = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
  static constexpr UINT OUTPUT_MISC = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED;
  static constexpr UINT PROTECTED_FLAGS = D3D11_RESOURCE_MISC_RESTRICTED_CONTENT | D3D11_RESOURCE_MISC_HW_PROTECTED
      | D3D11_RESOURCE_MISC_RESTRICT_SHARED_RESOURCE | D3D11_RESOURCE_MISC_RESTRICT_SHARED_RESOURCE_DRIVER;

  struct Plane {
    DXGI_FORMAT texture, srv;
  };
  static constexpr Plane DepthPlane(DXGI_FORMAT format) noexcept {
    switch (format) {
      case DXGI_FORMAT_R16_FLOAT:
      case DXGI_FORMAT_R16_UNORM:
      case DXGI_FORMAT_R32_FLOAT: return {format, format};
      case DXGI_FORMAT_D16_UNORM:
      case DXGI_FORMAT_R16_TYPELESS: return {DXGI_FORMAT_R16_TYPELESS, DXGI_FORMAT_R16_UNORM};
      case DXGI_FORMAT_D24_UNORM_S8_UINT:
      case DXGI_FORMAT_R24G8_TYPELESS: return {DXGI_FORMAT_R24G8_TYPELESS, DXGI_FORMAT_R24_UNORM_X8_TYPELESS};
      case DXGI_FORMAT_D32_FLOAT:
      case DXGI_FORMAT_R32_TYPELESS: return {DXGI_FORMAT_R32_TYPELESS, DXGI_FORMAT_R32_FLOAT};
      case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
      case DXGI_FORMAT_R32G8X24_TYPELESS: return {DXGI_FORMAT_R32G8X24_TYPELESS, DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS};
      default: return {};
    }
  }

  static bool Simple(const D3D11_TEXTURE2D_DESC& desc) noexcept {
    return desc.Usage == D3D11_USAGE_DEFAULT && !desc.CPUAccessFlags && desc.SampleDesc.Count
        && !desc.SampleDesc.Quality && desc.MipLevels == 1 && desc.ArraySize == 1;
  }
  static bool OutputFormat(DXGI_FORMAT format) noexcept {
    return format == DXGI_FORMAT_R16_FLOAT || format == DXGI_FORMAT_R32_FLOAT;
  }
  static bool Owned(ID3D11Device* device, ID3D11Texture2D* texture) noexcept {
    ComPtr<ID3D11Device> owner;
    texture->GetDevice(&owner);
    return owner.Get() == device || renodx::utils::directx::SameNativeObject(device, owner.Get());
  }

 public:
  static HRESULT CreateOutput(ID3D11Device* device, UINT width, UINT height, DXGI_FORMAT format,
                              ID3D11Texture2D** texture, HANDLE* handle) noexcept {
    if (texture) *texture = nullptr;
    if (handle) *handle = nullptr;
    if (!device || !texture || !handle) return E_POINTER;
    const auto level = device->GetFeatureLevel();
    if (level < D3D_FEATURE_LEVEL_10_0) return DXGI_ERROR_UNSUPPORTED;
    const UINT limit = level < D3D_FEATURE_LEVEL_11_0 ? 8192u : D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION;
    if (!width || !height || width > limit || height > limit || !OutputFormat(format)) return E_INVALIDARG;
    UINT support = 0;
    auto hr = device->CheckFormatSupport(format, &support);
    if (FAILED(hr)) return hr;
    constexpr UINT REQUIRED = D3D11_FORMAT_SUPPORT_RENDER_TARGET | D3D11_FORMAT_SUPPORT_SHADER_LOAD;
    if ((support & REQUIRED) != REQUIRED) return DXGI_ERROR_UNSUPPORTED;
    const D3D11_TEXTURE2D_DESC desc{
        .Width = width, .Height = height, .MipLevels = 1, .ArraySize = 1, .Format = format,
        .SampleDesc = {1, 0}, .Usage = D3D11_USAGE_DEFAULT, .BindFlags = OUTPUT_BIND, .MiscFlags = OUTPUT_MISC};
    ComPtr<ID3D11Texture2D> created;
    ComPtr<IDXGIResource1> resource;
    if (FAILED(hr = device->CreateTexture2D(&desc, nullptr, &created)) || FAILED(hr = created.As(&resource))) return hr;
    hr = resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, handle);
    if (FAILED(hr)) return hr;
    *texture = created.Detach();
    return S_OK;
  }

  void Reset() noexcept { *this = {}; }

  // A permanently unsupported MSAA mode must not allocate an export or
  // start the session's transfer backoff. Probe failures remain retryable.
  HRESULT CheckSamples(ID3D11Device* device, UINT samples) noexcept {
    if (!device) return E_POINTER;
    if (device_.Get() != device) {
      Reset();
      device_ = device;
    }
    return samples_.Check(device, samples);
  }

  HRESULT Record(ID3D11DeviceContext* immediate, ID3D11Texture2D* depth, bool reversed, ID3D11Texture2D* shared,
                 bool snapshot = false, float min_depth = 0.f, float max_depth = 1.f,
                 const legacy::Image& region = {}) noexcept {
    if (!immediate || !depth || !shared) return E_POINTER;
    if (immediate->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE || depth == shared
        || !(min_depth >= 0 && min_depth < max_depth && max_depth <= 1)) return E_INVALIDARG;
    const float scale = (reversed ? 1.f : -1.f) / (max_depth - min_depth);
    if (!std::isfinite(scale)) return E_INVALIDARG;
    D3D11_TEXTURE2D_DESC source{}, output{};
    depth->GetDesc(&source);
    shared->GetDesc(&output);
    const auto plane = DepthPlane(source.Format);
    const auto samples = source.SampleDesc.Count;
    const auto width = region.width ? region.width : source.Width;
    const auto height = region.height ? region.height : source.Height;
    if (!Simple(source) || !Simple(output) || output.SampleDesc.Count != 1
        || region.x >= source.Width || region.y >= source.Height
        || width > source.Width - region.x || height > source.Height - region.y
        || width > output.Width || height > output.Height
        || (source.MiscFlags & PROTECTED_FLAGS) || !OutputFormat(output.Format)
        || output.BindFlags != OUTPUT_BIND || output.MiscFlags != OUTPUT_MISC) return E_INVALIDARG;
    if (plane.texture == DXGI_FORMAT_UNKNOWN) return DXGI_ERROR_UNSUPPORTED;
    if (snapshot) {
      if (source.Format != plane.texture || source.MiscFlags
          || (source.BindFlags & ~D3D11_BIND_DEPTH_STENCIL) != D3D11_BIND_SHADER_RESOURCE) return E_INVALIDARG;
    } else if (!(source.BindFlags & D3D11_BIND_DEPTH_STENCIL)
               && !(source.Format == plane.texture && (source.BindFlags & D3D11_BIND_SHADER_RESOURCE))) {
      return E_INVALIDARG;
    }
    ComPtr<ID3D11Device> device;
    immediate->GetDevice(&device);
    if (!device || !Owned(device.Get(), depth) || !Owned(device.Get(), shared)) return E_INVALIDARG;
    if (samples > 1 && plane.texture != DXGI_FORMAT_R24G8_TYPELESS) return DXGI_ERROR_UNSUPPORTED;
    if (const auto hr = CheckSamples(device.Get(), samples); FAILED(hr)) return hr;
    auto hr = Prepare(immediate, {reversed ? min_depth : max_depth, scale, static_cast<float>(samples),
                                  0.f, static_cast<float>(region.x), static_cast<float>(region.y)});
    if (FAILED(hr)) return hr;
    ID3D11RenderTargetView* rtv = nullptr;
    if (FAILED(hr = OutputView(shared, &rtv))) return hr;
    ComPtr<ID3D11ShaderResourceView> input;
    if (FAILED(hr = InputView(immediate, depth, source, plane, snapshot, input))) return hr;

    const D3D11_VIEWPORT viewport{0, 0, static_cast<float>(width), static_cast<float>(height), 0, 1};
    immediate->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    immediate->RSSetViewports(1, &viewport);
    immediate->VSSetShader(vertex_.Get(), nullptr, 0);
    immediate->PSSetShader(samples > 1 ? multisample_.Get() : pixel_.Get(), nullptr, 0);
    immediate->PSSetConstantBuffers(0, 1, constants_.GetAddressOf());
    immediate->PSSetShaderResources(0, 1, input.GetAddressOf());
    immediate->OMSetRenderTargets(1, &rtv, nullptr);
    immediate->Draw(3, 0);

    // The isolated state survives across frames. Do not let it pin a game
    // texture, output slot or converter after the enclosing state swap.
    ID3D11ShaderResourceView* empty_srv = nullptr;
    ID3D11Buffer* empty_cb = nullptr;
    immediate->OMSetRenderTargets(0, nullptr, nullptr);
    immediate->PSSetShaderResources(0, 1, &empty_srv);
    immediate->PSSetConstantBuffers(0, 1, &empty_cb);
    immediate->PSSetShader(nullptr, nullptr, 0);
    immediate->VSSetShader(nullptr, nullptr, 0);
    return S_OK;
  }

 private:
  HRESULT Prepare(ID3D11DeviceContext* context, const std::array<float, 8>& range) noexcept {
    HRESULT hr = S_OK;
    if (!vertex_ && FAILED(hr = device_->CreateVertexShader(__bridge_depth_sm4_vs.data(), __bridge_depth_sm4_vs.size(),
                                                           nullptr, &vertex_))) return hr;
    if (range[2] > 1) {
      if (!multisample_ && FAILED(hr = device_->CreatePixelShader(__bridge_depth_sm4_ms.data(),
                                                                 __bridge_depth_sm4_ms.size(), nullptr, &multisample_))) return hr;
    } else if (!pixel_ && FAILED(hr = device_->CreatePixelShader(__bridge_depth_sm4_ps.data(), __bridge_depth_sm4_ps.size(),
                                                                nullptr, &pixel_))) return hr;
    if (!constants_) {
      const D3D11_BUFFER_DESC desc{.ByteWidth = sizeof(range), .Usage = D3D11_USAGE_DEFAULT,
                                   .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
      const D3D11_SUBRESOURCE_DATA data{.pSysMem = range.data()};
      if (FAILED(hr = device_->CreateBuffer(&desc, &data, &constants_))) return hr;
    } else if (range != range_) {
      context->UpdateSubresource(constants_.Get(), 0, nullptr, range.data(), 0, 0);
    }
    range_ = range;
    return S_OK;
  }

  HRESULT InputView(ID3D11DeviceContext* context, ID3D11Texture2D* depth, const D3D11_TEXTURE2D_DESC& source,
                    Plane plane, bool snapshot, ComPtr<ID3D11ShaderResourceView>& input) noexcept {
    const bool multisampled = source.SampleDesc.Count > 1;
    D3D11_SHADER_RESOURCE_VIEW_DESC view{
        .Format = plane.srv, .ViewDimension = multisampled ? D3D11_SRV_DIMENSION_TEXTURE2DMS : D3D11_SRV_DIMENSION_TEXTURE2D};
    if (!multisampled) view.Texture2D.MipLevels = 1;
    if (!snapshot && source.Format == plane.texture && (source.BindFlags & D3D11_BIND_SHADER_RESOURCE)) {
      // Use the game's typeless DSV, an early pass copy or a synchronized
      // relay surface directly. Its view is borrowed for this draw only.
      const auto hr = device_->CreateShaderResourceView(depth, &view, &input);
      if (SUCCEEDED(hr) && private_ && private_idle_.Expired(GetTickCount64())) {
        input_.Reset();
        private_.Reset();
        captured_ = false;
      }
      return hr;
    }
    private_idle_ = {};
    const bool reuse = snapshot ? depth == private_.Get() && captured_
                                : !captured_ && private_ && width_ == source.Width && height_ == source.Height
                                      && format_ == plane.texture && count_ == source.SampleDesc.Count;
    if (!reuse) {
      ComPtr<ID3D11Texture2D> image;
      if (snapshot) {
        image = depth;
      } else {
        // Preserve every sample. Only the FL10_1+ multisampled copy also
        // needs a depth binding. ResolveSubresource cannot resolve a DSV.
        const D3D11_TEXTURE2D_DESC desc{
            .Width = source.Width, .Height = source.Height, .MipLevels = 1, .ArraySize = 1, .Format = plane.texture,
            .SampleDesc = source.SampleDesc, .Usage = D3D11_USAGE_DEFAULT,
            .BindFlags = D3D11_BIND_SHADER_RESOURCE | (multisampled ? D3D11_BIND_DEPTH_STENCIL : 0u)};
        const auto hr = device_->CreateTexture2D(&desc, nullptr, &image);
        if (FAILED(hr)) return hr;
      }
      ComPtr<ID3D11ShaderResourceView> srv;
      const auto hr = device_->CreateShaderResourceView(image.Get(), &view, &srv);
      if (FAILED(hr)) return hr;
      private_ = std::move(image);
      input_ = std::move(srv);
      captured_ = snapshot;
      width_ = source.Width;
      height_ = source.Height;
      count_ = source.SampleDesc.Count;
      format_ = plane.texture;
    }
    if (!snapshot) context->CopyResource(private_.Get(), depth);
    input = input_;
    return S_OK;
  }

  HRESULT OutputView(ID3D11Texture2D* texture, ID3D11RenderTargetView** result) noexcept {
    for (const auto& slot : slots_) {
      if (slot.texture == texture) {
        *result = slot.view.Get();
        return S_OK;
      }
    }
    ComPtr<ID3D11RenderTargetView> view;
    const auto hr = device_->CreateRenderTargetView(texture, nullptr, &view);
    if (FAILED(hr)) return hr;
    *result = view.Get();
    slots_[next_] = {texture, std::move(view)};
    next_ = (next_ + 1) % SLOT_COUNT;
    return S_OK;
  }

  ComPtr<ID3D11Device> device_;
  ComPtr<ID3D11VertexShader> vertex_;
  ComPtr<ID3D11PixelShader> pixel_, multisample_;
  sm4::SampleSupport samples_;
  sm4::PrivateIdle private_idle_;
  ComPtr<ID3D11Buffer> constants_;
  std::array<float, 8> range_{};
  ComPtr<ID3D11Texture2D> private_;
  ComPtr<ID3D11ShaderResourceView> input_;
  UINT width_ = 0, height_ = 0, count_ = 0;
  DXGI_FORMAT format_ = DXGI_FORMAT_UNKNOWN;
  bool captured_ = false;
  struct Slot {
    ID3D11Texture2D* texture = nullptr;  // Retained by the cached RTV.
    ComPtr<ID3D11RenderTargetView> view;
  };
  std::array<Slot, SLOT_COUNT> slots_{};
  UINT next_ = 0;
};

}  // namespace renodx::addons::dlss5::bridge
