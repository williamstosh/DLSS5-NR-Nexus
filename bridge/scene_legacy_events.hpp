/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <d3d9.h>
#include <d3d10.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <shared_mutex>
#include <span>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "../temporal/scene_program.hpp"
#include "gl_api.hpp"
#include "scene_legacy_graph.hpp"

namespace renodx::addons::dlss5::bridge::legacy {

namespace events {

inline bool Whole(const Surface& image, const api::subresource_box* box) noexcept {
  return !box || (!box->left && !box->top && !box->front && box->right == image.width
                  && box->bottom == image.height && box->back == 1);
}

inline bool DepthFormat(api::format format) noexcept {
  using F = api::format;
  return format == F::intz || format == F::d16_unorm || format == F::d16_unorm_s8_uint
      || format == F::d24_unorm_s8_uint || format == F::d24_unorm_x8_uint || format == F::d32_float
      || format == F::d32_float_s8_uint;
}

inline api::blend_factor Factor(D3D10_BLEND value) noexcept {
  using F = api::blend_factor;
  switch (value) {
    case D3D10_BLEND_ZERO: return F::zero;
    case D3D10_BLEND_ONE: return F::one;
    case D3D10_BLEND_SRC_COLOR: return F::source_color;
    case D3D10_BLEND_INV_SRC_COLOR: return F::one_minus_source_color;
    case D3D10_BLEND_SRC_ALPHA: return F::source_alpha;
    case D3D10_BLEND_INV_SRC_ALPHA: return F::one_minus_source_alpha;
    case D3D10_BLEND_DEST_ALPHA: return F::dest_alpha;
    case D3D10_BLEND_INV_DEST_ALPHA: return F::one_minus_dest_alpha;
    case D3D10_BLEND_DEST_COLOR: return F::dest_color;
    case D3D10_BLEND_INV_DEST_COLOR: return F::one_minus_dest_color;
    case D3D10_BLEND_SRC_ALPHA_SAT: return F::source_alpha_saturate;
    case D3D10_BLEND_BLEND_FACTOR: return F::constant_color;
    case D3D10_BLEND_INV_BLEND_FACTOR: return F::one_minus_constant_color;
    case D3D10_BLEND_SRC1_COLOR: return F::source1_color;
    case D3D10_BLEND_INV_SRC1_COLOR: return F::one_minus_source1_color;
    case D3D10_BLEND_SRC1_ALPHA: return F::source1_alpha;
    default: return F::one_minus_source1_alpha;
  }
}

// ReShade 6.9 reports the GL object but not the attachment level,
// glBindImageTexture access, or layered writes. Read these only at bind.
struct Gl {
  using GetAttachment = void(APIENTRY*)(GLenum, GLenum, GLenum, GLint*);
  using GetIndexed = void(APIENTRY*)(GLenum, GLuint, GLint*);
  GetAttachment attachment = nullptr;
  GetIndexed indexed = nullptr;
  GLint(APIENTRY* location)(GLuint, const char*) = nullptr;
  void(APIENTRY* uniform)(GLuint, GLint, GLint*) = nullptr;

  void Load() noexcept {
    attachment = gl::Proc<GetAttachment>("glGetFramebufferAttachmentParameteriv");
    indexed = gl::Proc<GetIndexed>("glGetIntegeri_v");
    location = gl::Proc<decltype(location)>("glGetUniformLocation");
    uniform = gl::Proc<decltype(uniform)>("glGetUniformiv");
  }

  void Region(bool depth, uint32_t slot, const api::resource_desc& desc, uint32_t& mip, uint32_t& layer) const noexcept {
    if (!attachment || (desc.texture.levels <= 1 && desc.texture.depth_or_layers <= 1)) return;
    GLint target = 0x8D00;  // GL_DEPTH_ATTACHMENT
    if (!depth) glGetIntegerv(0x8825 + slot, &target);  // GL_DRAW_BUFFER0
    if (target < int(gl::COLOR_ATTACHMENT)) return;
    GLint level = 0, slice = 0;
    attachment(gl::DRAW_FRAMEBUFFER, target, 0x8CD2, &level);
    if (desc.texture.depth_or_layers > 1) attachment(gl::DRAW_FRAMEBUFFER, target, 0x8CD4, &slice);
    mip += level;
    layer += slice;
  }
};

// As in RE6DLSS (GreatDanish, MIT), the VS constant table identifies a
// float4 register range by name. Inspect only the bytecode ReShade supplied.
inline uint32_t CameraPosition(const api::shader_desc& shader, std::string_view name) noexcept {
  const auto* bytes = static_cast<const std::byte*>(shader.code);
  const auto word = [](const std::byte* address) {
    uint32_t value;
    std::memcpy(&value, address, sizeof(value));
    return value;
  };
  if (!bytes || shader.code_size < 8 || shader.code_size % 4 || name.empty()
      || word(bytes) < D3DVS_VERSION(2, 0) || word(bytes) >= D3DVS_VERSION(4, 0)) return UINT32_MAX;
  const auto words = shader.code_size / 4;
  for (size_t i = 1; i < words;) {
    const auto token = word(bytes + i++ * 4);
    const auto opcode = token & D3DSI_OPCODE_MASK;
    if (opcode == D3DSIO_END) break;
    if (opcode != D3DSIO_COMMENT) {
      i += (token & D3DSI_INSTLENGTH_MASK) >> D3DSI_INSTLENGTH_SHIFT;
      continue;
    }
    const size_t size = (token & D3DSI_COMMENTSIZE_MASK) >> D3DSI_COMMENTSIZE_SHIFT;
    if (size > words - i) break;
    const auto* comment = bytes + i * 4;
    i += size;
    if (size < 8 || word(comment) != MAKEFOURCC('C', 'T', 'A', 'B')) continue;
    const auto* table = comment + 4;
    const auto length = (size - 1) * 4;
    const auto count = word(table + 12), first = word(table + 16);
    if (first > length || count > (length - first) / 20) break;
    for (uint32_t j = 0; j < count; ++j) {
      const auto* entry = table + first + j * 20;
      const auto offset = word(entry), location = word(entry + 4);
      const auto index = location >> 16;
      if ((location & 0xffff) != 2 || (word(entry + 8) & 0xffff) < 4 || index > 256 - 4
          || offset >= length || name.size() >= length - offset) continue;
      const auto* text = reinterpret_cast<const char*>(table + offset);
      if (!text[name.size()] && std::string_view(text, name.size()) == name) return index * 4;
    }
  }
  return UINT32_MAX;
}

struct Program {
  struct Input {
    uint32_t slot = UINT32_MAX, format = 0;
    GLint location = -1;
  };
  Input color, depth, motion, history;
  uint32_t camera = UINT32_MAX;
  bool tonemap = false;

  ProgramInputs Resolve(const Gl& gl, uint64_t pipeline, std::span<const Surface> reads) const noexcept {
    const auto resolve = [&](const Input& input) -> uint64_t {
      auto slot = input.slot;
      if (input.location >= 0 && gl.uniform) {
        // glProgramUniform* does not issue a push_constants callback.
        // Only the location, never the sampler unit, is fixed at link time.
        GLint unit[16]{-1};
        gl.uniform(static_cast<GLuint>(pipeline), input.location, unit);
        if (unit[0] < 0) return 0;
        slot = static_cast<uint32_t>(unit[0]);
      }
      if (slot == UINT32_MAX) return 0;
      const auto found = std::ranges::lower_bound(reads, slot, {}, &Surface::slot);
      if (found == reads.end() || found->slot != slot || !*found
          || (input.format && input.format != static_cast<uint32_t>(Dxgi(found->format)))) return 0;
      return found->id;
    };
    const auto scene = resolve(color);
    return {.color = scene, .depth = resolve(depth), .motion = resolve(motion),
            .history = resolve(history), .camera = camera, .tonemap = tonemap && scene};
  }
};

struct Entry {
  api::resource_desc desc;
  uint64_t first = 0;
  uint32_t levels = 1, layers = 1;
};

struct State {
  std::mutex mutex;
  api::device* device = nullptr;
  api::command_list* list = nullptr;
  api::swapchain* owner = nullptr;
  api::device_api type{};
  Demand demand;
  Sink sink;
  Graph graph;
  Gl gl;
  bool active = false, failed = false;
  uint64_t sequence = 0, next = 1, vertex = 0, pixel = 0, compute = 0;
  std::unordered_map<uint64_t, Program> programs;
  const Program* pixel_program = nullptr;
  std::unordered_map<uint64_t, database::program::Tag> pending;
  const database::program::Tag* waiting = nullptr;
  std::unordered_set<uint64_t> checked9;
  uint32_t revision9 = UINT32_MAX, seeded9 = UINT32_MAX;
  bool pixel_rules9 = false, vertex_rules9 = false;
  uint32_t vs_camera = UINT32_MAX;
  uint32_t order = 0;
  std::unordered_map<uint64_t, Entry> images;
  std::unordered_map<uint64_t, Surface> views;
  std::unordered_map<uint32_t, uint64_t> gl_textures;
  std::vector<Surface> reads, outputs, image_reads, image_writes;
  std::vector<Material> materials;
  bool processing_vertices = false;
  Surface displayed, depth;
  api::viewport viewport{};
  bool test = true, write = true;
  api::compare_op compare = api::compare_op::less;
  Draw blend;
  uint32_t factors = 0;
  std::array<uint8_t, 8> masks{15, 15, 15, 15, 15, 15, 15, 15};

  // Without DSA, deletes and image binds may be reported with the
  // generic GL_TEXTURE target. Resolve only texture names, never a
  // renderbuffer or framebuffer with the same integer name.
  uint64_t Canonical(uint64_t handle) const noexcept {
    if (type != api::device_api::opengl || (handle >> 40) != GL_TEXTURE) return handle;
    const auto found = gl_textures.find(uint32_t(handle));
    return found == gl_textures.end() ? 0 : found->second;
  }

  // Allocate a compact token for each subresource. The graph uses
  // uintptr_t even on 32-bit games. A GL target plus name is 64 bits.
  Surface Resource(api::resource handle, uint32_t sub = 0, bool create = true) {
    handle.handle = Canonical(handle.handle);
    if (!handle.handle) return {};
    auto it = images.find(handle.handle);
    if (it == images.end()) {
      if (!create) return {};
      const auto desc = device->get_resource_desc(handle);
      if (desc.type != api::resource_type::texture_2d && desc.type != api::resource_type::surface) return {};
      Entry entry{desc, next, (std::max)(1u, uint32_t(desc.texture.levels)),
                  (std::max)(1u, uint32_t(desc.texture.depth_or_layers))};
      next += uint64_t(entry.levels) * entry.layers;
      it = images.emplace(handle.handle, entry).first;
      if (type == api::device_api::opengl && (handle.handle >> 40) != 0x8D41
          && (handle.handle >> 40) != 0x8218 /* GL_FRAMEBUFFER_DEFAULT */) {
        gl_textures[uint32_t(handle.handle)] = handle.handle;
      }
    }
    const auto& entry = it->second;
    if (sub >= uint64_t(entry.levels) * entry.layers) return {};
    const auto& image = entry.desc.texture;
    const auto level = (std::min)(31u, sub % entry.levels);
    const auto height = (std::max)(1u, image.height >> level);
    return {.resource = handle, .id = entry.first + sub, .format = image.format,
            .width = (std::max)(1u, image.width >> level), .height = height,
            .subresource = sub, .samples = image.samples, .depth = DepthFormat(image.format), .storage_height = height};
  }

  Surface View(api::resource_view view, uint32_t slot, bool output = false, bool dsv = false) {
    view.handle = Canonical(view.handle);
    if (!view.handle) return {};
    const bool framebuffer = output && type == api::device_api::opengl;
    if (auto it = views.find(view.handle); !framebuffer && it != views.end()) {
      auto result = it->second;
      result.slot = slot;
      return result;
    }
    // DX9 resolves the surface container (and sRGB bit), DX10 the COM
    // view and GL texture views their allocation. No IUnknown survives.
    const auto handle = device->get_resource_from_view(view);
    if (!Resource(handle, 0, output)) return {};
    const auto& entry = images.at(handle.handle);
    const auto desc = device->get_resource_view_desc(view);
    if (desc.type == api::resource_view_type::buffer) return {};
    auto level = desc.texture.first_level;
    auto layer = desc.texture.first_layer;
    if (framebuffer && (view.handle >> 40) != 0x8D41 /* GL_RENDERBUFFER */) {
      gl.Region(dsv, slot, entry.desc, level, layer);
    }
    auto image = Resource(handle, layer * entry.levels + level, false);
    if (!image) return {};
    image.view = view;
    image.slot = slot;
    if (desc.format != api::format::unknown) image.format = desc.format;
    image.depth |= dsv || DepthFormat(image.format);
    if (!framebuffer) views[view.handle] = image;
    return image;
  }

  template <class T>
  static void Bind(std::vector<T>& table, T image, uint32_t slot) {
    const auto it = std::lower_bound(table.begin(), table.end(), slot,
        [](const T& item, uint32_t index) { return item.slot < index; });
    if (it != table.end() && it->slot == slot) {
      if (image) *it = image;
      else table.erase(it);
    } else if (image) {
      table.insert(it, image);
    }
  }

  void Targets(uint32_t count, const api::resource_view* rt, api::resource_view z) {
    outputs.clear();
    for (uint32_t i = 0; i < count; ++i) {
      const auto image = View(rt[i], i, true);
      if (image) outputs.push_back(image);
    }
    depth = View(z, 0, true, true);
    // OMSetRenderTargets drops aliasing SRVs without another PSSet*.
    if (type == api::device_api::d3d10) {
      std::erase_if(reads, [&](const Surface& input) {
        return input.id == depth.id || std::ranges::any_of(outputs, [&](const Surface& out) { return out.id == input.id; });
      });
    }
  }

  void Descriptors(api::shader_stage stages, api::pipeline_layout layout, uint32_t param,
                   const api::descriptor_table_update& update) {
    if (sink.descriptors) sink.descriptors(sink.context, list, stages, layout, param, update);
    if (!update.descriptors || (!(uint32_t(stages) & uint32_t(api::shader_stage::pixel | api::shader_stage::compute)))) return;
    using Type = api::descriptor_type;
    if (update.type != Type::sampler_with_resource_view && update.type != Type::shader_resource_view
        && update.type != Type::unordered_access_view) return;
    for (uint32_t i = 0; i < update.count; ++i) {
      const auto slot = update.binding + i;
      const auto view = update.type == Type::sampler_with_resource_view
          ? static_cast<const api::sampler_with_resource_view*>(update.descriptors)[i].view
          : static_cast<const api::resource_view*>(update.descriptors)[i];
      if (update.type != Type::unordered_access_view) {
        // DX10 reads the sampler state directly. DX9 and GL report
        // these bindings even for textures which were never rendered to.
        if (demand.temporal && type != api::device_api::d3d10) {
          const auto target = view.handle >> 40;
          const bool material = type == api::device_api::d3d9
              || ((target == GL_TEXTURE_2D || target == GL_TEXTURE) && uint32_t(view.handle));
          Bind(materials, Material{material ? view : api::resource_view{}, slot}, slot);
        }
        Bind(reads, View(view, slot), slot);
        continue;
      }
      if (!gl.indexed) continue;
      GLint access = 0, level = 0, layer = 0;
      Surface image;
      if (Canonical(view.handle)) {
        gl.indexed(0x8F3E, slot, &access);  // GL_IMAGE_BINDING_ACCESS
        gl.indexed(0x8F3B, slot, &level);
        gl.indexed(0x8F3D, slot, &layer);
        const api::resource_view bound{Canonical(view.handle)};
        const auto handle = device->get_resource_from_view(bound);
        if (Resource(handle, 0, access != 0x88B8)) {
          image = Resource(handle, level + layer * images.at(handle.handle).levels, false);
          image.view = bound;
          image.slot = slot;
        }
      }
      Bind(image_reads, access == 0x88B8 || access == 0x88BA ? image : Surface{}, slot);
      Bind(image_writes, access == 0x88B9 || access == 0x88BA ? image : Surface{}, slot);
    }
  }

  void StateChange(api::dynamic_state state, uint32_t value) noexcept {
    using S = api::dynamic_state;
    switch (state) {
      case S::depth_enable: test = value != 0; break;
      case S::depth_write_mask: write = value != 0; break;
      case S::depth_func: compare = static_cast<api::compare_op>(value); break;
      case S::blend_enable: blend.blend = value != 0; blend.blend_known = true; break;
      case S::source_color_blend_factor: blend.src = static_cast<api::blend_factor>(value); factors |= 1; break;
      case S::dest_color_blend_factor: blend.dst = static_cast<api::blend_factor>(value); factors |= 2; break;
      case S::color_blend_op: blend.op = static_cast<api::blend_op>(value); factors |= 4; break;
      case S::render_target_write_mask:
        blend.color_mask = value & 15u;
        blend.mask_known = true;
        if (type == api::device_api::opengl) masks.fill(uint8_t(blend.color_mask));
        else masks[0] = uint8_t(blend.color_mask);
        break;
      default:
        if (type == api::device_api::d3d9 && uint32_t(state) >= D3DRS_COLORWRITEENABLE1
            && uint32_t(state) <= D3DRS_COLORWRITEENABLE3) masks[1 + uint32_t(state) - D3DRS_COLORWRITEENABLE1] = value & 15u;
        break;
    }
    blend.factors_known = factors == 7;
  }

  void ForgetProgram(uint64_t handle) noexcept {
    if (pixel == handle) {
      pixel_program = nullptr;
      waiting = nullptr;
    }
    if (vertex == handle) vs_camera = UINT32_MAX;
    if (type == api::device_api::opengl && sink.forget_program) sink.forget_program(sink.context, handle);
    programs.erase(handle);
    pending.erase(handle);
    checked9.erase(handle);
  }

  void MatchPixel(uint64_t handle, const database::program::Tag& tag) {
    const auto program = database::program::Read(tag);
    if (!program) {
      if (type == api::device_api::d3d9 && (tag.crc || tag.fnv || tag.short64)) checked9.insert(handle);
      return;
    }
    const auto input = [&](database::Field field) -> Program::Input {
      const auto& entry = program->Get(field);
      if (!entry.Direct()) return {};
      if (entry.method == "shader.srv" && entry.value == "srv") {
        return {.slot = entry.slot, .format = entry.format};
      }
      if (entry.method == "shader.sampler" && !entry.value.empty() && gl.location && gl.uniform) {
        return {.format = entry.format, .location = gl.location(static_cast<GLuint>(handle), entry.value.c_str())};
      }
      return {};
    };
    auto& matched = programs[handle];
    matched.tonemap = program->pass == "tonemap";
    matched.color = input(database::Field::COLOR);
    matched.depth = input(database::Field::DEPTH);
    matched.motion = input(database::Field::MOTION);
    matched.history = input(database::Field::HISTORY);
    const auto& camera = program->Get(database::Field::CAMERA);
    if (type == api::device_api::opengl && camera.Direct() && camera.method == "shader.constants" && camera.value == "vp"
        && camera.count >= 2 && camera.words[0] == 4 && camera.words[1] % sizeof(float) == 0) {
      matched.camera = camera.words[1] / sizeof(float);
    }
    if (pixel == handle) pixel_program = &matched;
  }

  void Shader(uint64_t handle, bool is_vertex, const api::shader_desc& shader) {
    if (is_vertex) {
      const auto named = database::program::Named(demand.source_api);
      if (!named) return;
      const auto& camera = named->Get(database::Field::CAMERA);
      if (!camera.Direct() || camera.method != "shader.ctab") return;
      const auto offset = CameraPosition(shader, camera.value);
      if (offset == UINT32_MAX) {
        checked9.insert(handle);
        return;
      }
      programs[handle].camera = offset;
      if (vertex == handle) vs_camera = offset;
      return;
    }
    const auto tag = database::program::Identify(demand.source_api, false, shader.code, shader.code_size);
    if (!tag.entry && tag.api != database::Api::SOURCE && !database::program::current.load(std::memory_order_acquire)) {
      // Only numeric signatures survive the creation callback while the
      // worker opens the catalog. A relink or release drops the pending tag.
      auto& signature = pending[handle];
      signature = tag;
      if (pixel == handle) waiting = &signature;
      return;
    }
    MatchPixel(handle, tag);
  }

  void Rules9() noexcept {
    const auto revision = database::program::revision.load(std::memory_order_acquire);
    if (revision == revision9) return;
    const auto index = database::program::current.load(std::memory_order_acquire);
    const auto api_index = static_cast<size_t>(demand.source_api);
    pixel_rules9 = index && index->algorithms[api_index][0];
    const auto* named = (index ? index->named[api_index].get() : nullptr);
    vertex_rules9 = named && named->Get(database::Field::CAMERA).Direct()
        && named->Get(database::Field::CAMERA).method == "shader.ctab";
    revision9 = revision;
  }

  void Pipeline(api::pipeline_stage stages, api::pipeline object) {
    using P = api::pipeline_stage;
    // D3D9 exposes the immutable CPU token stream on the bound shader.
    // This recovers pre-demand creations without enumerating device objects.
    const auto recover = [&](auto* shader, bool is_vertex) {
      if (!shader || !active || !scene_feed::Enabled()) return;
      Rules9();
      if (!(is_vertex ? vertex_rules9 && (demand.camera || demand.motion || demand.temporal)
                      : pixel_rules9 && (demand.depth || demand.camera || demand.motion || demand.temporal))
          || !checked9.insert(object.handle).second) return;
      UINT bytes = 0;
      if (FAILED(shader->GetFunction(nullptr, &bytes)) || !bytes) return;
      std::unique_ptr<std::byte[]> data(new (std::nothrow) std::byte[bytes]);
      UINT written = bytes;
      if (data && SUCCEEDED(shader->GetFunction(data.get(), &written)) && written && written <= bytes) {
        Shader(object.handle, is_vertex, {.code = data.get(), .code_size = written});
      }
    };
    if (uint32_t(stages) & uint32_t(P::pixel_shader)) {
      pixel = object.handle;
      const auto it = (programs.empty() ? programs.end() : programs.find(pixel));
      pixel_program = (it == programs.end() ? nullptr : &it->second);
      const auto deferred = (pending.empty() ? pending.end() : pending.find(pixel));
      waiting = (deferred == pending.end() ? nullptr : &deferred->second);
      if (!pixel_program && !waiting && type == api::device_api::d3d9 && stages == P::pixel_shader) {
        recover(reinterpret_cast<IDirect3DPixelShader9*>(static_cast<uintptr_t>(pixel)), false);
      }
    }
    if (type == api::device_api::d3d9 && (uint32_t(stages) & uint32_t(P::vertex_shader))) {
      vertex = object.handle;
      const auto it = (programs.empty() ? programs.end() : programs.find(vertex));
      vs_camera = (it == programs.end() ? UINT32_MAX : it->second.camera);
      if (it == programs.end() && stages == P::vertex_shader) {
        recover(reinterpret_cast<IDirect3DVertexShader9*>(static_cast<uintptr_t>(vertex)), true);
      }
    }
    if (uint32_t(stages) & uint32_t(P::compute_shader)) compute = object.handle;
    if (type != api::device_api::d3d10) return;
    if (stages == P::all && !object.handle) {
      reads.clear();
      outputs.clear();
      depth = {};
      viewport = {};
    }
    if (uint32_t(stages) & uint32_t(P::depth_stencil)) {
      D3D10_DEPTH_STENCIL_DESC desc{TRUE, D3D10_DEPTH_WRITE_MASK_ALL, D3D10_COMPARISON_LESS};
      if (object.handle) reinterpret_cast<ID3D10DepthStencilState*>(static_cast<uintptr_t>(object.handle))->GetDesc(&desc);
      test = desc.DepthEnable;
      write = desc.DepthWriteMask != D3D10_DEPTH_WRITE_MASK_ZERO;
      compare = static_cast<api::compare_op>(uint32_t(desc.DepthFunc) - 1);
    }
    if (uint32_t(stages) & uint32_t(P::output_merger)) {
      D3D10_BLEND_DESC desc{};
      desc.SrcBlend = D3D10_BLEND_ONE;
      desc.DestBlend = D3D10_BLEND_ZERO;
      desc.BlendOp = D3D10_BLEND_OP_ADD;
      std::fill_n(desc.RenderTargetWriteMask, 8, 15);
      if (object.handle) reinterpret_cast<ID3D10BlendState*>(static_cast<uintptr_t>(object.handle))->GetDesc(&desc);
      blend.blend = desc.BlendEnable[0];
      blend.src = Factor(desc.SrcBlend);
      blend.dst = Factor(desc.DestBlend);
      blend.op = static_cast<api::blend_op>(uint32_t(desc.BlendOp) - 1);
      blend.color_mask = desc.RenderTargetWriteMask[0];
      blend.blend_known = !desc.AlphaToCoverageEnable;
      blend.factors_known = blend.mask_known = true;
      std::copy_n(desc.RenderTargetWriteMask, 8, masks.begin());
    }
  }

  void SeedPrograms9(IDirect3DDevice9* native, bool first) {
    Rules9();
    seeded9 = revision9;
    const bool camera = demand.camera || demand.motion || demand.temporal;
    if (first || (pixel_rules9 && (camera || demand.depth) && !pixel_program && !waiting)) {
      Microsoft::WRL::ComPtr<IDirect3DPixelShader9> ps;
      if (SUCCEEDED(native->GetPixelShader(&ps)) && ps) {
        Pipeline(api::pipeline_stage::pixel_shader, {reinterpret_cast<uintptr_t>(ps.Get())});
      }
    }
    if (vertex_rules9 && camera && vs_camera == UINT32_MAX && scene_feed::Enabled()) {
      Microsoft::WRL::ComPtr<IDirect3DVertexShader9> vs;
      if (SUCCEEDED(native->GetVertexShader(&vs)) && vs) {
        Pipeline(api::pipeline_stage::vertex_shader, {reinterpret_cast<uintptr_t>(vs.Get())});
      }
    }
  }

  // Activation can follow a menu or a hot toggle. Seed retained state
  // once, then consume API binding changes rather than querying each draw.
  void Seed() {
    const auto native = static_cast<uintptr_t>(device->get_native());
    if (type == api::device_api::d3d10) {
      auto* d = reinterpret_cast<ID3D10Device*>(native);
      ID3D10DepthStencilState* z = nullptr;
      ID3D10BlendState* color = nullptr;
      d->OMGetDepthStencilState(&z, nullptr);
      d->OMGetBlendState(&color, nullptr, nullptr);
      Pipeline(api::pipeline_stage::depth_stencil, {reinterpret_cast<uintptr_t>(z)});
      Pipeline(api::pipeline_stage::output_merger, {reinterpret_cast<uintptr_t>(color)});
      if (z) z->Release();
      if (color) color->Release();
      UINT count = 1;
      D3D10_VIEWPORT view{};
      d->RSGetViewports(&count, &view);
      if (count) viewport = {float(view.TopLeftX), float(view.TopLeftY), float(view.Width), float(view.Height),
                             view.MinDepth, view.MaxDepth};
      ID3D10PixelShader* ps = nullptr;
      d->PSGetShader(&ps);
      pixel = reinterpret_cast<uintptr_t>(ps);
      if (ps) ps->Release();
      ID3D10RenderTargetView* rt[8]{};
      ID3D10DepthStencilView* dsv = nullptr;
      d->OMGetRenderTargets(8, rt, &dsv);
      api::resource_view bindings[8]{};
      for (uint32_t i = 0; i < 8; ++i) bindings[i].handle = reinterpret_cast<uintptr_t>(rt[i]);
      Targets(8, bindings, {reinterpret_cast<uintptr_t>(dsv)});
      for (auto* target : rt) if (target) target->Release();
      if (dsv) dsv->Release();
    } else if (type == api::device_api::d3d9) {
      auto* d = reinterpret_cast<IDirect3DDevice9*>(native);
      DWORD value = 0;
      if (SUCCEEDED(d->GetRenderState(D3DRS_ZENABLE, &value))) test = value != 0;
      if (SUCCEEDED(d->GetRenderState(D3DRS_ZWRITEENABLE, &value))) write = value != 0;
      if (SUCCEEDED(d->GetRenderState(D3DRS_ZFUNC, &value))) compare = static_cast<api::compare_op>(value - 1);
      if (SUCCEEDED(d->GetRenderState(D3DRS_ALPHABLENDENABLE, &value))) StateChange(api::dynamic_state::blend_enable, value);
      if (SUCCEEDED(d->GetRenderState(D3DRS_COLORWRITEENABLE, &value))) StateChange(api::dynamic_state::render_target_write_mask, value);
      D3DVIEWPORT9 view{};
      if (SUCCEEDED(d->GetViewport(&view))) viewport = {float(view.X), float(view.Y), float(view.Width), float(view.Height),
                                                        view.MinZ, view.MaxZ};
      SeedPrograms9(d, true);
      IDirect3DSurface9* surface = nullptr;
      if (SUCCEEDED(d->GetRenderTarget(0, &surface)) && surface) {
        const auto target = View({reinterpret_cast<uintptr_t>(surface)}, 0, true);
        if (target) outputs.push_back(target);
        surface->Release();
      }
      if (SUCCEEDED(d->GetDepthStencilSurface(&surface)) && surface) {
        depth = View({reinterpret_cast<uintptr_t>(surface)}, 0, true, true);
        surface->Release();
      }
    } else {
      gl.Load();
      test = glIsEnabled(GL_DEPTH_TEST) != GL_FALSE;
      GLboolean mask = GL_FALSE;
      GLint program = 0, fbo = 0, operation = 0;
      glGetBooleanv(GL_DEPTH_WRITEMASK, &mask);
      write = mask != GL_FALSE;
      glGetIntegerv(GL_DEPTH_FUNC, &operation);
      compare = static_cast<api::compare_op>(operation - GL_NEVER);
      glGetIntegerv(0x8B8D, &program);  // GL_CURRENT_PROGRAM
      if (program) pixel = compute = (uint64_t(0x82E2 /* GL_PROGRAM */) << 40) | uint32_t(program);
      glGetIntegerv(gl::DRAW_FRAMEBUFFER_BINDING, &fbo);
      if (!fbo && displayed) outputs.push_back(displayed);
      GLfloat view[4]{};
      glGetFloatv(GL_VIEWPORT, view);
      viewport = {view[0], view[1], view[2], view[3]};
      StateChange(api::dynamic_state::blend_enable, glIsEnabled(GL_BLEND));
      GLboolean rgba[4]{};
      glGetBooleanv(GL_COLOR_WRITEMASK, rgba);
      StateChange(api::dynamic_state::render_target_write_mask, rgba[0] | rgba[1] << 1 | rgba[2] << 2 | rgba[3] << 3);
    }
  }

  void BeforeWrite(const Surface& image) {
    if (!sink.temporal || !image) return;
    const auto pass = graph.BeforeWrite(image, order);
    if (!pass.order) return;
    const Draw draw{.list = list, .sequence = sequence, .order = order, .direct = false, .displayed = displayed};
    sink.temporal(sink.context, draw, pass);
  }

  void Clear(Surface image, const float* z, bool full) {
    if (!image) return;
    ++order;
    BeforeWrite(image);
    if (sink.clear) sink.clear(sink.context, image, z, full);
    graph.Clear(image, z, full, order);
  }

  void Copy(Surface dst, Surface src, bool resolve, bool full,
            api::filter_mode filter = api::filter_mode::min_mag_mip_point) {
    if (!dst) return;
    ++order;
    BeforeWrite(dst);
    if (sink.transfer) sink.transfer(sink.context, dst, src, resolve, full, filter);
    graph.Transfer(dst, src, resolve, full, order);
  }

  void ReleaseMaterial(uint64_t handle) noexcept {
    if (materials.empty()) return;
    if (type == api::device_api::opengl) {
      if ((handle >> 40) != GL_TEXTURE && (handle >> 40) != GL_TEXTURE_2D) return;
      std::erase_if(materials, [&](const Material& item) { return uint32_t(item.view.handle) == uint32_t(handle); });
    } else {
      std::erase_if(materials, [&](const Material& item) { return item.view.handle == handle; });
    }
  }

  void ReleaseView(api::resource_view view) noexcept {
    ReleaseMaterial(view.handle);
    view.handle = Canonical(view.handle);
    if (!view.handle) return;
    if (!views.erase(view.handle) && type != api::device_api::opengl) return;
    const auto match = [&](const Surface& item) { return item.view.handle == view.handle; };
    for (auto* table : {&reads, &outputs, &image_reads, &image_writes}) std::erase_if(*table, match);
    if (match(depth)) depth = {};
    graph.ReleaseView(view);
  }

  void Destroy(api::resource resource, bool deleting) {
    ReleaseMaterial(resource.handle);
    resource.handle = Canonical(resource.handle);
    if (!resource.handle) return;
    const auto it = images.find(resource.handle);
    if (it != images.end()) {
      if (active && deleting && type == api::device_api::opengl && sink.temporal) {
        // ReShade sends this notification before the native GL delete.
        // DX9/10 destruction callbacks may already be inside final Release.
        ++order;
        for (uint32_t sub = 0; sub < it->second.levels * it->second.layers; ++sub) {
          BeforeWrite(Resource(resource, sub, false));
        }
      }
      const auto match = [&](const Surface& item) { return item.resource.handle == resource.handle; };
      for (auto* table : {&reads, &outputs, &image_reads, &image_writes}) std::erase_if(*table, match);
      if (match(depth)) depth = {};
      if (match(displayed)) displayed = {};
      std::erase_if(views, [&](const auto& pair) { return match(pair.second); });
      if (type == api::device_api::opengl) {
        const auto found = gl_textures.find(uint32_t(resource.handle));
        if (found != gl_textures.end() && found->second == resource.handle) gl_textures.erase(found);
      }
      graph.Destroy(resource);
      images.erase(it);
    }
    if (deleting && active && sink.destroy) sink.destroy(sink.context, resource);
  }

  bool Execute(Draw draw) {
    if (!draw.vertices || !draw.instances) return false;
    draw.list = list;
    draw.sequence = sequence;
    draw.order = ++order;
    draw.pipeline = draw.compute ? compute : pixel;
    draw.displayed = displayed;
    draw.clip = sink.clip;
    std::array<Surface, trace::kWrites> colors;
    std::vector<Surface> combined;
    if (draw.compute) {
      draw.colors = image_writes;
      if (!image_reads.empty()) {
        combined = reads;
        combined.insert(combined.end(), image_reads.begin(), image_reads.end());
        draw.reads = combined;
      } else {
        draw.reads = reads;
      }
    } else {
      if (waiting && database::program::revision.load(std::memory_order_acquire) != waiting->revision) {
        MatchPixel(pixel, *waiting);
        waiting = nullptr;
        pending.erase(pixel);
      }
      if (pixel_program) draw.program = pixel_program->Resolve(gl, pixel, reads);
      if (type == api::device_api::d3d9) draw.program.camera = vs_camera;
      uint32_t count = 0;
      for (const auto& target : outputs) {
        if (target.slot < masks.size() && masks[target.slot]) colors[count++] = target;
      }
      draw.colors = std::span(colors.data(), count);
      draw.reads = reads;
      draw.materials = materials;
      draw.depth = depth;
      draw.viewport = viewport;
      if (type == api::device_api::opengl && viewport.height > 0) {
        const auto height = depth ? depth.height : count ? colors[0].height : 0;
        if (height) draw.viewport.y = float(height) - viewport.y - viewport.height;
      }
      using Compare = api::compare_op;
      draw.depth_write = depth && test && write && compare != Compare::never && compare != Compare::equal;
      if (test && (compare == Compare::less || compare == Compare::less_equal)) draw.reversed = false;
      if (test && (compare == Compare::greater || compare == Compare::greater_equal)) draw.reversed = true;
    }
    if (sink.draw) sink.draw(sink.context, draw);
    if (demand.depth || demand.motion || demand.temporal || demand.camera) {
      const auto candidate = graph.Record(draw);
      if (candidate.order && sink.temporal && sink.temporal(sink.context, draw, candidate)) return true;
    }
    return !draw.compute && draw.direct && sink.edit && sink.edit(sink.context, draw);
  }
};

inline std::shared_mutex registry;
inline std::vector<State*> observers;
inline std::atomic<bool> attached{false};

template <class F>
inline void Visit(api::device* device, api::command_list* list, F&& callback, bool lifetime = false) noexcept {
  if (ScopedIgnore::Active() || !attached.load(std::memory_order_acquire)) return;
  ScopedIgnore ignore;
  std::shared_lock lock(registry);
  for (auto* state : observers) {
    if (list ? list != state->list : device != state->device) continue;
    std::lock_guard guard(state->mutex);
    if (state->failed || (!lifetime && !state->active)) continue;
    try {
      callback(*state);
    } catch (...) {
      // The host owns every callback boundary. A failed allocation loses
      // this interval, and activation starts afresh at the next base.
      state->failed = true;
    }
  }
}

// Even an unsubmitted Present ends this swap chain's interval. Another
// window may use the same immediate list, with its own pending frame.
inline void Skip(api::command_list* list, api::swapchain* owner) noexcept {
  Visit(nullptr, list, [&](State& state) {
    if (state.owner != owner) return;
    state.active = false;
    if (state.sink.skip) state.sink.skip(state.sink.context);
    state.sink = {};
  });
}

inline void Targets(api::command_list* list, uint32_t count, const api::resource_view* colors, api::resource_view depth) {
  Visit(nullptr, list, [&](State& state) { state.Targets(count, colors, depth); });
}
inline void Viewport(api::command_list* list, uint32_t first, uint32_t count, const api::viewport* views) {
  if (!first) Visit(nullptr, list, [&](State& state) { state.viewport = count ? views[0] : api::viewport{}; });
}

inline void InitPipeline(api::device* device, api::pipeline_layout, uint32_t count,
                         const api::pipeline_subobject* objects, api::pipeline pipeline) {
  if (!pipeline.handle) return;
  Visit(device, nullptr, [&](State& state) {
    // GL can relink the same program. D3D9 does not always report shader
    // destruction, so a newly allocated pointer must also retire old rules.
    state.ForgetProgram(pipeline.handle);
    if (!state.active || !objects) return;
    using Type = api::pipeline_subobject_type;
    for (uint32_t i = 0; i < count; ++i) {
      const auto& part = objects[i];
      if (!part.count || !part.data) continue;
      const bool vertex = part.type == Type::vertex_shader && state.type == api::device_api::d3d9;
      if (part.type != Type::pixel_shader && !vertex) continue;
      const auto& shader = *static_cast<const api::shader_desc*>(part.data);
      if (!shader.code || !shader.code_size) continue;
      state.Shader(pipeline.handle, vertex, shader);
    }
  }, true);
}
inline void DestroyPipeline(api::device* device, api::pipeline object) {
  Visit(device, nullptr, [&](State& state) { state.ForgetProgram(object.handle); }, true);
}
inline void Pipeline(api::command_list* list, api::pipeline_stage stages, api::pipeline object) {
  Visit(nullptr, list, [&](State& state) { state.Pipeline(stages, object); });
}
inline void States(api::command_list* list, uint32_t count, const api::dynamic_state* keys, const uint32_t* values) {
  Visit(nullptr, list, [&](State& state) {
    for (uint32_t i = 0; i < count; ++i) state.StateChange(keys[i], values[i]);
  });
}
inline void Descriptors(api::command_list* list, api::shader_stage stages, api::pipeline_layout layout,
                        uint32_t param, const api::descriptor_table_update& update) {
  Visit(nullptr, list, [&](State& state) { state.Descriptors(stages, layout, param, update); });
}
inline void Constants(api::command_list* list, api::shader_stage stages, api::pipeline_layout layout,
                      uint32_t param, uint32_t first, uint32_t count, const void* data) {
  Visit(nullptr, list, [&](State& state) {
    const auto& sink = state.sink;
    if (sink.constants) sink.constants(sink.context, list, stages, layout, param, first, count, data);
  });
}
inline void Init(api::device* device, const api::resource_desc& desc, const api::subresource_data* data,
                 api::resource_usage usage, api::resource resource) {
  Visit(device, nullptr, [&](State& state) {
    state.Destroy(resource, false);
    const auto& sink = state.sink;
    if (state.active && sink.init) sink.init(sink.context, device, desc, data, usage, resource);
  }, true);
}
inline void Destroy(api::device* device, api::resource resource) {
  Visit(device, nullptr, [&](State& state) { state.Destroy(resource, true); }, true);
}
inline void ReleaseView(api::device* device, api::resource_view view) {
  Visit(device, nullptr, [&](State& state) { state.ReleaseView(view); }, true);
}
inline void InitView(api::device* device, api::resource, api::resource_usage, const api::resource_view_desc&,
                     api::resource_view view) {
  ReleaseView(device, view);
}
inline void Map(api::device* device, api::resource resource, uint64_t offset, uint64_t size, api::map_access access, void** data) {
  Visit(device, nullptr, [&](State& state) {
    const auto& sink = state.sink;
    if (sink.map) sink.map(sink.context, device, resource, offset, size, access, data);
  });
}
inline void Unmap(api::device* device, api::resource resource) {
  Visit(device, nullptr, [&](State& state) {
    const auto& sink = state.sink;
    if (sink.unmap) sink.unmap(sink.context, device, resource);
  });
}
inline bool Update(api::device* device, const void* data, api::resource dest, uint64_t offset, uint64_t size) {
  Visit(device, nullptr, [&](State& state) {
    const auto& sink = state.sink;
    if (sink.update) sink.update(sink.context, device, data, dest, offset, size);
  });
  return false;
}

// The D3D9 host brackets ProcessVertices with stream-output binds
// and a draw event. The operation writes a vertex buffer, not the scene.
inline void StreamOutput(api::command_list* list, uint32_t first, uint32_t count, const api::resource* buffers,
                         const uint64_t*, const uint64_t*, const api::resource*, const uint64_t*) {
  if (first) return;
  Visit(nullptr, list, [&](State& state) {
    if (state.type == api::device_api::d3d9) state.processing_vertices = count && buffers && buffers[0].handle;
  });
}
inline bool DrawCall(api::command_list* list, uint32_t count, uint32_t instances, uint32_t first, uint32_t first_instance,
                     bool indexed = false, int32_t offset = 0, bool compute = false, bool direct = true) {
  bool replaced = false;
  Visit(nullptr, list, [&](State& state) {
    if (replaced || state.processing_vertices) return;
    // D3D10 DrawAuto is exposed as draw(0, 0, 0, 0). Observe one
    // indirect command without replaying or reading the vertex count.
    const bool automatic = state.type == api::device_api::d3d10 && direct && !indexed && !compute
        && !count && !instances && !first && !first_instance;
    Draw draw = compute ? Draw{} : state.blend;
    draw.vertices = automatic ? 1u : count;
    draw.instances = automatic ? 1u : instances;
    draw.indexed = indexed;
    draw.first = first;
    draw.first_instance = first_instance;
    draw.base_vertex = offset;
    draw.compute = compute;
    draw.direct = direct && !automatic;
    replaced = state.Execute(draw);
  });
  return replaced;
}
inline bool DrawVertices(api::command_list* list, uint32_t count, uint32_t instances, uint32_t first, uint32_t first_instance) {
  return DrawCall(list, count, instances, first, first_instance);
}
inline bool DrawIndexed(api::command_list* list, uint32_t count, uint32_t instances, uint32_t first, int32_t offset,
                        uint32_t first_instance) {
  return DrawCall(list, count, instances, first, first_instance, true, offset);
}
inline bool Dispatch(api::command_list* list, uint32_t x, uint32_t y, uint32_t z) {
  return z && DrawCall(list, x, y, 0, 0, false, 0, true);
}
inline bool Indirect(api::command_list* list, api::indirect_command type, api::resource, uint64_t, uint32_t count, uint32_t) {
  using Command = api::indirect_command;
  if (type != Command::dispatch && type != Command::draw && type != Command::draw_indexed) return false;
  return DrawCall(list, count, 1, 0, 0, type == Command::draw_indexed, 0, type == Command::dispatch, false);
}

inline bool Clear(api::command_list* list, api::resource_view view, const float* depth, uint32_t count, const api::rect* rects) {
  Visit(nullptr, list, [&](State& state) {
    const auto image = state.View(view, 0, true, depth != nullptr);
    bool full = !count || (count == 1 && rects && rects->left == 0 && rects->top == 0
                           && rects->right == int32_t(image.width) && rects->bottom == int32_t(image.height));
    if (state.type == api::device_api::opengl && glIsEnabled(GL_SCISSOR_TEST)) full = false;
    state.Clear(image, depth, full);
  });
  return false;
}
inline bool ClearDepth(api::command_list* list, api::resource_view view, const float* depth, const uint8_t*,
                       uint32_t count, const api::rect* rects) {
  return depth && Clear(list, view, depth, count, rects);
}
inline bool ClearColor(api::command_list* list, api::resource_view view, const float*, uint32_t count, const api::rect* rects) {
  return Clear(list, view, nullptr, count, rects);
}
inline bool ClearUint(api::command_list* list, api::resource_view view, const uint32_t*, uint32_t count, const api::rect* rects) {
  return Clear(list, view, nullptr, count, rects);
}
inline bool CopyBuffer(api::command_list* list, api::resource, uint64_t, api::resource dest, uint64_t, uint64_t) {
  Visit(nullptr, list, [&](State& state) {
    if (state.sink.copy) state.sink.copy(state.sink.context, dest);
  });
  return false;
}
inline bool CopyResource(api::command_list* list, api::resource source, api::resource dest) {
  Visit(nullptr, list, [&](State& state) {
    if (state.sink.copy) state.sink.copy(state.sink.context, dest);
    source.handle = state.Canonical(source.handle);
    dest.handle = state.Canonical(dest.handle);
    if (!state.images.contains(source.handle) && !state.images.contains(dest.handle)) return;
    if (!state.Resource(dest)) return;
    const auto& entry = state.images.at(dest.handle);
    const uint32_t count = entry.levels * entry.layers;
    for (uint32_t i = 0; i < count; ++i) {
      state.Copy(state.Resource(dest, i, false), state.Resource(source, i, false), false, true);
    }
  });
  return false;
}
inline bool CopyRegion(api::command_list* list, api::resource source, uint32_t source_sub, const api::subresource_box* from,
                       api::resource dest, uint32_t dest_sub, const api::subresource_box* to, api::filter_mode filter) {
  Visit(nullptr, list, [&](State& state) {
    const auto src = state.Resource(source, source_sub, false);
    const auto dst = state.Resource(dest, dest_sub, bool(src));
    state.Copy(dst, src, false, Whole(src, from) && Whole(dst, to), filter);
  });
  return false;
}
inline bool Resolve(api::command_list* list, api::resource source, uint32_t source_sub, const api::subresource_box* from,
                    api::resource dest, uint32_t dest_sub, uint32_t x, uint32_t y, uint32_t z, api::format) {
  Visit(nullptr, list, [&](State& state) {
    const auto src = state.Resource(source, source_sub, false);
    const auto dst = state.Resource(dest, dest_sub, bool(src));
    state.Copy(dst, src, true, !x && !y && !z && Whole(src, from) && src.width == dst.width && src.height == dst.height);
  });
  return false;
}
inline bool UpdateTexture(api::device* device, const api::subresource_data&, api::resource dest, uint32_t sub,
                          const api::subresource_box* box) {
  Visit(device, nullptr, [&](State& state) {
    const auto image = state.Resource(dest, sub, false);
    state.Clear(image, nullptr, Whole(image, box));
  });
  return false;
}
inline bool CopyUpload(api::command_list* list, api::resource, uint64_t, uint32_t, uint32_t, api::resource dest,
                       uint32_t sub, const api::subresource_box* box) {
  Visit(nullptr, list, [&](State& state) {
    const auto image = state.Resource(dest, sub, false);
    state.Clear(image, nullptr, Whole(image, box));
  });
  return false;
}

}  // namespace events

class Observer {
  std::unique_ptr<events::State> state_;

  void Detach() noexcept {
    if (!state_) return;
    std::erase(events::observers, state_.get());
    events::attached.store(!events::observers.empty(), std::memory_order_release);
    state_.reset();
  }

 public:
  ~Observer() { Reset(); }

  void Reset() noexcept {
    std::unique_lock lock(events::registry);
    Detach();
  }

  // Called synchronously from Sink::constants while the matching source
  // is already locked. GL uniforms are local to the currently bound program.
  uint64_t Pipeline() const noexcept { return state_ ? state_->pixel : 0; }

  bool Open(api::command_list* list, api::swapchain* owner, uint64_t sequence, uint32_t width, uint32_t height,
            Demand demand, Sink sink = {}, const MotionFeedback& report = {}, uint64_t direct_motion = 0) noexcept {
    ScopedIgnore ignore;
    std::unique_lock lock(events::registry);
    if (!list || !owner || !demand.Any()) {
      Detach();
      return false;
    }
    if (state_ && (state_->failed || state_->list != list || state_->owner != owner)) Detach();
    try {
      auto* device = list->get_device();
      const auto type = device->get_api();
      if (type != api::device_api::d3d9 && type != api::device_api::d3d10 && type != api::device_api::opengl) return false;
      const bool fresh = !state_;
      if (fresh) {
        state_ = std::make_unique<events::State>();
        state_->device = device;
        state_->list = list;
        state_->owner = owner;
        state_->type = type;
      }
      auto& source = *state_;
      source.demand = demand;
      if (!demand.temporal) source.materials.clear();
      source.sink = sink;
      source.sequence = sequence;
      source.order = 0;
      source.displayed = source.Resource(owner->get_current_back_buffer());
      source.graph.Begin(sequence, width, height, demand, report, direct_motion);
      source.active = true;
      if (fresh) {
        source.Seed();
        events::observers.push_back(&source);
        events::attached.store(true, std::memory_order_release);
      } else if (type == api::device_api::d3d9 && scene_feed::Enabled()
                 && source.seeded9 != database::program::revision.load(std::memory_order_acquire)) {
        // A retained shader may not have been rebound since catalog loading.
        source.SeedPrograms9(reinterpret_cast<IDirect3DDevice9*>(static_cast<uintptr_t>(device->get_native())), false);
      }
      return true;
    } catch (...) {
      Detach();
      return false;
    }
  }

  // An empty pass still has an interval and may carry an independent
  // camera or UI layer. A switched GL context has no such interval.
  std::optional<Pass> Close(api::command_list* list, api::resource displayed) noexcept {
    ScopedIgnore ignore;
    std::unique_lock lock(events::registry);
    if (!state_ || !state_->active || state_->list != list) return {};
    state_->active = false;
    state_->sink = {};
    if (!state_->failed) {
      try {
        return state_->graph.Finish(state_->Resource(displayed));
      } catch (...) {
        // Match Visit's allocation-failure contract.
      }
    }
    Detach();
    return {};
  }
};

inline void Events(bool install) {
#define NR_LEGACY_EVENT(event, callback) \
  if (install) reshade::register_event<reshade::addon_event::event>(&events::callback); \
  else reshade::unregister_event<reshade::addon_event::event>(&events::callback)
  NR_LEGACY_EVENT(init_resource, Init);
  NR_LEGACY_EVENT(destroy_resource, Destroy);
  NR_LEGACY_EVENT(init_resource_view, InitView);
  NR_LEGACY_EVENT(destroy_resource_view, ReleaseView);
  NR_LEGACY_EVENT(map_buffer_region, Map);
  NR_LEGACY_EVENT(unmap_buffer_region, Unmap);
  NR_LEGACY_EVENT(update_buffer_region, Update);
  NR_LEGACY_EVENT(update_texture_region, UpdateTexture);
  NR_LEGACY_EVENT(bind_render_targets_and_depth_stencil, Targets);
  NR_LEGACY_EVENT(bind_viewports, Viewport);
  NR_LEGACY_EVENT(init_pipeline, InitPipeline);
  NR_LEGACY_EVENT(destroy_pipeline, DestroyPipeline);
  NR_LEGACY_EVENT(bind_pipeline, Pipeline);
  NR_LEGACY_EVENT(bind_pipeline_states, States);
  NR_LEGACY_EVENT(push_descriptors, Descriptors);
  NR_LEGACY_EVENT(push_constants, Constants);
  NR_LEGACY_EVENT(bind_stream_output_buffers, StreamOutput);
  NR_LEGACY_EVENT(draw, DrawVertices);
  NR_LEGACY_EVENT(draw_indexed, DrawIndexed);
  NR_LEGACY_EVENT(dispatch, Dispatch);
  NR_LEGACY_EVENT(draw_or_dispatch_indirect, Indirect);
  NR_LEGACY_EVENT(copy_resource, CopyResource);
  NR_LEGACY_EVENT(copy_buffer_region, CopyBuffer);
  NR_LEGACY_EVENT(copy_buffer_to_texture, CopyUpload);
  NR_LEGACY_EVENT(copy_texture_region, CopyRegion);
  NR_LEGACY_EVENT(resolve_texture_region, Resolve);
  NR_LEGACY_EVENT(clear_depth_stencil_view, ClearDepth);
  NR_LEGACY_EVENT(clear_render_target_view, ClearColor);
  NR_LEGACY_EVENT(clear_unordered_access_view_uint, ClearUint);
  NR_LEGACY_EVENT(clear_unordered_access_view_float, ClearColor);
#undef NR_LEGACY_EVENT
}

}  // namespace renodx::addons::dlss5::bridge::legacy
