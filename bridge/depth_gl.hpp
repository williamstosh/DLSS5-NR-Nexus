/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <GL/gl.h>
#include <dxgiformat.h>

#include <array>
#include <cstdint>

#include "capture.hpp"
#include "depth_gl_source.hpp"
#include "gl_api.hpp"

namespace renodx::addons::dlss5::bridge::depth_gl {

inline constexpr GLenum FRAMEBUFFER = 0x8D40;
inline constexpr GLenum RENDERBUFFER = 0x8D41;
inline constexpr GLenum DEPTH_ATTACHMENT = 0x8D00;
inline constexpr GLenum DEPTH_STENCIL_ATTACHMENT = 0x821A;
inline constexpr GLenum DEPTH24_STENCIL8 = 0x88F0;

inline constexpr char VERTEX[] = R"glsl(#version 430 core
void main() {
  vec2 t = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
  gl_Position = vec4(t * 2.0 - 1.0, 0.0, 1.0);
})glsl";
inline constexpr char FRAGMENT[] = R"glsl(#version 430 core
layout(binding = 0) uniform sampler2D src;
layout(location = 0) uniform bool reversed;
layout(location = 0) out float result;
void main() {
  ivec2 p = ivec2(gl_FragCoord.xy);
  p.y = textureSize(src, 0).y - 1 - p.y;
  float z = texelFetch(src, p, 0).x;
  result = reversed ? z : 1.0 - z;
})glsl";

// Resolve only for an actual depth request, on the owning HGLRC.
struct Functions {
  void(APIENTRY* active_texture)(GLenum) = nullptr;
  void(APIENTRY* gen_samplers)(GLsizei, GLuint*) = nullptr;
  void(APIENTRY* delete_samplers)(GLsizei, const GLuint*) = nullptr;
  void(APIENTRY* bind_sampler)(GLuint, GLuint) = nullptr;
  void(APIENTRY* sampler_parameteri)(GLuint, GLenum, GLint) = nullptr;
  void(APIENTRY* gen_vertex_arrays)(GLsizei, GLuint*) = nullptr;
  void(APIENTRY* delete_vertex_arrays)(GLsizei, const GLuint*) = nullptr;
  void(APIENTRY* bind_vertex_array)(GLuint) = nullptr;
  void(APIENTRY* tex_storage_2d)(GLenum, GLsizei, GLenum, GLsizei, GLsizei) = nullptr;
  GLboolean(APIENTRY* is_framebuffer)(GLuint) = nullptr;
  void(APIENTRY* get_framebuffer_attachment_parameteriv)(GLenum, GLenum, GLenum, GLint*) = nullptr;
  GLboolean(APIENTRY* is_renderbuffer)(GLuint) = nullptr;
  void(APIENTRY* bind_renderbuffer)(GLenum, GLuint) = nullptr;
  void(APIENTRY* get_renderbuffer_parameteriv)(GLenum, GLenum, GLint*) = nullptr;
  GLuint(APIENTRY* create_shader)(GLenum) = nullptr;
  void(APIENTRY* shader_source)(GLuint, GLsizei, const char* const*, const GLint*) = nullptr;
  void(APIENTRY* compile_shader)(GLuint) = nullptr;
  void(APIENTRY* get_shaderiv)(GLuint, GLenum, GLint*) = nullptr;
  void(APIENTRY* delete_shader)(GLuint) = nullptr;
  GLuint(APIENTRY* create_program)() = nullptr;
  void(APIENTRY* attach_shader)(GLuint, GLuint) = nullptr;
  void(APIENTRY* link_program)(GLuint) = nullptr;
  void(APIENTRY* get_programiv)(GLuint, GLenum, GLint*) = nullptr;
  void(APIENTRY* get_program_stageiv)(GLuint, GLenum, GLenum, GLint*) = nullptr;
  void(APIENTRY* use_program)(GLuint) = nullptr;
  void(APIENTRY* delete_program)(GLuint) = nullptr;
  void(APIENTRY* uniform1i)(GLint, GLint) = nullptr;
  void(APIENTRY* get_booleani_v)(GLenum, GLuint, GLboolean*) = nullptr;
  void(APIENTRY* color_maski)(GLuint, GLboolean, GLboolean, GLboolean, GLboolean) = nullptr;
  GLboolean(APIENTRY* is_enabledi)(GLenum, GLuint) = nullptr;
  void(APIENTRY* viewport_indexedf)(GLuint, GLfloat, GLfloat, GLfloat, GLfloat) = nullptr;
  void(APIENTRY* get_floati_v)(GLenum, GLuint, GLfloat*) = nullptr;
  void(APIENTRY* get_queryiv)(GLenum, GLenum, GLint*) = nullptr;

  bool Load() noexcept {
    active_texture = gl::Proc<decltype(active_texture)>("glActiveTexture");
    gen_samplers = gl::Proc<decltype(gen_samplers)>("glGenSamplers");
    delete_samplers = gl::Proc<decltype(delete_samplers)>("glDeleteSamplers");
    bind_sampler = gl::Proc<decltype(bind_sampler)>("glBindSampler");
    sampler_parameteri = gl::Proc<decltype(sampler_parameteri)>("glSamplerParameteri");
    gen_vertex_arrays = gl::Proc<decltype(gen_vertex_arrays)>("glGenVertexArrays");
    delete_vertex_arrays = gl::Proc<decltype(delete_vertex_arrays)>("glDeleteVertexArrays");
    bind_vertex_array = gl::Proc<decltype(bind_vertex_array)>("glBindVertexArray");
    tex_storage_2d = gl::Proc<decltype(tex_storage_2d)>("glTexStorage2D");
    is_framebuffer = gl::Proc<decltype(is_framebuffer)>("glIsFramebuffer");
    get_framebuffer_attachment_parameteriv =
        gl::Proc<decltype(get_framebuffer_attachment_parameteriv)>("glGetFramebufferAttachmentParameteriv");
    is_renderbuffer = gl::Proc<decltype(is_renderbuffer)>("glIsRenderbuffer");
    bind_renderbuffer = gl::Proc<decltype(bind_renderbuffer)>("glBindRenderbuffer");
    get_renderbuffer_parameteriv = gl::Proc<decltype(get_renderbuffer_parameteriv)>("glGetRenderbufferParameteriv");
    create_shader = gl::Proc<decltype(create_shader)>("glCreateShader");
    shader_source = gl::Proc<decltype(shader_source)>("glShaderSource");
    compile_shader = gl::Proc<decltype(compile_shader)>("glCompileShader");
    get_shaderiv = gl::Proc<decltype(get_shaderiv)>("glGetShaderiv");
    delete_shader = gl::Proc<decltype(delete_shader)>("glDeleteShader");
    create_program = gl::Proc<decltype(create_program)>("glCreateProgram");
    attach_shader = gl::Proc<decltype(attach_shader)>("glAttachShader");
    link_program = gl::Proc<decltype(link_program)>("glLinkProgram");
    get_programiv = gl::Proc<decltype(get_programiv)>("glGetProgramiv");
    get_program_stageiv = gl::Proc<decltype(get_program_stageiv)>("glGetProgramStageiv");
    use_program = gl::Proc<decltype(use_program)>("glUseProgram");
    delete_program = gl::Proc<decltype(delete_program)>("glDeleteProgram");
    uniform1i = gl::Proc<decltype(uniform1i)>("glUniform1i");
    get_booleani_v = gl::Proc<decltype(get_booleani_v)>("glGetBooleani_v");
    color_maski = gl::Proc<decltype(color_maski)>("glColorMaski");
    is_enabledi = gl::Proc<decltype(is_enabledi)>("glIsEnabledi");
    viewport_indexedf = gl::Proc<decltype(viewport_indexedf)>("glViewportIndexedf");
    get_floati_v = gl::Proc<decltype(get_floati_v)>("glGetFloati_v");
    get_queryiv = gl::Proc<decltype(get_queryiv)>("glGetQueryiv");
    return active_texture && gen_samplers && delete_samplers && bind_sampler && sampler_parameteri
           && gen_vertex_arrays && delete_vertex_arrays && bind_vertex_array && tex_storage_2d
           && is_framebuffer && get_framebuffer_attachment_parameteriv && is_renderbuffer && bind_renderbuffer
           && get_renderbuffer_parameteriv && create_shader && shader_source && compile_shader
           && get_shaderiv && delete_shader && create_program && attach_shader && link_program
           && get_programiv && get_program_stageiv && use_program && delete_program && uniform1i
           && get_booleani_v && color_maski && is_enabledi && viewport_indexedf && get_floati_v
           && get_queryiv;
  }
};

// Save only state touched on the game's context. The private pass writes target 0
// from viewport 0. Non-indexed blend, scissor, mask or viewport setters also
// overwrite the other targets and viewports.
class State {
 public:
  State(const gl::Api& api, const Functions& functions) noexcept : api_(api), f_(functions) {}
  State(const State&) = delete;
  State& operator=(const State&) = delete;

  bool Begin(bool compatibility, bool clip_control) noexcept {
    GLint value = 0;
    glGetIntegerv(0x8E24 /* GL_TRANSFORM_FEEDBACK_ACTIVE */, &value);
    if (value) return false;
    if (compatibility) {
      glGetIntegerv(GL_RENDER_MODE, &value);
      if (value != GL_RENDER) return false;
    }
    if (clip_control) {
      glGetIntegerv(0x935C /* GL_CLIP_ORIGIN */, &value);
      if (value != 0x8CA1 /* GL_LOWER_LEFT */) return false;
    }
    // Occlusion and primitive counters must not count this triangle.
    for (const GLenum query : {0x8914u, 0x8C2Fu, 0x8D6Au, 0x8C87u, 0x8C88u}) {
      f_.get_queryiv(query, 0x8865 /* GL_CURRENT_QUERY */, &value);
      if (value) return false;
    }
    glGetIntegerv(0x8B8D /* GL_CURRENT_PROGRAM */, &program_);
    if (program_) {
      // An unbind can destroy a pending deletion, or lose the last successful
      // executable of a program whose most recent relink failed.
      f_.get_programiv(program_, 0x8B80 /* GL_DELETE_STATUS */, &value);
      if (value) return false;
      f_.get_programiv(program_, 0x8B82 /* GL_LINK_STATUS */, &value);
      if (!value) return false;
      // glUseProgram resets subroutine selections.
      for (const GLenum stage : {0x8B31u, 0x8E88u, 0x8E87u, 0x8DD9u, 0x8B30u, 0x91B9u}) {
        f_.get_program_stageiv(program_, stage, 0x8DE6 /* GL_ACTIVE_SUBROUTINE_UNIFORMS */, &value);
        if (value) return false;
      }
    } else {
      glGetIntegerv(0x825A /* GL_PROGRAM_PIPELINE_BINDING */, &value);
      if (value) return false;
    }
    GLint polygon[2]{};
    glGetIntegerv(GL_POLYGON_MODE, polygon);
    // Core exposes a single FRONT_AND_BACK mode. Only compatibility contexts
    // can leave the front and back faces in distinct polygon modes.
    front_ = polygon[0];
    back_ = compatibility ? polygon[1] : front_;
    glGetIntegerv(gl::READ_FRAMEBUFFER_BINDING, &read_);
    glGetIntegerv(gl::DRAW_FRAMEBUFFER_BINDING, &draw_);
    glGetIntegerv(0x85B5 /* GL_VERTEX_ARRAY_BINDING */, &vao_);
    glGetIntegerv(0x84E0 /* GL_ACTIVE_TEXTURE */, &unit_);
    f_.get_floati_v(GL_VIEWPORT, 0, viewport_.data());
    f_.get_booleani_v(GL_COLOR_WRITEMASK, 0, mask_.data());
    blend_ = f_.is_enabledi(GL_BLEND, 0) != 0;
    scissor_ = f_.is_enabledi(GL_SCISSOR_TEST, 0) != 0;
    if (blend_) api_.disable_indexed(GL_BLEND, 0);
    if (scissor_) api_.disable_indexed(GL_SCISSOR_TEST, 0);
    f_.color_maski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    if (front_ != GL_FILL || back_ != GL_FILL) glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
    const auto count = compatibility ? CAPS.size() : CAPS.size() - 2;
    for (size_t i = 0; i < count; ++i) {
      if (!glIsEnabled(CAPS[i])) continue;
      enabled_[i] = true;
      glDisable(CAPS[i]);
    }
    f_.active_texture(0x84C0 /* GL_TEXTURE0 */);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture_);
    glGetIntegerv(0x8919 /* GL_SAMPLER_BINDING */, &sampler_);
    return true;
  }

  ~State() {
    if (!unit_) return;
    f_.use_program(program_);
    f_.bind_vertex_array(vao_);
    f_.bind_sampler(0, sampler_);
    glBindTexture(GL_TEXTURE_2D, texture_);
    f_.active_texture(unit_);
    api_.bind_framebuffer(gl::DRAW_FRAMEBUFFER, draw_);
    api_.bind_framebuffer(gl::READ_FRAMEBUFFER, read_);
    f_.viewport_indexedf(0, viewport_[0], viewport_[1], viewport_[2], viewport_[3]);
    if (front_ != back_) {
      glPolygonMode(GL_FRONT, front_);
      glPolygonMode(GL_BACK, back_);
    } else if (front_ != GL_FILL) {
      glPolygonMode(GL_FRONT_AND_BACK, front_);
    }
    f_.color_maski(0, mask_[0], mask_[1], mask_[2], mask_[3]);
    if (blend_) api_.enable_indexed(GL_BLEND, 0);
    if (scissor_) api_.enable_indexed(GL_SCISSOR_TEST, 0);
    for (size_t i = 0; i < CAPS.size(); ++i) {
      if (enabled_[i]) glEnable(CAPS[i]);
    }
  }

 private:
  // GL_CLIP_DISTANCE0..7 share the legacy clip-plane tokens. The last
  // two capabilities exist only on a compatibility context.
  static constexpr std::array<GLenum, 17> CAPS{
      GL_DEPTH_TEST, GL_STENCIL_TEST, GL_CULL_FACE, gl::RASTERIZER_DISCARD, gl::FRAMEBUFFER_SRGB,
      GL_DITHER, GL_COLOR_LOGIC_OP, 0x3000, 0x3001, 0x3002, 0x3003, 0x3004, 0x3005, 0x3006, 0x3007,
      GL_ALPHA_TEST, GL_POLYGON_STIPPLE};
  const gl::Api& api_;
  const Functions& f_;
  GLint read_ = 0, draw_ = 0, program_ = 0, vao_ = 0, unit_ = 0, texture_ = 0, sampler_ = 0;
  GLenum front_ = GL_FILL, back_ = GL_FILL;
  std::array<GLfloat, 4> viewport_{};
  std::array<GLboolean, 4> mask_{};
  std::array<bool, CAPS.size()> enabled_{};
  bool blend_ = false;
  bool scissor_ = false;
};

inline bool Matches(const Source& source, HGLRC context, HDC dc, uint32_t width, uint32_t height) noexcept {
  if (!source.generation || !context || !dc || source.context != context || source.dc != dc
      || !width || !height || source.width != width || source.height != height) return false;
  switch (source.kind) {
    case Kind::DEFAULT_D24S8: return !source.framebuffer && !source.object;
    case Kind::RENDERBUFFER_D24S8:
    case Kind::TEXTURE_2D_D24S8: return source.framebuffer && source.object;
    default: return false;
  }
}

// One converter per GlSource. Like the color targets, objects are destroyed only
// with the original HGLRC current. No game-owned GL name survives this call.
class Converter {
 public:
  void Configure(bool clip_control, bool dsa, bool legacy_compatibility) noexcept {
    supported_ = true;
    clip_control_ = clip_control;
    dsa_ = dsa;
    legacy_compatibility_ = legacy_compatibility;
  }

  bool Supported() const noexcept { return supported_; }
  bool ImportFailed() const noexcept { return import_failed_; }

  void ReleaseImages(const gl::Api& api) noexcept {
    for (auto& image : outputs_) image.Release(api);
    scratch_.Release(api);
    idle_tick_ = 0;
  }

  void OnColorOnly(const gl::Api& api) noexcept {
    if (!program_) return;
    const auto tick = GetTickCount64();
    if (!idle_tick_) idle_tick_ = tick;
    else if (tick - idle_tick_ >= 1000) ReleaseImages(api);
  }

  void Reset(const gl::Api& api) noexcept {
    ReleaseImages(api);
    if (program_) f_.delete_program(program_);
    if (sampler_) f_.delete_samplers(1, &sampler_);
    if (vao_) f_.delete_vertex_arrays(1, &vao_);
    *this = {};
  }

  // Called only after acquiring a free color slot and sealing one current-frame
  // scene. Return a local texture name for the caller's *one* semaphore signal.
  GLuint Record(const gl::Api& api, const Source& source, const CaptureSlot& slot,
                HANDLE handle, DXGI_FORMAT format, uint64_t generation) noexcept {
    import_failed_ = false;
    const GLenum internal = format == DXGI_FORMAT_R16_FLOAT ? 0x822D
                            : format == DXGI_FORMAT_R32_FLOAT ? 0x822E : 0;
    if (!supported_ || !internal || !handle || !generation || !slot.generation || !slot.value
        || slot.index >= outputs_.size() || slot.texture_handle == handle
        || wglGetCurrentContext() != source.context || wglGetCurrentDC() != source.dc
        || (api.read_dc && api.read_dc() != source.dc)) return 0;
    if (!program_ && !Initialize(api)) return 0;
    State restore(api, f_);
    if (!restore.Begin(compatibility_, clip_control_)) return 0;
    const GLsizei w = static_cast<GLsizei>(source.width);
    const GLsizei h = static_cast<GLsizei>(source.height);
    const auto input = Input(api, source, w, h);
    if (input == InputType::INVALID) return 0;

    auto& output = outputs_[slot.index];
    if (output.handle != handle || output.generation != generation || output.format != internal) {
      output.Release(api);
      // Do not continuously re-import a failed resource of this generation.
      if (!output.Create(api, f_, w, h, internal, handle)) output.Release(api);
      output.handle = handle;
      output.generation = generation;
      output.format = internal;
    }
    if (!output.framebuffer) {
      import_failed_ = true;
      return 0;
    }
    GLuint texture = source.object;
    if (input == InputType::BLIT) {
      if (!scratch_.framebuffer && !scratch_.Create(api, f_, w, h, DEPTH24_STENCIL8, nullptr)) {
        scratch_.Release(api);
        return 0;
      }
      api.bind_framebuffer(gl::READ_FRAMEBUFFER, source.framebuffer);
      api.bind_framebuffer(gl::DRAW_FRAMEBUFFER, scratch_.framebuffer);
      // Never change the game's read/draw selectors. Keep GL row order until
      // texelFetch reverses the rows exactly once to match the DXGI color.
      api.blit(0, 0, w, h, 0, 0, w, h, GL_DEPTH_BUFFER_BIT, GL_NEAREST);
      texture = scratch_.texture;
    }
    api.bind_framebuffer(gl::DRAW_FRAMEBUFFER, output.framebuffer);
    glBindTexture(GL_TEXTURE_2D, texture);
    f_.bind_sampler(0, sampler_);
    f_.use_program(program_);
    f_.uniform1i(0, source.reversed ? 1 : 0);
    f_.bind_vertex_array(vao_);
    f_.viewport_indexedf(0, 0, 0, static_cast<float>(w), static_cast<float>(h));
    glDrawArrays(GL_TRIANGLES, 0, 3);
    idle_tick_ = 0;
    return output.texture;
  }

 private:
  static bool MatchesTexture(GLsizei w, GLsizei h, GLenum format) noexcept {
    GLint width = 0, height = 0, internal = 0;
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &width);
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &height);
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT, &internal);
    return width == w && height == h && static_cast<GLenum>(internal) == format;
  }

  struct Image {
    GLuint framebuffer = 0, texture = 0, memory = 0;
    HANDLE handle = nullptr;  // Identity only. The exporter owns the NT handle.
    uint64_t generation = 0;
    GLenum format = 0;

    void Release(const gl::Api& api) noexcept {
      if (framebuffer) api.delete_framebuffers(1, &framebuffer);
      if (texture) glDeleteTextures(1, &texture);
      if (memory) api.delete_memory(1, &memory);
      *this = {};
    }

    bool Create(const gl::Api& api, const Functions& f, GLsizei w, GLsizei h, GLenum internal, HANDLE shared) noexcept {
      glGenTextures(1, &texture);
      api.gen_framebuffers(1, &framebuffer);
      if (!texture || !framebuffer) return false;
      glBindTexture(GL_TEXTURE_2D, texture);
      if (shared) {
        api.create_memory(1, &memory);
        if (!memory) return false;
        const GLint dedicated = GL_TRUE;
        api.memory_parameter(memory, gl::DEDICATED_MEMORY_OBJECT, &dedicated);
        api.import_memory(memory, 0, gl::D3D12_RESOURCE, shared);
        api.storage(GL_TEXTURE_2D, 1, internal, w, h, memory, 0);
      } else {
        // Unlike glTexImage2D, immutable allocation ignores a bound unpack PBO.
        f.tex_storage_2d(GL_TEXTURE_2D, 1, internal, w, h);
      }
      if (!MatchesTexture(w, h, internal)) return false;
      api.bind_framebuffer(FRAMEBUFFER, framebuffer);
      const auto attachment = shared ? gl::COLOR_ATTACHMENT : DEPTH_STENCIL_ATTACHMENT;
      api.attach_texture(FRAMEBUFFER, attachment, GL_TEXTURE_2D, texture, 0);
      if (!shared) {
        glReadBuffer(GL_NONE);
        glDrawBuffer(GL_NONE);
      }
      return api.check_framebuffer(FRAMEBUFFER) == gl::FRAMEBUFFER_COMPLETE;
    }
  };

  enum class InputType { INVALID, BLIT, DIRECT };

  InputType Input(const gl::Api& api, const Source& source, GLsizei w, GLsizei h) const noexcept {
    if (source.framebuffer && !f_.is_framebuffer(source.framebuffer)) return InputType::INVALID;
    api.bind_framebuffer(FRAMEBUFFER, source.framebuffer);
    GLint buffers = 0;
    glGetIntegerv(0x80A8 /* GL_SAMPLE_BUFFERS */, &buffers);
    if (buffers || api.check_framebuffer(FRAMEBUFFER) != gl::FRAMEBUFFER_COMPLETE) return InputType::INVALID;
    const auto get = [&](GLenum attachment, GLenum parameter) {
      GLint value = 0;
      f_.get_framebuffer_attachment_parameteriv(FRAMEBUFFER, attachment, parameter, &value);
      return value;
    };
    if (source.kind == Kind::DEFAULT_D24S8) {
      if (!get(GL_DEPTH, 0x8CD0) || !get(GL_STENCIL, 0x8CD0)) return InputType::INVALID;
      return get(GL_DEPTH, 0x8216 /* DEPTH_SIZE */) == 24 && get(GL_STENCIL, 0x8217 /* STENCIL_SIZE */) == 8
          ? InputType::BLIT : InputType::INVALID;
    }
    const GLint type = get(DEPTH_ATTACHMENT, 0x8CD0 /* OBJECT_TYPE */);
    if (type == GL_NONE || static_cast<GLuint>(get(DEPTH_ATTACHMENT, 0x8CD1 /* OBJECT_NAME */)) != source.object)
      return InputType::INVALID;
    if (source.kind == Kind::RENDERBUFFER_D24S8) {
      if (type != RENDERBUFFER || !f_.is_renderbuffer(source.object)) return InputType::INVALID;
      GLint previous = 0, width = 0, height = 0, format = 0;
      glGetIntegerv(0x8CA7 /* GL_RENDERBUFFER_BINDING */, &previous);
      f_.bind_renderbuffer(RENDERBUFFER, source.object);
      f_.get_renderbuffer_parameteriv(RENDERBUFFER, 0x8D42 /* WIDTH */, &width);
      f_.get_renderbuffer_parameteriv(RENDERBUFFER, 0x8D43 /* HEIGHT */, &height);
      f_.get_renderbuffer_parameteriv(RENDERBUFFER, 0x8D44 /* INTERNAL_FORMAT */, &format);
      f_.bind_renderbuffer(RENDERBUFFER, previous);
      return width == w && height == h && format == DEPTH24_STENCIL8 ? InputType::BLIT : InputType::INVALID;
    }
    if (source.kind != Kind::TEXTURE_2D_D24S8 || type != GL_TEXTURE || !glIsTexture(source.object)
        || get(DEPTH_ATTACHMENT, 0x8CD2 /* TEXTURE_LEVEL */)
        || get(DEPTH_ATTACHMENT, 0x8DA7 /* LAYERED */)) return InputType::INVALID;
    // The observer must establish GL_TEXTURE_2D before sealing. With DSA we can
    // also check the live target without accidentally binding a different type.
    if (dsa_) {
      GLint target = 0;
      get_texture_parameter_(source.object, 0x1006 /* GL_TEXTURE_TARGET */, &target);
      if (target != GL_TEXTURE_2D) return InputType::INVALID;
    }
    glBindTexture(GL_TEXTURE_2D, source.object);
    if (!MatchesTexture(w, h, DEPTH24_STENCIL8)) return InputType::INVALID;
    GLint base = 0, swizzle = 0, aspect = 0;
    glGetTexParameteriv(GL_TEXTURE_2D, 0x813C /* GL_TEXTURE_BASE_LEVEL */, &base);
    glGetTexParameteriv(GL_TEXTURE_2D, 0x8E42 /* GL_TEXTURE_SWIZZLE_R */, &swizzle);
    glGetTexParameteriv(GL_TEXTURE_2D, 0x90EA /* GL_DEPTH_STENCIL_TEXTURE_MODE */, &aspect);
    return !base && swizzle == GL_RED && aspect == GL_DEPTH_COMPONENT ? InputType::DIRECT : InputType::BLIT;
  }

  bool Initialize(const gl::Api& api) noexcept {
    supported_ = false;
    if (!f_.Load() || !api.enable_indexed || !api.disable_indexed) return false;
    if (dsa_) {
      get_texture_parameter_ = gl::Proc<decltype(get_texture_parameter_)>("glGetTextureParameteriv");
      if (!get_texture_parameter_) return false;
    }
    GLint profile = 0, distances = 0;
    glGetIntegerv(0x9126 /* GL_CONTEXT_PROFILE_MASK */, &profile);
    glGetIntegerv(0x0D32 /* GL_MAX_CLIP_DISTANCES */, &distances);
    // A traditional wglCreateContext can expose modern GL and the
    // compatibility extension without a profile mask (NVIDIA 4.6 legacy
    // context). The extension supplies the fixed-function semantics.
    compatibility_ = profile == 2 || (profile == 0 && legacy_compatibility_);
    if ((profile != 1 && !compatibility_) || distances != 8) return false;

    program_ = f_.create_program();
    if (!program_) return false;
    const auto attach = [&](GLenum type, const char* code) {
      const auto shader = f_.create_shader(type);
      if (!shader) return false;
      f_.shader_source(shader, 1, &code, nullptr);
      f_.compile_shader(shader);
      GLint compiled = 0;
      f_.get_shaderiv(shader, 0x8B81 /* GL_COMPILE_STATUS */, &compiled);
      if (compiled) f_.attach_shader(program_, shader);
      f_.delete_shader(shader);
      return compiled != 0;
    };
    GLint linked = 0;
    if (attach(0x8B31 /* GL_VERTEX_SHADER */, VERTEX) && attach(0x8B30 /* GL_FRAGMENT_SHADER */, FRAGMENT)) {
      f_.link_program(program_);
      f_.get_programiv(program_, 0x8B82 /* GL_LINK_STATUS */, &linked);
    }
    f_.gen_vertex_arrays(1, &vao_);
    f_.gen_samplers(1, &sampler_);
    if (!linked || !vao_ || !sampler_) {
      Reset(api);
      return false;
    }
    // A separate sampler overrides game depth comparison and filtering
    // without editing the texture or any game-owned sampler.
    f_.sampler_parameteri(sampler_, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    f_.sampler_parameteri(sampler_, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    f_.sampler_parameteri(sampler_, 0x884C /* GL_TEXTURE_COMPARE_MODE */, GL_NONE);
    supported_ = true;
    return true;
  }

  Functions f_;
  void(APIENTRY* get_texture_parameter_)(GLuint, GLenum, GLint*) = nullptr;
  bool supported_ = false;
  bool import_failed_ = false;
  bool compatibility_ = false;
  bool clip_control_ = false;
  bool dsa_ = false;
  bool legacy_compatibility_ = false;
  GLuint program_ = 0, sampler_ = 0, vao_ = 0;
  Image scratch_;
  std::array<Image, SLOT_COUNT> outputs_{};
  uint64_t idle_tick_ = 0;
};
}  // namespace renodx::addons::dlss5::bridge::depth_gl
