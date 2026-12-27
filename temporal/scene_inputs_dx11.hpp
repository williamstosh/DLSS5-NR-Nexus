/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d11_1.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include <include/reshade.hpp>
#if __has_include(<utils/hash.hpp>)
#include <utils/hash.hpp>
#else
#include "../../../utils/hash.hpp"
#endif

namespace renodx::addons::dlss5::scene_feed::dx11 {

using Microsoft::WRL::ComPtr;

enum class Kind : uint8_t { OTHER, COLOR, DEPTH, MOTION };

struct Surface {
  uint64_t id = 0;
  uint32_t slot = 0, mip = 0, width = 0, height = 0;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  DXGI_FORMAT storage = DXGI_FORMAT_UNKNOWN;
  Kind kind = Kind::OTHER;
  bool depth_stencil = false;
};

struct Shader {
  uint32_t crc32 = 0;
  uint32_t size = 0;
  std::array<uint32_t, 3> threads{};
  std::bitset<D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT> textures;
  std::bitset<D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT> buffers;
  bool reflected = false;
};

struct Frame {
  uint64_t sequence = 0, epoch = 0;
  uint32_t width = 0, height = 0;
};

// A format and a binding identify candidates only. Neither proves how the shader
// decodes a surface, whether a branch samples it, or which color is current.
struct Pass {
  Frame frame;
  uint64_t qpc = 0;
  uint32_t index = 0;
  bool compute = false;
  Shader shader;
  std::array<uint32_t, 3> groups{};
  D3D11_VIEWPORT viewport{};
  std::array<Surface, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT> inputs;
  std::array<Surface, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> outputs;
  uint32_t input_count = 0, output_count = 0;
  uint32_t colors = 0, depths = 0, motions = 0;
  bool other_views = false;
};

struct Resources {
  std::array<std::byte, 29 * 16> globals;
  std::array<std::byte, 145 * 16> view;
  bool constants_valid = false;
  bool globals_valid = false, view_valid = false;
  // Binding metadata names the live CS b1 range, even when a write map
  // prevents a CPU copy. A COM reference does not preserve its contents.
  bool view_bound = false;
  uint32_t view_bytes = 0, view_offset = 0, view_size = 0;
  ComPtr<ID3D11Buffer> view_buffer;
  // Compact arrays follow Pass::inputs and Pass::outputs, not register numbers.
  std::array<ComPtr<ID3D11Texture2D>, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT> inputs;
  std::array<ComPtr<ID3D11Texture2D>, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> outputs;
};

namespace internal {

inline constexpr GUID SHADER_KEY = {0x7776d4bd, 0x82b1, 0x4773, {0xab, 0x92, 0x29, 0x58, 0xe4, 0x7d, 0xa1, 0x7b}};
inline constexpr GUID SURFACE_KEY = {0x873dc7fa, 0x2cc1, 0x4ae3, {0x84, 0x1f, 0xa3, 0x16, 0xfd, 0x19, 0x50, 0xa2}};

inline void TagShader(ID3D11DeviceChild* native, const void* code, size_t size, bool compute) noexcept {
  if (native == nullptr || code == nullptr || size < 32 || size > UINT32_MAX) return;
  Shader shader{};
  UINT bytes = sizeof(shader);
  if (SUCCEEDED(native->GetPrivateData(SHADER_KEY, &bytes, &shader)) && bytes == sizeof(shader)) return;
  shader.size = static_cast<uint32_t>(size);
  shader.crc32 = utils::hash::ComputeCRC32(static_cast<const uint8_t*>(code), size);
  // A stripped SM4/5 shader can report successful reflection and zero bound
  // resources. Its executable declarations still carry the register numbers.
  const auto word = [code](size_t offset) {
    uint32_t value;
    std::memcpy(&value, static_cast<const uint8_t*>(code) + offset, sizeof(value));
    return value;
  };
  if (word(0) == 0x43425844 && word(24) == size && word(28) <= (size - 32) / 4) {
    for (size_t i = 0; i < word(28); ++i) {
      const size_t part = word(32 + i * 4);
      if (part > size - 16 || (word(part) != 0x52444853 && word(part) != 0x58454853)) continue;  // SHDR / SHEX
      const size_t length = word(part + 4);
      if (length < 8 || length > size - part - 8 || length % 4 != 0 || word(part + 12) != length / 4) break;
      const uint32_t model = word(part + 8) & 0xffff;
      if (model != 0x40 && model != 0x41 && model != 0x50) break;
      const size_t end = part + 8 + length;
      size_t cursor = part + 16;
      while (cursor < end) {
        const auto token = word(cursor);
        const auto opcode = token & 0x7ff;
        const auto count = (token >> 24) & 0x7f;
        if (count == 0 || count > (end - cursor) / 4) break;
        if (opcode == 0x58 || opcode == 0x59 || opcode == 0x9b) {
          if (count != 4 || (token >> 31) != 0) break;
          const auto slot = word(cursor + 8);
          if (opcode == 0x58) {  // dcl_resource
            if (slot >= shader.textures.size() || (word(cursor + 4) >> 12) != 0x107) break;
            shader.textures[slot] = true;
          } else if (opcode == 0x59) {  // dcl_constantbuffer
            if (slot >= shader.buffers.size() || (word(cursor + 4) >> 12) != 0x208) break;
            shader.buffers[slot] = true;
          } else if (compute) {  // dcl_thread_group
            shader.threads = {word(cursor + 4), word(cursor + 8), word(cursor + 12)};
          }
        }
        cursor += 4 * count;
      }
      shader.reflected = (cursor == end && shader.textures.any());
      break;
    }
  }
  native->SetPrivateData(SHADER_KEY, sizeof(shader), &shader);
}

inline bool SceneSize(const Frame& frame, uint32_t width, uint32_t height) {
  if (width == 0 || height == 0 || width * 4u < frame.width || height * 4u < frame.height) return false;
  const auto x = static_cast<uint64_t>(width) * frame.height;
  const auto y = static_cast<uint64_t>(height) * frame.width;
  return std::max(x, y) * 95 <= std::min(x, y) * 100;
}

inline bool ReadSurface(ID3D11View* view, const Frame& frame, uint32_t slot, uint32_t mip, DXGI_FORMAT format,
                        Surface* surface, ComPtr<ID3D11Texture2D>* texture) {
  ComPtr<ID3D11Resource> resource;
  view->GetResource(&resource);
  if (resource == nullptr || FAILED(resource.As(texture))) return false;
  D3D11_TEXTURE2D_DESC desc{};
  (*texture)->GetDesc(&desc);
  if (desc.SampleDesc.Count != 1 || desc.ArraySize != 1 || mip >= desc.MipLevels) return false;

  // Attach the generation to the texture itself. Recycled COM addresses must
  // not link a previous history output to an unrelated allocation.
  static std::atomic_uint64_t next_id{1};
  uint64_t id = 0;
  UINT bytes = sizeof(id);
  if (FAILED(resource->GetPrivateData(SURFACE_KEY, &bytes, &id)) || bytes != sizeof(id)) {
    id = next_id.fetch_add(1, std::memory_order_relaxed);
    if (FAILED(resource->SetPrivateData(SURFACE_KEY, sizeof(id), &id))) id = 0;
  }
  *surface = {.id = id, .slot = slot, .mip = mip, .width = std::max(1u, desc.Width >> mip),
              .height = std::max(1u, desc.Height >> mip), .format = format, .storage = desc.Format,
              .depth_stencil = (desc.BindFlags & D3D11_BIND_DEPTH_STENCIL) != 0};
  if (!SceneSize(frame, surface->width, surface->height)) return true;
  switch (format) {
    case DXGI_FORMAT_R16G16_FLOAT:
    case DXGI_FORMAT_R16G16_UNORM:
    case DXGI_FORMAT_R16G16_SNORM:
    case DXGI_FORMAT_R32G32_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_UNORM:
      surface->kind = Kind::MOTION;
      break;
    case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
    case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:
    case DXGI_FORMAT_R32_FLOAT:
    case DXGI_FORMAT_R16_UNORM:
    case DXGI_FORMAT_R16_FLOAT:
      surface->kind = Kind::DEPTH;
      break;
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
    case DXGI_FORMAT_R32G32B32A32_FLOAT:
    case DXGI_FORMAT_R11G11B10_FLOAT:
    case DXGI_FORMAT_R10G10B10A2_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
      surface->kind = Kind::COLOR;
      break;
    default: break;
  }
  return true;
}

}  // namespace internal

inline void OnInitPipeline(reshade::api::device* device, reshade::api::pipeline_layout, uint32_t count,
                           const reshade::api::pipeline_subobject* objects, reshade::api::pipeline pipeline) noexcept {
  using Type = reshade::api::pipeline_subobject_type;
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11
      || pipeline.handle == 0 || objects == nullptr || count != 1 || objects->count != 1 || objects->data == nullptr
      || (objects->type != Type::pixel_shader && objects->type != Type::compute_shader)) return;
  const auto* shader = static_cast<const reshade::api::shader_desc*>(objects->data);
  internal::TagShader(reinterpret_cast<ID3D11DeviceChild*>(static_cast<uintptr_t>(pipeline.handle)),
                      shader->code, shader->code_size, objects->type == Type::compute_shader);
}

}  // namespace renodx::addons::dlss5::scene_feed::dx11
