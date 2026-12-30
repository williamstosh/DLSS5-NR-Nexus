// Luma Framework, Copyright (c) 2024+ Filippo Tarpini.
// Non-commercial Luma License. See ../database/sources/luma-license.md.
// https://github.com/Filoppi/Luma-Framework/blob/78405c46ec4284362dccd22bf12d4e78287a30c7/Source/Games/Unreal%20Engine/main.cpp
// Extracts from the compute branch of OnDrawOrDispatch (2240-2309,
// 2375-2387, 2407-2442, 2509-2515). WRL replaces Luma's com_ptr. The
// fixture supplies a known TAA candidate, dimensions and an immediate
// context. No shader, map hooks, SR evaluation or game state is included.
#pragma once

#include <d3d11.h>
#include <wrl/client.h>

#include <array>
#include <cfloat>
#include <cmath>

namespace capture_cost::luma {

using Microsoft::WRL::ComPtr;

struct Slots {
  int color = -1, depth = -1, velocity = -1;
  bool operator==(const Slots&) const = default;
};

inline Slots Locate(ID3D11DeviceContext* context, UINT width, UINT height) {
  std::array<ID3D11ShaderResourceView*, 16> inputs{};
  context->CSGetShaderResources(0, static_cast<UINT>(inputs.size()), inputs.data());
  Slots slots;
  unsigned colors = 0, depths = 0, velocities = 0;
  const float aspect = static_cast<float>(width) / height;
  for (int i = 0; i < static_cast<int>(inputs.size()); ++i) {
    ComPtr<ID3D11ShaderResourceView> view;
    view.Attach(inputs[i]);
    if (!view) continue;
    ComPtr<ID3D11Resource> resource;
    view->GetResource(&resource);
    if (!resource) continue;
    D3D11_RESOURCE_DIMENSION type;
    resource->GetType(&type);
    if (type != D3D11_RESOURCE_DIMENSION_TEXTURE2D) continue;
    ComPtr<ID3D11Texture2D> texture = static_cast<ID3D11Texture2D*>(resource.Get());
    D3D11_TEXTURE2D_DESC desc;
    texture->GetDesc(&desc);
    if (std::fabs(static_cast<float>(desc.Width) / desc.Height - aspect) > FLT_EPSILON
        || desc.Width < width || desc.Height < height) continue;
    switch (desc.Format) {
      case DXGI_FORMAT_R11G11B10_FLOAT:
      case DXGI_FORMAT_R16G16B16A16_FLOAT:
        ++colors;
        if (slots.color == -1) slots.color = i;
        break;
      case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
      case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
      case DXGI_FORMAT_R24G8_TYPELESS:
      case DXGI_FORMAT_R32G8X24_TYPELESS:
      case DXGI_FORMAT_D24_UNORM_S8_UINT:
      case DXGI_FORMAT_D16_UNORM:
        ++depths;
        if (slots.depth == -1) slots.depth = i;
        break;
      case DXGI_FORMAT_R16G16_UNORM:
      case DXGI_FORMAT_R16G16B16A16_UNORM:
        ++velocities;
        if (slots.velocity == -1) slots.velocity = i;
        break;
      default:
        break;
    }
  }
  return colors >= 2 && depths && velocities ? slots : Slots{};
}

// Call only after Locate has returned all three input registers.
inline bool Read(ID3D11DeviceContext* context, const Slots& slots, UINT width, UINT height,
                 const std::array<ID3D11Resource*, 4>& expected) {
  std::array<ID3D11ShaderResourceView*, 16> inputs{};
  std::array<ID3D11UnorderedAccessView*, D3D11_PS_CS_UAV_REGISTER_COUNT> outputs{};
  context->CSGetShaderResources(0, static_cast<UINT>(inputs.size()), inputs.data());
  context->CSGetUnorderedAccessViews(0, static_cast<UINT>(outputs.size()), outputs.data());
  std::array<ComPtr<ID3D11ShaderResourceView>, 16> srvs;
  std::array<ComPtr<ID3D11UnorderedAccessView>, D3D11_PS_CS_UAV_REGISTER_COUNT> uavs;
  for (size_t i = 0; i < inputs.size(); ++i) srvs[i].Attach(inputs[i]);
  for (size_t i = 0; i < outputs.size(); ++i) uavs[i].Attach(outputs[i]);
  if (!srvs[slots.color] || !srvs[slots.depth] || !srvs[slots.velocity] || !uavs[0]) return false;
  ComPtr<ID3D11Resource> output, color, depth, motion;
  uavs[0]->GetResource(&output);
  ComPtr<ID3D11Texture2D> texture;
  if (FAILED(output.As(&texture))) return false;
  D3D11_TEXTURE2D_DESC desc;
  texture->GetDesc(&desc);
  if ((desc.Width != width || desc.Height != height)
      && std::fabs(static_cast<float>(desc.Width) / desc.Height - static_cast<float>(width) / height) > FLT_EPSILON) {
    return false;
  }
  srvs[slots.color]->GetResource(&color);
  srvs[slots.depth]->GetResource(&depth);
  srvs[slots.velocity]->GetResource(&motion);
  return std::array{color.Get(), depth.Get(), motion.Get(), output.Get()} == expected;
}

}  // namespace capture_cost::luma
