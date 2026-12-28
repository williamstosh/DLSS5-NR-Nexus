/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <windows.h>
#include <d3d9.h>
#include <d3d11.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>
#include <optional>
#include <cstring>
#include <iterator>
#include <memory>
#include <new>
#include <span>
#include <utility>

#include "scene_camera.hpp"

namespace renodx::addons::dlss5::bridge::depth9 {

// Local, borrowed view of one slot. Only the matching D3D9 EVENT makes
// it readable. Neither the D3D11 pointer nor the KMT handle leaves the game.
struct Ready {
  ID3D11Texture2D* texture = nullptr;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  uint64_t generation = 0;
  bool reversed = false;
  float min_depth = 0.f, max_depth = 1.f;
  std::optional<SceneCamera> camera;
  int64_t source_qpc = 0;
  uint64_t route_generation = 0, sequence = 0;
  bool before_clear = false;
  uint64_t graph_key = 0;  // Source fingerprint, independent of the event generation.
};

class Plane {
  friend class Converter;
  Microsoft::WRL::ComPtr<IDirect3DSurface9> target_;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> opened_;
  DXGI_FORMAT format_ = DXGI_FORMAT_UNKNOWN;
  UINT width_ = 0, height_ = 0;
  ULONGLONG used_ = 0;

  HRESULT Allocate(IDirect3DDevice9* device, ID3D11Device* relay, UINT width, UINT height, DXGI_FORMAT format,
                   D3DFORMAT source = D3DFMT_UNKNOWN) noexcept {
    if (format_ == format && width_ == width && height_ == height) return S_OK;
    if (source == D3DFMT_UNKNOWN) source = format == DXGI_FORMAT_R16_FLOAT ? D3DFMT_R16F : D3DFMT_R32F;
    // The level-zero surface, not a CloseHandle owner, keeps this KMT allocation alive.
    Microsoft::WRL::ComPtr<IDirect3DTexture9> texture;
    HANDLE handle = nullptr;
    auto hr = device->CreateTexture(width, height, 1, D3DUSAGE_RENDERTARGET, source, D3DPOOL_DEFAULT, &texture, &handle);
    if (FAILED(hr)) return hr;
    if (!handle) return E_HANDLE;
    Plane next;
    if (FAILED(hr = texture->GetSurfaceLevel(0, &next.target_))
        || FAILED(hr = relay->OpenSharedResource(handle, IID_PPV_ARGS(&next.opened_)))) return hr;
    D3D11_TEXTURE2D_DESC desc{};
    next.opened_->GetDesc(&desc);
    if (desc.Width != width || desc.Height != height || desc.Format != format || desc.ArraySize != 1
        || desc.MipLevels != 1 || desc.SampleDesc.Count != 1 || desc.Usage != D3D11_USAGE_DEFAULT) {
      return DXGI_ERROR_UNSUPPORTED;
    }
    next.format_ = format;
    next.width_ = width;
    next.height_ = height;
    *this = std::move(next);
    return S_OK;
  }

 public:
  // Each plane uses the color slot's existing producer EVENT and reader fence.
  ID3D11Texture2D* Copy(IDirect3DDevice9* device, ID3D11Device* relay, IDirect3DSurface9* source,
                        UINT width, UINT height, D3DFORMAT format9, DXGI_FORMAT format11,
                        const RECT* from, const RECT* to) noexcept {
    if (FAILED(Allocate(device, relay, width, height, format11, format9))
        || FAILED(device->StretchRect(source, from, target_.Get(), to, D3DTEXF_NONE))) return nullptr;
    used_ = GetTickCount64();
    return opened_.Get();
  }

  bool Owns(const Ready& depth) const noexcept {
    return depth.texture && depth.texture == opened_.Get() && depth.format == format_
        && depth.generation && depth.route_generation && depth.sequence;
  }

  // Called only after the color slot retires both its producer and reader.
  void ReleaseIfIdle() noexcept {
    if (opened_ && GetTickCount64() - used_ >= 1000) {
      *this = {};
    }
  }
};

struct Alternate {
  Plane plane;
  Ready depth;
};

namespace internal {
inline constexpr auto INTZ_FORMAT = static_cast<D3DFORMAT>(MAKEFOURCC('I', 'N', 'T', 'Z'));

inline bool Supported(const D3DSURFACE_DESC& desc, UINT width, UINT height) noexcept {
  return desc.Format == INTZ_FORMAT && desc.Usage == D3DUSAGE_DEPTHSTENCIL && desc.Pool == D3DPOOL_DEFAULT
      && desc.MultiSampleType == D3DMULTISAMPLE_NONE && !desc.MultiSampleQuality
      && desc.Width == width && desc.Height == height;
}

// Save only touched state on ordinary devices. On PURE devices, numeric
// render/sampler getters are unavailable. Keep a D3DSBT_ALL block local
// to this draw so it cannot retain application resources across Reset.
class DrawState {
  template <class T>
  using Ptr = Microsoft::WRL::ComPtr<T>;

  static constexpr std::pair<D3DRENDERSTATETYPE, DWORD> RENDER[] = {
      {D3DRS_ZENABLE, FALSE}, {D3DRS_ZWRITEENABLE, FALSE}, {D3DRS_STENCILENABLE, FALSE},
      {D3DRS_ALPHATESTENABLE, FALSE}, {D3DRS_ALPHABLENDENABLE, FALSE}, {D3DRS_FOGENABLE, FALSE},
      {D3DRS_SCISSORTESTENABLE, FALSE}, {D3DRS_SRGBWRITEENABLE, FALSE}, {D3DRS_DITHERENABLE, FALSE},
      {D3DRS_COLORWRITEENABLE, D3DCOLORWRITEENABLE_RED}, {D3DRS_CULLMODE, D3DCULL_NONE},
      {D3DRS_FILLMODE, D3DFILL_SOLID}, {D3DRS_WRAP0, 0}, {D3DRS_CLIPPLANEENABLE, 0},
      {D3DRS_MULTISAMPLEMASK, 0xffffffffu},
  };
  static constexpr std::pair<D3DSAMPLERSTATETYPE, DWORD> SAMPLER[] = {
      {D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP}, {D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP},
      {D3DSAMP_MAGFILTER, D3DTEXF_POINT}, {D3DSAMP_MINFILTER, D3DTEXF_POINT},
      {D3DSAMP_MIPFILTER, D3DTEXF_NONE}, {D3DSAMP_SRGBTEXTURE, FALSE}, {D3DSAMP_MAXMIPLEVEL, 0},
  };
  std::array<DWORD, std::size(RENDER)> render_{};
  std::array<DWORD, std::size(SAMPLER)> sampler_{};
  std::array<Ptr<IDirect3DSurface9>, 4> colors_;
  Ptr<IDirect3DSurface9> depth_;
  Ptr<IDirect3DStateBlock9> block_;
  Ptr<IDirect3DBaseTexture9> texture_;
  Ptr<IDirect3DVertexDeclaration9> declaration_;
  Ptr<IDirect3DVertexShader9> vs_;
  Ptr<IDirect3DPixelShader9> ps_;
  Ptr<IDirect3DVertexBuffer9> stream_;
  UINT offset_ = 0, stride_ = 0, frequency_ = 0;
  DWORD fvf_ = 0;
  DWORD coordinates_ = 0, transform_ = 0;
  D3DVIEWPORT9 viewport_{};
  RECT scissor_{};
  float constants_[4]{};

 public:
  HRESULT Save(IDirect3DDevice9* device, IDirect3DSurface9* expected, UINT targets, bool pure) noexcept {
    // A tracked input texture may already be unbound by post-processing.
    // Restore whatever DSV the game has now, including an empty binding.
    auto hr = device->GetDepthStencilSurface(&depth_);
    if (FAILED(hr) && hr != D3DERR_NOTFOUND) return hr;
    if (expected && depth_.Get() != expected) return E_INVALIDARG;
    for (UINT i = 0; i < targets; ++i) {
      hr = device->GetRenderTarget(i, &colors_[i]);
      if (FAILED(hr) && (!i || hr != D3DERR_NOTFOUND)) return hr;
    }
    // D3DDDIARG_STATESET excludes realized textures and current streams
    // from the driver's pure state. DrawPrimitiveUP implicitly clears stream 0.
    if (FAILED(hr = device->GetTexture(0, &texture_))
        || FAILED(hr = device->GetStreamSource(0, &stream_, &offset_, &stride_))
        || FAILED(hr = device->GetStreamSourceFreq(0, &frequency_))) return hr;
    if (pure) {
      if (FAILED(hr = device->CreateStateBlock(D3DSBT_ALL, &block_))) return hr;
      return block_ ? block_->Capture() : E_FAIL;
    }
    if (FAILED(hr = device->GetFVF(&fvf_))
        || (!fvf_ && FAILED(hr = device->GetVertexDeclaration(&declaration_)))
        || FAILED(hr = device->GetVertexShader(&vs_))
        || FAILED(hr = device->GetPixelShader(&ps_))
        || FAILED(hr = device->GetPixelShaderConstantF(0, constants_, 1))
        || FAILED(hr = device->GetTextureStageState(0, D3DTSS_TEXCOORDINDEX, &coordinates_))
        || FAILED(hr = device->GetTextureStageState(0, D3DTSS_TEXTURETRANSFORMFLAGS, &transform_))
        || FAILED(hr = device->GetViewport(&viewport_))
        || FAILED(hr = device->GetScissorRect(&scissor_))) return hr;
    for (size_t i = 0; i < render_.size(); ++i) {
      if (FAILED(hr = device->GetRenderState(RENDER[i].first, &render_[i]))) return hr;
    }
    for (size_t i = 0; i < sampler_.size(); ++i) {
      if (FAILED(hr = device->GetSamplerState(0, SAMPLER[i].first, &sampler_[i]))) return hr;
    }
    return S_OK;
  }

  HRESULT Draw(IDirect3DDevice9* device, IDirect3DTexture9* texture, IDirect3DSurface9* target,
               IDirect3DPixelShader9* shader, UINT width, UINT height, bool reversed) const noexcept {
    auto hr = device->SetDepthStencilSurface(nullptr);
    if (FAILED(hr)) return hr;
    for (UINT i = 1; i < colors_.size(); ++i) {
      if (colors_[i] && FAILED(hr = device->SetRenderTarget(i, nullptr))) return hr;
    }
    const D3DVIEWPORT9 viewport{0, 0, width, height, 0, 1};
    const float range[] = {reversed ? 0.f : 1.f, reversed ? 1.f : -1.f, 0, 0};
    if (FAILED(hr = device->SetRenderTarget(0, target))
        || FAILED(hr = device->SetViewport(&viewport))
        || FAILED(hr = device->SetVertexShader(nullptr))
        || FAILED(hr = device->SetFVF(D3DFVF_XYZRHW | D3DFVF_TEX1))
        || FAILED(hr = device->SetStreamSourceFreq(0, 1))
        || ((block_ || coordinates_) && FAILED(hr = device->SetTextureStageState(0, D3DTSS_TEXCOORDINDEX, 0)))
        || ((block_ || transform_) && FAILED(hr = device->SetTextureStageState(0, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE)))
        || FAILED(hr = device->SetPixelShader(shader))
        || FAILED(hr = device->SetPixelShaderConstantF(0, range, 1))) return hr;
    for (size_t i = 0; i < render_.size(); ++i) {
      if ((block_ || render_[i] != RENDER[i].second)
          && FAILED(hr = device->SetRenderState(RENDER[i].first, RENDER[i].second))) return hr;
    }
    for (size_t i = 0; i < sampler_.size(); ++i) {
      if ((block_ || sampler_[i] != SAMPLER[i].second)
          && FAILED(hr = device->SetSamplerState(0, SAMPLER[i].first, SAMPLER[i].second))) return hr;
    }
    if (FAILED(hr = device->SetTexture(0, texture))) return hr;
    // D3D9 integer pixel centers. Keep the same row order as StretchRect.
    const float right = static_cast<float>(width) - .5f, bottom = static_cast<float>(height) - .5f;
    struct Vertex { float x, y, z, rhw, u, v; };
    const Vertex strip[] = {{-.5f, -.5f, .5f, 1, 0, 0}, {right, -.5f, .5f, 1, 1, 0},
                            {-.5f, bottom, .5f, 1, 0, 1}, {right, bottom, .5f, 1, 1, 1}};
    return device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, strip, sizeof(Vertex));
  }

  HRESULT Restore(IDirect3DDevice9* device) const noexcept {
    HRESULT result = S_OK;
    const auto check = [&](HRESULT hr) {
      if (FAILED(hr) && SUCCEEDED(result)) {
        result = hr;
      }
    };
    check(device->SetTexture(0, nullptr));
    check(device->SetRenderTarget(0, colors_[0].Get()));
    for (UINT i = 1; i < colors_.size(); ++i) {
      if (colors_[i]) {
        check(device->SetRenderTarget(i, colors_[i].Get()));
      }
    }
    check(device->SetDepthStencilSurface(depth_.Get()));
    if (block_) {
      // SetRenderTarget resets the viewport and scissor. Apply the captured
      // state only after reinstating all original output surfaces.
      check(block_->Apply());
      check(device->SetStreamSource(0, stream_.Get(), offset_, stride_));
      check(device->SetStreamSourceFreq(0, frequency_));
      check(device->SetTexture(0, texture_.Get()));
      return result;
    }
    check(device->SetViewport(&viewport_));
    check(device->SetScissorRect(&scissor_));
    check(fvf_ ? device->SetFVF(fvf_) : device->SetVertexDeclaration(declaration_.Get()));
    check(device->SetVertexShader(vs_.Get()));
    check(device->SetPixelShader(ps_.Get()));
    check(device->SetPixelShaderConstantF(0, constants_, 1));
    check(device->SetStreamSource(0, stream_.Get(), offset_, stride_));
    check(device->SetStreamSourceFreq(0, frequency_));
    if (coordinates_) {
      check(device->SetTextureStageState(0, D3DTSS_TEXCOORDINDEX, coordinates_));
    }
    if (transform_) {
      check(device->SetTextureStageState(0, D3DTSS_TEXTURETRANSFORMFLAGS, transform_));
    }
    for (size_t i = 0; i < render_.size(); ++i) {
      if (render_[i] != RENDER[i].second) {
        check(device->SetRenderState(RENDER[i].first, render_[i]));
      }
    }
    for (size_t i = 0; i < sampler_.size(); ++i) {
      if (sampler_[i] != SAMPLER[i].second) {
        check(device->SetSamplerState(0, SAMPLER[i].first, sampler_[i]));
      }
    }
    check(device->SetTexture(0, texture_.Get()));
    return result;
  }
};

// Keep a direct event's camera and depth convention if both routes found
// the same INTZ. After a clear, the saved copy is the original scene.
inline bool SameIntz(const auto& source, const auto& graph, uint64_t captured, uintptr_t saved_texture) noexcept {
  if (!source || !graph) return false;
  if (source.texture) return graph.texture.Get() == source.texture.Get();
  if constexpr (requires { source.snapshot_ticket; }) {
    return captured && captured == source.snapshot_ticket && saved_texture == reinterpret_cast<uintptr_t>(graph.texture.Get());
  } else {
    return false;
  }
}

inline auto Choose(const auto& source, const auto& graph, bool linked, uint64_t captured,
                   uintptr_t saved_texture, const auto& convert) noexcept {
  if (!graph || SameIntz(source, graph, captured, saved_texture)) return convert(source, false);
  if (!source) return convert(graph, true);
  auto result = linked ? convert(graph, true) : convert(source, false);
  if (result.texture) return result;
  return linked ? convert(source, false) : convert(graph, true);
}
}  // namespace internal

// One instance per DX9Ex relay generation. No game surface or application
// state is retained between calls. Draw only inside the host's open scene.
class Converter {
  Microsoft::WRL::ComPtr<IDirect3DPixelShader9> shader_;
  UINT width_ = 0, height_ = 0, targets_ = 0;
  bool half_unsupported_ = false, pure_ = false;
  HRESULT error_ = S_OK;
  ULONGLONG retry_ = 0, graph_retry_ = 0, alternate_retry_ = 0;

  // Private, device-local color RT. The relay only sees a copy in the
  // matching slot, so subsequent clears can reuse this RT in D3D9 order.
  struct Snapshot {
    Microsoft::WRL::ComPtr<IDirect3DSurface9> target;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    uint64_t ticket = 0;
    uintptr_t device_id = 0, texture_id = 0;
    bool reversed = false, float_only = false;
    ULONGLONG retry = 0;

    HRESULT Allocate(IDirect3DDevice9* device, UINT width, UINT height, DXGI_FORMAT requested) noexcept {
      if (format == requested) return S_OK;
      Microsoft::WRL::ComPtr<IDirect3DSurface9> surface;
      const auto type = requested == DXGI_FORMAT_R16_FLOAT ? D3DFMT_R16F : D3DFMT_R32F;
      const auto hr = device->CreateRenderTarget(width, height, type, D3DMULTISAMPLE_NONE, 0, FALSE, &surface, nullptr);
      if (FAILED(hr)) return hr;
      target = std::move(surface);
      format = requested;
      return S_OK;
    }
  } snapshot_;

  bool MatchesSnapshot(IDirect3DDevice9* device, const auto& source, uint64_t captured) const noexcept {
    return captured && source.snapshot_ticket == captured && snapshot_.target
        && snapshot_.device_id == reinterpret_cast<uintptr_t>(device) && source.reversed == snapshot_.reversed;
  }

  HRESULT Initialize(IDirect3DDevice9* device, std::span<const uint8_t> bytes) noexcept {
    D3DCAPS9 caps{};
    D3DDEVICE_CREATION_PARAMETERS creation{};
    auto hr = device->GetDeviceCaps(&caps);
    if (FAILED(hr) || FAILED(hr = device->GetCreationParameters(&creation))) return hr;
    if (caps.PixelShaderVersion < D3DPS_VERSION(3, 0) || !caps.NumSimultaneousRTs || caps.NumSimultaneousRTs > 4) {
      return DXGI_ERROR_UNSUPPORTED;
    }
    pure_ = (creation.BehaviorFlags & D3DCREATE_PUREDEVICE) != 0;
    if (bytes.size() < 2 * sizeof(DWORD) || bytes.size() % sizeof(DWORD)) return E_INVALIDARG;
    const auto count = bytes.size() / sizeof(DWORD);
    const std::unique_ptr<DWORD[]> code(new (std::nothrow) DWORD[count]);
    if (!code) return E_OUTOFMEMORY;
    std::memcpy(code.get(), bytes.data(), bytes.size());
    if (code[0] != D3DPS_VERSION(3, 0) || code[count - 1] != D3DPS_END()) return E_INVALIDARG;
    targets_ = caps.NumSimultaneousRTs;
    return device->CreatePixelShader(code.get(), &shader_);
  }

  static bool Unsupported(HRESULT hr) noexcept {
    return hr == D3DERR_NOTAVAILABLE || hr == D3DERR_INVALIDCALL || hr == DXGI_ERROR_UNSUPPORTED
        || hr == DXGI_ERROR_INVALID_CALL || hr == E_INVALIDARG || hr == E_NOINTERFACE;
  }

  HRESULT Normalize(IDirect3DDevice9* device, IDirect3DTexture9* texture, bool reversed,
                    bool full_precision, bool& float_only, std::span<const uint8_t> bytes,
                    const auto& allocate, bool graph = false) noexcept {
    Microsoft::WRL::ComPtr<IDirect3DDevice9> owner;
    Microsoft::WRL::ComPtr<IDirect3DSurface9> surface;
    D3DSURFACE_DESC desc{};
    if (!texture || texture->GetLevelCount() != 1 || FAILED(texture->GetLevelDesc(0, &desc))
        || !internal::Supported(desc, width_, height_) || FAILED(texture->GetDevice(&owner))
        || owner.Get() != device || FAILED(texture->GetSurfaceLevel(0, &surface))) return S_FALSE;
    HRESULT hr = S_OK;
    if (!shader_ && FAILED(hr = Initialize(device, bytes))) return hr;
    internal::DrawState state;
    if (FAILED(hr = state.Save(device, graph ? nullptr : surface.Get(), targets_, pure_))) return hr;
    IDirect3DSurface9* target = nullptr;
    if (!full_precision && !float_only) {
      hr = allocate(DXGI_FORMAT_R16_FLOAT, &target);
      if (Unsupported(hr)) float_only = true;
    }
    if (full_precision || float_only) hr = allocate(DXGI_FORMAT_R32_FLOAT, &target);
    if (FAILED(hr)) return hr;
    hr = state.Draw(device, texture, target, shader_.Get(), width_, height_, reversed);
    const auto restored = state.Restore(device);
    return FAILED(restored) ? restored : hr;
  }

 public:
  Converter() = default;
  Converter(UINT width, UINT height) noexcept : width_(width), height_(height) {}
  HRESULT Error() const noexcept { return error_; }
  void DropSnapshot() noexcept { snapshot_ = {}; }

  // The 9On12 hand-off borrows the existing normalized render target
  // during this Present. Consume the same one-shot ticket as the Ex relay.
  IDirect3DSurface9* TakeSnapshot9(IDirect3DDevice9* device, const auto& candidate) noexcept {
    return MatchesSnapshot(device, candidate, std::exchange(snapshot_.ticket, 0)) ? snapshot_.target.Get() : nullptr;
  }

  // Match the original INTZ identity after TakeSnapshot9 lends its
  // pre-clear copy. This value is never an owned or dereferenceable pointer.
  uintptr_t SnapshotTexture9() const noexcept { return snapshot_.texture_id; }

  bool IsSnapshot9(IDirect3DSurface9* surface) const noexcept {
    return surface && snapshot_.target.Get() == surface;
  }

  // Called before the application's destructive Clear. Do not start or
  // end a scene. A failed attempt cannot authorize an older snapshot.
  bool Capture(IDirect3DDevice9* device, IDirect3DTexture9* texture, bool reversed, uint64_t ticket,
               bool full_precision, std::span<const uint8_t> bytes) noexcept {
    snapshot_.ticket = 0;
    const auto now = GetTickCount64();
    if (!ticket || !device || !texture || !width_ || !height_ || now < snapshot_.retry) return false;
    const auto hr = Normalize(device, texture, reversed, full_precision || half_unsupported_, snapshot_.float_only,
        bytes, [&](DXGI_FORMAT format, IDirect3DSurface9** target) {
          const auto result = snapshot_.Allocate(device, width_, height_, format);
          if (SUCCEEDED(result)) *target = snapshot_.target.Get();
          return result;
        });
    if (hr != S_OK) {
      error_ = FAILED(hr) ? hr : E_INVALIDARG;
      if (FAILED(hr)) snapshot_.retry = now + 2000;
      return false;
    }
    snapshot_.ticket = ticket;
    snapshot_.device_id = reinterpret_cast<uintptr_t>(device);
    snapshot_.texture_id = reinterpret_cast<uintptr_t>(texture);
    snapshot_.reversed = reversed;
    error_ = S_OK;
    return true;
  }

  template <class Candidate>
  Ready Convert(IDirect3DDevice9* device, ID3D11Device* relay, Plane& plane, const Candidate& source,
                bool full_precision, std::span<const uint8_t> bytes,
                const Candidate& graph = {}, bool linked = false,
                const Candidate& other = {}, Alternate* spare = nullptr) noexcept {
    // Consume one ticket for the whole source picture. Keep the event's
    // camera and generation with it even when it matches the second read.
    const auto captured = std::exchange(snapshot_.ticket, 0);
    const auto saved = snapshot_.texture_id;
    if (spare) spare->depth = {};
    const bool pair = spare && graph && other && graph.texture.Get() != other.texture.Get();
    const bool swap = other && (!graph || (pair && internal::SameIntz(source, other, captured, saved)));
    const auto& first = swap ? other : graph;
    auto primary = internal::Choose(source, first, linked || pair, captured, saved,
        [&](const Candidate& candidate, bool from_graph) {
          auto result = ConvertOne(device, relay, plane, candidate, full_precision, bytes, captured,
                                   from_graph, from_graph ? graph_retry_ : retry_);
          if (result.texture && (from_graph || internal::SameIntz(source, first, captured, saved))) {
            result.graph_key = first.generation;
          }
          return result;
        });
    if (pair) {
      const auto& second = swap ? graph : other;
      spare->depth = ConvertOne(device, relay, spare->plane, second, full_precision, bytes,
                                captured, true, alternate_retry_);
      if (spare->depth.texture) spare->depth.graph_key = second.generation;
    }
    return primary;
  }

 private:
  Ready ConvertOne(IDirect3DDevice9* device, ID3D11Device* relay, Plane& plane, const auto& source,
                   bool full_precision, std::span<const uint8_t> bytes, uint64_t captured, bool graph,
                   ULONGLONG& retry) noexcept {
    const auto now = GetTickCount64();
    if (!device || !relay || !source || !source.generation || source.min_depth != 0 || source.max_depth != 1
        || !width_ || !height_) return {};
    if (auto* texture = source.texture.Get()) {
      if (now < retry) return {};
      const auto hr = Normalize(device, texture, source.reversed, full_precision, half_unsupported_, bytes,
          [&](DXGI_FORMAT format, IDirect3DSurface9** target) {
            const auto result = plane.Allocate(device, relay, width_, height_, format);
            if (SUCCEEDED(result)) *target = plane.target_.Get();
            return result;
          }, graph);
      if (FAILED(hr)) {
        error_ = hr;
        retry = now + 2000;
      }
      if (hr != S_OK) return {};
    } else if constexpr (requires { source.snapshot_ticket; }) {
      if (!MatchesSnapshot(device, source, captured) || (full_precision && snapshot_.format != DXGI_FORMAT_R32_FLOAT)) return {};
      auto hr = plane.Allocate(device, relay, width_, height_, snapshot_.format);
      if (SUCCEEDED(hr)) {
        hr = device->StretchRect(snapshot_.target.Get(), nullptr, plane.target_.Get(), nullptr, D3DTEXF_NONE);
      }
      if (FAILED(hr)) {
        error_ = hr;
        if (snapshot_.format == DXGI_FORMAT_R16_FLOAT && Unsupported(hr)) snapshot_.float_only = true;
        else snapshot_.retry = now + 2000;
        return {};
      }
    } else {
      return {};
    }
    plane.used_ = now;
    error_ = S_OK;
    return {.texture = plane.opened_.Get(), .format = plane.format_, .generation = source.generation,
            .reversed = source.reversed, .min_depth = source.min_depth, .max_depth = source.max_depth,
            .camera = source.camera, .before_clear = !source.texture};
  }
};

}  // namespace renodx::addons::dlss5::bridge::depth9
