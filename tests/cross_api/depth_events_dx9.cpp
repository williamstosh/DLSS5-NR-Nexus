/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include "../../bridge/depth_events_dx9.hpp"

#pragma warning(push)
#pragma warning(disable : 4100)
#include <vulkan_test_api_stubs.hpp>
#pragma warning(pop)

#include <cstdio>
#include <cstdlib>
#include <map>
#include <thread>

namespace {
namespace depth = renodx::addons::dlss5::bridge::depth9;
namespace api = reshade::api;
using Event = reshade::addon_event;
std::map<Event, void*> callbacks;

void Check(bool pass, const char* reason) {
  if (pass) return;
  std::fprintf(stderr, "FAIL %s\n", reason);
  std::exit(1);
}

template <Event event>
auto Callback() {
  return reinterpret_cast<typename reshade::addon_event_traits<event>::decl>(callbacks.at(event));
}

// Test only the native COM calls the observer is allowed to make. A null
// slot would expose unexpected state mutations or access to another method.
struct Face {
  void* const* table;
  ULONG references = 1;
  uint64_t Id() const { return reinterpret_cast<uintptr_t>(this); }
};
void* device_table[77]{};
void* surface_table[13]{};
void* texture_table[19]{};
Face native_face{device_table}, foreign_face{device_table}, color{surface_table}, surface{surface_table}, texture{texture_table};

struct Scene {
  D3DSURFACE_DESC desc{depth::internal::INTZ, D3DRTYPE_SURFACE, D3DUSAGE_DEPTHSTENCIL,
                       D3DPOOL_DEFAULT, D3DMULTISAMPLE_NONE, 0, 1280, 720};
  D3DVIEWPORT9 viewport{0, 0, 1280, 720, 0, 1};
  DWORD z = D3DZB_TRUE, write = TRUE, compare = D3DCMP_LESSEQUAL, scissor = FALSE;
  bool pure = false, extended = true, getters = true, bound = true, multi = false, foreign = false;
  UINT levels = 1;
  unsigned reads = 0;
} scene;

ULONG STDMETHODCALLTYPE Add(Face* face) { return ++face->references; }
ULONG STDMETHODCALLTYPE Release(Face* face) {
  Check(face->references > 1, "COM reference underflow");
  return --face->references;
}
HRESULT Borrow(Face* face, Face** result) {
  *result = face;
  if (!face) return D3DERR_NOTFOUND;
  Add(face);
  return S_OK;
}
HRESULT STDMETHODCALLTYPE Query(Face* face, REFIID id, Face** result) {
  if (id == __uuidof(IUnknown) || (scene.extended && id == __uuidof(IDirect3DDevice9Ex))) return Borrow(face, result);
  *result = nullptr;
  return E_NOINTERFACE;
}
HRESULT STDMETHODCALLTYPE Owner(Face*, Face** result) { return Borrow(scene.foreign ? &foreign_face : &native_face, result); }
HRESULT STDMETHODCALLTYPE Caps(Face*, D3DCAPS9* caps) {
  caps->NumSimultaneousRTs = 4;
  return S_OK;
}
HRESULT STDMETHODCALLTYPE Creation(Face*, D3DDEVICE_CREATION_PARAMETERS* params) {
  params->BehaviorFlags = scene.pure ? D3DCREATE_PUREDEVICE : 0;
  return S_OK;
}
HRESULT STDMETHODCALLTYPE Target(Face*, DWORD index, Face** result) {
  return Borrow(!index || scene.multi ? &color : nullptr, result);
}
HRESULT STDMETHODCALLTYPE Bound(Face*, Face** result) {
  ++scene.reads;
  return Borrow(scene.bound ? &surface : nullptr, result);
}
HRESULT STDMETHODCALLTYPE Viewport(Face*, D3DVIEWPORT9* view) {
  *view = scene.viewport;
  return scene.getters ? S_OK : D3DERR_INVALIDCALL;
}
HRESULT STDMETHODCALLTYPE Scissor(Face*, RECT* rect) {
  *rect = {10, 10, 1260, 700};
  return S_OK;
}
HRESULT STDMETHODCALLTYPE State(Face*, D3DRENDERSTATETYPE state, DWORD* value) {
  ++scene.reads;
  if (!scene.getters) return D3DERR_INVALIDCALL;
  switch (state) {
    case D3DRS_ZENABLE: *value = scene.z; break;
    case D3DRS_ZWRITEENABLE: *value = scene.write; break;
    case D3DRS_ZFUNC: *value = scene.compare; break;
    case D3DRS_SCISSORTESTENABLE: *value = scene.scissor; break;
    default: return D3DERR_INVALIDCALL;
  }
  return S_OK;
}
HRESULT STDMETHODCALLTYPE Describe(Face* face, D3DSURFACE_DESC* desc) {
  *desc = scene.desc;
  if (face == &color) desc->Format = D3DFMT_X8R8G8B8;
  return S_OK;
}
HRESULT STDMETHODCALLTYPE Container(Face* face, REFIID id, Face** result) {
  Check(face == &surface && id == __uuidof(IDirect3DTexture9), "native surface texture container");
  return Borrow(&texture, result);
}
DWORD STDMETHODCALLTYPE Levels(Face*) { return scene.levels; }
HRESULT STDMETHODCALLTYPE Level(Face*, UINT level, Face** result) {
  Check(!level, "texture mip zero");
  return Borrow(&surface, result);
}

void Methods() {
  for (auto* table : {device_table, texture_table, surface_table}) {
    table[0] = reinterpret_cast<void*>(&Query);
    table[1] = reinterpret_cast<void*>(&Add);
    table[2] = reinterpret_cast<void*>(&Release);
    table[3] = reinterpret_cast<void*>(&Owner);
  }
  device_table[7] = reinterpret_cast<void*>(&Caps);
  device_table[9] = reinterpret_cast<void*>(&Creation);
  device_table[38] = reinterpret_cast<void*>(&Target);
  device_table[40] = reinterpret_cast<void*>(&Bound);
  device_table[48] = reinterpret_cast<void*>(&Viewport);
  device_table[58] = reinterpret_cast<void*>(&State);
  device_table[76] = reinterpret_cast<void*>(&Scissor);
  surface_table[11] = reinterpret_cast<void*>(&Container);
  surface_table[12] = reinterpret_cast<void*>(&Describe);
  texture_table[13] = reinterpret_cast<void*>(&Levels);
  texture_table[18] = reinterpret_cast<void*>(&Level);
}

struct Device final : nr::test::vk::DeviceApiStubs {
  uint64_t get_native() const override { return native_face.Id(); }
  api::device_api get_api() const override { return api::device_api::d3d9; }
} fixture_device;

struct List final : nr::test::vk::CommandListApiStubs {
  api::device* get_device() override { return &fixture_device; }
} commands, unrelated;

struct Queue final : api::command_queue {
  uint64_t get_native() const override { return native_face.Id(); }
  api::device* get_device() override { return &fixture_device; }
  void get_private_data(const uint8_t*, uint64_t*) const override {}
  void set_private_data(const uint8_t*, uint64_t) override {}
  api::command_queue_type get_type() const override { return api::command_queue_type::graphics; }
  api::command_list* get_immediate_command_list() override { return &commands; }
  void wait_idle() const override { Check(false, "global wait"); }
  void flush_immediate_command_list() const override { Check(false, "unexpected flush"); }
  void begin_debug_event(const char*, const float*) override {}
  void end_debug_event() override {}
  void insert_debug_marker(const char*, const float*) override {}
  bool wait(api::fence, uint64_t) override { return false; }
  bool signal(api::fence, uint64_t) override { return false; }
  uint64_t get_timestamp_frequency() const override { return 0; }
} queue;

struct Chain final : api::swapchain {
  uint64_t get_native() const override { return 0; }
  api::device* get_device() override { return &fixture_device; }
  void get_private_data(const uint8_t*, uint64_t*) const override {}
  void set_private_data(const uint8_t*, uint64_t) override {}
  void* get_hwnd() const override { return nullptr; }
  api::resource get_back_buffer(uint32_t) override { return {color.Id()}; }
  uint32_t get_back_buffer_count() const override { return 1; }
  uint32_t get_current_back_buffer_index() const override { return 0; }
  bool check_color_space_support(api::color_space) const override { return false; }
  api::color_space get_color_space() const override { return api::color_space::srgb; }
} chain, second;

void Clear(float value = 1.f, uint32_t count = 0) {
  Check(!Callback<Event::clear_depth_stencil_view>()(&commands, {surface.Id()}, &value, nullptr, count, nullptr),
        "never consume clear");
}
void Draw() {
  Check(!Callback<Event::draw>()(&commands, 3, 1, 0, 0), "never consume draw");
}
uint64_t Present(bool expect, bool reversed = false, bool demand = true) {
  uint64_t generation = 0;
  {
    depth::PresentScope scope;
    scope.Begin(&queue, &chain);
    const auto candidate = demand ? scope.GetCandidate(1280, 720) : depth::Candidate{};
    Check(bool(candidate) == expect, "unexpected depth selection");
#if defined(NR_NEXUS_DEV_CONTROL)
    if (demand) {
      Check((scope.Selection() == depth::SelectionResult::BORROWED) == expect,
            "selection result must describe actual candidate ownership");
    }
#endif
    if (candidate) {
      Check(candidate.reversed == reversed && candidate.min_depth == 0 && candidate.max_depth == 1
                && reinterpret_cast<uintptr_t>(candidate.texture.Get()) == texture.Id(), "wrong selected texture/range");
      generation = candidate.generation;
      Check(!scope.GetCandidate(1280, 720), "duplicate per-present consumption");
    }
  }
  Callback<Event::finish_present>()(&queue, &chain);
  Check(native_face.references == 1 && foreign_face.references == 1 && color.references == 1
            && surface.references == 1 && texture.references == 1, "references escaped the frame");
  return generation;
}
}  // namespace

extern "C" __declspec(dllexport) void ReShadeRegisterEvent(Event event, void* callback) {
  Check(callbacks.emplace(event, callback).second, "duplicate event");
}
extern "C" __declspec(dllexport) void ReShadeUnregisterEvent(Event event, void* callback) {
  Check(callbacks.at(event) == callback, "wrong callback removed");
  callbacks.erase(event);
}

int main() {
  Methods();
  reshade::internal::get_reshade_module_handle(GetModuleHandleW(nullptr));
  depth::Events(false);
  Check(callbacks.empty(), "disabled observer has no callbacks");
  depth::Events(true);
  depth::Events(true);
  Callback<Event::init_command_queue>()(&queue);
  Callback<Event::init_swapchain>()(&chain, false);
  Clear();
  Draw();
  Check(!scene.reads, "no native polling before demand");
  Present(false);
  Clear();
  Draw();
  const auto generation = Present(true);
  Clear(0.f);
  scene.compare = D3DCMP_GREATER;
  Check(!Callback<Event::draw_indexed>()(&commands, 3, 1, 0, 0, 0), "never consume indexed draw");
  Check(Present(true, true) == generation, "stable generation");
  Present(false);
  Draw();
  Present(false);
  scene = {};
  Clear();
  Present(false);

  const auto reject = [](auto change) {
    scene = {};
    Clear();
    change();
    Draw();
    Present(false);
  };
  reject([] { scene.z = D3DZB_FALSE; });
  reject([] { scene.write = FALSE; });
  reject([] { scene.z = D3DZB_USEW; });
  reject([] { scene.getters = false; });
  reject([] { scene.compare = D3DCMP_ALWAYS; });
  reject([] { scene.compare = D3DCMP_GREATER; });
  reject([] { scene.scissor = TRUE; });
  reject([] { --scene.viewport.Width; });
  reject([] { scene.viewport.MinZ = .2f; });
  reject([] { scene.foreign = true; });
  reject([] { scene.bound = false; });
  reject([] { scene.multi = true; });
  reject([] { scene.desc.MultiSampleType = D3DMULTISAMPLE_4_SAMPLES; });
  reject([] { scene.desc.Format = D3DFMT_D24S8; });
  reject([] { scene.levels = 2; });
  reject([] { Draw(); Clear(); });
  reject([] { Draw(); scene.compare = D3DCMP_GREATER; });
  reject([] { Callback<Event::destroy_resource_view>()(&fixture_device, {surface.Id()}); });
  reject([] { Callback<Event::destroy_resource>()(&fixture_device, {texture.Id()}); });
  reject([] {
    const api::resource_view rt{color.Id()};
    Callback<Event::bind_render_targets_and_depth_stencil>()(&commands, 1, &rt, {});
    Callback<Event::bind_render_targets_and_depth_stencil>()(&commands, 1, &rt, {surface.Id()});
  });
  reject([] { Callback<Event::copy_resource>()(&commands, {}, {texture.Id()}); });
  reject([] {
    std::thread outside([] { Draw(); });
    outside.join();
    scene.write = FALSE;
  });
  reject([] {
    const api::resource buffer{100};
    Callback<Event::bind_stream_output_buffers>()(&commands, 0, 1, &buffer, nullptr, nullptr, nullptr, nullptr);
  });
  const api::resource unbound{};
  Callback<Event::bind_stream_output_buffers>()(&commands, 0, 1, &unbound, nullptr, nullptr, nullptr, nullptr);
  scene = {};
  --scene.viewport.Height;
  Clear();
  ++scene.viewport.Height;
  Draw();
  Present(false);
  Clear(1.f, 1);
  Draw();
  Present(false);
  Clear(.5f);
  Draw();
  Present(false);
  Clear();
  Callback<Event::draw>()(&unrelated, 3, 1, 0, 0);
  Present(false);

  Clear();
  Draw();
  scene.write = FALSE;  // Read-only HUD and stencil-only clear cannot erase a proven write.
  Draw();
  Callback<Event::clear_depth_stencil_view>()(&commands, {surface.Id()}, nullptr, nullptr, 0, nullptr);
  Check(Present(true) != generation, "same numeric handle after destruction gets a new generation");
  scene = {};
  Clear();
  Draw();
  Present(false, false, false);
  scene.reads = 0;
  Clear();
  Draw();
  Check(!scene.reads, "skip deactivates recording");
  Present(false);
  Clear();
  Draw();
  Callback<Event::init_swapchain>()(&second, false);
  Present(false);
  Callback<Event::destroy_swapchain>()(&second, false);
  Present(false);
  Clear();
  Draw();
  Present(true);
  Callback<Event::destroy_swapchain>()(&chain, true);
  Callback<Event::init_swapchain>()(&chain, true);
  Present(false);
  scene.pure = true;
  Present(false);
  scene.pure = false;
  scene.extended = false;
  Present(false);
  scene.extended = true;
  scene.reads = 0;
  Clear();
  Draw();
  Check(!scene.reads, "pure and non-Ex devices never arm");
  Callback<Event::destroy_swapchain>()(&chain, false);
  Callback<Event::destroy_command_queue>()(&queue);
  depth::Events(false);
  Check(callbacks.empty() && depth::internal::devices.empty() && !depth::internal::recording, "observer teardown");
  std::printf("PASS DX9Ex INTZ selection forward/reverse viewport/write/clear ownership reset idle x%zu CPU+MOCK\n",
              sizeof(void*) * 8);
}
