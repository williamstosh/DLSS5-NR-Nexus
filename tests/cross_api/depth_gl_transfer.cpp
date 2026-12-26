/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
// Test the uninstrumented source. All GPU readback is in the D3D12 oracle after publication.
#include "gl.hpp"

#include <bit>

#include <DirectXPackedVector.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>

namespace {
using namespace renodx::addons::dlss5::bridge;
using Microsoft::WRL::ComPtr;
constexpr int WIDTH = 127, HEIGHT = 65;
constexpr UINT D24 = (1u << 24) - 1;
constexpr GLuint FRAMEBUFFER = 0x8D40, RENDERBUFFER = 0x8D41, D24S8 = 0x88F0, DEPTH_STENCIL_ATTACHMENT = 0x821A;
constexpr GLuint UNIT0 = 0x84C0, ACTIVE_TEXTURE = 0x84E0, SAMPLER_BINDING = 0x8919, COMPARE_MODE = 0x884C;
constexpr GLuint DISCARD = 0x8C89;
constexpr GLenum PACK = 0x88EB, UNPACK = 0x88EC;
constexpr std::array<GLenum, 8> FLAGS{GL_DEPTH_TEST, GL_STENCIL_TEST, GL_CULL_FACE, DISCARD,
                                      gl::FRAMEBUFFER_SRGB, GL_DITHER, GL_COLOR_LOGIC_OP, GL_CLIP_PLANE0};
constexpr std::array NAMES{"default_blit", "renderbuffer_blit", "texture_direct"};
static_assert(SLOT_COUNT == NAMES.size());

#define CHECK(test) do { if (!(test)) { \
  std::fprintf(stderr, "FAIL line=%d test=%s win32=%lu\n", __LINE__, #test, GetLastError()); \
  throw std::runtime_error(#test); \
} } while (false)
#define HR(op) do { const auto status = (op); if (FAILED(status)) { \
  std::fprintf(stderr, "HRESULT=0x%08lx\n", status); CHECK(SUCCEEDED(status)); \
} } while (false)

void CheckGl(const char* stage) {
  const auto error = glGetError();
  if (error != GL_NO_ERROR) {
    std::fprintf(stderr, "GL error stage=%s enum=0x%x\n", stage, error);
    throw std::runtime_error(stage);
  }
}

template <typename T>
T Load(const char* name) {
  const auto address = gl::Proc<T>(name);
  if (!address) {
    std::fprintf(stderr, "missing GL entry point %s\n", name);
    throw std::runtime_error(name);
  }
  return address;
}

// No external GL headers or loader. Each HGLRC owns all its entry points and names.
struct Functions {
#define ENTRY(name, result, ...) \
  using name##Type = result(APIENTRY*)(__VA_ARGS__); \
  name##Type name = Load<name##Type>("gl" #name)
  ENTRY(GenQueries, void, GLsizei, GLuint*);
  ENTRY(BeginQuery, void, GLenum, GLuint);
  ENTRY(EndQuery, void, GLenum);
  ENTRY(DeleteQueries, void, GLsizei, const GLuint*);
  ENTRY(ActiveTexture, void, GLenum);
  ENTRY(GenBuffers, void, GLsizei, GLuint*);
  ENTRY(BindBuffer, void, GLenum, GLuint);
  ENTRY(BufferData, void, GLenum, ptrdiff_t, const void*, GLenum);
  ENTRY(GetBufferSubData, void, GLenum, ptrdiff_t, ptrdiff_t, void*);
  ENTRY(GenSamplers, void, GLsizei, GLuint*);
  ENTRY(BindSampler, void, GLuint, GLuint);
  ENTRY(SamplerParameteri, void, GLuint, GLenum, GLint);
  ENTRY(GenVertexArrays, void, GLsizei, GLuint*);
  ENTRY(BindVertexArray, void, GLuint);
  ENTRY(GenFramebuffers, void, GLsizei, GLuint*);
  ENTRY(BindFramebuffer, void, GLenum, GLuint);
  ENTRY(FramebufferTexture2D, void, GLenum, GLenum, GLenum, GLuint, GLint);
  ENTRY(CheckFramebufferStatus, GLenum, GLenum);
  ENTRY(GetFramebufferAttachmentParameteriv, void, GLenum, GLenum, GLenum, GLint*);
  ENTRY(GenRenderbuffers, void, GLsizei, GLuint*);
  ENTRY(BindRenderbuffer, void, GLenum, GLuint);
  ENTRY(RenderbufferStorage, void, GLenum, GLenum, GLsizei, GLsizei);
  ENTRY(FramebufferRenderbuffer, void, GLenum, GLenum, GLenum, GLuint);
  ENTRY(CreateShader, GLuint, GLenum);
  ENTRY(ShaderSource, void, GLuint, GLsizei, const char* const*, const GLint*);
  ENTRY(CompileShader, void, GLuint);
  ENTRY(GetShaderiv, void, GLuint, GLenum, GLint*);
  ENTRY(GetShaderInfoLog, void, GLuint, GLsizei, GLsizei*, char*);
  ENTRY(DeleteShader, void, GLuint);
  ENTRY(CreateProgram, GLuint);
  ENTRY(AttachShader, void, GLuint, GLuint);
  ENTRY(LinkProgram, void, GLuint);
  ENTRY(GetProgramiv, void, GLuint, GLenum, GLint*);
  ENTRY(GetProgramInfoLog, void, GLuint, GLsizei, GLsizei*, char*);
  ENTRY(UseProgram, void, GLuint);
  ENTRY(GetUniformLocation, GLint, GLuint, const char*);
  ENTRY(Uniform1i, void, GLint, GLint);
  ENTRY(GetBooleani_v, void, GLenum, GLuint, GLboolean*);
  ENTRY(ColorMaski, void, GLuint, GLboolean, GLboolean, GLboolean, GLboolean);
  ENTRY(IsEnabledi, GLboolean, GLenum, GLuint);
  ENTRY(Enablei, void, GLenum, GLuint);
  ENTRY(Disablei, void, GLenum, GLuint);
#undef ENTRY

  using Viewport = void(APIENTRY*)(GLuint, GLfloat, GLfloat, GLfloat, GLfloat);
  using ViewportQuery = void(APIENTRY*)(GLenum, GLuint, GLfloat*);
  Viewport viewport = nullptr;
  ViewportQuery query_viewport = nullptr;
  Functions() {
    GLint major = 0, minor = 0;
    glGetIntegerv(0x821B, &major);
    glGetIntegerv(0x821C, &minor);
    bool arrays = (major > 4 || (major == 4 && minor >= 1));
    if (!arrays) {
      const auto extension = Load<const GLubyte*(APIENTRY*)(GLenum, GLuint)>("glGetStringi");
      GLint count = 0;
      glGetIntegerv(0x821D, &count);
      for (GLint i = 0; i < count; ++i) {
        const auto* name = reinterpret_cast<const char*>(extension(GL_EXTENSIONS, static_cast<GLuint>(i)));
        if (name && std::strcmp(name, "GL_ARB_viewport_array") == 0) {
          arrays = true;
          break;
        }
      }
    }
    if (arrays) {
      viewport = Load<Viewport>("glViewportIndexedf");
      query_viewport = Load<ViewportQuery>("glGetFloati_v");
    }
  }
  void SetViewport(float x, float y, float width, float height) const {
    if (viewport) {
      viewport(0, x, y, width, height);
    } else {
      glViewport(static_cast<GLint>(x), static_cast<GLint>(y), static_cast<GLsizei>(width), static_cast<GLsizei>(height));
    }
  }
  void Enable(GLenum cap, bool active) const {
    if (cap == GL_BLEND || (cap == GL_SCISSOR_TEST && viewport)) {
      if (active) Enablei(cap, 0);
      else Disablei(cap, 0);
    } else if (active) {
      glEnable(cap);
    } else {
      glDisable(cap);
    }
  }
  GLuint Program(const char* fragment) const {
    const auto program = CreateProgram();
    const auto attach = [&](GLenum kind, const char* code) {
      const auto shader = CreateShader(kind);
      ShaderSource(shader, 1, &code, nullptr);
      CompileShader(shader);
      GLint compiled = 0;
      GetShaderiv(shader, 0x8B81, &compiled);
      if (!compiled) {
        char message[2048]{};
        GetShaderInfoLog(shader, sizeof(message), nullptr, message);
        std::fprintf(stderr, "%s\n", message);
      }
      CHECK(compiled);
      AttachShader(program, shader);
      DeleteShader(shader);
    };
    attach(0x8B31, R"glsl(#version 330 core
      void main() {
        vec2 t = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
        gl_Position = vec4(t * 2.0 - 1.0, 0.0, 1.0);
      })glsl");
    attach(0x8B30, fragment);
    LinkProgram(program);
    GLint linked = 0;
    GetProgramiv(program, 0x8B82, &linked);
    if (!linked) {
      char message[2048]{};
      GetProgramInfoLog(program, sizeof(message), nullptr, message);
      std::fprintf(stderr, "%s\n", message);
    }
    CHECK(linked);
    return program;
  }
};

struct State {
  GLint draw = 0, read = 0, draw_selector = 0, read_selector = 0;
  GLint program = 0, vao = 0, rbo = 0, unit = 0, texture = 0, texture0 = 0, sampler0 = 0;
  GLint pack = 0, unpack = 0;
  std::array<GLint, 2> polygon{};
  std::array<GLint, 4> box{};
  std::array<GLfloat, 4> viewport{}, viewport1{};
  std::array<GLdouble, 2> depth_range{};
  std::array<GLboolean, 4> mask{}, mask1{};
  std::array<GLboolean, FLAGS.size()> enabled{};
  GLboolean scissor = 0, scissor1 = 0, blend = 0, blend1 = 0;
  bool operator==(const State&) const = default;

  explicit State(const Functions& glx) {
    glGetIntegerv(gl::DRAW_FRAMEBUFFER_BINDING, &draw);
    glGetIntegerv(gl::READ_FRAMEBUFFER_BINDING, &read);
    glGetIntegerv(GL_DRAW_BUFFER, &draw_selector);
    glGetIntegerv(GL_READ_BUFFER, &read_selector);
    glGetIntegerv(0x8B8D, &program);
    glGetIntegerv(0x85B5, &vao);
    glGetIntegerv(0x8CA7, &rbo);
    glGetIntegerv(0x88ED, &pack);
    glGetIntegerv(0x88EF, &unpack);
    glGetIntegerv(ACTIVE_TEXTURE, &unit);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);
    glx.ActiveTexture(UNIT0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture0);
    glGetIntegerv(SAMPLER_BINDING, &sampler0);
    glx.ActiveTexture(unit);
    glGetIntegerv(GL_POLYGON_MODE, polygon.data());
    glGetIntegerv(GL_SCISSOR_BOX, box.data());
    glGetFloatv(GL_VIEWPORT, viewport.data());
    glGetDoublev(GL_DEPTH_RANGE, depth_range.data());
    if (glx.viewport) {
      glx.query_viewport(GL_VIEWPORT, 1, viewport1.data());
      scissor1 = glx.IsEnabledi(GL_SCISSOR_TEST, 1);
    }
    scissor = glIsEnabled(GL_SCISSOR_TEST);
    blend = glx.IsEnabledi(GL_BLEND, 0);
    blend1 = glx.IsEnabledi(GL_BLEND, 1);
    glx.GetBooleani_v(GL_COLOR_WRITEMASK, 0, mask.data());
    glx.GetBooleani_v(GL_COLOR_WRITEMASK, 1, mask1.data());
    for (size_t i = 0; i < FLAGS.size(); ++i) enabled[i] = glIsEnabled(FLAGS[i]);
  }
  void Restore(const Functions& glx) const {
    glx.UseProgram(program);
    glx.BindVertexArray(vao);
    glx.BindSampler(0, sampler0);
    glx.ActiveTexture(UNIT0);
    glBindTexture(GL_TEXTURE_2D, texture0);
    glx.ActiveTexture(unit);
    glx.BindFramebuffer(gl::DRAW_FRAMEBUFFER, draw);
    glx.BindFramebuffer(gl::READ_FRAMEBUFFER, read);
    glx.SetViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
    glPolygonMode(GL_FRONT_AND_BACK, polygon[0]);
    glx.ColorMaski(0, mask[0], mask[1], mask[2], mask[3]);
    glx.Enable(GL_BLEND, blend != 0);
    glx.Enable(GL_SCISSOR_TEST, scissor != 0);
    for (size_t i = 0; i < FLAGS.size(); ++i) glx.Enable(FLAGS[i], enabled[i] != 0);
  }
};

struct Handle {
  HANDLE value = nullptr;
  ~Handle() {
    if (value) CloseHandle(value);
  }
};
struct Plane {
  ComPtr<ID3D12Resource> image, readback;
  Handle shared;
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout{};

  void Create(ID3D12Device* device, DXGI_FORMAT format) {
    const D3D12_RESOURCE_DESC desc{
        .Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, .Width = WIDTH, .Height = HEIGHT,
        .DepthOrArraySize = 1, .MipLevels = 1, .Format = format, .SampleDesc = {1, 0},
        .Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET};
    const D3D12_HEAP_PROPERTIES gpu{.Type = D3D12_HEAP_TYPE_DEFAULT};
    HR(device->CreateCommittedResource(&gpu, D3D12_HEAP_FLAG_SHARED, &desc, D3D12_RESOURCE_STATE_COMMON,
                                       nullptr, IID_PPV_ARGS(&image)));
    HR(device->CreateSharedHandle(image.Get(), nullptr, GENERIC_ALL, nullptr, &shared.value));
    UINT64 bytes = 0;
    device->GetCopyableFootprints(&desc, 0, 1, 0, &layout, nullptr, nullptr, &bytes);
    const D3D12_RESOURCE_DESC buffer{
        .Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = bytes, .Height = 1, .DepthOrArraySize = 1,
        .MipLevels = 1, .SampleDesc = {1, 0}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
    const D3D12_HEAP_PROPERTIES cpu{.Type = D3D12_HEAP_TYPE_READBACK};
    HR(device->CreateCommittedResource(&cpu, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_COPY_DEST,
                                       nullptr, IID_PPV_ARGS(&readback)));
  }

  void Read(ID3D12GraphicsCommandList* list) const {
    D3D12_RESOURCE_BARRIER barrier{
        .Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
        .Transition = {image.Get(), 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE}};
    list->ResourceBarrier(1, &barrier);
    const D3D12_TEXTURE_COPY_LOCATION src{.pResource = image.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
                                         .SubresourceIndex = 0};
    const D3D12_TEXTURE_COPY_LOCATION dst{.pResource = readback.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
                                         .PlacedFootprint = layout};
    list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    list->ResourceBarrier(1, &barrier);
  }
};

struct Slot {
  Plane color, depth;
  Handle event, shared;
  ComPtr<ID3D12Fence> ready;
  uint64_t value = 0;
  bool got_depth = false;
  UINT frame = 0;
  bool published = false;
};

struct Pattern {
  static constexpr std::array<UINT, 4> R{197, 13, 89, 240};
  static UINT Code(UINT cell, UINT frame) {
    // Interior values land just above an exactly representable half. Round-to-nearest
    // and truncation must return the same half code even after D24 quantization.
    const UINT codes[]{0, D24, ((5u + frame) << 19) + 32, (14u << 20) + 32};
    return codes[cell];
  }
  static void Verify(const Slot& slot, bool half) {
    void* color = nullptr;
    void* depth = nullptr;
    HR(slot.color.readback->Map(0, nullptr, &color));
    if (slot.got_depth) HR(slot.depth.readback->Map(0, nullptr, &depth));
    for (int y = 0; y < HEIGHT; ++y) {
      const auto* rgba = static_cast<const uint8_t*>(color) + slot.color.layout.Footprint.RowPitch * y;
      const auto* row = depth ? static_cast<const uint8_t*>(depth) + slot.depth.layout.Footprint.RowPitch * y : nullptr;
      for (int x = 0; x < WIDTH; ++x) {
        const auto cell = (x < 41 ? 0u : 1u) + ((HEIGHT - 1 - y) < 23 ? 0u : 2u);
        const auto expected = static_cast<float>(Code(cell, slot.frame)) / D24;
        const auto* pixel = rgba + 4 * x;
        float actual = 0;
        bool good = false;
        if (!slot.got_depth) good = true;
        else if (half) {
          const auto bits = reinterpret_cast<const uint16_t*>(row)[x];
          good = bits == DirectX::PackedVector::XMConvertFloatToHalf(expected);
          actual = DirectX::PackedVector::XMConvertHalfToFloat(bits);
        } else {
          actual = reinterpret_cast<const float*>(row)[x];
          good = (cell <= 1 ? actual == expected : std::abs(actual - expected) <= 2.f / D24);
        }
        if (!good || pixel[0] != R[cell] || pixel[1] != slot.frame + 50 || pixel[2] != 21 || pixel[3] != 255) {
          std::fprintf(stderr, "frame=%u xy=%d,%d rgba=%u,%u,%u,%u expected_rg=%u,%u z=%.9f expected=%.9f\n",
                       slot.frame, x, y, pixel[0], pixel[1], pixel[2], pixel[3], R[cell], slot.frame + 50, actual, expected);
          throw std::runtime_error("paired pixel or orientation mismatch");
        }
      }
    }
    const D3D12_RANGE untouched{0, 0};
    if (slot.got_depth) slot.depth.readback->Unmap(0, &untouched);
    slot.color.readback->Unmap(0, &untouched);
  }
};

struct Scene {
  const Functions& f;

  GLuint sources[3]{}, texture = 0, rbo = 0;
  GLuint buffers[2]{};
  GLuint game_program = 0, vaos[2]{}, samplers[2]{}, poisons[2]{};

  explicit Scene(const Functions& functions) : f(functions) {
    game_program = f.Program(R"glsl(#version 330 core
      out vec4 color;
      void main() { color = vec4(1.0); })glsl");
    f.GenVertexArrays(2, vaos);
    f.GenSamplers(2, samplers);
    f.SamplerParameteri(samplers[0], GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    f.SamplerParameteri(samplers[0], GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    f.SamplerParameteri(samplers[0], COMPARE_MODE, GL_NONE);
    f.SamplerParameteri(samplers[1], COMPARE_MODE, 0x884E);
    glGenTextures(2, poisons);
    f.GenFramebuffers(2, sources + 1);
    const auto depth_only = [&] {
      glReadBuffer(GL_NONE);
      glDrawBuffer(GL_NONE);
      CHECK(f.CheckFramebufferStatus(FRAMEBUFFER) == gl::FRAMEBUFFER_COMPLETE);
    };
    f.BindFramebuffer(FRAMEBUFFER, sources[1]);
    f.GenRenderbuffers(1, &rbo);
    f.BindRenderbuffer(RENDERBUFFER, rbo);
    f.RenderbufferStorage(RENDERBUFFER, D24S8, WIDTH, HEIGHT);
    f.FramebufferRenderbuffer(FRAMEBUFFER, DEPTH_STENCIL_ATTACHMENT, RENDERBUFFER, rbo);
    depth_only();
    const auto image = [&](GLuint fbo, GLuint* name) {
      f.BindFramebuffer(FRAMEBUFFER, fbo);
      glGenTextures(1, name);
      glBindTexture(GL_TEXTURE_2D, *name);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
      glTexImage2D(GL_TEXTURE_2D, 0, D24S8, WIDTH, HEIGHT, 0, 0x84F9, 0x84FA, nullptr);
      f.FramebufferTexture2D(FRAMEBUFFER, DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, *name, 0);
      depth_only();
    };
    image(sources[2], &texture);
    glTexParameteri(GL_TEXTURE_2D, COMPARE_MODE, 0x884E);
    f.GenBuffers(2, buffers);
    f.BindBuffer(PACK, buffers[0]);
    f.BufferData(PACK, SLOT_COUNT * 8, nullptr, 0x88E1 /* GL_STREAM_READ */);
    f.BindBuffer(UNPACK, buffers[1]);
    f.BufferData(UNPACK, 32, nullptr, 0x88E0 /* GL_STREAM_DRAW */);
    CheckGl("D24S8 fixtures");
  }

  void Draw(UINT frame, bool reversed) const {
    const auto surface = sources[frame % SLOT_COUNT];
    f.BindFramebuffer(FRAMEBUFFER, 0);
    glReadBuffer(GL_FRONT);
    glDrawBuffer(GL_BACK);
    for (const auto cap : FLAGS) glDisable(cap);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_TRUE);
    glEnable(GL_SCISSOR_TEST);
    for (UINT cell = 0; cell < 4; ++cell) {
      const int x = ((cell & 1) ? 41 : 0);
      const int y = ((cell & 2) ? 23 : 0);
      glScissor(x, y, x ? WIDTH - x : 41, y ? HEIGHT - y : 23);
      const UINT near_code = Pattern::Code(cell, frame);
      const UINT raw = (reversed ? near_code : D24 - near_code);
      glClearDepth(static_cast<double>(raw) / D24);
      glClearColor(Pattern::R[cell] / 255.f, (50.f + frame) / 255.f, 21.f / 255.f, 1);
      f.BindFramebuffer(gl::DRAW_FRAMEBUFFER, 0);
      glClear(GL_COLOR_BUFFER_BIT);
      f.BindFramebuffer(gl::DRAW_FRAMEBUFFER, surface);
      glClear(GL_DEPTH_BUFFER_BIT);
    }
    // Leave different, complete read/draw FBOs, a cropped viewport and hostile state.
    f.BindFramebuffer(gl::DRAW_FRAMEBUFFER, sources[1]);
    f.BindFramebuffer(gl::READ_FRAMEBUFFER, sources[2]);
    f.ActiveTexture(UNIT0);
    glBindTexture(GL_TEXTURE_2D, poisons[0]);
    f.BindSampler(0, samplers[1]);
    f.ActiveTexture(UNIT0 + 3);
    glBindTexture(GL_TEXTURE_2D, poisons[1]);
    f.UseProgram(game_program);
    f.BindVertexArray(vaos[1]);
    glDepthRange(.125, .875);
    glScissor(3, 1, 2, 7);
    f.SetViewport(7, 5, 43, 19);
    if (f.viewport) {
      f.viewport(1, 13, 23, 7, 9);
      f.Disablei(GL_SCISSOR_TEST, 1);
    }
    f.ColorMaski(0, GL_FALSE, GL_TRUE, GL_FALSE, GL_TRUE);
    f.ColorMaski(1, GL_TRUE, GL_FALSE, GL_FALSE, GL_TRUE);
    f.Enablei(GL_BLEND, 0);
    f.Disablei(GL_BLEND, 1);
    glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
    for (const auto cap : FLAGS) glEnable(cap);
    CheckGl("game render");
  }
};

struct Probe {
  const Scene& scene;
  bool half;
  UINT frame = 0, pairs = 0, color_only = 0, batch = 0, requests = 0;
  bool reversed = false;
  std::array<Slot, SLOT_COUNT> slots;
  ComPtr<ID3D12Device> device;

  Probe(const Scene& input, bool fp16) : scene(input), half(fp16) {}
  bool ExpectedDepth() const { return batch < 2 || batch >= 5; }

  bool Acquire12(ID3D12Device* source, UINT width, UINT height, DXGI_FORMAT format, CaptureSlot* slot) {
    CHECK(width == WIDTH && height == HEIGHT && format == DXGI_FORMAT_R8G8B8A8_UNORM);
    if (!device) {
      device = source;
      const auto id = source->GetAdapterLuid();
      std::printf("LUID=%08lx:%08lx output=%s\n", id.HighPart, id.LowPart, half ? "R16F" : "R32F");
    }
    CHECK(device.Get() == source);
    const UINT index = frame % SLOT_COUNT;
    auto& entry = slots[index];
    if (!entry.ready) {
      entry.event.value = CreateEventW(nullptr, FALSE, FALSE, nullptr);
      CHECK(entry.event.value);
      HR(device->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&entry.ready)));
      HR(device->CreateSharedHandle(entry.ready.Get(), nullptr, GENERIC_ALL, nullptr, &entry.shared.value));
      entry.color.Create(source, format);
      entry.depth.Create(source, half ? DXGI_FORMAT_R16_FLOAT : DXGI_FORMAT_R32_FLOAT);
    }
    CHECK(!entry.published && entry.ready->GetCompletedValue() == entry.value);
    if (batch == 6) {
      CHECK(CloseHandle(entry.depth.shared.value));
      entry.depth.shared.value = nullptr;
      entry.depth.image.Reset();
      entry.depth.readback.Reset();
      entry.depth.Create(source, half ? DXGI_FORMAT_R16_FLOAT : DXGI_FORMAT_R32_FLOAT);
    }
    entry.got_depth = false;
    entry.value = (1ull << 35) + frame + 1;
    entry.frame = frame;
    *slot = {.texture = entry.color.image.Get(), .ready = entry.ready.Get(), .texture_handle = entry.color.shared.value,
             .ready_handle = entry.shared.value, .value = entry.value, .generation = 1, .index = index};
    return true;
  }

  void Cancel12(const CaptureSlot&) { throw std::runtime_error("external color import or blit failed"); }

  struct Export {
    HANDLE texture_handle = nullptr;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    uint64_t generation = 0;
  };

  Export Depth12(const CaptureSlot& target, UINT) {
    ++requests;
    auto& slot = slots.at(target.index);
    CHECK(slot.frame == frame && target.value == slot.value);
    Export plane{slot.depth.shared.value, half ? DXGI_FORMAT_R16_FLOAT : DXGI_FORMAT_R32_FLOAT, batch == 6 ? 2ull : 1ull};
    if (batch == 3) {
      if (!target.index) return {};
      if (target.index == 1) plane.texture_handle = target.texture_handle;
      if (target.index == 2) plane.format = DXGI_FORMAT_B8G8R8A8_UNORM;
    }
    return plane;
  }

  bool Publish12(const CaptureSlot& target, uint64_t generation, bool direction) {
    CHECK(ExpectedDepth() && generation == frame + 100 && direction == reversed);
    auto& slot = slots.at(target.index);
    CHECK(!slot.published && slot.value == target.value && slot.frame == frame);
    slot.got_depth = true;
    slot.published = true;
    ++pairs;
    return batch != 6;  // Simulate a disconnect after the signal. No retry.
  }

  bool Publish12(const CaptureSlot& target) {
    CHECK(!ExpectedDepth());
    auto& slot = slots.at(target.index);
    CHECK(!slot.published && slot.value == target.value && slot.frame == frame);
    slot.published = true;
    ++color_only;
    return true;
  }

  struct ColorSink {
    Probe* owner;
    bool Acquire12(ID3D12Device* device, UINT w, UINT h, DXGI_FORMAT fmt, CaptureSlot* slot) {
      return owner->Acquire12(device, w, h, fmt, slot);
    }
    void Cancel12(const CaptureSlot& slot) { owner->Cancel12(slot); }
    bool Publish12(const CaptureSlot& slot) { return owner->Publish12(slot); }
  };

  void VerifyBatch() {
    // Oracle only, outside the capture path. Do not put a GPU queue wait
    // on an unproven signal, even if the GL driver lost the submission.
    std::array<HANDLE, SLOT_COUNT> events{};
    for (UINT i = 0; i < SLOT_COUNT; ++i) {
      auto& slot = slots[i];
      CHECK(slot.published);
      events[i] = slot.event.value;
      HR(slot.ready->SetEventOnCompletion(slot.value, events[i]));
    }
    CHECK(WaitForMultipleObjects(SLOT_COUNT, events.data(), TRUE, 5000) == WAIT_OBJECT_0);
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> done;
    const D3D12_COMMAND_QUEUE_DESC desc{.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
    HR(device->CreateCommandQueue(&desc, IID_PPV_ARGS(&queue)));
    HR(device->CreateCommandAllocator(desc.Type, IID_PPV_ARGS(&allocator)));
    HR(device->CreateCommandList(0, desc.Type, allocator.Get(), nullptr, IID_PPV_ARGS(&list)));
    HR(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&done)));
    for (const auto& slot : slots) {
      CHECK(slot.ready->GetCompletedValue() == slot.value);
      HR(queue->Wait(slot.ready.Get(), slot.value));
      slot.color.Read(list.Get());
      if (slot.got_depth) slot.depth.Read(list.Get());
    }
    HR(list->Close());
    ID3D12CommandList* lists[]{list.Get()};
    queue->ExecuteCommandLists(1, lists);
    HR(queue->Signal(done.Get(), 1));
    HR(done->SetEventOnCompletion(1, events[0]));
    CHECK(WaitForSingleObject(events[0], 5000) == WAIT_OBJECT_0 && done->GetCompletedValue() == 1);
    for (auto& slot : slots) {
      CHECK(slot.got_depth == ExpectedDepth());
      Pattern::Verify(slot, half);
      std::printf("PASS frame=%u route=%s near=%s output=%s pixels=%d signal=%llu state=restored orientation=top-left\n",
                  slot.frame, slot.got_depth ? NAMES[slot.frame % SLOT_COUNT] : "color_only",
                  reversed ? "z" : "1-z", half ? "R16F" : "R32F",
                  WIDTH * HEIGHT, static_cast<unsigned long long>(slot.value));
      slot.published = false;
    }
  }
};
}  // namespace

int main(int argc, char** argv) try {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  CHECK(argc == 2);
  const int requested = 43;
  const int requested_profile = std::atoi(argv[1]);
  CHECK(requested_profile >= 0 && requested_profile <= 2);
  const WNDCLASSW wc{.style = CS_OWNDC, .lpfnWndProc = DefWindowProcW, .hInstance = GetModuleHandleW(nullptr),
                     .lpszClassName = L"NrGlDepthProbe"};
  CHECK(RegisterClassW(&wc));
  const auto window = CreateWindowExW(WS_EX_NOACTIVATE, wc.lpszClassName, L"", WS_POPUP, 0, 0,
                                      WIDTH, HEIGHT, nullptr, nullptr, wc.hInstance, nullptr);
  CHECK(window);
  const auto dc = GetDC(window);
  const PIXELFORMATDESCRIPTOR fmt{.nSize = sizeof(PIXELFORMATDESCRIPTOR), .nVersion = 1,
      .dwFlags = PFD_DRAW_TO_WINDOW | PFD_DOUBLEBUFFER | PFD_SUPPORT_OPENGL, .iPixelType = PFD_TYPE_RGBA,
      .cColorBits = 32, .cAlphaBits = 8, .cDepthBits = 24, .cStencilBits = 8};
  const int pixel = ChoosePixelFormat(dc, &fmt);
  PIXELFORMATDESCRIPTOR actual{};
  CHECK(pixel && DescribePixelFormat(dc, pixel, sizeof(actual), &actual) && SetPixelFormat(dc, pixel, &actual));
  CHECK(actual.cDepthBits == 24 && actual.cStencilBits == 8 && (actual.dwFlags & PFD_DOUBLEBUFFER));
  const auto bootstrap = wglCreateContext(dc);
  CHECK(bootstrap && wglMakeCurrent(dc, bootstrap));
  auto context = bootstrap;
  if (requested_profile) {
    const auto create = Load<HGLRC(WINAPI*)(HDC, HGLRC, const int*)>("wglCreateContextAttribsARB");
    const int attrs[]{0x2091, requested / 10, 0x2092, requested % 10, 0x9126, requested_profile, 0};
    context = create(dc, nullptr, attrs);
    CHECK(context && wglMakeCurrent(dc, context) && wglDeleteContext(bootstrap));
  }
  const Functions f;
  GLint depth = 0, stencil = 0, samples = -1, profile = 0;
  f.GetFramebufferAttachmentParameteriv(FRAMEBUFFER, GL_DEPTH, 0x8216, &depth);
  f.GetFramebufferAttachmentParameteriv(FRAMEBUFFER, GL_STENCIL, 0x8217, &stencil);
  glGetIntegerv(0x80A9, &samples);
  glGetIntegerv(0x9126, &profile);
  std::printf("NATIVE_GPU bits=%u requested=%d actual=%s renderer=%s profile=%d viewport_array=%d D=%d S=%d samples=%d\n",
              static_cast<UINT>(8 * sizeof(void*)), requested, glGetString(GL_VERSION), glGetString(GL_RENDERER),
              profile, f.viewport != nullptr, depth, stencil, samples);
  CheckGl("WGL default framebuffer");
  bool legacy_compatibility = false;
  if (!requested_profile) {
    const auto extension = Load<const GLubyte*(APIENTRY*)(GLenum, GLuint)>("glGetStringi");
    GLint count = 0;
    glGetIntegerv(0x821D, &count);
    for (GLint i = 0; i < count; ++i) {
      const auto* name = reinterpret_cast<const char*>(extension(GL_EXTENSIONS, static_cast<GLuint>(i)));
      if (name && std::strcmp(name, "GL_ARB_compatibility") == 0) {
        legacy_compatibility = true;
        break;
      }
    }
    CHECK(legacy_compatibility && (profile == 0 || profile == 2));
    std::printf("Legacy WGL compatibility extension=%u actual_profile=%d\n",
                static_cast<unsigned>(legacy_compatibility), profile);
  } else {
    CHECK(profile == requested_profile);
  }
  const bool compatibility = requested_profile != 1;
  CHECK(depth == 24 && stencil == 8 && !samples);
  const Scene scene(f);
  GLuint query = 0;
  f.GenQueries(1, &query);
  CHECK(query);
  for (const bool half : {true, false}) {
    Probe sink(scene, half);
    GlSource capture;
    for (UINT batch = 0; batch < 7; ++batch) {
      sink.batch = batch;
      const bool reversed = (batch & 1) != 0;
      sink.reversed = reversed;
      for (UINT i = 0; i < SLOT_COUNT; ++i) {
        sink.frame = batch * 3 + i;
        std::printf("batch=%u slot=%u frame=%u\n", batch, i, sink.frame);
        scene.Draw(sink.frame, reversed);
        if (compatibility && i != 0) {
          glPolygonMode(GL_FRONT, i == 1 ? GL_FILL : GL_POINT);
          glPolygonMode(GL_BACK, GL_LINE);
        }
        const State before(f);
        CHECK(before.polygon[0] == (compatibility && i != 0 ? (i == 1 ? GL_FILL : GL_POINT) : GL_LINE));
        if (compatibility) CHECK(before.polygon[1] == GL_LINE);
        CHECK(static_cast<GLuint>(before.pack) == scene.buffers[0] && static_cast<GLuint>(before.unpack) == scene.buffers[1]);
        using depth_gl::Kind;
        const Kind kinds[]{Kind::DEFAULT_D24S8, Kind::RENDERBUFFER_D24S8, Kind::TEXTURE_2D_D24S8};
        depth_gl::Source source{.kind = kinds[i], .context = context, .dc = dc, .framebuffer = scene.sources[i],
            .object = i == 1 ? scene.rbo : (i == 2 ? scene.texture : 0), .width = WIDTH, .height = HEIGHT,
            .generation = sink.frame + 100, .reversed = reversed};
        if (batch == 2 && i == 1) source.context = nullptr;
        if (batch == 2 && i == 2) ++source.width;
        if (batch == 4 && !i) f.BeginQuery(0x8914, query);
        if (batch == 4 && i == 1) ++source.object;
        if (batch == 4 && i == 2) source.framebuffer = scene.sources[1];
        if (batch == 5 && i == 2) {
          glBindTexture(GL_TEXTURE_2D, scene.texture);
          glTexParameteri(GL_TEXTURE_2D, 0x8E42, GL_ONE);
          glBindTexture(GL_TEXTURE_2D, before.texture);
        }
        if (compatibility) {
          glAlphaFunc(GL_NEVER, 0);
          glEnable(GL_ALPHA_TEST);
          glEnable(GL_POLYGON_STIPPLE);
        }
        CheckGl("state before");
        Probe::ColorSink legacy{&sink};
        // No callback or Depth12 API in the legacy color sink. Separately,
        // an explicit off mode keeps the normal sink from requesting depth.
        bool began = false;
        const auto begin = [&](GlSource::Route active, bool can_supply_depth) {
          CHECK(!began && active == GlSource::Route::EXTERNAL_D3D12 && can_supply_depth);
          began = true;
        };
        const bool legacy_only = batch == 2 && !i && half;
        const bool ok = legacy_only ? capture.Present(WIDTH, HEIGHT, &legacy)
                                    : capture.Present(WIDTH, HEIGHT, &sink, source, (batch == 2 && !i) ? 0u : 1u, begin);
        CHECK(began != legacy_only && ok == (batch != 6));
        CHECK(capture.GetRoute() == GlSource::Route::EXTERNAL_D3D12);
        CheckGl("depth and color capture");
        if (batch == 4 && !i) f.EndQuery(0x8914);
        if (compatibility) {
          CHECK(glIsEnabled(GL_ALPHA_TEST) && glIsEnabled(GL_POLYGON_STIPPLE));
          glDisable(GL_ALPHA_TEST);
          glDisable(GL_POLYGON_STIPPLE);
        }
        if (batch == 5 && i == 2) {
          glBindTexture(GL_TEXTURE_2D, scene.texture);
          GLint swizzle = 0;
          glGetTexParameteriv(GL_TEXTURE_2D, 0x8E42, &swizzle);
          CHECK(swizzle == GL_ONE);
          glTexParameteri(GL_TEXTURE_2D, 0x8E42, GL_RED);
          glBindTexture(GL_TEXTURE_2D, before.texture);
        }
        CHECK(before == State(f));
        CHECK(wglGetCurrentContext() == context && wglGetCurrentDC() == dc);
        f.BindFramebuffer(gl::READ_FRAMEBUFFER, 0);
        GLint selector = 0, draw = 0;
        glGetIntegerv(GL_READ_BUFFER, &selector);
        CHECK(selector == GL_FRONT);
        f.BindFramebuffer(gl::READ_FRAMEBUFFER, before.read);
        f.BindFramebuffer(gl::DRAW_FRAMEBUFFER, 0);
        glGetIntegerv(GL_DRAW_BUFFER, &draw);
        CHECK(draw == GL_BACK);
        f.BindFramebuffer(gl::DRAW_FRAMEBUFFER, before.draw);
        CheckGl("state verification");
      }
      sink.VerifyBatch();
    }
    CHECK(sink.pairs == 12 && sink.color_only == 9 && sink.requests == 18);
    capture.Reset();
  }
  f.DeleteQueries(1, &query);
  CheckGl("release");
  CHECK(wglMakeCurrent(nullptr, nullptr) && wglDeleteContext(context));
  ReleaseDC(window, dc);
  DestroyWindow(window);
  std::printf("PASS gl-depth-v8 profile=%d bits=%u frames=42 pairs=24 color_only=18 gl_errors=0\n",
              requested_profile, static_cast<UINT>(8 * sizeof(void*)));
  return 0;
} catch (const std::exception& ex) {
  std::fprintf(stderr, "FAIL %s\n", ex.what());
  return 1;
}
