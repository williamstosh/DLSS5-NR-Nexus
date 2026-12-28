/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include "../../bridge/depth_events_dx9.hpp"

#pragma warning(push)
#pragma warning(disable : 4100)
#include <vulkan_test_api_stubs.hpp>
#pragma warning(pop)

#include <cstdio>
#include <cstdlib>
#include <map>
#include <optional>
#include <string>
#include <vector>
#include <thread>

namespace {
namespace bridge = renodx::addons::dlss5::bridge;
namespace depth = bridge::depth9;
namespace api = reshade::api;
using Event = reshade::addon_event;
std::map<Event, void*> callbacks;
#if defined(NR_NEXUS_DEV_CONTROL)
std::vector<std::string> bound_logs;
depth::FailureReport failures;
using Cause = depth::internal::Cause;
#endif

void Check(bool pass, const char* reason) {
  if (pass) return;
  std::fprintf(stderr, "FAIL %s\n", reason);
  std::exit(1);
}

#if defined(NR_NEXUS_DEV_CONTROL)
const depth::FailureReport::Bucket& Failure(Cause cause, depth::SelectionResult reason = depth::SelectionResult::CONFLICT) {
  const auto& bucket = failures.buckets[static_cast<size_t>(cause)];
  Check(bucket.count == 1 && bucket.reason == reason, "wrong first rejection for this request");
  return bucket;
}
#endif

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
void* device_table[94]{};
void* declaration_table[5]{};
void* surface_table[13]{};
void* texture_table[19]{};
Face native_face{device_table}, foreign_face{device_table}, color{surface_table}, offscreen{surface_table},
    surface{surface_table}, shadow_depth{surface_table}, texture{texture_table},
    declaration{declaration_table}, vertex_shader{declaration_table};

struct Scene {
  D3DSURFACE_DESC desc{depth::internal::INTZ, D3DRTYPE_SURFACE, D3DUSAGE_DEPTHSTENCIL,
                       D3DPOOL_DEFAULT, D3DMULTISAMPLE_NONE, 0, 1280, 720};
  D3DVIEWPORT9 viewport{0, 0, 1280, 720, 0, 1};
  DWORD z = D3DZB_TRUE, write = TRUE, compare = D3DCMP_LESSEQUAL, scissor = FALSE;
  bool pure = false, extended = true, getters = true, bound = true, multi = false, foreign = false;
  bool indirect_color = false, missing_color = false, depth_desc_fails = false, color_desc_fails = false,
      color_extent_differs = false;
  Face* depth_surface = &surface;
  unsigned color_desc_reads = 0, depth_desc_reads = 0;
  void (*during_viewport)() = nullptr;
  UINT levels = 1;
  unsigned reads = 0;
  unsigned camera_queries = 0, transform_queries = 0;
  DWORD fvf = D3DFVF_XYZ;
  bool programmable = false, transformed_declaration = false;
  float view_x = 1.25f, projection_z = -.5f;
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
  params->BehaviorFlags = scene.pure
      ? D3DCREATE_PUREDEVICE | D3DCREATE_HARDWARE_VERTEXPROCESSING | D3DCREATE_FPU_PRESERVE : 0;
  return S_OK;
}
HRESULT STDMETHODCALLTYPE Target(Face*, DWORD index, Face** result) {
  if (!index) {
    if (scene.missing_color) return Borrow(nullptr, result);
    return Borrow(scene.indirect_color ? &offscreen : &color, result);
  }
  return Borrow(scene.multi ? &color : nullptr, result);
}
HRESULT STDMETHODCALLTYPE Bound(Face*, Face** result) {
  ++scene.reads;
  return Borrow(scene.bound ? scene.depth_surface : nullptr, result);
}
HRESULT STDMETHODCALLTYPE Viewport(Face*, D3DVIEWPORT9* view) {
  if (auto callback = std::exchange(scene.during_viewport, nullptr)) callback();
  *view = scene.viewport;
  return scene.getters ? S_OK : D3DERR_INVALIDCALL;
}
HRESULT STDMETHODCALLTYPE Scissor(Face*, RECT* rect) {
  *rect = {10, 10, 1260, 700};
  return S_OK;
}
HRESULT STDMETHODCALLTYPE State(Face*, D3DRENDERSTATETYPE state, DWORD* value) {
  Check(!scene.pure, "PURE device has no effective GetRenderState");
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
HRESULT STDMETHODCALLTYPE VertexShader(Face*, Face** shader) {
  ++scene.camera_queries;
  *shader = nullptr;
  return scene.programmable ? Borrow(&vertex_shader, shader) : S_OK;
}
HRESULT STDMETHODCALLTYPE VertexFormat(Face*, DWORD* fvf) {
  *fvf = scene.fvf;
  return S_OK;
}
HRESULT STDMETHODCALLTYPE VertexDeclaration(Face*, Face** value) {
  return Borrow(&declaration, value);
}
HRESULT STDMETHODCALLTYPE GetDeclaration(Face*, D3DVERTEXELEMENT9* elements, UINT* count) {
  if (!elements || *count < 2) return D3DERR_INVALIDCALL;
  elements[0] = {0, 0, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT,
                 static_cast<BYTE>(scene.transformed_declaration ? D3DDECLUSAGE_POSITIONT : D3DDECLUSAGE_POSITION), 0};
  elements[1] = D3DDECL_END();
  *count = 2;
  return S_OK;
}
HRESULT STDMETHODCALLTYPE Transform(Face*, D3DTRANSFORMSTATETYPE kind, D3DMATRIX* matrix) {
  Check(!scene.pure, "PURE device has no effective GetTransform");
  ++scene.transform_queries;
  *matrix = {};
  if (kind == D3DTS_VIEW) {
    matrix->_11 = matrix->_22 = matrix->_33 = matrix->_44 = 1.f;
    matrix->_41 = scene.view_x;
    return S_OK;
  }
  if (kind == D3DTS_PROJECTION) {
    matrix->_11 = 1.25f;
    matrix->_22 = 2.5f;
    matrix->_33 = matrix->_34 = 1.f;
    matrix->_43 = scene.projection_z;
    return S_OK;
  }
  return D3DERR_INVALIDCALL;
}

HRESULT STDMETHODCALLTYPE Describe(Face* face, D3DSURFACE_DESC* desc) {
  *desc = scene.desc;
  if (face == &surface) ++scene.depth_desc_reads;
  if (face == &surface && scene.depth_desc_fails) return D3DERR_INVALIDCALL;
  if (face == &shadow_depth) desc->Width = desc->Height = 1024;
  if (face == &color || face == &offscreen) {
    ++scene.color_desc_reads;
    if (scene.color_desc_fails) return D3DERR_INVALIDCALL;
    desc->Format = D3DFMT_X8R8G8B8;
    if (scene.color_extent_differs) {
      --desc->Width;
    }
  }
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
  for (auto* table : {device_table, texture_table, surface_table, declaration_table}) {
    table[0] = reinterpret_cast<void*>(&Query);
    table[1] = reinterpret_cast<void*>(&Add);
    table[2] = reinterpret_cast<void*>(&Release);
    table[3] = reinterpret_cast<void*>(&Owner);
  }
  device_table[7] = reinterpret_cast<void*>(&Caps);
  device_table[9] = reinterpret_cast<void*>(&Creation);
  device_table[38] = reinterpret_cast<void*>(&Target);
  device_table[40] = reinterpret_cast<void*>(&Bound);
  device_table[45] = reinterpret_cast<void*>(&Transform);
  device_table[48] = reinterpret_cast<void*>(&Viewport);
  device_table[58] = reinterpret_cast<void*>(&State);
  device_table[76] = reinterpret_cast<void*>(&Scissor);
  device_table[88] = reinterpret_cast<void*>(&VertexDeclaration);
  device_table[90] = reinterpret_cast<void*>(&VertexFormat);
  device_table[93] = reinterpret_cast<void*>(&VertexShader);
  declaration_table[4] = reinterpret_cast<void*>(&GetDeclaration);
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
  Check(!Callback<Event::clear_depth_stencil_view>()(&commands, {scene.depth_surface->Id()}, &value, nullptr, count, nullptr),
        "never consume clear");
}
void Draw(uint32_t vertices = 3) {
  Check(!Callback<Event::draw>()(&commands, vertices, 1, 0, 0), "never consume draw");
}
uint64_t Present(bool expect, bool reversed = false, bool demand = true,
                 std::optional<bridge::SceneCamera>* camera = nullptr, uint64_t snapshot_ticket = 0) {
  uint64_t generation = 0;
  {
    depth::PresentScope scope;
    scope.Begin(&queue, &chain);
    const auto candidate = demand ? scope.GetCandidate(1280, 720, camera != nullptr) : depth::Candidate{};
    Check(bool(candidate) == expect, "unexpected depth selection");
    if (camera) *camera = candidate.camera;
#if defined(NR_NEXUS_DEV_CONTROL)
    if (demand) {
      Check((scope.Selection() == depth::SelectionResult::BORROWED) == expect,
            "selection result must describe actual candidate ownership");
      failures = {};
      scope.ReportFailure(failures);
      uint32_t total = 0;
      for (const auto& bucket : failures.buckets) total += bucket.count;
      const bool rejected = scope.Selection() == depth::SelectionResult::CONFLICT
          || scope.Selection() == depth::SelectionResult::NO_WRITE;
      Check(total == static_cast<uint32_t>(rejected) && !failures.buckets[0].count,
            "account once per conflict/no-write and never on accepted or unrelated outcomes");
    }
#endif
    if (candidate) {
      Check(candidate.reversed == reversed && candidate.min_depth == 0 && candidate.max_depth == 1
                && candidate.snapshot_ticket == snapshot_ticket
                && reinterpret_cast<uintptr_t>(candidate.texture.Get()) == (snapshot_ticket ? 0 : texture.Id()),
            "wrong selected texture/range or stale pre-clear copy");
      generation = candidate.generation;
      Check(!scope.GetCandidate(1280, 720), "duplicate per-present consumption");
    }
  }
  Callback<Event::finish_present>()(&queue, &chain);
  Check(native_face.references == 1 && foreign_face.references == 1 && color.references == 1
            && offscreen.references == 1 && surface.references == 1 && shadow_depth.references == 1
            && texture.references == 1
            && declaration.references == 1 && vertex_shader.references == 1, "references escaped the frame");
  return generation;
}

void TestSegments(bool pure) {
  scene = {};
  scene.pure = pure;
  std::optional<bridge::SceneCamera> camera;
  Present(false, false, true, &camera);
  const auto bind = [](bool off, Face* ds) {
    scene.indirect_color = off;
    scene.depth_surface = ds;
    const api::resource_view rt{off ? offscreen.Id() : color.Id()};
    Callback<Event::bind_render_targets_and_depth_stencil>()(&commands, 1, &rt, {ds ? ds->Id() : 0});
  };

  Clear();
  Draw(600);
  scene.view_x = 9.f;
  scene.projection_z = .5f;
  scene.compare = D3DCMP_GREATER;
  Clear(0.f);
  Draw();
  Present(true, true, true, &camera);
  Check(pure ? !camera : camera && camera->view[12] == 9.f, "only the last full clear owns the camera and direction");
  scene.projection_z = -.5f;
  scene.compare = D3DCMP_LESSEQUAL;
  Clear();
  Draw();
  Clear();
  Present(false);  // A full clear cannot inherit earlier draws.
#if defined(NR_NEXUS_DEV_CONTROL)
  Failure(Cause::NO_DRAW, depth::SelectionResult::NO_WRITE);
#endif

  for (const bool written : {false, true}) {
    Clear();
    if (written) Draw();
    bind(true, &shadow_depth);
    Clear();
    const auto reads = scene.reads;
    Draw();
    Check(reads == scene.reads, "unrelated depth draws skip the main attachment");
    bind(false, &surface);
    Present(written);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (!written) Failure(Cause::OTHER_DEPTH, depth::SelectionResult::NO_WRITE);
#endif
  }

  Clear();
  bind(false, nullptr);
  bind(false, &surface);
  const auto before = scene.depth_desc_reads;
  Draw();
  Draw();
  Check(scene.depth_desc_reads == before + 1, "return to the original depth binding is verified once");
  Present(true);
  Clear();
  bind(false, nullptr);
  bind(false, &surface);
  scene.foreign = true;
  Draw();
  scene.foreign = false;
  Present(false);  // Event handles cannot replace a successful native rebind check.
#if defined(NR_NEXUS_DEV_CONTROL)
  Failure(Cause::REBIND);
#endif

  for (const bool reclear : {false, true}) {
    Clear();
    Draw();
    bind(true, &surface);
    const auto comparison = [&](bool reverse) {
      scene.compare = reverse ? D3DCMP_GREATER : D3DCMP_LESSEQUAL;
      if (pure) {
        const auto name = api::dynamic_state::depth_func;
        const auto op = static_cast<uint32_t>(reverse ? api::compare_op::greater : api::compare_op::less_equal);
        Callback<Event::bind_pipeline_states>()(&commands, 1, &name, &op);
      }
    };
    --scene.viewport.Width;
    comparison(true);
    Draw();
    comparison(false);
    ++scene.viewport.Width;
    bind(false, &surface);
    if (reclear) Clear();
    Draw();
    Present(reclear);  // A different comparison direction still conflicts, even inside a subviewport.
#if defined(NR_NEXUS_DEV_CONTROL)
    if (!reclear) {
      const auto& rejected = Failure(Cause::DIRECTION);
      Check(rejected.other_color == 1 && rejected.previous_draw == 1 && rejected.pure_unset == static_cast<uint32_t>(pure),
            "record draw context before the original target is rebound");
      const auto lines = bound_logs.size();
      failures.Report(3, 101, 220);
      Check(bound_logs.size() == lines + 1
                && bound_logs.back().find("depth9_cause evidence=cpu_events generation=3 first=101 last=220 "
                                          "reason=conflict cause=direction count=1 previous_draw=1 other_color=1")
                    != std::string::npos, "only nonempty causes accompany the matching window");
    }
#endif
  }
  Clear();
  Draw();
  Clear(1.f, 1);
  Draw();
  Present(false);
  Clear();
  std::thread outside([] { Draw(); });
  outside.join();
  Clear();
  Draw();
  Present(false);  // No full clear repairs overlapping ownership.
  Clear();
  Draw();
  std::thread partial([] { Clear(1.f, 1); });
  partial.join();
  Clear();
  Draw();
  Present(false);  // A foreign clear is reported before the native command.
  Present(false, false, false);
}

struct CaptureProbe {
  uint64_t ticket = 0;
  unsigned count = 0;
  bool success = true;
} capture_probe;

bool Capture(api::swapchain* source, IDirect3DDevice9* device, IDirect3DTexture9* input,
             bool reversed, uint64_t ticket) noexcept {
  Check(source == &chain && reinterpret_cast<uintptr_t>(device) == native_face.Id()
            && reinterpret_cast<uintptr_t>(input) == texture.Id() && texture.references > 1
            && reversed && ticket && ticket != capture_probe.ticket, "wrong pre-clear device, segment, resource or ticket");
  capture_probe.ticket = ticket;
  ++capture_probe.count;
  return capture_probe.success;
}

void TestBeforeClear(bool pure) {
  scene = {};
  scene.pure = pure;
  capture_probe = {};
  std::optional<bridge::SceneCamera> camera;
  Present(false, false, true, &camera);
  const auto passes = [](bool scene_draw = true) {
    Clear();
    Draw(30);
    scene.compare = D3DCMP_GREATER;
    scene.projection_z = .5f;
    scene.view_x = 7.f;
    Clear(0.f);
    scene.indirect_color = true;
    const api::resource_view rt{offscreen.Id()};
    Callback<Event::bind_render_targets_and_depth_stencil>()(&commands, 1, &rt, {surface.Id()});
    if (scene_draw) {
      Draw(360);
      Draw(240);
    }
    scene.compare = D3DCMP_LESSEQUAL;
    scene.projection_z = -.5f;
    scene.view_x = 1.f;
    Clear();
    scene.indirect_color = false;
    const api::resource_view back{color.Id()};
    Callback<Event::bind_render_targets_and_depth_stencil>()(&commands, 1, &back, {surface.Id()});
    Draw(420);
    Clear();
  };
  passes();
  Present(false, false, true, &camera);
  Check(!capture_probe.count, "learn without copying every pass");
#if defined(NR_NEXUS_DEV_CONTROL)
  auto& report = depth::internal::devices.at(&fixture_device).bound_report;
  report = {};
#endif
  passes();
#if defined(NR_NEXUS_DEV_CONTROL)
  const auto& chosen = report.segments[1];
  Check(report.segments[0].vertices == 30 && chosen.count == 1 && chosen.draws == 2 && chosen.vertices == 600
            && chosen.attempts == 1 && chosen.captured == 1 && report.segments[2].vertices == 420,
        "diagnostics distinguish valid draw totals from copies before clear");
#endif
  Check(capture_probe.count == 1, "capture only the strongest interval, including all its draws");
  const auto generation = Present(true, true, true, &camera, capture_probe.ticket);
  Check(pure ? !camera : camera && camera->view[12] == 7.f, "the copy owns only its own camera");
  passes();
  --scene.viewport.Width;
  Draw();
  ++scene.viewport.Width;
  Check(Present(true, true, true, &camera, capture_probe.ticket) == generation && capture_probe.count == 2,
        "a later small depth interval does not spoil a completed copy");
  capture_probe.success = false;
  passes();
  Present(false, false, true, &camera);
  Check(capture_probe.count == 3, "failure neither retries a second pass nor reuses the last capture");
  capture_probe.success = true;
  passes();
  Draw(900);
  Check(Present(true, false, true, &camera) == generation && capture_probe.count == 4,
        "a larger live final pass overrides a learned copy");
  passes();
  Draw(900);
  Present(true, false, true, &camera);
  Check(capture_probe.count == 4, "no pre-clear work when the direct route wins");
  passes();
  Present(false, false, true, &camera);
  passes(false);
  Present(false, false, true, &camera);
  Check(capture_probe.count == 4, "the learned segment cannot lend a draw to this frame");
  Present(false, false, false);
}
}  // namespace

extern "C" __declspec(dllexport) void ReShadeRegisterEvent(Event event, void* callback) {
  Check(callbacks.emplace(event, callback).second, "duplicate event");
}
extern "C" __declspec(dllexport) void ReShadeUnregisterEvent(Event event, void* callback) {
  Check(callbacks.at(event) == callback, "wrong callback removed");
  callbacks.erase(event);
}

extern "C" __declspec(dllexport) void ReShadeLogMessage(void*, int, const char* message) {
#if defined(NR_NEXUS_DEV_CONTROL)
  bound_logs.emplace_back(message);
#else
  (void)message;
  Check(false, "unexpected production depth diagnostic");
#endif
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
  using Stage = depth::internal::BoundStage;
  const auto verify_bound = [](Stage expected, auto change, bool depth_known, bool color_known) {
    scene = {};
    change();
#if defined(NR_NEXUS_DEV_CONTROL)
    depth::internal::BoundProbe probe;
#endif
    const auto view = depth::internal::Bound(reinterpret_cast<IDirect3DDevice9*>(&native_face),
        {color.Id(), 1280, 720}, surface.Id(), 0
#if defined(NR_NEXUS_DEV_CONTROL)
        , &probe
#else
        // The same candidate path without DEV descriptors or logging.
#endif
        );
    Check(bool(view) == (expected == Stage::MATCHED), "bound candidate eligibility");
#if defined(NR_NEXUS_DEV_CONTROL)
    Check(probe.stage == expected && probe.depth_known == depth_known && probe.color_known == color_known,
          "wrong first-failure stage or unreached descriptor reported");
    Check(probe.width == 1280 && probe.height == 720, "wrong requested depth extent");
    if (depth_known) {
      Check(probe.depth.Width == scene.desc.Width && probe.depth.Format == scene.desc.Format,
            "depth descriptor fabricated or replaced by requested format");
    }
#else
    (void)depth_known;
    (void)color_known;
#endif
    Check(scene.color_desc_reads == (color_known || scene.color_desc_fails ? 1u : 0u),
          "unexpected native color query after rejected identity or descriptor");
  };
  verify_bound(Stage::DEPTH_GET, [] { scene.bound = false; }, false, false);
  verify_bound(Stage::DEPTH_DESC, [] { scene.depth_desc_fails = true; }, false, false);
  verify_bound(Stage::DEPTH_UNSUPPORTED, [] { scene.desc.Format = D3DFMT_D24S8; }, true, false);
  verify_bound(Stage::DEPTH_UNSUPPORTED, [] { --scene.desc.Width; }, true, false);
  verify_bound(Stage::COLOR_GET, [] { scene.missing_color = true; }, true, false);
  verify_bound(Stage::COLOR_NOT_BACKBUFFER, [] { scene.indirect_color = true; }, true, false);
  verify_bound(Stage::COLOR_DESC, [] { scene.color_desc_fails = true; }, true, false);
  verify_bound(Stage::COLOR_UNSUPPORTED, [] { scene.color_extent_differs = true; }, true, true);
  verify_bound(Stage::LEVELS, [] { scene.levels = 2; }, true, true);
  verify_bound(Stage::DEVICE, [] { scene.foreign = true; }, true, true);
  verify_bound(Stage::EXTRA_RT, [] { scene.multi = true; }, true, true);
  verify_bound(Stage::MATCHED, [] {}, true, true);

  // Multiple clear attempts can fail different conditions in one frame.
  scene = {};
  scene.indirect_color = true;
  Clear();
  Clear();
  scene.indirect_color = false;
  scene.desc.Format = D3DFMT_D24S8;
  Clear();
  Draw();
#if defined(NR_NEXUS_DEV_CONTROL)
  auto& report = depth::internal::devices.at(&fixture_device).bound_report;
  const auto offscreen_count = report.stages[static_cast<size_t>(Stage::COLOR_NOT_BACKBUFFER)].count;
  const auto format_count = report.stages[static_cast<size_t>(Stage::DEPTH_UNSUPPORTED)].count;
  Check(offscreen_count == 2 && format_count == 1 && report.first == report.last,
        "per-clear count must retain distinct rejection conditions and actual ticket");
  report.since = GetTickCount64() - 1001;
#endif
  Present(false);
#if defined(NR_NEXUS_DEV_CONTROL)
  const auto has = [](const char* stage, const char* descriptor) {
    for (const auto& line : bound_logs) {
      if (line.find(stage) != std::string::npos && line.find(descriptor) != std::string::npos) return true;
    }
    return false;
  };
  Check(has("stage=color_not_backbuffer count=2", "color_known=0"), "missing offscreen mismatch receipt");
  Check(has("stage=depth_unsupported count=1", "depth_format=0000004b"), "missing D24S8 mismatch receipt");
  Check(!report.first, "diagnostic counters not reset after reporting");
#endif
  scene = {};
  Clear();
  Draw();
  const auto generation = Present(true);
  Clear(0.f);
  scene.compare = D3DCMP_GREATER;
  Check(!Callback<Event::draw_indexed>()(&commands, 3, 1, 0, 0, 0), "never consume indexed draw");
  std::optional<bridge::SceneCamera> camera;
  Check(Present(true, true, true, &camera) == generation && !scene.camera_queries && !camera,
        "depth-only generation is stable without probing transforms");

  // SetTransform and StateBlock changes can be invisible to the public events.
  // Vary the mock's effective values directly, as the live getters would see them.
  scene = {};
  Clear();
  for (uint32_t i = 0; i < 128; ++i) Draw(600);
  Present(true, false, true, &camera);
  Check(camera && camera->view[12] == 1.25f && camera->projection[14] == -.5f
            && scene.camera_queries == 3 && scene.transform_queries == 6,
        "same camera on many depth draws is available with bounded native queries");

  scene = {};
  Clear();
  Draw(600);
  scene.view_x = 9.f;
  for (uint32_t i = 1; i < 8; ++i) Draw(600);
  Present(true, false, true, &camera);
  Check(!camera && scene.camera_queries == 2, "equal conflicting camera samples leave depth available");

  scene = {};
  Clear();
  Draw(80);
  scene.view_x = 9.f;
  Draw(1200);
  Present(true, false, true, &camera);
  Check(camera && camera->view[12] == 9.f, "larger sampled depth geometry identifies the primary camera");

  scene = {};
  scene.programmable = true;
  Clear();
  Draw();
  Present(true, false, true, &camera);
  Check(!camera && !scene.transform_queries, "programmable geometry cannot lend fixed transforms");

  scene = {};
  scene.fvf = D3DFVF_XYZRHW;
  Clear();
  Draw();
  Present(true, false, true, &camera);
  Check(!camera && !scene.transform_queries, "pre-transformed FVF cannot lend fixed transforms");

  scene = {};
  scene.fvf = 0;
  scene.transformed_declaration = true;
  Clear();
  Draw();
  Present(true, false, true, &camera);
  Check(!camera && !scene.transform_queries, "POSITIONT declaration cannot lend fixed transforms");

  scene = {};
  scene.fvf = 0;
  scene.compare = D3DCMP_GREATER;
  scene.projection_z = .5f;
  Clear(0.f);
  Draw();
  Present(true, true, true, &camera);
  Check(camera && camera->projection[14] == .5f, "custom object-space declaration retains original reversed projection");

  scene = {};
  scene.projection_z = .5f;
  Clear();
  Draw();
  Present(true, false, true, &camera);
  Check(!camera && scene.transform_queries == 2, "projection with the wrong Z convention leaves depth available");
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
#if defined(NR_NEXUS_DEV_CONTROL)
  Failure(Cause::COMPARE);
#endif
  reject([] { scene.compare = D3DCMP_GREATER; });
  scene = {};
  Present(false, false, true, &camera);
  Clear();
  scene.scissor = TRUE;
  --scene.viewport.Width;
  scene.viewport.MinZ = .2f;
  Draw();
  Present(true, false, true, &camera);
  Check(!camera && !scene.transform_queries, "local viewport retains device depth without borrowing a full camera");
  scene = {};
  Clear();
  Draw(600);
  scene.scissor = TRUE;
  scene.viewport.MaxZ = .2f;
  Draw();
  Present(true, false, true, &camera);
  Check(camera.has_value(), "a clipped foreground draw retains the scene depth and camera");
  reject([] { scene.foreign = true; });
  reject([] { scene.bound = false; });
  scene = {};
  Clear();
  scene.multi = true;
  Draw();
  Present(true);  // The same selected DSV can outlive a color pass.
  reject([] { scene.desc.MultiSampleType = D3DMULTISAMPLE_4_SAMPLES; });
  reject([] { scene.desc.Format = D3DFMT_D24S8; });
  reject([] { scene.levels = 2; });
  scene = {};
  Clear();
  Draw();
  Clear(.5f);
  Draw();
  Present(true);  // The current directional writer supplies the missing convention.
  reject([] { Draw(); scene.compare = D3DCMP_GREATER; });
#if defined(NR_NEXUS_DEV_CONTROL)
  Check(Failure(Cause::DIRECTION).previous_draw == 1, "preserve an earlier accepted draw on conflict");
#endif
  reject([] { Callback<Event::destroy_resource_view>()(&fixture_device, {surface.Id()}); });
  reject([] { Callback<Event::destroy_resource>()(&fixture_device, {texture.Id()}); });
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
  Present(true);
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
  scene = {};
  scene.pure = true;
  Present(false);
#if defined(NR_NEXUS_DEV_CONTROL)
  Check(has("depth9_device evidence=pure_present", "flags=00000052 pure=1")
            && has("depth_format=5a544e49", "texture_hr=00000000 texture_levels=1"),
        "PURE device reports the actual bound INTZ texture");
  const auto lines = bound_logs.size();
  auto& next = depth::internal::devices.at(&fixture_device).next_device_probe;
  next = UINT64_MAX;
  Present(false);
  Check(bound_logs.size() == lines, "PURE observation preserves the device probe throttle");
  next = 0;
  scene.desc.Format = D3DFMT_D24S8;
  Present(false);
  Check(has("depth9_device evidence=pure_present", "depth_format=0000004b"),
        "original D24S8 at Present cannot be identified as INTZ");
  next = 0;
#endif
  scene = {};
  scene.pure = true;
  using Dynamic = api::dynamic_state;
  const auto state = [](Dynamic name, uint32_t value) {
    Callback<Event::bind_pipeline_states>()(&commands, 1, &name, &value);
  };
  Check(depth::internal::pure_recording, "a demanded PURE device arms observation");
  Clear();
  Present(false, false, true, &camera);
  Clear();
  Draw(600);
  const auto pure_generation = Present(true, false, true, &camera);
  Check(!camera && !scene.camera_queries, "same-frame INTZ draw without queryable state does not invent a camera");
  const Dynamic changes[]{Dynamic::depth_enable, Dynamic::depth_write_mask, Dynamic::depth_func};
  const uint32_t values[]{D3DZB_TRUE, TRUE, static_cast<uint32_t>(api::compare_op::greater_equal)};
  Callback<Event::bind_pipeline_states>()(&commands, 3, changes, values);
  Clear(0.f);
  Callback<Event::draw_indexed>()(&commands, 9, 1, 0, 0, 0);
  state(Dynamic::depth_write_mask, FALSE);
  Draw();
  Check(Present(true, true) == pure_generation, "PURE reverse Z and a read-only HUD retain the bound allocation");
  Clear();
  state(Dynamic::depth_enable, FALSE);
  Draw();
  Present(false);
#if defined(NR_NEXUS_DEV_CONTROL)
  Failure(Cause::TEST_OFF, depth::SelectionResult::NO_WRITE);
#endif
  Clear();
  state(Dynamic::depth_write_mask, FALSE);
  Draw();
  Present(false);
#if defined(NR_NEXUS_DEV_CONTROL)
  Failure(Cause::MASK_OFF, depth::SelectionResult::NO_WRITE);
#endif
  Clear();
  state(Dynamic::depth_func, static_cast<uint32_t>(api::compare_op::greater));
  Draw();
  Present(false);
#if defined(NR_NEXUS_DEV_CONTROL)
  Check(Failure(Cause::DIRECTION).pure_unset == 1, "observed comparison wins even with unobserved test and mask");
#endif
  Clear();
  Draw(600);
  state(Dynamic::scissor_enable, TRUE);
  --scene.viewport.Width;
  Draw();
  ++scene.viewport.Width;
  Present(true);  // PURE also keeps the same INTZ after local draws.
  scene.desc.Format = D3DFMT_D24S8;
  Clear();
  Draw();
  Present(false);
  scene.desc.Format = depth::internal::INTZ;
  Clear();
  Draw();
  scene.bound = false;
  Present(false);
  scene.bound = true;
  Clear();
  std::thread foreign_state([&] { state(Dynamic::depth_write_mask, TRUE); });
  foreign_state.join();
  Draw();
  Present(false);
#if defined(NR_NEXUS_DEV_CONTROL)
  Failure(Cause::THREAD);
#endif
  scene.during_viewport = [] {
    // The interrupted Clear still holds its borrowed texture. Check the
    // reference count at the outer Present after that callback unwinds.
    {
      depth::PresentScope scope;
      scope.Begin(&queue, &chain);
      Check(!scope.GetCandidate(1280, 720), "an interrupted clear cannot lend a depth candidate");
    }
    Callback<Event::finish_present>()(&queue, &chain);
  };
  Clear();
  Draw();
  Present(false);  // The old sample cannot finish into the next ticket.
  Clear();
  Draw();
  Present(true);
  Present(false, false, false);
  Check(!depth::internal::pure_recording, "PURE recording stops with demand");
  scene.pure = false;
  scene.extended = false;
#if defined(NR_NEXUS_DEV_CONTROL)
  next = 0;
#endif
  Present(false);
#if defined(NR_NEXUS_DEV_CONTROL)
  Check(has("ex_hr=80004002", "creation_hr=8000000a"), "non-Ex and unevaluated creation state");
#endif
  scene.extended = true;
  scene.reads = 0;
  Clear();
  Draw();
  Check(!scene.reads, "non-Ex devices never arm");
  TestSegments(false);
  TestSegments(true);
  Callback<Event::destroy_swapchain>()(&chain, false);
  Callback<Event::destroy_command_queue>()(&queue);
  depth::Events(false);
  depth::Events(true, Capture);
  Callback<Event::init_command_queue>()(&queue);
  Callback<Event::init_swapchain>()(&chain, false);
  TestBeforeClear(false);
  TestBeforeClear(true);
  Callback<Event::destroy_swapchain>()(&chain, false);
  Callback<Event::destroy_command_queue>()(&queue);
  depth::Events(false);
  Check(callbacks.empty() && depth::internal::devices.empty() && !depth::internal::recording, "observer teardown");
  std::printf("PASS DX9Ex INTZ selection forward/reverse viewport/write/clear ownership reset idle x%zu CPU+MOCK\n",
              sizeof(void*) * 8);
}
