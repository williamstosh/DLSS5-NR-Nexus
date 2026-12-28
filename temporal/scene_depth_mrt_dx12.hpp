/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <algorithm>
#include <array>
#include <optional>
#include <span>

#include "../third_party/mfg-unlocker/source/native/scene_feed/d3d12_bindings.h"
#include "scene_depth_copy_dx12.hpp"

namespace renodx::addons::dlss5::temporal_backend::standalone_camera_source::mrt {

namespace shader = ::scene_feed::d3d12_bindings;

// Adapted from MFG Unlocker v1.8.2 (Michael Robles, MIT), live_d3d12.cpp
// shader declaration collection, typed render targets and NoteColourTargets.
// The application must have created this pipeline successfully. Unknown or
// directly indexed bindings cannot establish the absence of texture writes.
inline bool NoStorageWrites(const D3D12_SHADER_BYTECODE& code) {
  uint32_t bytes = 0;
  const auto* dxil = shader::FindPart(code.pShaderBytecode, code.BytecodeLength, shader::FourCC('D', 'X', 'I', 'L'), bytes);
  const auto* program = shader::FindPart(code.pShaderBytecode, code.BytecodeLength, shader::FourCC('S', 'H', 'E', 'X'), bytes);
  if (!program) {
    program = shader::FindPart(code.pShaderBytecode, code.BytecodeLength, shader::FourCC('S', 'H', 'D', 'R'), bytes);
  }
  std::array<shader::ShaderRegisters, 32> ranges{};
  uint32_t count = 0;
  if (dxil) {
    const auto* features = shader::FindPart(code.pShaderBytecode, code.BytecodeLength, shader::FourCC('S', 'F', 'I', '0'), bytes);
    // Direct resource/sampler heap indexing bypasses reflected tables.
    if (!features || bytes != 8 || (shader::ReadWord(features) & 0x06000000u)) return false;
    const auto* psv = shader::FindPart(code.pShaderBytecode, code.BytecodeLength, shader::FourCC('P', 'S', 'V', '0'), bytes);
    if (!shader::ReadPsv(psv, bytes, ranges.data(), static_cast<uint32_t>(ranges.size()), count)) return false;
  } else if (!shader::ReadTokens(program, bytes, ranges.data(), static_cast<uint32_t>(ranges.size()), count)) {
    return false;
  }
  return std::ranges::none_of(std::span(ranges).first(count), [](const auto& range) {
    return range.kind == shader::Register::eWrite;
  });
}

inline bool Color(DXGI_FORMAT format) {
  return format == DXGI_FORMAT_R8G8B8A8_UNORM || format == DXGI_FORMAT_B8G8R8A8_UNORM
      || format == DXGI_FORMAT_R10G10B10A2_UNORM || format == DXGI_FORMAT_R16G16B16A16_FLOAT;
}

inline bool Auxiliary(DXGI_FORMAT format) {
  return format == DXGI_FORMAT_R16G16_FLOAT || format == DXGI_FORMAT_R32G32_FLOAT
      || format == DXGI_FORMAT_R16G16B16A16_SNORM || format == DXGI_FORMAT_R16G16_SNORM
      || format == DXGI_FORMAT_R16G16_UNORM || format == DXGI_FORMAT_R16G16B16A16_UNORM;
}

inline bool Whole(const D3D12_RESOURCE_DESC& desc) {
  return desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && desc.DepthOrArraySize == 1
      && desc.MipLevels == 1 && desc.SampleDesc.Count == 1 && (desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET)
      && !(desc.Flags & (D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS | D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS
                        | D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER));
}

struct Pipeline {
  DXGI_FORMAT color = DXGI_FORMAT_UNKNOWN, auxiliary = DXGI_FORMAT_UNKNOWN;
  bool reversed = false;
};

inline constexpr GUID kPipelineTag = {0xee61b730, 0x388c, 0x469b, {0x8d, 0x8d, 0xd7, 0xc7, 0xe5, 0xa5, 0x79, 0x6e}};

inline void Register(ID3D12PipelineState* state, const D3D12_GRAPHICS_PIPELINE_STATE_DESC& desc) {
  const auto& depth = desc.DepthStencilState;
  if (!state || desc.NumRenderTargets != 2 || !Color(desc.RTVFormats[0]) || !Auxiliary(desc.RTVFormats[1])
      || !scene_feed::dx12::SceneDepthView(desc.DSVFormat) || desc.SampleDesc.Count != 1 || !(desc.SampleMask & 1)
      || desc.PrimitiveTopologyType != D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE
      || desc.BlendState.AlphaToCoverageEnable || (desc.BlendState.RenderTarget[0].RenderTargetWriteMask & 7) != 7
      || desc.HS.BytecodeLength || desc.DS.BytecodeLength || desc.GS.BytecodeLength
      || desc.StreamOutput.NumEntries || !depth.DepthEnable || depth.DepthWriteMask != D3D12_DEPTH_WRITE_MASK_ALL) return;
  const bool reversed = depth.DepthFunc == D3D12_COMPARISON_FUNC_GREATER || depth.DepthFunc == D3D12_COMPARISON_FUNC_GREATER_EQUAL;
  if (!reversed && depth.DepthFunc != D3D12_COMPARISON_FUNC_LESS && depth.DepthFunc != D3D12_COMPARISON_FUNC_LESS_EQUAL) return;
  if (!desc.VS.BytecodeLength || !desc.PS.BytecodeLength || !NoStorageWrites(desc.VS) || !NoStorageWrites(desc.PS)) return;
  const Pipeline metadata{desc.RTVFormats[0], desc.RTVFormats[1], reversed};
  state->SetPrivateData(kPipelineTag, sizeof(metadata), &metadata);
}

inline std::optional<Pipeline> Binding(ID3D12Object* object) {
  if (!object) return {};
  Pipeline result;
  UINT size = sizeof(result);
  if (FAILED(object->GetPrivateData(kPipelineTag, &size, &result)) || size != sizeof(result)) return {};
  return result;
}

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_camera_source::mrt
