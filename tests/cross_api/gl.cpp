/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include "../../bridge/gl.hpp"

#include <cstdio>
#include <cstdlib>

namespace {
using namespace renodx::addons::dlss5::bridge;
using Microsoft::WRL::ComPtr;

#define CHECK(expression) do { if (!(expression)) { \
  std::fprintf(stderr, "FAIL line %d: %s (GL=0x%x WGL=%lu)\n", __LINE__, #expression, glGetError(), GetLastError()); \
  std::exit(1); \
} } while (false)

struct Sink {
  struct Slot {
    ComPtr<ID3D12Resource> texture;
    HANDLE handle = nullptr;
    ~Slot() {
      if (handle) {
        CloseHandle(handle);
      }
    }
  };
  std::array<Slot, SLOT_COUNT> slots;
  ComPtr<ID3D12Device> device;
  ComPtr<ID3D12Fence> ready;
  HANDLE shared = nullptr;
  uint64_t generation = 1;
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t frame = 0;
  DXGI_FORMAT expected = DXGI_FORMAT_R8G8B8A8_UNORM;
  ComPtr<ID3D11Fence> fence;
  uint64_t signal = 0;
  bool busy = false;
  bool cancelled = false;

  ~Sink() {
    if (shared) {
      CloseHandle(shared);
    }
  }

  void CheckPixels(const void* data, uint32_t pitch) const {
    const auto* bytes = static_cast<const uint8_t*>(data);
    for (uint32_t y = 0; y < height; ++y) {
      for (uint32_t x = 0; x < width; ++x) {
        const bool top = y < height - height / 2;
        if (expected == DXGI_FORMAT_R16G16B16A16_FLOAT) {
          const auto* rgba = reinterpret_cast<const uint16_t*>(bytes + y * pitch + 8 * x);
          CHECK(rgba[0] == (top ? 0x3F00 : 0x3400) && rgba[1] == 0x3800
              && rgba[2] == (top ? 0xB000 : 0x4000) && rgba[3] == (top ? 0x3000 : 0x3900));
          continue;
        }
        if (expected == DXGI_FORMAT_R10G10B10A2_UNORM) {
          const auto encoded = *reinterpret_cast<const uint32_t*>(bytes + y * pitch + 4 * x);
          CHECK((encoded & 1023) == (top ? 991U : 1U) && ((encoded >> 10) & 1023) == 513
              && ((encoded >> 20) & 1023) == (top ? 3U : 1007U) && (encoded >> 30) == (top ? 1U : 2U));
          continue;
        }
        const auto* pixel = bytes + y * pitch + 4 * x;
        if (pixel[0] != (top ? 197 : 13) || pixel[1] != frame + 50 || pixel[2] != (top ? 29 : 149)
            || pixel[3] != (top ? 77 : 194)) {
          std::fprintf(stderr, "frame=%u x=%u y=%u pixel=%u,%u,%u,%u\n",
              frame, x, y, pixel[0], pixel[1], pixel[2], pixel[3]);
          CHECK(false);
        }
      }
    }
  }

  bool Acquire12(ID3D12Device* source, uint32_t w, uint32_t h, DXGI_FORMAT format, CaptureSlot* slot) {
    if (busy) return false;
    CHECK(format == expected);
    if (!device) {
      device = source;
      const auto luid = source->GetAdapterLuid();
      std::printf(" LUID=%08lx:%08lx", luid.HighPart, luid.LowPart);
      CHECK(SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&ready))));
      CHECK(SUCCEEDED(device->CreateSharedHandle(ready.Get(), nullptr, GENERIC_ALL, nullptr, &shared)));
    }
    if (width != w || height != h || frame == 5) {
      ++generation;
      width = w;
      height = h;
      for (auto& entry : slots) {
        if (entry.handle) {
          CloseHandle(entry.handle);
          entry.handle = nullptr;
        }
        entry.texture.Reset();
      }
    }
    const uint32_t index = frame % SLOT_COUNT;
    auto& entry = slots[index];
    if (!entry.texture) {
      const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
      const D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, .Width = w, .Height = h,
          .DepthOrArraySize = 1, .MipLevels = 1, .Format = format, .SampleDesc = {1, 0},
          .Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET};
      CHECK(SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_SHARED, &desc,
          D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&entry.texture))));
      CHECK(SUCCEEDED(device->CreateSharedHandle(entry.texture.Get(), nullptr, GENERIC_ALL, nullptr, &entry.handle)));
    }
    *slot = {.texture = entry.texture.Get(), .ready = ready.Get(), .texture_handle = entry.handle,
        .ready_handle = shared, .value = (1ull << 35) + frame + 1, .generation = generation, .index = index};
    return true;
  }

  void Cancel12(const CaptureSlot&) { cancelled = true; }

  bool Publish12(const CaptureSlot& slot) {
    const auto wait = [](ID3D12Fence* fence, uint64_t value) {
      const auto event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
      CHECK(event && SUCCEEDED(fence->SetEventOnCompletion(value, event)));
      CHECK(WaitForSingleObject(event, 3000) == WAIT_OBJECT_0);
      CHECK(fence->GetCompletedValue() == value);
      CloseHandle(event);
    };
    wait(slot.ready, slot.value);
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Resource> readback;
    ComPtr<ID3D12Fence> done;
    const D3D12_COMMAND_QUEUE_DESC queue_desc{};
    CHECK(SUCCEEDED(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue))));
    CHECK(SUCCEEDED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator))));
    CHECK(SUCCEEDED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list))));
    const auto desc = slot.texture->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout{};
    UINT64 bytes = 0;
    device->GetCopyableFootprints(&desc, 0, 1, 0, &layout, nullptr, nullptr, &bytes);
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_READBACK};
    const D3D12_RESOURCE_DESC buffer{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = bytes,
        .Height = 1, .DepthOrArraySize = 1, .MipLevels = 1, .SampleDesc = {1, 0}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
    CHECK(SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer,
        D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback))));
    const D3D12_TEXTURE_COPY_LOCATION src{.pResource = slot.texture, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
        .SubresourceIndex = 0};
    const D3D12_TEXTURE_COPY_LOCATION dst{.pResource = readback.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
        .PlacedFootprint = layout};
    list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    CHECK(SUCCEEDED(list->Close()));
    ID3D12CommandList* lists[] = {list.Get()};
    queue->ExecuteCommandLists(1, lists);
    CHECK(SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&done))));
    CHECK(SUCCEEDED(queue->Signal(done.Get(), 1)));
    wait(done.Get(), 1);
    void* memory = nullptr;
    CHECK(SUCCEEDED(readback->Map(0, nullptr, &memory)));
    CheckPixels(memory, layout.Footprint.RowPitch);
    readback->Unmap(0, nullptr);
    return true;
  }

  bool Submit11(ID3D11DeviceContext* immediate, ID3D11Texture2D* texture, int64_t source_qpc = 0) {
    CHECK(source_qpc >= 0);
    if (busy) return false;
    ComPtr<ID3D11Device> owner;
    texture->GetDevice(&owner);
    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    width = desc.Width;
    height = desc.Height;
    CHECK(desc.Format == expected);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    desc.BindFlags = 0;
    desc.MiscFlags = 0;
    ComPtr<ID3D11Texture2D> readback;
    CHECK(SUCCEEDED(owner->CreateTexture2D(&desc, nullptr, &readback)));
    immediate->CopyResource(readback.Get(), texture);
    ComPtr<ID3D11DeviceContext4> context;
    CHECK(SUCCEEDED(immediate->QueryInterface(IID_PPV_ARGS(&context))));
    if (!fence) {
      ComPtr<ID3D11Device5> device11;
      CHECK(SUCCEEDED(owner.As(&device11)));
      CHECK(SUCCEEDED(device11->CreateFence(0, D3D11_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))));
    }
    CHECK(SUCCEEDED(context->Signal(fence.Get(), ++signal)));
    immediate->Flush();
    D3D11_MAPPED_SUBRESOURCE mapped{};
    const auto start = GetTickCount64();
    while (true) {
      const HRESULT result = immediate->Map(readback.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
      if (result == S_OK) break;
      CHECK(result == DXGI_ERROR_WAS_STILL_DRAWING && GetTickCount64() - start < 3000);
      SwitchToThread();
    }
    CheckPixels(mapped.pData, mapped.RowPitch);
    immediate->Unmap(readback.Get(), 0);
    return true;
  }

  bool LastSignal11(ID3D11Fence** value, uint64_t* counter) {
    if (frame % 2 == 0) return false;
    *counter = signal;
    return SUCCEEDED(fence.CopyTo(value));
  }
};
}  // namespace

int main() {
  const WNDCLASSW wc{.style = CS_OWNDC, .lpfnWndProc = DefWindowProcW, .hInstance = GetModuleHandleW(nullptr),
      .lpszClassName = L"NrGlCaptureFixture"};
  CHECK(RegisterClassW(&wc));
  const auto hwnd = CreateWindowExW(WS_EX_NOACTIVATE, wc.lpszClassName, L"", WS_POPUP, 0, 0, 127, 65,
      nullptr, nullptr, wc.hInstance, nullptr);
  CHECK(hwnd);
  const auto dc = GetDC(hwnd);
  const PIXELFORMATDESCRIPTOR fmt{.nSize = sizeof(PIXELFORMATDESCRIPTOR), .nVersion = 1,
      .dwFlags = PFD_DRAW_TO_WINDOW | PFD_DOUBLEBUFFER | PFD_SUPPORT_OPENGL, .iPixelType = PFD_TYPE_RGBA,
      .cColorBits = 32, .cAlphaBits = 8};
  CHECK(SetPixelFormat(dc, ChoosePixelFormat(dc, &fmt), &fmt));
  struct Case {
    GlSource::Policy policy;
    GlSource::Route route;
    const char* name;
  };
  const Case routes[] = {
      {GlSource::Policy::AUTOMATIC, GlSource::Route::EXTERNAL_D3D12, "EXT12"},
      {GlSource::Policy::DX11_RELAY, GlSource::Route::NV_D3D11, "NV11"},
      {GlSource::Policy::KEYED_RELAY, GlSource::Route::KEYED_D3D11, "KEYED11"}};
  const auto legacy = wglCreateContext(dc);
  CHECK(legacy && wglMakeCurrent(dc, legacy));
  const auto create = gl::Proc<HGLRC(WINAPI*)(HDC, HGLRC, const int*)>("wglCreateContextAttribsARB");
  CHECK(create);
  const int attributes[] = {0x2091, 4, 0x2092, 3, 0x9126, 1, 0};
  const auto core = create(dc, nullptr, attributes);
  CHECK(core);
  const int gl33[] = {0x2091, 3, 0x2092, 3, 0x9126, 1, 0};
  const auto core33 = create(dc, nullptr, gl33);
  CHECK(core33);
  for (auto context : {legacy, core, core33}) {
    CHECK(wglMakeCurrent(dc, context));
    const auto gen = gl::Proc<decltype(gl::Api::gen_framebuffers)>("glGenFramebuffers");
    const auto bind = gl::Proc<decltype(gl::Api::bind_framebuffer)>("glBindFramebuffer");
    const auto erase = gl::Proc<decltype(gl::Api::delete_framebuffers)>("glDeleteFramebuffers");
    const auto disable = gl::Proc<decltype(gl::Api::disable_indexed)>("glDisablei");
    const auto enabled = gl::Proc<GLboolean(APIENTRY*)(GLenum, GLuint)>("glIsEnabledi");
    CHECK(gen && bind && erase && disable && enabled);
    GLuint fbos[2]{};
    gen(2, fbos);
    GLuint texture = 0;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    for (const auto& [policy, route, name] : routes) {
      std::printf("NATIVE_GPU bits=%u context=%s version=%s adapter=%s route=%s",
          static_cast<unsigned>(8 * sizeof(void*)), (context == legacy ? "legacy" : "core"),
          glGetString(GL_VERSION), glGetString(GL_RENDERER), name);
      std::fflush(stdout);
      Sink sink;
      GlSource source(policy);
      CHECK(!source.Present(0, 65, &sink));
      for (sink.frame = 0; sink.frame < 12; ++sink.frame) {
        const uint32_t width = (sink.frame < 8 ? 127 : 93);
        const uint32_t height = (sink.frame < 8 ? 65 : 51);
        bind(gl::DRAW_FRAMEBUFFER, 0);
        bind(gl::READ_FRAMEBUFFER, 0);
        glDisable(gl::FRAMEBUFFER_SRGB);
        glDisable(GL_SCISSOR_TEST);
        glDrawBuffer(GL_BACK);
        glReadBuffer(GL_FRONT);
        glClearColor(197 / 255.f, (50 + sink.frame) / 255.f, 29 / 255.f, 77 / 255.f);
        glClear(GL_COLOR_BUFFER_BIT);
        glEnable(GL_SCISSOR_TEST);
        disable(GL_SCISSOR_TEST, 1);
        glScissor(0, 0, width, height / 2);
        glClearColor(13 / 255.f, (50 + sink.frame) / 255.f, 149 / 255.f, 194 / 255.f);
        glClear(GL_COLOR_BUFFER_BIT);
        glScissor(0, 0, 1, 2);
        glEnable(gl::FRAMEBUFFER_SRGB);
        bind(gl::DRAW_FRAMEBUFFER, fbos[0]);
        bind(gl::READ_FRAMEBUFFER, fbos[1]);
        const bool discard = (sink.frame & 1u) != 0;
        if (discard) glEnable(gl::RASTERIZER_DISCARD);
        CHECK(glGetError() == GL_NO_ERROR);
        if (sink.frame == 3) {
          sink.busy = true;
          CHECK(!source.Present(width, height, &sink));
          sink.busy = false;
        }
        if (sink.frame == 2) {
          glEnable(0);  // An error owned by the application must survive capture.
        }
        CHECK(source.Present(width, height, &sink));
        CHECK(!sink.cancelled);
        CHECK(source.GetRoute() == route);
        CHECK((glIsEnabled(gl::RASTERIZER_DISCARD) == GL_TRUE) == discard);
        if (discard) glDisable(gl::RASTERIZER_DISCARD);
        if (sink.frame == 2) {
          CHECK(glGetError() == GL_INVALID_ENUM);
        }
        CHECK(glGetError() == GL_NO_ERROR);
        GLint current = 0;
        glGetIntegerv(gl::DRAW_FRAMEBUFFER_BINDING, &current);
        CHECK(static_cast<GLuint>(current) == fbos[0]);
        glGetIntegerv(gl::READ_FRAMEBUFFER_BINDING, &current);
        CHECK(static_cast<GLuint>(current) == fbos[1]);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &current);
        CHECK(static_cast<GLuint>(current) == texture);
        CHECK(glIsEnabled(gl::FRAMEBUFFER_SRGB) && enabled(GL_SCISSOR_TEST, 0) && !enabled(GL_SCISSOR_TEST, 1));
        bind(gl::READ_FRAMEBUFFER, 0);
        glGetIntegerv(GL_READ_BUFFER, &current);
        CHECK(current == GL_FRONT);
        glReadBuffer(GL_BACK);
        uint8_t original[4]{};
        glReadPixels(1, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, original);
        CHECK(original[0] == 13 && original[1] == 50 + sink.frame && original[2] == 149 && original[3] == 194);
        if (sink.frame == 6) {
          CHECK(wglMakeCurrent(dc, (context == core ? legacy : core)));
          CHECK(!source.Present(width, height, &sink));
          CHECK(wglMakeCurrent(dc, context));
        }
      }
      std::printf(" release_disagreements=%llu", static_cast<unsigned long long>(source.ReleaseDisagreements()));
      source.Reset();
      source.Reset();
      CHECK(source.GetRoute() == GlSource::Route::NONE && glGetError() == GL_NO_ERROR);
      std::printf(" frames=12 pixels=exact orientation=top-left state=preserved reset=pass\n");
    }
    erase(2, fbos);
    glDeleteTextures(1, &texture);
  }
  const auto choose = gl::Proc<BOOL(WINAPI*)(HDC, const int*, const FLOAT*, UINT, int*, UINT*)>("wglChoosePixelFormatARB");
  CHECK(choose);
  for (const auto format : {DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R10G10B10A2_UNORM,
           DXGI_FORMAT_R16G16B16A16_FLOAT}) {
    const int bits = (format == DXGI_FORMAT_R8G8B8A8_UNORM ? 8 : (format == DXGI_FORMAT_R10G10B10A2_UNORM ? 10 : 16));
    const int attrs[] = {0x2001, TRUE, 0x2010, TRUE, 0x2011, TRUE, 0x2012, FALSE, 0x2013, (bits == 16 ? 0x21A0 : 0x202B),
        0x2015, bits, 0x2017, bits, 0x2019, bits, 0x201B, (bits == 10 ? 2 : bits), 0x2042, (bits == 8 ? 4 : 0), 0};
    int index = 0;
    UINT count = 0;
    if (!choose(dc, attrs, nullptr, 1, &index, &count) || !count) {
      std::printf("SKIP WGL format bits=%d unsupported\n", bits);
      continue;
    }
    const auto window = CreateWindowExW(WS_EX_NOACTIVATE, wc.lpszClassName, L"", WS_POPUP, 0, 0, 127, 65,
        nullptr, nullptr, wc.hInstance, nullptr);
    const auto surface = GetDC(window);
    PIXELFORMATDESCRIPTOR description{};
    CHECK(window && surface && DescribePixelFormat(surface, index, sizeof(description), &description));
    CHECK(SetPixelFormat(surface, index, &description));
    const auto rc = create(surface, nullptr, attributes);
    CHECK(rc && wglMakeCurrent(surface, rc));
    glDisable(GL_DITHER);
    glDisable(gl::FRAMEBUFFER_SRGB);
    GLint samples = 0;
    glGetIntegerv(0x80A9 /* GL_SAMPLES */, &samples);
    CHECK(bits != 8 || samples == 4);
    glDrawBuffer(GL_BACK);
    glDisable(GL_SCISSOR_TEST);
    switch (bits) {
      case 8: glClearColor(197 / 255.f, 50 / 255.f, 29 / 255.f, 77 / 255.f); break;
      case 10: glClearColor(991 / 1023.f, 513 / 1023.f, 3 / 1023.f, 1 / 3.f); break;
      case 16: glClearColor(1.75f, 0.5f, -0.125f, 0.125f); break;
    }
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
    glScissor(0, 0, 127, 32);
    switch (bits) {
      case 8: glClearColor(13 / 255.f, 50 / 255.f, 149 / 255.f, 194 / 255.f); break;
      case 10: glClearColor(1 / 1023.f, 513 / 1023.f, 1007 / 1023.f, 2 / 3.f); break;
      case 16: glClearColor(0.25f, 0.5f, 2.0f, 0.625f); break;
    }
    glClear(GL_COLOR_BUFFER_BIT);
    CHECK(glGetError() == GL_NO_ERROR);
    for (const auto& [policy, route, name] : routes) {
      std::printf("NATIVE_GPU dxgi=%u samples=%d route=%s", static_cast<unsigned>(format), samples,
          name);
      std::fflush(stdout);
      Sink sink;
      sink.expected = format;
      GlSource source(policy);
      CHECK(source.Present(127, 65, &sink));
      CHECK(!sink.cancelled && glGetError() == GL_NO_ERROR);
      CHECK(source.GetRoute() == route);
      std::printf(" release_disagreements=%llu pixels=exact\n", static_cast<unsigned long long>(source.ReleaseDisagreements()));
    }
    CHECK(wglMakeCurrent(dc, core));
    CHECK(wglDeleteContext(rc));
    ReleaseDC(window, surface);
    DestroyWindow(window);
  }
  CHECK(wglMakeCurrent(nullptr, nullptr));
  CHECK(wglDeleteContext(core33) && wglDeleteContext(core) && wglDeleteContext(legacy));
  ReleaseDC(hwnd, dc);
  DestroyWindow(hwnd);
}
