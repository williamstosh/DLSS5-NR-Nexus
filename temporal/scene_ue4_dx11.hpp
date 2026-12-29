/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3dcompiler.h>
#include <DirectXMath.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <utility>

#if __has_include(<utils/directx.hpp>)
#include <utils/directx.hpp>
#else
#include "../../../utils/directx.hpp"
#endif

#include "../shaders/scene_ue4_dx11.h"
#include "scene_inputs_dx11.hpp"
#include "scene_motion_evidence_dx11.hpp"
#include "scene_ue4_layout_dx11.hpp"

namespace renodx::addons::dlss5::scene_feed::dx11::ue4 {

// Verified Stray 4.27 TAA and temporal upsampling permutations. A matching
// resource layout alone cannot identify another game's encoding.
inline constexpr uint32_t SHADER_BYTES = 10864;
inline constexpr uint32_t TAAU_SHADER_BYTES = 10292;

inline bool KnownShader(uint32_t crc32) noexcept {
  return crc32 == SHADER_CRC32 || crc32 == TAAU_SHADER_CRC32;
}

inline Ue4Program Program(const Pass& pass) noexcept {
  if (pass.ue4_program != Ue4Program::NONE) return pass.ue4_program;
  if (pass.shader.crc32 == SHADER_CRC32) return Ue4Program::TAA;
  if (pass.shader.crc32 == TAAU_SHADER_CRC32) return Ue4Program::TAAU;
  return Ue4Program::NONE;
}

enum class WriteFailure : uint8_t {
  NONE, TICKET, ALIAS, RESULT_DEVICE, RESULT_DESC, ARG_DEVICE, ARG_DESC, SOURCE_VIEW, CONTEXT, PREDICATION,
  SHADER, OUTPUT, RANGE_API, GLOBALS, GLOBALS_RANGE, VIEW, VIEW_RANGE, SAMPLERS,
  INPUT0, INPUT1, INPUT2, INPUT3, INPUT4, INPUT5, SOURCE_BIND,
};

inline const char* WriteFailureName(WriteFailure failure) noexcept {
  constexpr std::array names{
      "none", "ticket", "alias", "result_device", "result_desc", "arg_device", "arg_desc", "source_view",
      "context", "predication", "cs", "u0", "range_api", "b0", "b0_range", "b1", "b1_range", "samplers",
      "t0", "t1", "t2", "t3", "t4", "t5", "source_bind"};
  static_assert(names.size() == static_cast<size_t>(WriteFailure::SOURCE_BIND) + 1);
  return static_cast<size_t>(failure) < names.size() ? names[static_cast<size_t>(failure)] : "unknown";
}

struct Fields {
  Frame frame;  // Output extent. All private inputs use the active render extent below.
  uint32_t pass_index = 0, width = 0, height = 0;
  uint64_t color_id = 0, history_id = 0, output_id = 0, depth_id = 0;
  uint64_t layout = 0, shader_generation = 0;
  bool packed_globals = false;
  // Raster offset in input pixels, +Y down. Both matrices use row vectors.
  float jitter_x = 0, jitter_y = 0;
  float previous_jitter_x = 0, previous_jitter_y = 0;
  float pre_exposure = 1.f, history_pre_exposure_scale = 1.f;
  // These describe CPU evidence. The GPU can still use the actual b1
  // binding for per-pixel reprojection when none of these values are known.
  bool camera_known = false, previous_jitter_known = false, pre_exposure_known = false;
  bool scene_linear = false;  // Private RGB already divided by the game's pre-exposure.
  std::array<float, 16> clip_to_previous{}, view_to_clip{};
  // Motion is previous UV minus current UV without raster jitter. Reprojection
  // fills only the pixels not covered by a game velocity sample.
  ComPtr<ID3D11Texture2D> motion, depth;  // RG16F, reversed device Z in R32F.
  ComPtr<ID3D11Texture2D> coverage;       // R8_UINT: 0 invalid, 1 reprojected, 2 game velocity.
  ComPtr<ID3D11Texture2D> color;          // Optional private RGBA16F.
  // Generic sources can provide a complete game velocity field without
  // camera reconstruction and may have no independently verified phase.
  bool discovered_motion = false, jitter_known = true;
  bool color_size_rejected = false, game_reset = false;
#if defined(NR_NEXUS_DEV_CONTROL)
  uint64_t motion_id = 0;
  database::RuleUses rules;
#endif

  void DropMotion() noexcept {
    motion.Reset();
    coverage.Reset();
#if defined(NR_NEXUS_DEV_CONTROL)
    motion_id = 0;
    rules.motion = rules.decode = {};
    rules.object_input = false;
#endif
  }

  bool Follows(const Fields& prior) const noexcept {
    return !game_reset && prior.frame.sequence + 1 == frame.sequence && prior.frame.epoch == frame.epoch
           && prior.width == width && prior.height == height && prior.layout == layout
           && prior.shader_generation == shader_generation && prior.packed_globals == packed_globals
           && prior.output_id && prior.output_id == history_id
           && (!previous_jitter_known || (std::abs(previous_jitter_x - prior.jitter_x) < 1.e-5f
                                          && std::abs(previous_jitter_y - prior.jitter_y) < 1.e-5f));
  }
};

inline bool Matches(const Pass& pass) noexcept {
  const auto& shader = pass.shader;
  const auto& frame = pass.frame;
  const bool stencil = pass.input_count == 6;
  if (!pass.compute || !frame.sequence || !frame.epoch || !pass.index || !frame.width || !frame.height
      || !shader.reflected || shader.threads != std::array{8u, 8u, 1u}
      || shader.textures != (stencil ? 0x3fu : 0x1fu) || shader.buffers != 3u
      || pass.groups != std::array{(frame.width + 7) / 8, (frame.height + 7) / 8, 1u}
      || pass.other_views || pass.output_count != 1) return false;
  if (pass.ue4_program != Ue4Program::NONE) {
    if (shader.taa_srvs != pass.input_count || (pass.input_count != 5 && !stencil)) return false;
  } else if (KnownShader(shader.crc32)) {
    if (!stencil || shader.size != (shader.crc32 == SHADER_CRC32 ? SHADER_BYTES : TAAU_SHADER_BYTES)) return false;
  } else if (!internal::EngineEvidence(pass)) {
    return false;
  }
  const auto& in = pass.inputs;
  const auto& out = pass.outputs[0];
  const auto& history = in[pass.input_count - 1];
  if (out.slot || out.mip || !out.id || out.format != DXGI_FORMAT_R16G16B16A16_FLOAT
      || out.width < frame.width || out.height < frame.height
      || in[0].width != 1 || in[0].height != 1 || in[0].format != DXGI_FORMAT_R32G32B32A32_FLOAT
      || !internal::IsHdrColor(in[1].format)
      || !in[1].width || !in[1].height
      || !in[2].depth_stencil || in[2].format != DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS
      || !internal::IsVelocityFormat(in[3].format)
      || (stencil && (in[4].format != DXGI_FORMAT_X32_TYPELESS_G8X24_UINT || in[4].id != in[2].id))
      || history.format != out.format || history.width != out.width || history.height != out.height) return false;
  for (uint32_t i = 0; i < pass.input_count; ++i) {
    if (!in[i].id || in[i].id == out.id || in[i].slot != i || in[i].mip) return false;
    if (i >= 2 && i < pass.input_count - 1 && (in[i].width != in[1].width || in[i].height != in[1].height)) return false;
    for (uint32_t j = 0; j < i; ++j) {
      if (in[i].id == in[j].id && !(stencil && i == 4 && j == 2)) return false;
    }
  }
  return true;
}

// Borrow the immutable pass for one observer call. Standalone readers
// validate on entry; the scheduler shares that result with the decoder.
struct PassLayout {
  const Pass& pass;
  const bool matches;
  PassLayout(const Pass& source) noexcept : pass(source), matches(Matches(source)) {}
};

inline bool ReadView(PassLayout layout, const Resources& resources, Fields* fields,
                     Fields* inputs = nullptr) noexcept {
  if (!fields) return false;
  *fields = {};
  if (!layout.matches) return false;
  const auto& pass = layout.pass;
  const bool engine = !KnownShader(pass.shader.crc32);
  // The pool may bind a much larger allocation. Only the shader's declared
  // registers can describe the current pass. c26..28 may contain stale data.
  const bool packed = engine && pass.shader.globals_registers == internal::PACKED_REGISTERS;
  const auto globals_bytes = packed ? internal::PACKED_REGISTERS * 16 : sizeof(resources.globals);
  const auto view_bytes = engine ? sizeof(internal::ViewRegisters) : sizeof(resources.view);
  if ((!resources.globals_valid && !(packed && resources.globals_valid_bytes >= globals_bytes))
      || resources.constants_valid != (resources.globals_valid && resources.view_valid)
      || !resources.view_bound || !resources.view_buffer || resources.view_offset > resources.view_bytes
      || resources.view_size < view_bytes
      || resources.view_size > resources.view_bytes - resources.view_offset) return false;
  if (engine && !internal::BoundConstants(pass.shader, resources)) return false;
  internal::Globals globals{};
  std::memcpy(globals.data(), resources.globals.data(), globals_bytes);
  const float ow = static_cast<float>(pass.frame.width);
  const float oh = static_cast<float>(pass.frame.height);
  const auto extent = [](const auto& data, float x, float y) {
    return data[0] == x && data[1] == y && std::abs(data[2] * x - 1.f) < 1.e-5f
        && std::abs(data[3] * y - 1.f) < 1.e-5f;
  };
  // cb0[0].z is the integer cut flag. A sub-view, a shifted output rect
  // or an inconsistent allocation must not be treated as the full image.
  uint32_t cut = 0;
  std::memcpy(&cut, resources.globals.data() + 8, sizeof(cut));
  std::array<uint32_t, 4> input_bounds;
  std::memcpy(input_bounds.data(), resources.globals.data() + 20 * 16, sizeof(input_bounds));
  // The inclusive clamp is in input pixels. The pool allocation and TAA
  // history can both be larger than this active render rectangle.
  if (input_bounds[0] || input_bounds[1] || input_bounds[2] >= pass.inputs[1].width
      || input_bounds[3] >= pass.inputs[1].height) return false;
  const uint32_t width = input_bounds[2] + 1, height = input_bounds[3] + 1;
  const float w = static_cast<float>(width);
  const float h = static_cast<float>(height);
  if (!(globals[0][0] > 0) || !std::isfinite(globals[0][0])
      || !extent(globals[19], static_cast<float>(pass.inputs[1].width), static_cast<float>(pass.inputs[1].height))
      || !extent(globals[23], ow, oh) || globals[24] != std::array{0.f, 0.f, ow, oh}) return false;
  const auto program = Program(pass);
  if (program == Ue4Program::NONE && (pass.graph.width != width || pass.graph.height != height)) return false;
  const auto& history = pass.inputs[pass.input_count - 1];
  // UE4 reuses the TAA permutation for temporal upsampling. The active
  // input clamp, not the shader ID or the pool allocation, determines scale.
  const bool upscale = program == Ue4Program::TAAU || width != pass.frame.width || height != pass.frame.height;
  float jitter_x = 0, jitter_y = 0;
  if (packed) {
    // This native layout has no proven scale or varying exposure contract.
    if (upscale || width != pass.inputs[1].width || height != pass.inputs[1].height
        || width != history.width || height != history.height || globals[0][0] != 1
        || !internal::GaussianPhase(globals, &jitter_x, &jitter_y)) return false;
  } else {
    jitter_x = globals[28][0];
    jitter_y = globals[28][1];
    const float limit = engine ? .50001f : 1.f;
    if (globals[26][0] != 0 || globals[26][1] != 0 || globals[27][0] != w || globals[27][1] != h
        || !(std::abs(jitter_x) <= limit && std::abs(jitter_y) <= limit)) return false;
  }
  if (upscale || engine) {
    const float hw = static_cast<float>(history.width);
    const float hh = static_cast<float>(history.height);
    const auto& uv = globals[22];
    if ((upscale && (width >= pass.frame.width || height >= pass.frame.height))
        || !extent(globals[21], hw, hh)
        || !(std::abs(uv[0] - .5f / hw) < 1.e-6f && std::abs(uv[1] - .5f / hh) < 1.e-6f
             && std::abs(uv[2] - (ow - .5f) / hw) < 1.e-6f && std::abs(uv[3] - (oh - .5f) / hh) < 1.e-6f)) return false;
    if (!packed) {
      const float ratio = globals[28][2];
      if (!(extent(globals[27], w, h) && std::abs(ratio - w / ow) < 1.e-5f
            && std::abs(ratio * oh - h) <= 1.f && std::abs(ratio * globals[28][3] - 1.f) < 1.e-5f)) return false;
    }
  }
  Fields result{.frame = pass.frame, .pass_index = pass.index, .width = width, .height = height,
                .color_id = pass.inputs[1].id, .history_id = history.id, .output_id = pass.outputs[0].id,
                .depth_id = pass.inputs[2].id,
                .layout = program == Ue4Program::NONE ? pass.graph.layout : 0, .shader_generation = pass.shader.generation,
                .packed_globals = packed, .jitter_x = jitter_x, .jitter_y = jitter_y,
                .history_pre_exposure_scale = globals[0][0], .game_reset = cut != 0};
#if defined(NR_NEXUS_DEV_CONTROL)
  result.motion_id = pass.inputs[3].id;
#endif
  // The active rectangle and typed velocity binding are independent of
  // the camera transform. Keep them when b1 cannot drive reprojection.
  if (inputs) *inputs = result;
  if (result.game_reset) return false;  // No history transform or TAA replacement on a camera cut.
  if (!resources.view_valid) {
    // A b0 phase alone does not give the CPU a camera or exposure.
    *fields = std::move(result);
    return true;
  }
  internal::ViewRegisters view;
  std::memcpy(view.data(), resources.view.data(), sizeof(view));
  internal::RasterPhase phase{};
  if (!extent(view[internal::VIEW_SIZE], w, h) || !internal::ViewLayoutOk(view, engine, &phase)
      || !(std::abs(phase.x - jitter_x) < 1.e-5f && std::abs(phase.y - jitter_y) < 1.e-5f)) return false;
  if (packed && (!extent(view[132], w, h) || view[135][1] != 1 || view[135][2] != 1)) return false;
  // The shader multiplies eye adaptation by the inverse pre-exposure
  // (b1[135].z), and history RGB by current/previous pre-exposure (b0[0].x).
  const float pre_exposure = view[135][1];
  if (!(pre_exposure > 0 && view[135][2] > 0 && std::abs(pre_exposure * view[135][2] - 1.f) < 1.e-5f)) return false;
  // Cross-check raster and non-jittered perspective matrices, including
  // infinite far, reversed Z and the location of the near plane.
  const auto finite = [](float x) { return std::isfinite(x); };
  for (size_t i = 0; i < 4; ++i) {
    auto raster = view[28 + i];
    if (i == 2) {
      raster[0] = raster[1] = 0;
    }
    if (raster != view[32 + i] || !std::ranges::all_of(raster, finite)) return false;
  }
  if (view[32][0] <= 0 || view[33][1] <= 0 || view[35][2] <= 0
      || view[34] != std::array{0.f, 0.f, 0.f, 1.f} || view[35] != std::array{0.f, 0.f, view[35][2], 0.f}
      || view[32] != std::array{view[32][0], 0.f, 0.f, 0.f} || view[33] != std::array{0.f, view[33][1], 0.f, 0.f}
      || view[125][3] <= 0) return false;
  DirectX::XMFLOAT4X4 transform;
  std::memcpy(&transform, view.data() + internal::CLIP_TO_PREV_CLIP, sizeof(transform));
  const float determinant = DirectX::XMVectorGetX(DirectX::XMMatrixDeterminant(DirectX::XMLoadFloat4x4(&transform)));
  if (!(determinant > 0) || !std::isfinite(determinant)) return false;
  result.jitter_x = phase.x;
  result.jitter_y = phase.y;
  result.previous_jitter_x = phase.previous_x;
  result.previous_jitter_y = phase.previous_y;
  result.pre_exposure = pre_exposure;
  result.camera_known = result.previous_jitter_known = result.pre_exposure_known = true;
  std::memcpy(result.clip_to_previous.data(), view.data() + internal::CLIP_TO_PREV_CLIP, sizeof(result.clip_to_previous));
  std::memcpy(result.view_to_clip.data(), view.data() + 32, sizeof(result.view_to_clip));
  *fields = std::move(result);
  return true;
}

namespace internal {

struct Target {
  ComPtr<ID3D11Texture2D> texture;
  ComPtr<ID3D11UnorderedAccessView> uav;
};

// Object identities only, compared within the same synchronous TAA callback.
// Never keep game resources alive for an abandoned write-back ticket.
struct Route {
  uintptr_t shader = 0, destination = 0, globals = 0, view = 0;
  UINT first = 0, count = 0, view_first = 0, view_count = 0;
  std::array<uintptr_t, 3> samplers{};
  WriteFailure Compare(const Route& other) const noexcept {
    if (shader != other.shader) return WriteFailure::SHADER;
    if (destination != other.destination) return WriteFailure::OUTPUT;
    if (globals != other.globals) return WriteFailure::GLOBALS;
    if (first != other.first || count != other.count) return WriteFailure::GLOBALS_RANGE;
    if (view != other.view) return WriteFailure::VIEW;
    if (view_first != other.view_first || view_count != other.view_count) return WriteFailure::VIEW_RANGE;
    if (samplers != other.samplers) return WriteFailure::SAMPLERS;
    return WriteFailure::NONE;
  }
};

// Only the original TAA's CS, t0 and u0..u3 can change. Check the current
// bindings again after any third-party work and before touching the output.
struct Bindings {
  Route route;
  ComPtr<ID3D11ComputeShader> shader;
  ComPtr<ID3D11UnorderedAccessView> output;
  ComPtr<ID3D11ShaderResourceView> exposure;

  WriteFailure Capture(ID3D11DeviceContext* context, const Pass& pass, const Resources& resources) noexcept {
    if (!context || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return WriteFailure::CONTEXT;
    ComPtr<ID3D11Predicate> predicate;
    BOOL value = FALSE;
    context->GetPredication(&predicate, &value);
    if (predicate) return WriteFailure::PREDICATION;
    context->CSGetShader(&shader, nullptr, nullptr);
    Shader current{};
    UINT bytes = sizeof(current);
    if (!shader || FAILED(shader->GetPrivateData(dx11::internal::SHADER_KEY, &bytes, &current))
        || bytes != sizeof(current) || current.crc32 != pass.shader.crc32
        || current.size != pass.shader.size || current.generation != pass.shader.generation
        || current.taa_srvs != pass.shader.taa_srvs || current.globals_registers != pass.shader.globals_registers
        || current.view_registers != pass.shader.view_registers) return WriteFailure::SHADER;
    context->CSGetUnorderedAccessViews(0, 1, &output);
    if (!output || !resources.outputs[0]) return WriteFailure::OUTPUT;
    D3D11_UNORDERED_ACCESS_VIEW_DESC destination{};
    output->GetDesc(&destination);
    if (destination.ViewDimension != D3D11_UAV_DIMENSION_TEXTURE2D
        || destination.Format != pass.outputs[0].format || destination.Texture2D.MipSlice != 0) return WriteFailure::OUTPUT;
    route.shader = reinterpret_cast<uintptr_t>(shader.Get());
    route.destination = reinterpret_cast<uintptr_t>(output.Get());
    ComPtr<ID3D11DeviceContext1> ranged;
    if (FAILED(context->QueryInterface(IID_PPV_ARGS(&ranged)))) return WriteFailure::RANGE_API;
    // A constant buffer can be rebound to another range on the same object.
    ComPtr<ID3D11Buffer> globals, view;
    ranged->CSGetConstantBuffers1(0, 1, &globals, &route.first, &route.count);
    ranged->CSGetConstantBuffers1(1, 1, &view, &route.view_first, &route.view_count);
    const bool engine = !KnownShader(pass.shader.crc32);
    if (!globals || (engine && globals != resources.globals_buffer)) return WriteFailure::GLOBALS;
    if (!view || view != resources.view_buffer) return WriteFailure::VIEW;
    D3D11_BUFFER_DESC desc{};
    globals->GetDesc(&desc);
    const auto required = engine && pass.shader.globals_registers == PACKED_REGISTERS
        ? PACKED_REGISTERS * 16 : sizeof(resources.globals);
    if (route.count > D3D11_REQ_CONSTANT_BUFFER_ELEMENT_COUNT || route.first >= desc.ByteWidth / 16
        || std::min(desc.ByteWidth - route.first * 16, route.count * 16) < required) {
      return WriteFailure::GLOBALS_RANGE;
    }
    if (engine && (desc.ByteWidth != resources.globals_bytes || !(desc.BindFlags & D3D11_BIND_CONSTANT_BUFFER)
                   || route.first * 16 != resources.globals_offset
                   || std::min(desc.ByteWidth - route.first * 16, route.count * 16) != resources.globals_size)) {
      return WriteFailure::GLOBALS_RANGE;
    }
    view->GetDesc(&desc);
    if (route.view_count > D3D11_REQ_CONSTANT_BUFFER_ELEMENT_COUNT || desc.ByteWidth != resources.view_bytes
        || !(desc.BindFlags & D3D11_BIND_CONSTANT_BUFFER)
        || route.view_first >= desc.ByteWidth / 16 || route.view_first * 16 != resources.view_offset
        || std::min(desc.ByteWidth - route.view_first * 16, route.view_count * 16) != resources.view_size) {
      return WriteFailure::VIEW_RANGE;
    }
    route.globals = reinterpret_cast<uintptr_t>(globals.Get());
    route.view = reinterpret_cast<uintptr_t>(view.Get());
    for (UINT slot = 0; slot < route.samplers.size(); ++slot) {
      ComPtr<ID3D11SamplerState> sampler;
      context->CSGetSamplers(slot, 1, &sampler);
      route.samplers[slot] = reinterpret_cast<uintptr_t>(sampler.Get());
    }
    ComPtr<ID3D11Resource> resource;
    output->GetResource(&resource);
    if (resource.Get() != resources.outputs[0].Get()) return WriteFailure::OUTPUT;
    for (UINT slot = 0; slot < pass.input_count; ++slot) {
      const auto mismatch = static_cast<WriteFailure>(static_cast<UINT>(WriteFailure::INPUT0) + slot);
      ComPtr<ID3D11ShaderResourceView> input;
      context->CSGetShaderResources(slot, 1, &input);
      if (!input || !resources.inputs[slot]) return mismatch;
      D3D11_SHADER_RESOURCE_VIEW_DESC source{};
      input->GetDesc(&source);
      if (source.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D
          || source.Format != pass.inputs[slot].format || source.Texture2D.MostDetailedMip != 0) return mismatch;
      input->GetResource(&resource);
      if (resource.Get() != resources.inputs[slot].Get()) return mismatch;
      if (slot == 0) {
        exposure = std::move(input);
      }
    }
    return WriteFailure::NONE;
  }
};

}  // namespace internal

#if defined(NR_NEXUS_DEV_CONTROL)
// One outcome per current-frame GPU-only view check. The writer's later
// conditional receipt belongs to a different consumer.
struct PhaseCounts {
  uint64_t checks = 0, prepare_failed = 0, not_queued = 0, pending = 0;
  uint64_t failed = 0, invalid_view = 0, mismatch = 0, verified = 0;

  void Record(const dx11::internal::MotionReadback::Report& read, bool accepted) noexcept {
    ++checks;
    if (accepted) {
      ++verified;
    } else if (read.prepare_failed) {
      ++prepare_failed;
    } else if (!read.queued) {
      ++not_queued;
    } else if (read.poll == S_FALSE || read.poll == DXGI_ERROR_WAS_STILL_DRAWING) {
      ++pending;
    } else if (!read.words) {
      ++failed;
    } else if (std::isfinite(std::bit_cast<float>((*read.words)[1]))) {
      ++mismatch;
    } else {
      // The decoder leaves the cleared NaNs in place when b1 fails validation.
      ++invalid_view;
    }
  }
};
#endif

// Serialized by the immediate-context owner. Returned textures are refreshed
// at the next Decode. A later consumer must enqueue its own copy before then.
class Decoder {
 public:
  void Reset() noexcept { *this = {}; }
  WriteFailure LastFailure() const noexcept { return last_failure_; }
#if defined(NR_NEXUS_DEV_CONTROL)
  void RecordPhase(PhaseCounts& counts, bool accepted) const noexcept { counts.Record(phase_.LastRead(), accepted); }
#endif

  // A pending check applies only to these GPU-validated, unjittered UVs.
  // It cannot attest CPU camera data or authorize the independent TAA writer.
  bool VerifyMotion(ID3D11DeviceContext* context, const Fields& fields, bool* pending = nullptr,
                    bool* game_only = nullptr) noexcept {
    if (game_only) *game_only = false;
    if (pending) *pending = false;
    if (!fields.motion || fields.motion != targets_[0].texture || fields.coverage != targets_[2].texture
        || fields.width != width_ || fields.height != height_) return false;
    const auto words = phase_.PollWords(context, fields.frame.sequence, fields.frame.epoch, pending);
    if (game_only) *game_only = words && (*words)[0] == (INVALID_PHASE | 1u);
    return words && std::abs(std::bit_cast<float>((*words)[0]) - expected_x_) < 1.e-5f
           && std::abs(std::bit_cast<float>((*words)[1]) - expected_y_) < 1.e-5f;
  }

  bool Decode(ID3D11DeviceContext* context, PassLayout layout, const Resources& resources,
              Fields* fields, bool copy_color = false, bool gpu_color = false, const Fields* previous = nullptr,
              bool (*accept_size)(const Fields&) noexcept = nullptr) noexcept {
    pending_ = {};
    phase_.Expire();
    if (!fields) return false;
    *fields = {};
    Fields result, inputs;
    internal::Bindings original;
    const auto& pass = layout.pass;
    const bool valid_view = ReadView(layout, resources, &result, &inputs);
    if (!valid_view) {
      if (!inputs.frame.sequence || (!previous && !inputs.game_reset)) return false;
      result = std::move(inputs);
      copy_color = false;
    }
    if (original.Capture(context, pass, resources) != WriteFailure::NONE) return false;
    const bool gpu_view = !result.camera_known;
    const bool game_only = previous && (!valid_view || !result.Follows(*previous));
    if (game_only && !gpu_view) copy_color = false;
    result.color_size_rejected = copy_color && accept_size && !accept_size(result);
    copy_color = copy_color && !result.color_size_rejected && (!gpu_view || gpu_color);
    result.scene_linear = copy_color && gpu_view;
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    if (device != device_) {
      Reset();
      device_ = device;
    }
    // WRL's overloaded address-of clears a ComPtr when it is passed as an
    // output. Keep the cached shader alive until a new device needs it.
    const auto compile = [&](const char* option, ComPtr<ID3D11ComputeShader>& shader, bool receipt = false) {
      if (shader) return true;
      const D3D_SHADER_MACRO macros[]{{option, "1"}, {"PACKED_GLOBALS", result.packed_globals ? "1" : "0"},
                                     {(gpu_view || receipt ? "GPU_VIEW_ONLY" : nullptr), "1"},
                                     {(receipt ? "MOTION_RECEIPT" : nullptr), "1"},
                                     {(result.layout ? "INFERRED_LAYOUT" : nullptr), "1"}, {nullptr, nullptr}};
      std::array<char, sizeof(internal::GPU_VIEW) + sizeof(internal::PROGRAM) - 2> source;
      std::memcpy(source.data(), internal::GPU_VIEW, sizeof(internal::GPU_VIEW) - 1);
      std::memcpy(source.data() + sizeof(internal::GPU_VIEW) - 1, internal::PROGRAM, sizeof(internal::PROGRAM) - 1);
      ComPtr<ID3DBlob> code;
      return SUCCEEDED(D3DCompile(source.data(), source.size(), "scene_ue4_dx11", macros, nullptr,
                                  "main", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, nullptr))
          && SUCCEEDED(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr,
                                                   shader.GetAddressOf()));
    };
    const auto* option = copy_color ? "COPY_COLOR" : "GUIDES";
    auto& checked = checked_[result.packed_globals ? 2 : result.layout != 0][copy_color];
    const bool verify = !result.game_reset && (game_only || (gpu_view && previous && previous->jitter_known))
        && phase_.Prepare(device.Get(), context, pass.frame, true) && compile(option, checked, true);
    // A missing or contradictory history invalidates reprojection only.
    // The existing checked kernel can still return explicit object motion.
    // A declared cut selects the GPU object-only decode; its pixel mask is authoritative.
    result.discovered_motion = result.game_reset || (game_only && verify);
    auto& regular = gpu_view ? gpu_[result.packed_globals][copy_color] : (copy_color ? with_color_ : guides_);
    auto& compute = verify ? checked : regular;
    auto& complete = (gpu_view ? gpu_complete_ : complete_);
    if (!compile(option, compute)
        || (copy_color && !compile("COMPLETE_TAA", complete))) return false;
    if (width_ != result.width || height_ != result.height) {
      targets_ = {};
      width_ = result.width;
      height_ = result.height;
    }
    constexpr DXGI_FORMAT formats[]{DXGI_FORMAT_R16G16_FLOAT, DXGI_FORMAT_R32_FLOAT,
                                    DXGI_FORMAT_R8_UINT, DXGI_FORMAT_R16G16B16A16_FLOAT};
    const UINT count = (copy_color ? 4u : 3u);
    ID3D11UnorderedAccessView* outputs[4]{};
    for (UINT slot = 0; slot < count; ++slot) {
      auto& target = targets_[slot];
      if (!target.uav) {
        D3D11_TEXTURE2D_DESC desc{.Width = width_, .Height = height_, .MipLevels = 1, .ArraySize = 1,
                                  .Format = formats[slot], .SampleDesc = {1, 0},
                                  .BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS};
        if (FAILED(device->CreateTexture2D(&desc, nullptr, &target.texture))
            || FAILED(device->CreateUnorderedAccessView(target.texture.Get(), nullptr, &target.uav))) return false;
      }
      outputs[slot] = target.uav.Get();
    }
    ComPtr<ID3D11UnorderedAccessView> prior;
    if (verify) {
      expected_x_ = game_only ? std::bit_cast<float>(INVALID_PHASE) : previous->jitter_x;
      expected_y_ = game_only ? std::bit_cast<float>(INVALID_PHASE) : previous->jitter_y;
      phase_.Initialize(context, {INVALID_PHASE, INVALID_PHASE, std::bit_cast<uint32_t>(expected_x_),
                                  std::bit_cast<uint32_t>(expected_y_)});
      auto* receipt = phase_.View();
      context->CSGetUnorderedAccessViews(4, 1, &prior);
      context->CSSetUnorderedAccessViews(4, 1, &receipt, nullptr);
    }
    context->CSSetShader(compute.Get(), nullptr, 0);
    context->CSSetUnorderedAccessViews(0, count, outputs, nullptr);
    context->Dispatch((width_ + 7) / 8, (height_ + 7) / 8, 1);
    ID3D11UnorderedAccessView* restore[4]{original.output.Get()};
    context->CSSetUnorderedAccessViews(0, count, restore, nullptr);
    if (verify) {
      context->CSSetUnorderedAccessViews(4, 1, prior.GetAddressOf(), nullptr);
      phase_.Submit(context);
    }
    context->CSSetShader(original.shader.Get(), nullptr, 0);
    result.motion = targets_[0].texture;
    result.depth = targets_[1].texture;
    result.coverage = targets_[2].texture;
#if defined(NR_NEXUS_DEV_CONTROL)
    result.rules.motion = pass.ue4_motion;
    result.rules.depth = pass.ue4_depth;
    // A matching graph rule can be attached later at Present. The decode
    // already consumed the sparse object texture regardless of rule origin.
    result.rules.object_input = true;
#endif
    if (copy_color) {
      result.color = targets_[3].texture;
      pending_ = {.context = context, .sequence = result.frame.sequence, .epoch = result.frame.epoch,
                  .output = result.output_id, .history = result.history_id, .layout = result.layout,
                  .shader_generation = result.shader_generation, .index = result.pass_index, .width = result.frame.width,
                  .height = result.frame.height, .route = original.route, .indirect = gpu_view};
    }
    *fields = std::move(result);
    return true;
  }

  bool Commit(ID3D11DeviceContext* context, const Pass& pass, const Resources& resources,
              ID3D11Texture2D* result) noexcept {
    return Write(context, pass, resources, result, nullptr);
  }

  // Arguments at byte offsets 0 and 16 are mutually exclusive dispatches
  // produced by the GPU gate. Success means both calls have been submitted,
  // not that the GPU selected the private output.
  bool CommitIndirect(ID3D11DeviceContext* context, const Pass& pass, const Resources& resources,
                      ID3D11Texture2D* result, ID3D11Buffer* arguments) noexcept {
    if (!arguments) {
      pending_ = {};
      return Reject(WriteFailure::ARG_DESC);
    }
    return Write(context, pass, resources, result, arguments);
  }

 private:
  bool Reject(WriteFailure reason) noexcept {
    last_failure_ = reason;
    return false;
  }

  bool Write(ID3D11DeviceContext* context, const Pass& pass, const Resources& resources,
             ID3D11Texture2D* result, ID3D11Buffer* arguments) noexcept {
    last_failure_ = WriteFailure::NONE;
    const auto pending = std::exchange(pending_, {});
    auto* complete = (pending.indirect ? gpu_complete_.Get() : complete_.Get());
    if (!context || !result || !complete || pending.indirect != (arguments != nullptr)
        || context != pending.context || !Matches(pass)
        || pass.frame.sequence != pending.sequence || pass.frame.epoch != pending.epoch
        || pass.index != pending.index || pass.outputs[0].id != pending.output
        || pass.shader.generation != pending.shader_generation || pass.inputs[pass.input_count - 1].id != pending.history
        || (Program(pass) == Ue4Program::NONE ? pass.graph.layout != pending.layout : pending.layout != 0)
        || pass.frame.width != pending.width || pass.frame.height != pending.height) return Reject(WriteFailure::TICKET);
    if (result == resources.outputs[0].Get()) return Reject(WriteFailure::ALIAS);
    for (uint32_t i = 0; i < pass.input_count; ++i) {
      if (result == resources.inputs[i].Get()) return Reject(WriteFailure::ALIAS);
    }
    D3D11_TEXTURE2D_DESC desc{};
    result->GetDesc(&desc);
    ComPtr<ID3D11Device> device;
    result->GetDevice(&device);
    // ReShade can return its device proxy from a resource created on the
    // native immediate context. Require the same canonical device identity.
    if (!renodx::utils::directx::SameNativeObject(device.Get(), device_.Get())) return Reject(WriteFailure::RESULT_DEVICE);
    if (desc.Width != pending.width || desc.Height != pending.height || desc.ArraySize != 1
        || desc.SampleDesc.Count != 1 || desc.Format != DXGI_FORMAT_R16G16B16A16_FLOAT
        || !(desc.BindFlags & D3D11_BIND_SHADER_RESOURCE)) return Reject(WriteFailure::RESULT_DESC);
    if (arguments) {
      D3D11_BUFFER_DESC indirect{};
      arguments->GetDesc(&indirect);
      ComPtr<ID3D11Device> owner;
      arguments->GetDevice(&owner);
      if (!renodx::utils::directx::SameNativeObject(owner.Get(), device_.Get())) return Reject(WriteFailure::ARG_DEVICE);
      if (indirect.ByteWidth < 32 || !(indirect.MiscFlags & D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS)) {
        return Reject(WriteFailure::ARG_DESC);
      }
    }
    ComPtr<ID3D11ShaderResourceView> source;
    internal::Bindings original;
    if (FAILED(device_->CreateShaderResourceView(result, nullptr, &source))) return Reject(WriteFailure::SOURCE_VIEW);
    if (auto failure = original.Capture(context, pass, resources); failure != WriteFailure::NONE) return Reject(failure);
    if (auto failure = original.route.Compare(pending.route); failure != WriteFailure::NONE) return Reject(failure);
    context->CSSetShaderResources(0, 1, source.GetAddressOf());
    ComPtr<ID3D11ShaderResourceView> bound;
    context->CSGetShaderResources(0, 1, &bound);
    if (bound != source) {
      context->CSSetShaderResources(0, 1, original.exposure.GetAddressOf());
      return Reject(WriteFailure::SOURCE_BIND);
    }
    context->CSSetShader(complete, nullptr, 0);
    if (arguments) {
      context->DispatchIndirect(arguments, 0);
    } else {
      context->Dispatch(pass.groups[0], pass.groups[1], 1);
    }
    context->CSSetShader(original.shader.Get(), nullptr, 0);
    context->CSSetShaderResources(0, 1, original.exposure.GetAddressOf());
    if (arguments) {
      context->DispatchIndirect(arguments, 16);
    }
    return true;
  }

  struct Pending {
    ID3D11DeviceContext* context = nullptr;
    uint64_t sequence = 0, epoch = 0, output = 0;
    uint64_t history = 0, layout = 0, shader_generation = 0;
    uint32_t index = 0, width = 0, height = 0;
    internal::Route route;
    bool indirect = false;
  } pending_;
  WriteFailure last_failure_ = WriteFailure::NONE;
  ComPtr<ID3D11Device> device_;
  static constexpr uint32_t INVALID_PHASE = 0x7fc00000u;
  dx11::internal::MotionReadback phase_;
  float expected_x_ = 0, expected_y_ = 0;
  std::array<std::array<ComPtr<ID3D11ComputeShader>, 2>, 3> checked_;
  std::array<std::array<ComPtr<ID3D11ComputeShader>, 2>, 2> gpu_;
  ComPtr<ID3D11ComputeShader> guides_, with_color_, complete_, gpu_complete_;
  std::array<internal::Target, 4> targets_;
  uint32_t width_ = 0, height_ = 0;
};

}  // namespace renodx::addons::dlss5::scene_feed::dx11::ue4
