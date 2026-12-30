/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d11.h>
#include <wrl/client.h>

#include <array>
#include <bit>
#include <cstdint>

#include "source_depth.hpp"

namespace nr::test::source {

// Normal D3D11 draws, constants and history. The application has no knowledge
// of the add-on's shader identities, graph, capture callbacks or transport.
class Dx11SceneFields {
  template <class T> using Ptr = Microsoft::WRL::ComPtr<T>;
  using Row = std::array<float, 4>;
  struct Image {
    Ptr<ID3D11Texture2D> texture;
    Ptr<ID3D11ShaderResourceView> srv;
    Ptr<ID3D11RenderTargetView> rtv;
    Ptr<ID3D11UnorderedAccessView> uav;
  };
  struct Geometry { Row bounds, tile; };
  struct Constants {
    std::array<Row, 29> globals;
    std::array<Row, 136> view;
  };

  static constexpr char MATERIAL[] = R"(
    cbuffer Geometry : register(b0) { float4 bounds; float4 tile; }
    Texture2D<float4> picture : register(t0);
    void main(float4 p : SV_Position, out float4 color : SV_Target0, out float2 velocity : SV_Target1) {
      uint w, h;
      picture.GetDimensions(w, h);
      color = picture[uint2(p.xy)];
      bool corner = (p.x < 32 || p.x >= w - 32) && (p.y < 32 || p.y >= h - 32);
      bool stamp = p.x >= 40 && p.x < 232 && p.y >= 8 && p.y < 24;
      // Explicit zero velocity for screen marks, cleared sentinel for camera-only pixels.
      velocity = float2(0, 0);
      if (corner || stamp || p.z > 0.5)
        velocity = 32767.0 / 65535.0 + float2(corner || stamp ? 0 : -0.499 * tile.z, 0);
    }
  )";
  static constexpr char TEMPORAL[] = R"(
    Texture2D<float4> exposure : register(t0);
    Texture2D<float4> scene : register(t1);
    Texture2D<float> depth : register(t2);
    Texture2D<float2> velocity : register(t3);
    Texture2D<float4> history : register(t4);
    RWTexture2D<float4> result : register(u0);
    cbuffer Globals : register(b0) { float4 g[29]; }
    cbuffer View : register(b1) { float4 v[136]; }
    [numthreads(8,8,1)]
    void main(uint3 tid : SV_DispatchThreadID) {
      uint2 pixel = tid.xy;
      if (any(pixel >= uint2(g[27].xy))) return;
      float2 uv = (pixel + 0.5 - g[28].xy) * g[27].zw;
      float2 ndc = uv * float2(2,-2) + float2(-1,1);
      float4 prev = ndc.x * v[122] + ndc.y * v[123] + depth[pixel] * v[124] + v[125];
      float2 old = prev.xy / prev.w * float2(0.5,-0.5) + 0.5;
      float2 packed = velocity[pixel];
      if (packed.x > 0) old = uv + (packed - 32767.0 / 65535.0) * float2(-0.5,0.5) / 0.2495;
      float4 color = scene[pixel] * exposure[uint2(0,0)].x * v[135].z;
      if (!asuint(g[0].z) && all(old >= 0) && all(old < 1)) {
        float4 prior = history[uint2(old * g[21].xy)] * g[0].x;
        if (all(abs(color.rgb - prior.rgb) < 0.06)) color = lerp(color, prior, 0.25);
      }
      result[pixel] = color;
    }
  )";
  static constexpr char DISPLAY[] = R"(
    Texture2D<float4> image : register(t0);
    float4 main(float4 p : SV_Position) : SV_Target { return image[uint2(p.xy)]; }
  )";

  template <size_t N>
  static Ptr<ID3DBlob> Compile(const char (&source)[N], const char* profile) {
    Ptr<ID3DBlob> code, errors;
    const auto hr = D3DCompile(source, N - 1, "scene_fields", nullptr, nullptr, "main", profile,
                               D3DCOMPILE_ENABLE_STRICTNESS, 0, &code, &errors);
    if (FAILED(hr) && errors) std::fputs(static_cast<const char*>(errors->GetBufferPointer()), stderr);
    CheckHr(hr, "Compile DX11 scene fields");
    return code;
  }

 public:
  using Counts = SceneFieldCounts;
  Counts Submitted() const { return counts_; }
  void Cut() { cut_ = true; }

  static void CheckShaders() {
    DepthScene::Compile(false, true, false, "vs_5_0", true);
    Compile(MATERIAL, "ps_5_0");
    Compile(TEMPORAL, "cs_5_0");
    Compile(DISPLAY, "ps_5_0");
  }

  void Resize(ID3D11Device* device, Size size) {
    const auto image = [&](DXGI_FORMAT format, UINT flags) {
      Image out;
      const bool dsv = (flags & D3D11_BIND_DEPTH_STENCIL) != 0;
      const bool unit = format == DXGI_FORMAT_R32G32B32A32_FLOAT;
      D3D11_TEXTURE2D_DESC desc{.Width = unit ? 1u : size.width, .Height = unit ? 1u : size.height,
                                .MipLevels = 1, .ArraySize = 1, .Format = format, .SampleDesc = {.Count = 1},
                                .BindFlags = flags | D3D11_BIND_SHADER_RESOURCE};
      const Row exposure{1, 1, 1, 1};
      const D3D11_SUBRESOURCE_DATA data{exposure.data(), sizeof(Row), 0};
      CheckHr(device->CreateTexture2D(&desc, unit ? &data : nullptr, &out.texture), "Scene texture");
      D3D11_SHADER_RESOURCE_VIEW_DESC view{.Format = dsv ? DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS : format,
                                           .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D};
      view.Texture2D.MipLevels = 1;
      CheckHr(device->CreateShaderResourceView(out.texture.Get(), &view, &out.srv), "Scene SRV");
      if (flags & D3D11_BIND_RENDER_TARGET)
        CheckHr(device->CreateRenderTargetView(out.texture.Get(), nullptr, &out.rtv), "Scene MRT");
      if (flags & D3D11_BIND_UNORDERED_ACCESS)
        CheckHr(device->CreateUnorderedAccessView(out.texture.Get(), nullptr, &out.uav), "Scene UAV");
      return out;
    };
    picture_ = image(DXGI_FORMAT_B8G8R8A8_UNORM, 0);
    color_ = image(DXGI_FORMAT_R16G16B16A16_FLOAT, D3D11_BIND_RENDER_TARGET);
    velocity_ = image(DXGI_FORMAT_R16G16_UNORM, D3D11_BIND_RENDER_TARGET);
    depth_ = image(DXGI_FORMAT_R32G8X24_TYPELESS, D3D11_BIND_DEPTH_STENCIL);
    D3D11_DEPTH_STENCIL_VIEW_DESC view{.Format = DXGI_FORMAT_D32_FLOAT_S8X24_UINT,
                                       .ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D};
    CheckHr(device->CreateDepthStencilView(depth_.texture.Get(), &view, dsv_.ReleaseAndGetAddressOf()), "Scene DSV");
    for (auto& h : history_) h = image(DXGI_FORMAT_R16G16B16A16_FLOAT, D3D11_BIND_UNORDERED_ACCESS);
    cut_ = true;
    if (vs_) return;
    exposure_ = image(DXGI_FORMAT_R32G32B32A32_FLOAT, 0);
    auto code = DepthScene::Compile(false, true, false, "vs_5_0", true);
    CheckHr(device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &vs_), "Scene VS");
    code = Compile(MATERIAL, "ps_5_0");
    CheckHr(device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &material_), "Scene PS");
    code = Compile(TEMPORAL, "cs_5_0");
    CheckHr(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &taa_), "Scene CS");
    code = Compile(DISPLAY, "ps_5_0");
    CheckHr(device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &display_), "Display PS");
    CD3D11_DEPTH_STENCIL_DESC state(D3D11_DEFAULT);
    state.DepthFunc = D3D11_COMPARISON_GREATER;
    CheckHr(device->CreateDepthStencilState(&state, &state_), "Scene depth");
    const auto buffer = [&](UINT bytes, ID3D11Buffer** target) {
      D3D11_BUFFER_DESC desc{.ByteWidth = bytes, .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
      CheckHr(device->CreateBuffer(&desc, nullptr, target), "Scene constants");
    };
    buffer(sizeof(Geometry), &geometry_);
    buffer(sizeof(Constants::globals), &globals_);
    buffer(sizeof(Constants::view), &view_);
  }

  void Draw(ID3D11Device* device, ID3D11DeviceContext* ctx, ID3D11Texture2D* target, Size size,
            const void* pixels, UINT pitch, uint32_t pan) {
    const float w = static_cast<float>(size.width), h = static_cast<float>(size.height);
    const float phase = (counts_.frames & 1) ? .25f : -.25f;
    const float jitter = phase * 2 / w;
    const auto box = Pattern::Foreground(size, pan);
    const float motion = cut_ ? 0 : (static_cast<float>(left_) - static_cast<float>(box.left)) / w;
    const float scroll = cut_ ? 0 : (static_cast<float>(pan) - static_cast<float>(pan_)) / w;
    Geometry geometry{DepthScene::Bounds(size, box), {0, 0, motion, 0}};
    geometry.bounds[0] += jitter;
    geometry.bounds[2] += jitter;
    ctx->UpdateSubresource(picture_.texture.Get(), 0, nullptr, pixels, pitch, 0);
    const D3D11_VIEWPORT viewport{0, 0, w, h, 0, 1};
    ctx->RSSetState(nullptr);
    ctx->RSSetViewports(1, &viewport);
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    ctx->VSSetShader(vs_.Get(), nullptr, 0);
    ctx->PSSetShader(material_.Get(), nullptr, 0);
    ctx->PSSetShaderResources(0, 1, picture_.srv.GetAddressOf());
    ctx->VSSetConstantBuffers(0, 1, geometry_.GetAddressOf());
    ctx->PSSetConstantBuffers(0, 1, geometry_.GetAddressOf());
    ID3D11RenderTargetView* mrt[]{color_.rtv.Get(), velocity_.rtv.Get()};
    ctx->OMSetRenderTargets(2, mrt, dsv_.Get());
    ctx->OMSetDepthStencilState(state_.Get(), 0);
    ctx->ClearDepthStencilView(dsv_.Get(), D3D11_CLEAR_DEPTH, 0, 0);
    // Disjoint strips, each with a near moving object and an occluded distant layer.
    for (int i = 0; i < 16; ++i) {
      geometry.tile[0] = .125f * i - 1;
      geometry.tile[1] = geometry.tile[0] + .125f;
      ctx->UpdateSubresource(geometry_.Get(), 0, nullptr, &geometry, 0, 0);
      ctx->DrawInstanced(4, 2, 0, 0);
    }
    ctx->OMSetRenderTargets(0, nullptr, nullptr);
    ctx->OMSetDepthStencilState(nullptr, 0);

    Constants cb{};
    auto& g = cb.globals;
    auto& v = cb.view;
    g[0] = {1, 0, std::bit_cast<float>(static_cast<uint32_t>(cut_)), 0};
    g[19] = g[21] = g[23] = g[27] = v[130] = {w, h, 1 / w, 1 / h};
    g[20] = std::bit_cast<Row>(std::array{0u, 0u, size.width - 1, size.height - 1});
    g[22] = {.5f / w, .5f / h, 1 - .5f / w, 1 - .5f / h};
    g[24] = {0, 0, w, h};
    g[28] = {phase, 0, 1, 1};
    for (size_t row : {28u, 32u}) {
      v[row] = {1, 0, 0, 0};
      v[row + 1] = {0, w / h, 0, 0};
      v[row + 2] = {0, 0, 0, 1};
      v[row + 3] = {0, 0, 1, 0};
    }
    v[30][0] = jitter;
    v[122] = {1, 0, 0, 0};
    v[123] = {0, 1, 0, 0};
    v[124] = {2 * scroll / .2f, 0, 1, 0};  // The distant texture scrolls by +pan in source coordinates.
    v[125] = {0, 0, 0, 1};
    v[126] = {jitter, 0, cut_ ? 0 : previous_jitter_, 0};
    v[135] = {0, 1, 1, 0};

    ctx->UpdateSubresource(globals_.Get(), 0, nullptr, g.data(), 0, 0);
    ctx->UpdateSubresource(view_.Get(), 0, nullptr, v.data(), 0, 0);
    ID3D11Buffer* buffers[]{globals_.Get(), view_.Get()};
    ctx->CSSetConstantBuffers(0, 2, buffers);
    auto& write = history_[counts_.frames & 1];
    auto& read = history_[(counts_.frames & 1) ^ 1];
    ID3D11ShaderResourceView* inputs[]{exposure_.srv.Get(), color_.srv.Get(), depth_.srv.Get(),
                                       velocity_.srv.Get(), read.srv.Get()};
    ctx->CSSetShader(taa_.Get(), nullptr, 0);
    ctx->CSSetShaderResources(0, 5, inputs);
    ctx->CSSetUnorderedAccessViews(0, 1, write.uav.GetAddressOf(), nullptr);
    ctx->Dispatch((size.width + 7) / 8, (size.height + 7) / 8, 1);
    ID3D11UnorderedAccessView* none = nullptr;
    ID3D11ShaderResourceView* empty[5]{};
    ctx->CSSetUnorderedAccessViews(0, 1, &none, nullptr);
    ctx->CSSetShaderResources(0, 5, empty);

    Ptr<ID3D11RenderTargetView> output;
    CheckHr(device->CreateRenderTargetView(target, nullptr, &output), "Scene backbuffer");
    ctx->OMSetRenderTargets(1, output.GetAddressOf(), nullptr);
    geometry = {{-1, 1, 1, -1}, {-1, 1, 0, 0}};
    ctx->UpdateSubresource(geometry_.Get(), 0, nullptr, &geometry, 0, 0);
    ctx->PSSetShader(display_.Get(), nullptr, 0);
    ctx->PSSetShaderResources(0, 1, write.srv.GetAddressOf());
    ctx->Draw(4, 0);
    ctx->PSSetShaderResources(0, 1, empty);
    ctx->OMSetRenderTargets(0, nullptr, nullptr);
    ++counts_.frames;
    counts_.resets += cut_;
    previous_jitter_ = jitter;
    left_ = box.left;
    pan_ = pan;
    cut_ = false;
  }

 private:
  Counts counts_;
  bool cut_ = true;
  float previous_jitter_ = 0;
  uint32_t left_ = 0, pan_ = 0;
  Image picture_, color_, velocity_, depth_, exposure_, history_[2];
  Ptr<ID3D11DepthStencilView> dsv_;
  Ptr<ID3D11DepthStencilState> state_;
  Ptr<ID3D11VertexShader> vs_;
  Ptr<ID3D11PixelShader> material_, display_;
  Ptr<ID3D11ComputeShader> taa_;
  Ptr<ID3D11Buffer> geometry_, globals_, view_;
};

}  // namespace nr::test::source
