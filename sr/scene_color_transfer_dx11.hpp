/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <array>
#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include "../dx11_context_state.hpp"

namespace renodx::addons::dlss5::sr::scene_dx11::internal {
using Microsoft::WRL::ComPtr;

struct SceneColorTransfer {
  ComPtr<ID3D11VertexShader> vertex;
  std::array<ComPtr<ID3D11PixelShader>, 4> pixel;
  ComPtr<ID3DDeviceContextState> state;
  enum Transfer : UINT { COPY, DECODE, ENCODE, RESAMPLE };

  bool Convert(ID3D11DeviceContext* context, ID3D11ShaderResourceView* source, ID3D11RenderTargetView* destination,
               UINT x, UINT y, Transfer mode) noexcept {
    ComPtr<ID3D11DeviceContext1> immediate;
    if (FAILED(context->QueryInterface(IID_PPV_ARGS(&immediate)))) return false;
    if (!state || !vertex || !pixel[mode]) {
      ComPtr<ID3D11Device1> device;
      ComPtr<ID3D11Device> base;
      context->GetDevice(&base);
      if (FAILED(base.As(&device))) return false;
      const auto level = device->GetFeatureLevel();
      if (!state && FAILED(device->CreateDeviceContextState(dx11_context_state::Flags(base.Get()), &level, 1, D3D11_SDK_VERSION,
                                                           __uuidof(ID3D11Device), nullptr, &state))) return false;
      static constexpr char SHADER[] = R"hlsl(
Texture2D<float4> image : register(t0);
struct Vertex { float4 pos : SV_Position; float2 uv : TEXCOORD; };
Vertex VS(uint i : SV_VertexID) {
  float2 uv = float2((i << 1) & 2, i & 2);
  Vertex v = { float4(uv * float2(2, -2) + float2(-1, 1), 0, 1), uv };
  return v;
}
float4 PS(Vertex v) : SV_Target {
#if MODE == 3
  uint w, h;
  image.GetDimensions(w, h);
  return image.Load(int3(min(uint2(v.uv * uint2(w, h)), uint2(w - 1, h - 1)), 0));
#else
  float4 value = image.Load(int3(v.pos.xy, 0));
#if MODE == 1
  const float3 hi = pow(max((value.rgb + .055) / 1.055, 0), 2.4);
  value.rgb = lerp(value.rgb / 12.92, hi, step(.04045, value.rgb));
#elif MODE == 2
  const float3 hi = 1.055 * pow(max(value.rgb, 0), 1.0 / 2.4) - .055;
  value.rgb = lerp(value.rgb * 12.92, hi, step(.0031308, value.rgb));
#endif
  return value;
#endif
}
)hlsl";
      const D3D_SHADER_MACRO defines[]{{"MODE", mode == DECODE ? "1" : mode == ENCODE ? "2" : mode == RESAMPLE ? "3" : "0"}, {}};
      ComPtr<ID3DBlob> code;
      if (!vertex && (FAILED(D3DCompile(SHADER, sizeof(SHADER) - 1, nullptr, defines, nullptr, "VS", "vs_5_0",
                                       D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, nullptr))
                      || FAILED(device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &vertex)))) {
        return false;
      }
      if (!pixel[mode] && (FAILED(D3DCompile(SHADER, sizeof(SHADER) - 1, nullptr, defines, nullptr, "PS", "ps_5_0",
                                             D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, code.ReleaseAndGetAddressOf(), nullptr))
          || FAILED(device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &pixel[mode])))) {
        return false;
      }
    }
    ComPtr<ID3DDeviceContextState> saved;
    immediate->SwapDeviceContextState(state.Get(), &saved);
    const D3D11_VIEWPORT viewport{.Width = float(x), .Height = float(y), .MaxDepth = 1.f};
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->RSSetViewports(1, &viewport);
    context->VSSetShader(vertex.Get(), nullptr, 0);
    context->PSSetShader(pixel[mode].Get(), nullptr, 0);
    context->PSSetShaderResources(0, 1, &source);
    context->OMSetRenderTargets(1, &destination, nullptr);
    context->Draw(3, 0);
    ID3D11ShaderResourceView* empty = nullptr;
    context->PSSetShaderResources(0, 1, &empty);
    context->OMSetRenderTargets(0, nullptr, nullptr);
    immediate->SwapDeviceContextState(saved.Get(), nullptr);
    return true;
  }
};
}  // namespace renodx::addons::dlss5::sr::scene_dx11::internal
