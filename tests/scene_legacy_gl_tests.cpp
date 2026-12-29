/* Copyright (C) 2026. SPDX-License-Identifier: MIT */

// Reuse the hidden core-profile fixture, state sentinel and readback
// resources. Only this test sink maps the data written by the source.
#define main LegacyGlDepthFixture
#include "cross_api/depth_gl_transfer.cpp"
#undef main

#include "../bridge/scene_legacy_layers.hpp"
#pragma warning(push)
#pragma warning(disable : 4100)
#include "vulkan_test_api_stubs.hpp"
#pragma warning(pop)

#include <vector>

namespace {
constexpr UINT X = 3, Y = 7, W = 92, H = 31;

struct SceneSink : Probe {
  using Probe::Probe;
  std::array<Plane, SLOT_COUNT> vectors, snorm, hudless, other_vectors, other_depth;
  int64_t qpc = 0;
  struct Ticket {
    uint64_t generation = 0, sequence = 0;
  };
  Ticket GetSceneTicket(int64_t timestamp) const {
    CHECK(timestamp == qpc && timestamp > 0);
    return {42, frame + 100};
  }
  bool RequestedMotion() const { return frame != 1 && frame != 4; }
  bool RequestedHudless() const { return frame != 3 && frame != 4; }
  UINT RequestedDepth() const { return frame == 2 || frame == 4 ? 0u : 2u; }
  bool HasMotion() const { return RequestedMotion() && frame != 3 && frame != 14; }
  bool HasDepth() const { return RequestedDepth() && frame != 14; }
  bool HasOtherMotion() const { return (frame >= 6 && frame < 9) || frame == 14 || frame == 15; }
  bool HasOtherDepth() const { return (frame >= 6 && frame < 9) || frame == 14 || frame == 16; }
  bool GraphWins() const { return frame == 10 || frame == 13; }
  uint64_t DepthKey() const { return !HasDepth() ? 0u : GraphWins() ? 20u : 18u; }

  Export Depth12(const CaptureSlot& target, UINT mode, bool alternate = false) {
    if (!alternate) return Probe::Depth12(target, mode);
    CHECK(HasOtherDepth() || frame == 15);
    auto& plane = other_depth[target.index];
    if (!plane.image) plane.Create(device.Get(), DXGI_FORMAT_R32_FLOAT);
    return {plane.shared.value, DXGI_FORMAT_R32_FLOAT, 1};
  }

  Export Motion12(const CaptureSlot& target, DXGI_FORMAT format, bool alternate = false) {
    if (!RequestedMotion()) return {};
    if (alternate) {
      CHECK((HasOtherMotion() || frame == 16) && format == DXGI_FORMAT_R32G32_FLOAT);
      auto& plane = other_vectors[target.index];
      if (!plane.image) plane.Create(device.Get(), format);
      return {plane.shared.value, format, 1};
    }
    auto& plane = (frame >= 6 ? snorm : vectors)[target.index];
    CHECK(format == (frame >= 6 ? DXGI_FORMAT_R16G16_SNORM : DXGI_FORMAT_R32G32_FLOAT));
    if (!plane.image) plane.Create(device.Get(), format);
    return {plane.shared.value, format, 1};
  }

  Export Hudless12(const CaptureSlot& target) {
    if (!RequestedHudless()) return {};
    auto& plane = hudless[target.index];
    if (!plane.image) plane.Create(device.Get(), DXGI_FORMAT_R8G8B8A8_UNORM);
    return {plane.shared.value, DXGI_FORMAT_R8G8B8A8_UNORM, 1};
  }

  void Metadata(const legacy::Frame& fields) const {
    CHECK(bool(fields.motion) == HasMotion() && bool(fields.before_ui) == RequestedHudless());
    CHECK(bool(fields.depth) == HasDepth() && bool(fields.alternate_depth) == HasOtherDepth());
    CHECK(bool(fields.alternate_motion) == HasOtherMotion() && fields.alternate_linked_depth == HasOtherDepth());
    if (fields.motion) CHECK(fields.motion.key == 17 && fields.motion.bottom_up);
    if (fields.alternate_motion) CHECK(fields.alternate_motion.key == 21 && fields.alternate_motion.bottom_up);
    for (const auto* motion : {&fields.motion, &fields.alternate_motion}) {
      if (*motion) CHECK(motion->width == W && motion->height == H && !motion->x && !motion->y);
    }
    if (fields.depth) {
      CHECK(fields.depth.key == DepthKey() && fields.depth.bottom_up && fields.depth.reversed == (frame % 2 != 0));
      CHECK(fields.depth.reversed_known == (frame % 2 != 0 || (frame >= 6 && !GraphWins())));
    }
    if (const auto& other = fields.alternate_depth) {
      CHECK(other.key == 22 && other.width == WIDTH && other.height == HEIGHT && other.format == DXGI_FORMAT_R32_FLOAT);
      CHECK(other.bottom_up && other.reversed_known && other.reversed == (frame % 2 == 0));
    }
    CHECK(fields.jitter_known && fields.jitter_declared == (frame >= 14));
    CHECK(fields.jitter_mixed == (frame == 15) && fields.reset == (frame == 16));
    if (frame == 14) CHECK(fields.jitter[0] == 0.f && fields.jitter[1] == 0.f);
    else CHECK(fields.jitter[0] == .125f / WIDTH && fields.jitter[1] == -.25f / HEIGHT);
    CHECK(fields.camera.world_to_clip[15] == frame + 1 && fields.reference == frame + 99);
    CHECK(fields.linked_depth == (frame == 10));
  }

  void CheckPixels(DXGI_FORMAT format, const void* data, UINT pitch, bool alternate) const {
    const auto* address = static_cast<const uint8_t*>(data);
    const bool motion = format == DXGI_FORMAT_R32G32_FLOAT || format == DXGI_FORMAT_R16G16_FLOAT
                     || format == DXGI_FORMAT_R16G16_SNORM;
    for (UINT y = 0; y < (motion ? H : HEIGHT); ++y) {
      const auto* row = address + y * pitch;
      const auto* f = reinterpret_cast<const float*>(row);
      for (UINT x = 0; x < (motion ? W : WIDTH); ++x) {
        if (format == DXGI_FORMAT_R16G16_SNORM) {
          const auto* values = reinterpret_cast<const int16_t*>(row);
          CHECK(values[2 * x] == static_cast<int>(x + X) * 11);
          CHECK(values[2 * x + 1] == -static_cast<int>(HEIGHT - Y - y) * 13);
        } else if (format == DXGI_FORMAT_R16G16_FLOAT) {
          const auto* halves = reinterpret_cast<const uint16_t*>(row);
          CHECK(DirectX::PackedVector::XMConvertHalfToFloat(halves[2 * x]) == float(x + X));
          CHECK(DirectX::PackedVector::XMConvertHalfToFloat(halves[2 * x + 1]) == -float(HEIGHT - Y - y));
        } else if (motion) {
          CHECK(f[2 * x] == float(x + X) && f[2 * x + 1] == -float(HEIGHT - Y - y));
        } else if (format == DXGI_FORMAT_R32_FLOAT) {
          if (!alternate && frame >= 6 && !GraphWins()) {
            const auto cell = (frame != 11 && x < 41 ? 0u : 1u) + ((HEIGHT - 1 - y) < 23 ? 0u : 2u);
            CHECK(std::abs(f[x] - static_cast<float>(Pattern::Code(cell, frame)) / D24) <= 2.f / D24);
            continue;
          }
          const float raw = float(HEIGHT - y) / 128.f;
          CHECK(f[x] == ((frame % 2 != 0) != alternate ? raw : 1.f - raw));
        } else {
          CHECK(format == DXGI_FORMAT_R8G8B8A8_UNORM);
          CHECK(row[4 * x] == x && row[4 * x + 1] == y && row[4 * x + 2] == 51 && row[4 * x + 3] == 255);
        }
      }
    }
  }

  bool PublishLegacy12(const CaptureSlot& capture, uint64_t key, bool direction, const legacy::Frame& fields) {
    Metadata(fields);
    CHECK(key == DepthKey());
    if (key) CHECK(direction == (frame % 2 != 0));
    const auto index = capture.index;
    auto& slot = slots[index];
    HR(slot.ready->SetEventOnCompletion(slot.value, slot.event.value));
    CHECK(WaitForSingleObject(slot.event.value, 5000) == WAIT_OBJECT_0);
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> done;
    const D3D12_COMMAND_QUEUE_DESC desc{.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
    HR(device->CreateCommandQueue(&desc, IID_PPV_ARGS(&queue)));
    HR(device->CreateCommandAllocator(desc.Type, IID_PPV_ARGS(&allocator)));
    HR(device->CreateCommandList(0, desc.Type, allocator.Get(), nullptr, IID_PPV_ARGS(&list)));
    HR(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&done)));
    const Plane* planes[]{key ? &slot.depth : nullptr, fields.motion ? &(frame >= 6 ? snorm : vectors)[index] : nullptr,
                          fields.before_ui ? &hudless[index] : nullptr, fields.alternate_motion ? &other_vectors[index] : nullptr,
                          fields.alternate_depth ? &other_depth[index] : nullptr};
    for (const auto* plane : planes) if (plane) plane->Read(list.Get());
    HR(list->Close());
    ID3D12CommandList* commands[]{list.Get()};
    queue->ExecuteCommandLists(1, commands);
    HR(queue->Signal(done.Get(), 1));
    HR(done->SetEventOnCompletion(1, slot.event.value));
    CHECK(WaitForSingleObject(slot.event.value, 5000) == WAIT_OBJECT_0);
    for (const auto* plane : planes) {
      if (!plane) continue;
      void* data = nullptr;
      HR(plane->readback->Map(0, nullptr, &data));
      CheckPixels(plane->layout.Footprint.Format, data, plane->layout.Footprint.RowPitch, plane == &other_depth[index]);
      plane->readback->Unmap(0, nullptr);
    }
    return true;
  }

  bool Submit11(ID3D11DeviceContext*, ID3D11Texture2D*, int64_t = 0) { return false; }
  bool SubmitLegacy11(ID3D11DeviceContext* immediate, ID3D11Texture2D*, int64_t timestamp, const legacy::Relay11& relay) {
    Metadata(relay.fields);
    CHECK(timestamp == qpc && (!timestamp || (relay.generation == 42 && relay.sequence == frame + 100)));
    CHECK(bool(relay.depth) == HasDepth() && relay.normalized_depth == bool(relay.depth));
    CHECK(bool(relay.alternate_depth) == HasOtherDepth() && relay.alternate_normalized_depth == HasOtherDepth());
    CHECK(bool(relay.alternate_motion) == HasOtherMotion());
    CHECK(bool(relay.motion) == HasMotion() && bool(relay.before_ui) == RequestedHudless());
    if (relay.depth) CHECK(relay.fields.depth.key == DepthKey() && relay.fields.depth.reversed == (frame % 2 != 0));
    ComPtr<ID3D11Device> owner;
    immediate->GetDevice(&owner);
    for (auto* plane : {relay.depth, relay.motion, relay.before_ui, relay.alternate_motion, relay.alternate_depth}) {
      if (!plane) continue;
      D3D11_TEXTURE2D_DESC desc{};
      plane->GetDesc(&desc);
      if (plane == relay.alternate_motion) CHECK(desc.Format == relay.fields.alternate_motion.format);
      if (plane == relay.motion) {
        CHECK(desc.Format == relay.fields.motion.format);
        if (frame == 0) std::printf("source DXGI_FORMAT=%u delivered DXGI_FORMAT=%u\n",
                                    unsigned(DXGI_FORMAT_R32G32_FLOAT), unsigned(desc.Format));
      }
      desc.Usage = D3D11_USAGE_STAGING;
      desc.BindFlags = desc.MiscFlags = 0;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      ComPtr<ID3D11Texture2D> readback;
      HR(owner->CreateTexture2D(&desc, nullptr, &readback));
      immediate->CopyResource(readback.Get(), plane);
      D3D11_MAPPED_SUBRESOURCE data{};
      HR(immediate->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &data));
      CheckPixels(desc.Format, data.pData, data.RowPitch, plane == relay.alternate_depth);
      immediate->Unmap(readback.Get(), 0);
    }
    return true;
  }
};
}  // namespace

int main() try {
  const WNDCLASSW wc{.style = CS_OWNDC, .lpfnWndProc = DefWindowProcW, .hInstance = GetModuleHandleW(nullptr),
                     .lpszClassName = L"NrLegacyGlScene"};
  CHECK(RegisterClassW(&wc));
  const auto window = CreateWindowExW(WS_EX_NOACTIVATE, wc.lpszClassName, L"", WS_POPUP, 0, 0,
                                      WIDTH, HEIGHT, nullptr, nullptr, wc.hInstance, nullptr);
  CHECK(window);
  const auto dc = GetDC(window);
  const PIXELFORMATDESCRIPTOR fmt{.nSize = sizeof(PIXELFORMATDESCRIPTOR), .nVersion = 1,
      .dwFlags = PFD_DRAW_TO_WINDOW | PFD_DOUBLEBUFFER | PFD_SUPPORT_OPENGL, .iPixelType = PFD_TYPE_RGBA,
      .cColorBits = 32, .cAlphaBits = 8, .cDepthBits = 24, .cStencilBits = 8};
  CHECK(SetPixelFormat(dc, ChoosePixelFormat(dc, &fmt), &fmt));
  const auto bootstrap = wglCreateContext(dc);
  CHECK(bootstrap && wglMakeCurrent(dc, bootstrap));
  const auto create = Load<HGLRC(WINAPI*)(HDC, HGLRC, const int*)>("wglCreateContextAttribsARB");
  const int attrs[]{0x2091, 4, 0x2092, 3, 0x9126, 1, 0};
  const auto context = create(dc, nullptr, attrs);
  CHECK(context && wglMakeCurrent(dc, context) && wglDeleteContext(bootstrap));
  const Functions f;
  const auto clip = Load<void(APIENTRY*)(GLenum, GLenum)>("glClipControl");
  const Scene scene(f);
  f.BindBuffer(UNPACK, 0);
  std::vector<float> motion(WIDTH * HEIGHT * 2), depth(WIDTH * HEIGHT);
  std::vector<int16_t> signed_motion(WIDTH * HEIGHT * 2);
  std::vector<uint8_t> hudless(WIDTH * HEIGHT * 4);
  for (int y = 0; y < HEIGHT; ++y) {
    for (int x = 0; x < WIDTH; ++x) {
      const int i = y * WIDTH + x;
      depth[i] = float(y + 1) / 128.f;
      signed_motion[2 * i] = static_cast<int16_t>(x * 11);
      signed_motion[2 * i + 1] = static_cast<int16_t>(-(y + 1) * 13);
      motion[2 * i] = static_cast<float>(x);
      motion[2 * i + 1] = -float(y + 1);
      hudless[4 * i] = static_cast<uint8_t>(x);
      hudless[4 * i + 1] = static_cast<uint8_t>(y);
      hudless[4 * i + 2] = 51;
      hudless[4 * i + 3] = 255;
    }
  }
  const auto upload = [&](DXGI_FORMAT format, GLenum internal, GLenum channels, GLenum type,
                          const void* data, UINT key, UINT scale = 1) {
    GLuint id = 0;
    glGenTextures(1, &id);
    glBindTexture(GL_TEXTURE_2D, id);
    glTexImage2D(GL_TEXTURE_2D, 0, internal, WIDTH * scale, HEIGHT * scale, 0, channels, type, data);
    return legacy::Image{.handle = (uint64_t{GL_TEXTURE_2D} << 40) | id, .key = key,
                         .width = WIDTH * scale, .height = HEIGHT * scale, .format = format, .storage_height = HEIGHT * scale};
  };
  legacy::Frame fields;
  fields.motion = upload(DXGI_FORMAT_R32G32_FLOAT, 0x8230, 0x8227, GL_FLOAT, motion.data(), 17);
  fields.motion.width = W;
  fields.motion.height = H;
  fields.motion.x = X;
  fields.motion.y = Y;
  auto signed_field = upload(DXGI_FORMAT_R16G16_SNORM, 0x8F99, 0x8227, GL_SHORT, signed_motion.data(), 17);
  signed_field.width = W;
  signed_field.height = H;
  signed_field.x = X;
  signed_field.y = Y;
  fields.depth = upload(DXGI_FORMAT_D32_FLOAT, 0x8CAC, GL_DEPTH_COMPONENT, GL_FLOAT, depth.data(), 18);
  fields.before_ui = upload(DXGI_FORMAT_R8G8B8A8_UNORM, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, hudless.data(), 19);
  namespace api = reshade::api;
  struct Adapter final : nr::test::vk::DeviceApiStubs {
    UINT scale = 1;
    uint64_t get_native() const override { return reinterpret_cast<uintptr_t>(wglGetCurrentContext()); }
    api::device_api get_api() const override { return api::device_api::opengl; }
    api::resource_desc get_resource_desc(api::resource) const override {
      return {WIDTH * scale, HEIGHT * scale, 1, 1, api::format::r8g8b8a8_unorm, 1, api::memory_heap::gpu_only,
              api::resource_usage::render_target | api::resource_usage::shader_resource};
    }
    bool create_resource(const api::resource_desc& desc, const api::subresource_data*, api::resource_usage,
                         api::resource* output, void**) override {
      const auto storage = Load<void(APIENTRY*)(GLenum, GLsizei, GLenum, GLsizei, GLsizei)>("glTexStorage2D");
      GLint previous = 0;
      glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous);
      GLuint texture = 0;
      glGenTextures(1, &texture);
      glBindTexture(GL_TEXTURE_2D, texture);
      storage(GL_TEXTURE_2D, 1, GL_RGBA8, desc.texture.width, desc.texture.height);
      glBindTexture(GL_TEXTURE_2D, previous);
      output->handle = (uint64_t{GL_TEXTURE_2D} << 40) | texture;
      return texture != 0;
    }
    void destroy_resource(api::resource resource) override {
      const auto texture = static_cast<GLuint>(resource.handle);
      glDeleteTextures(1, &texture);
    }
  } adapter;
  struct Commands final : nr::test::vk::CommandListApiStubs {
    api::device* owner = nullptr;
    int copies = 0, replays = 0;
    api::device* get_device() override { return owner; }
    void copy_texture_region(api::resource source, uint32_t, const api::subresource_box*, api::resource destination,
                             uint32_t, const api::subresource_box*, api::filter_mode) override {
      const auto copy = Load<void(APIENTRY*)(GLuint, GLenum, GLint, GLint, GLint, GLint, GLuint, GLenum, GLint,
                                            GLint, GLint, GLint, GLsizei, GLsizei, GLsizei)>("glCopyImageSubData");
      const auto desc = owner->get_resource_desc(source);
      copy(static_cast<GLuint>(source.handle), GL_TEXTURE_2D, 0, 0, 0, 0,
           static_cast<GLuint>(destination.handle), GL_TEXTURE_2D, 0, 0, 0, 0, desc.texture.width, desc.texture.height, 1);
      ++copies;
    }
    void draw(uint32_t count, uint32_t, uint32_t first, uint32_t) override {
      ++replays;
      glDrawArrays(GL_TRIANGLES, first, count);
    }
  } list;
  list.owner = &adapter;
  f.BindFramebuffer(FRAMEBUFFER, 0);
  f.BindVertexArray(scene.vaos[0]);
  f.ActiveTexture(UNIT0);
  f.SetViewport(0, 0, WIDTH, HEIGHT);
  const auto display_program = f.Program(R"glsl(#version 430 core
    layout(binding = 0) uniform sampler2D source;
    out vec4 color;
    void main() { color = texelFetch(source, ivec2(gl_FragCoord.xy), 0).brga; }
  )glsl");
  f.UseProgram(display_program);
  const legacy::Surface output{.resource = {(uint64_t{0x8218} << 40) | GL_BACK}, .id = 32,
                               .format = api::format::b8g8r8a8_unorm, .width = WIDTH, .height = HEIGHT};
  std::array<legacy::Layers, 3> layers;
  std::array<legacy::Image, 3> captured;
  for (size_t pass = 0; pass < layers.size(); ++pass) {
    // Native GL rows run bottom-up. The shader path also rotates channels.
    adapter.scale = (pass == 2 ? 2u : 1u);
    const auto scale = adapter.scale;
    std::vector<uint8_t> pixels(hudless.size() * scale * scale);
    for (UINT y = 0; y < HEIGHT * scale; ++y) {
      for (UINT x = 0; x < WIDTH * scale; ++x) {
        auto* p = pixels.data() + (y * WIDTH * scale + x) * 4;
        p[0] = static_cast<uint8_t>(x / scale);
        p[1] = static_cast<uint8_t>(HEIGHT - 1 - y / scale);
        p[2] = static_cast<uint8_t>(scale == 1 ? 51u : 50u + (x % 2) * 2);
        p[3] = 255;
        if (pass == 1) std::rotate(p, p + 1, p + 3);
      }
    }
    const auto picture = upload(DXGI_FORMAT_R8G8B8A8_UNORM, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data(), 19, scale);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    const legacy::Surface offscreen{.resource = {picture.handle}, .id = picture.key,
                                    .format = api::format::r8g8b8a8_unorm, .width = picture.width, .height = picture.height};
    auto& source = layers[pass];
    source.Open(&adapter, output.resource, WIDTH, HEIGHT, true);
    source.Transfer(output, offscreen, true);
    source.Take(output.resource);
    source.Open(&adapter, output.resource, WIDTH, HEIGHT, true);
    source.Transfer(offscreen, {}, true);
    legacy::Draw draw{.list = &list, .vertices = 6, .instances = 1, .blend = true,
                      .viewport = {0, 0, WIDTH, HEIGHT}, .colors = {&offscreen, 1},
                      .blend_known = true, .dst = api::blend_factor::one_minus_source_alpha,
                      .factors_known = true, .mask_known = true};
    const State state(f);
    source.OnDraw(draw);
    source.OnDraw(draw);
    std::fill(pixels.begin(), pixels.end(), 255);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, picture.width, picture.height, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
    if (pass == 1) {
      draw.blend = false;
      draw.vertices = 3;
      draw.colors = {&output, 1};
      draw.reads = {&offscreen, 1};
      source.OnDraw(draw);
    } else {
      source.Transfer(output, offscreen, true, api::filter_mode::min_mag_mip_linear);
    }
    bool quiet = false;
    captured[pass] = source.Take(output.resource, &quiet);
    CheckGl("capture private draw");
    CHECK(captured[pass] && captured[pass].bottom_up && !quiet && state == State(f));
  }
  CHECK(list.copies == 3 && list.replays == 1);
  fields.jitter = {.125f / WIDTH, -.25f / HEIGHT};
  fields.jitter_known = true;
  f.BindBuffer(UNPACK, scene.buffers[1]);
  CheckGl("input");
  std::printf("NATIVE_GPU bits=%u renderer=%s GL=%s\n", static_cast<UINT>(8 * sizeof(void*)),
              glGetString(GL_RENDERER), glGetString(GL_VERSION));
  for (const auto policy : {GlSource::Policy::AUTOMATIC, GlSource::Policy::DX11_RELAY, GlSource::Policy::KEYED_RELAY}) {
    SceneSink sink(scene, false);
    GlSource sender(policy);
    for (sink.frame = 0; sink.frame < 18; ++sink.frame) {
      scene.Draw(sink.frame, sink.frame % 2 != 0);
      const bool upper = sink.frame % 2 != 0;
      clip(upper ? 0x8CA2 : 0x8CA1, upper ? 0x935F : 0x935E);
      auto frame = fields;
      if (sink.frame % 4 != 3) frame.before_ui = captured[sink.frame % 4];
      frame.depth.reversed_known = upper;
      frame.depth.reversed = upper;
      frame.reference = sink.frame + 99;
      frame.camera.world_to_clip[15] = sink.frame + 1;
      if (sink.frame == 3) frame.motion.handle |= 0x70000000;
      struct Clip { bool upper_left, zero_to_one; float min_depth, max_depth; };
      const auto before = legacy::gl_scene::ReadClip<Clip>();
      CHECK(before.upper_left == upper && before.zero_to_one == upper);
      depth_gl::Source source;
      if (sink.frame >= 6) {
        const auto id = sink.frame % SLOT_COUNT;
        const depth_gl::Kind kinds[]{depth_gl::Kind::DEFAULT_D24S8, depth_gl::Kind::RENDERBUFFER_D24S8,
                                     depth_gl::Kind::TEXTURE_2D_D24S8};
        source = {.kind = kinds[id], .context = context, .dc = dc, .framebuffer = scene.sources[id],
                  .object = !id ? 0 : id == 1 ? scene.rbo : scene.texture, .width = WIDTH, .height = HEIGHT,
                  .generation = 18, .reversed = upper};
        if (sink.frame < 9 || sink.frame >= 14) {
          frame.depth = {};
          frame.alternate_motion = fields.motion;
          frame.alternate_motion.key = 21;
          frame.alternate_depth = fields.depth;
          frame.alternate_depth.key = 22;
          frame.alternate_depth.reversed_known = true;
          frame.alternate_depth.reversed = !upper;
          frame.alternate_linked_depth = true;
        } else {
          // 9 and 10 have two good but different images. A traced input
          // wins. 11 binds one texture by both paths with a graph crop.
          // 12 and 13 invalidate only the preferred source.
          frame.depth.key = 20;
          frame.linked_depth = sink.frame == 10 || sink.frame == 12;
          if (sink.frame == 11) {
            frame.depth = {.handle = (uint64_t{GL_TEXTURE_2D} << 40) | scene.texture, .key = 20,
                           .width = WIDTH - 41, .height = HEIGHT, .format = DXGI_FORMAT_D24_UNORM_S8_UINT,
                           .x = 41, .storage_height = HEIGHT};
          }
          if (sink.frame == 12) frame.depth.handle |= 0x70000000;
          if (sink.frame == 13) source.object |= 0x70000000;
        }
        frame.motion = signed_field;
        // Missing primary pair, independent secondary failures, then
        // duplicate regions. No successful plane may leak into a later slot.
        if (sink.frame == 14) {
          frame.motion.handle |= 0x70000000;
          source = {};
          frame.jitter = {};
        }
        if (sink.frame == 15) frame.alternate_depth.handle |= 0x70000000;
        if (sink.frame == 16) frame.alternate_motion.handle |= 0x70000000;
        if (sink.frame == 17) {
          frame.alternate_motion = frame.motion;
          frame.depth = {.handle = (uint64_t{GL_TEXTURE_2D} << 40) | scene.texture, .key = 20,
                         .width = WIDTH, .height = HEIGHT, .format = DXGI_FORMAT_D24_UNORM_S8_UINT, .storage_height = HEIGHT};
          frame.alternate_depth = frame.depth;
        }
        frame.jitter_declared = sink.frame >= 14;
        frame.jitter_mixed = sink.frame == 15;
        frame.reset = sink.frame == 16;
      }
      const State state(f);
      const auto begin = [&](GlSource::Route route, bool supported, int64_t timestamp) {
        CHECK(supported && (timestamp > 0) == (route == GlSource::Route::KEYED_D3D11));
        sink.qpc = timestamp;
      };
      CHECK(sender.Present(WIDTH, HEIGHT, &sink, source, 0, begin, frame));
      const auto after = legacy::gl_scene::ReadClip<Clip>();
      CHECK(after.upper_left == upper && after.zero_to_one == upper);
      CHECK(before.min_depth == after.min_depth && before.max_depth == after.max_depth && state == State(f));
      CheckGl("transfer and restore");
    }
    CHECK(static_cast<int>(sender.GetRoute()) == static_cast<int>(policy) + 1);
    std::printf("PASS route=%d M=RG32F+SNORM-crop D=D32F+D24S8 H=RGBA8 frames=18 choice=paired alternates=paired phase=paired GL-state=restored\n",
                static_cast<int>(sender.GetRoute()));
    sender.Reset();
  }
  for (auto& source : layers) source.Reset();
  CheckGl("release");
  CHECK(wglMakeCurrent(nullptr, nullptr) && wglDeleteContext(context));
  ReleaseDC(window, dc);
  DestroyWindow(window);
  return 0;
} catch (const std::exception& ex) {
  std::fprintf(stderr, "FAIL %s\n", ex.what());
  return 1;
}
