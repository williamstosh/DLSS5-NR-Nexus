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
#include <memory>
#include <mutex>
#include <optional>

#include <include/reshade.hpp>

#include "../scene_feed.hpp"
#include "scene_program.hpp"
#include "scene_motion_encoding.hpp"
#include "../third_party/mfg-unlocker/source/native/scene_feed/engine_motion.h"
#if __has_include(<utils/hash.hpp>)
#include <utils/hash.hpp>
#else
#include "../../../utils/hash.hpp"
#endif

namespace renodx::addons::dlss5::scene_feed::dx11 {

using Microsoft::WRL::ComPtr;
using MotionFamily = ::scene_feed::engine_motion::Family;

enum class Kind : uint8_t { OTHER, COLOR, DEPTH, MOTION };
// The depth-only scene_audit_decode dispatch receives this value in truth.x.
enum class DepthEncoding : uint8_t { DEVICE = 0, LINEAR_W = 1, SIGNED_SQUARE_W = 2, LINEAR_X = 3 };

inline bool LinearViewDepthFormat(DXGI_FORMAT format) noexcept {
  // An unsigned normalized view would need an independent distance scale.
  return format == DXGI_FORMAT_R32_FLOAT || format == DXGI_FORMAT_R16_FLOAT;
}

// Process-local tokens match the upstream graph's uintptr_t IDs on both
// Bridge architectures. Frame numbers, route generations and hashes stay 64-bit.
struct Surface {
  uintptr_t id = 0;
  uint32_t slot = 0, mip = 0, width = 0, height = 0;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  DXGI_FORMAT storage = DXGI_FORMAT_UNKNOWN;
  Kind kind = Kind::OTHER;
  bool depth_stencil = false;
  uint32_t subresource = 0, samples = 1;
  MotionEncoding motion_encoding{};
  DepthEncoding depth_encoding = DepthEncoding::DEVICE;
};

struct Shader {
  uint32_t crc32 = 0;
  uint32_t size = 0;
  std::array<uint32_t, 3> threads{};
  std::bitset<D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT> textures;
  std::bitset<D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT> buffers;
  bool reflected = false;
  uintptr_t generation = 0;
  uint32_t globals_registers = 0, view_registers = 0;
  uint8_t taa_srvs = 0;
  uint32_t taa_fnv32 = 0;
  database::program::Tag program{};
};

struct Frame {
  uint64_t sequence = 0, epoch = 0;
  uint32_t width = 0, height = 0;
  MotionFamily family = MotionFamily::eNone;
};

// MFG Unlocker live_d3d11.cpp, HoldStretch / StretchReads. The source
// TAA may be a smaller image, or occupy a corner of a display-size image.
enum class Stretch : uint8_t { NONE, RESAMPLE, CORNER };

// A shader descriptor can select the fixed UE4 reader only after the
// corresponding views have actually been bound on this dispatch.
enum class Ue4Program : uint8_t { NONE, TAA, TAAU };

// Indices address the compact arrays in Pass and Resources, not register
// numbers. A graph match identifies roles, never the motion encoding.
struct GraphEvidence {
  bool temporal = false, accepted = false;
  uint64_t layout = 0;
  uint32_t color = UINT32_MAX, depth = UINT32_MAX, motion = UINT32_MAX;
  uint32_t history = UINT32_MAX, output = UINT32_MAX;
  uint32_t width = 0, height = 0, depth_draws = 0, motion_draws = 0;
  std::optional<bool> reversed;
  uint32_t motion_previous = UINT32_MAX;
  bool part = false, cut = false;
  bool traced_history = false, scale_draw = false, camera_event = false, camera_redirect = false;
  uintptr_t camera_source = 0;  // Camera whose SR result reached the input, including a separate Unity screen.
  Stretch stretch = Stretch::NONE;
  uint32_t stretch_input = UINT32_MAX;
};

struct Draw {
  uint32_t count = 0, first = 0, instance = 0;
  int32_t base_vertex = 0;
  bool indexed = false;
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
  GraphEvidence graph;
  Draw draw;
  Ue4Program ue4_program = Ue4Program::NONE;
#if defined(NR_NEXUS_DEV_CONTROL)
  database::RuleUse ue4_motion, ue4_depth;
#endif
};

struct Resources {
  std::array<std::byte, 29 * 16> globals;
  std::array<std::byte, 145 * 16> view;
  bool constants_valid = false;
  bool globals_valid = false, view_valid = false;
  // A smaller declared buffer can still carry a generic camera. These
  // counts never certify a full UE view or cross a stage or a write map.
  bool constants_compute = true;
  uint32_t globals_valid_bytes = 0, view_valid_bytes = 0;
  // Packed fields beyond the ordinary b0/b1 mirrors. All source byte
  // offsets are relative to the shader binding, including split XY pairs.
  struct ConstantSpan {
    uint32_t offset, bytes;
  };
  // At most four camera positions, four phase components, size and reset.
  std::array<ConstantSpan, 10> phase_spans;
  std::array<std::byte, 64> phase_bytes;
  uint32_t phase_size = 0, phase_slot = UINT32_MAX;
  // The camera block can be bound separately from the phase block.
  // Keep only the three addressed matrices and the camera position.
  decltype(phase_spans) camera_spans;
  std::array<std::byte, (3 * 16 + 3) * sizeof(float)> camera_bytes;
  uint32_t camera_size = 0, camera_slot = UINT32_MAX;
  std::shared_ptr<const database::program::Bindings> constant_program;
  uint32_t mapped_constants = 0;
  // Binding metadata names the live b1 range, even when a write map
  // prevents a CPU copy. A COM reference does not preserve its contents.
  bool view_bound = false;
  uint32_t view_bytes = 0, view_offset = 0, view_size = 0;
  ComPtr<ID3D11Buffer> view_buffer;
  uint32_t globals_bytes = 0, globals_offset = 0, globals_size = 0;
  ComPtr<ID3D11Buffer> globals_buffer;
  // The camera event has no bound PS slot. Its view is a private
  // typed snapshot of what was rendered before the interface.
  ComPtr<ID3D11ShaderResourceView> camera_view;
  // The marker borrows an output pointer for this synchronous evaluation.
  // A later stretch takes its own references to the two private images.
  ComPtr<ID3D11ShaderResourceView>* camera_result = nullptr;
  ComPtr<ID3D11ShaderResourceView> camera_overlay;
  ComPtr<ID3D11RenderTargetView> camera_layer;
  // Compact arrays follow Pass::inputs and Pass::outputs, not register numbers.
  std::array<ComPtr<ID3D11Texture2D>, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT> inputs;
  std::array<ComPtr<ID3D11Texture2D>, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> outputs;
#if defined(NR_NEXUS_DEV_CONTROL)
  uint64_t capture_session = 0;
#endif
};

namespace internal {

inline constexpr GUID SHADER_KEY = {0x7776d4bd, 0x82b1, 0x4773, {0xab, 0x92, 0x29, 0x58, 0xe4, 0x7d, 0xa1, 0x7b}};
inline constexpr GUID SURFACE_KEY = {0x873dc7fa, 0x2cc1, 0x4ae3, {0x84, 0x1f, 0xa3, 0x16, 0xfd, 0x19, 0x50, 0xa2}};

inline void TagShader(ID3D11DeviceChild* native, const void* code, size_t size, bool compute) noexcept {
  if (native == nullptr || code == nullptr || size < 32 || size > UINT32_MAX) return;
  Shader shader{};
  UINT bytes = sizeof(shader);
  if (SUCCEEDED(native->GetPrivateData(SHADER_KEY, &bytes, &shader)) && bytes == sizeof(shader)) return;
  static std::atomic_uintptr_t next_generation{1};
  shader.generation = next_generation.fetch_add(1, std::memory_order_relaxed);
  shader.size = static_cast<uint32_t>(size);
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
      // Declaration masks and the five/six SRV test adapted from VisageDLSS
      // ParseDxbc and CodeTaaSrvCount, Copyright (c) 2026 GreatDanish.
      // MIT license in third_party/visage-dlss/LICENSE. Only bounded SM4/5.0
      // single-register operands are accepted in this D3D11 path.
      uint64_t uavs = 0;
      while (cursor < end) {
        const auto token = word(cursor);
        const auto opcode = token & 0x7ff;
        const auto count = opcode == 53 && end - cursor >= 8 ? word(cursor + 4) : (token >> 24) & 0x7f;
        if (count == 0 || count > (end - cursor) / 4) break;
        if (opcode == 0x9b) {
          if (!compute || count != 4 || (token >> 31) != 0) break;
          shader.threads = {word(cursor + 4), word(cursor + 8), word(cursor + 12)};
        } else if (opcode == 88 || opcode == 89 || opcode == 161 || opcode == 162
                   || (opcode >= 156 && opcode <= 158)) {
          const bool raw = opcode == 157 || opcode == 161;
          if (count != (raw ? 3u : 4u) || (token >> 31) != 0) break;
          const auto operand = word(cursor + 4) >> 12;
          const auto slot = word(cursor + 8);
          if (opcode == 89) {
            if (slot >= shader.buffers.size() || operand != 0x208) break;
            shader.buffers[slot] = true;
            if (slot == 0) shader.globals_registers = word(cursor + 12);
            if (slot == 1) shader.view_registers = word(cursor + 12);
          } else if (opcode >= 156 && opcode <= 158) {
            if (slot >= 64 || operand != 0x11e) break;
            uavs |= uint64_t{1} << slot;
          } else {
            if (slot >= shader.textures.size() || operand != 0x107) break;
            shader.textures[slot] = true;
          }
        }
        cursor += 4 * count;
      }
      shader.reflected = (cursor == end && shader.textures.any());
      if (compute && shader.reflected && uavs == 1) {
        shader.taa_srvs = shader.textures == 0x3fu ? 6 : shader.textures == 0x1fu ? 5 : 0;
      }
      break;
    }
  }
  // D3D11 has no bytecode getter. Retain declarations and the identity
  // needed by the UE4 matcher if discovery starts after shader creation.
  const bool taa = compute && shader.taa_srvs && shader.buffers == 3u;
  if (scene_feed::Enabled() || taa) {
    shader.crc32 = utils::hash::ComputeCRC32(static_cast<const uint8_t*>(code), size);
  }
  if (taa) {
    // StrayDLSS and VisageDLSS identify these CS bytecodes by FNV-1a.
    // Compute it once, only for the two supported declaration layouts.
    const auto* bytecode = static_cast<const uint8_t*>(code);
    uint32_t hash = 2166136261u;
    for (size_t i = 0; i < size; ++i) {
      hash = (hash ^ bytecode[i]) * 16777619u;
    }
    shader.taa_fnv32 = hash;
  }
  shader.program = database::program::Identify(database::Api::DX11, compute, code, size, shader.crc32, shader.taa_fnv32);
  native->SetPrivateData(SHADER_KEY, sizeof(shader), &shader);
}

inline bool SceneSize(const Frame& frame, uint32_t width, uint32_t height) {
  if (width == 0 || height == 0 || width * 4u < frame.width || height * 4u < frame.height) return false;
  const auto x = static_cast<uint64_t>(width) * frame.height;
  const auto y = static_cast<uint64_t>(height) * frame.width;
  return std::max(x, y) * 95 <= std::min(x, y) * 100;
}

inline uintptr_t SurfaceId(ID3D11Resource* resource, UINT subresource = 0) noexcept {
  if (!resource) return 0;
  // Attach the generation to the texture itself. Recycled COM addresses must
  // not link a previous history output to an unrelated allocation.
  // A mip or an array slice can hold a different view of the scene. Keep
  // each generation on its own allocation, including on 32-bit clients.
  auto key = SURFACE_KEY;
  key.Data1 ^= subresource;
  static std::atomic_uintptr_t next_id{1};
  uintptr_t id = 0;
  UINT bytes = sizeof(id);
  if (FAILED(resource->GetPrivateData(key, &bytes, &id)) || bytes != sizeof(id)) {
    // Immediate and deferred contexts can encounter a new allocation
    // simultaneously. Only serialize first publication, never a cache hit.
    static std::mutex publish;
    std::lock_guard lock(publish);
    bytes = sizeof(id);
    if (SUCCEEDED(resource->GetPrivateData(key, &bytes, &id)) && bytes == sizeof(id)) return id;
    id = next_id.fetch_add(1, std::memory_order_relaxed);
    if (FAILED(resource->SetPrivateData(key, sizeof(id), &id))) id = 0;
  }
  return id;
}

inline bool ReadSurface(ID3D11View* view, const Frame& frame, uint32_t slot, uint32_t mip, DXGI_FORMAT format,
                        Surface* surface, ComPtr<ID3D11Texture2D>* texture,
                        bool attachment = false, UINT slice = 0) {
  ComPtr<ID3D11Resource> resource;
  view->GetResource(&resource);
  if (resource == nullptr || FAILED(resource.As(texture))) return false;
  D3D11_TEXTURE2D_DESC desc{};
  (*texture)->GetDesc(&desc);
  if (mip >= desc.MipLevels || slice >= desc.ArraySize
      || (!attachment && (desc.SampleDesc.Count != 1 || desc.ArraySize != 1))) return false;
  const auto subresource = D3D11CalcSubresource(mip, slice, desc.MipLevels);
  const auto id = SurfaceId(resource.Get(), subresource);
  *surface = {.id = id, .slot = slot, .mip = mip, .width = std::max(1u, desc.Width >> mip),
              .height = std::max(1u, desc.Height >> mip), .format = format, .storage = desc.Format,
              .depth_stencil = (desc.BindFlags & D3D11_BIND_DEPTH_STENCIL) != 0,
              .subresource = subresource, .samples = desc.SampleDesc.Count};
  if (!SceneSize(frame, surface->width, surface->height)) return true;
  switch (format) {
    case DXGI_FORMAT_R16G16_FLOAT:
    case DXGI_FORMAT_R16G16_UNORM:
    case DXGI_FORMAT_R16G16_SNORM:
    case DXGI_FORMAT_R32G32_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_UNORM:
    case DXGI_FORMAT_R16G16B16A16_SNORM:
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
