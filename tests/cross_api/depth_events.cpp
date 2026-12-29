/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include "../../bridge/official_dx11/depth_events.hpp"
#include "../../bridge/depth_source_dx11.hpp"
#include "../../bridge/scene_camera_vs.hpp"
#include "../../bridge/depth_source_dx12.hpp"
#pragma warning(push)
#pragma warning(disable : 4100)  // Shared device stubs name their unused arguments.
#include "../vulkan_test_api_stubs.hpp"
#pragma warning(pop)

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include "parity_receipt.hpp"

extern "C" __declspec(dllexport) const char* ReShadeVersion = "6.9.1";

namespace {
namespace api = reshade::api;
namespace events = renodx::addons::dlss5::bridge::official_dx11;
namespace detail = events::detail;

void Check(bool ok, const char* reason) noexcept {
  if (!ok) {
    std::fprintf(stderr, "FAIL %s\n", reason);
    std::exit(1);
  }
}

// Layout-compatible COM fixtures. The SDK's own virtual calls exercise
// stdcall (including x86 stack cleanup). Unused entries must never be called.
struct Face {
  void* const* table;
  ULONG refs = 1, calls = 0, reads = 0;
  Face* controlling = this;
  Face* raw = nullptr;
  Face* reverse = nullptr;
  Face* device = nullptr;
  Face* context = nullptr;
  bool deferred = false, reject = false;
  size_t slot = 0;
  void* argument = nullptr;
  const D3D11_RECT* rects = nullptr;
  UINT count = 0;
  ID3DDeviceContextState** previous = nullptr;
  UINT notified = 0, before = 0;
};

ULONG STDMETHODCALLTYPE Add(Face* face) { return ++face->refs; }
ULONG STDMETHODCALLTYPE Release(Face* face) { return --face->refs; }
HRESULT STDMETHODCALLTYPE Query(Face* face, REFIID id, void** result) {
  Face* found = nullptr;
  if (id == __uuidof(IUnknown)) found = face->controlling;
  if (id == detail::DEVICE && !face->reject) found = face->controlling;
  if (id == detail::CONTEXT && !face->reject) found = face;
  if (id == detail::UNWRAPPED) found = face->raw;
  if (id == __uuidof(ID3D11Device)) found = face->device;
  *result = found;
  if (found) Add(found);
  return found ? S_OK : E_NOINTERFACE;
}
HRESULT STDMETHODCALLTYPE Private(Face* self, REFGUID id, UINT* size, void* result) {
  ++self->reads;
  if (id != detail::DEVICE || *size != sizeof(Face*) || !self->reverse) return DXGI_ERROR_NOT_FOUND;
  std::memcpy(result, &self->reverse, sizeof(self->reverse));
  return S_OK;
}
void STDMETHODCALLTYPE DeviceOf(Face* self, Face** result) {
  Add(self->device);
  *result = self->device;
}
void STDMETHODCALLTYPE Immediate(Face* self, Face** result) {
  ++self->calls;
  Add(self->context);
  *result = self->context;
}
D3D11_DEVICE_CONTEXT_TYPE STDMETHODCALLTYPE Type(Face* self) {
  return self->deferred ? D3D11_DEVICE_CONTEXT_DEFERRED : D3D11_DEVICE_CONTEXT_IMMEDIATE;
}
void Record(Face* self, size_t slot, void* argument) {
  ++self->calls;
  self->slot = slot;
  self->argument = argument;
  self->before = self->notified;
}
void STDMETHODCALLTYPE Resource(Face* self, ID3D11Resource* resource) { Record(self, 117, resource); }
void STDMETHODCALLTYPE View(Face* self, ID3D11View* view) { Record(self, 118, view); }
void STDMETHODCALLTYPE Swap(Face* self, ID3DDeviceContextState* state, ID3DDeviceContextState** previous) {
  Record(self, 131, state);
  self->previous = previous;
  if (previous) *previous = state;
}
void STDMETHODCALLTYPE View1(Face* self, ID3D11View* view, const D3D11_RECT* rects, UINT count) {
  Record(self, 133, view);
  self->rects = rects;
  self->count = count;
}
void STDMETHODCALLTYPE Unused() { Check(false, "unexpected COM call"); }

#define METHOD(name) reinterpret_cast<void*>(&name)
#define PAD METHOD(Unused)
#define PAD2 PAD, PAD
#define PAD4 PAD2, PAD2
#define PAD8 PAD4, PAD4
#define PAD16 PAD8, PAD8
#define PAD32 PAD16, PAD16
#define PAD64 PAD32, PAD32
#define UNKNOWN METHOD(Query), METHOD(Add), METHOD(Release)
void* const DXGI[]{UNKNOWN, PAD16, PAD};
void* const D3D[]{UNKNOWN, PAD16, PAD8, PAD4, PAD2, PAD, METHOD(Private), PAD4, PAD, METHOD(Immediate), PAD16, PAD8, PAD4};
void* const COMMANDS[]{
    UNKNOWN, METHOD(DeviceOf), PAD64, PAD32, PAD8, PAD4, METHOD(Type), PAD4, METHOD(Resource), METHOD(View),
    PAD8, PAD4, METHOD(Swap), PAD, METHOD(View1), PAD8, PAD4, PAD2, PAD};
static_assert(std::size(DXGI) == 20 && std::size(D3D) == 69 && std::size(COMMANDS) == 149);
#undef UNKNOWN
#undef PAD64
#undef PAD32
#undef PAD16
#undef PAD8
#undef PAD4
#undef PAD2
#undef PAD
#undef METHOD

struct Input final : ID3D11View {
  Face resource{DXGI};
  UINT reads = 0;
  api::command_queue* retire = nullptr;
  ID3D11Resource* Resource() { return reinterpret_cast<ID3D11Resource*>(&resource); }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void**) override { return E_NOINTERFACE; }
  ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
  ULONG STDMETHODCALLTYPE Release() override { return 1; }
  void STDMETHODCALLTYPE GetDevice(ID3D11Device**) override {}
  HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
  void STDMETHODCALLTYPE GetResource(ID3D11Resource** value) override {
    ++reads;
    *value = Resource();
    (*value)->AddRef();
    if (retire) events::Detach(retire);
  }
};

struct Device final : nr::test::vk::DeviceApiStubs {
  Face native{D3D};
  api::device_api type = api::device_api::d3d11;
  api::resource depth{};
  api::resource get_resource_from_view(api::resource_view) const override { return depth; }
  api::resource_view_desc get_resource_view_desc(api::resource_view) const override {
    return api::resource_view_desc(static_cast<api::format>(DXGI_FORMAT_D24_UNORM_S8_UINT));
  }
  uint64_t get_native() const override { return reinterpret_cast<uintptr_t>(&native); }
  api::device_api get_api() const override { return type; }
};

struct Queue final : api::command_queue {
  Device device;
  Face owner{DXGI}, proxy{D3D}, context{COMMANDS}, immediate{COMMANDS};
  Input input;
  ID3D11Resource* last = nullptr;
  bool detach = false;

  Queue() {
    device.native.reverse = &owner;
    owner.device = &proxy;
    proxy.controlling = &owner;
    owner.raw = proxy.raw = &device.native;
    proxy.context = &context;
    context.raw = &immediate;
    context.device = &proxy;
    immediate.device = &device.native;
  }
  ID3D11DeviceContext4* Commands() { return reinterpret_cast<ID3D11DeviceContext4*>(&context); }
  bool Balanced() const {
    return owner.refs == 1 && proxy.refs == 1 && device.native.refs == 1 && context.refs == 1 && immediate.refs == 1
        && input.resource.refs == 1;
  }
  ID3D12CommandQueue* direct = nullptr;
  api::command_list* list = nullptr;
  uint64_t get_native() const override {
    return direct ? reinterpret_cast<uintptr_t>(direct) : reinterpret_cast<uintptr_t>(&immediate);
  }
  api::device* get_device() override { return &device; }
  void get_private_data(const uint8_t*, uint64_t*) const override {}
  void set_private_data(const uint8_t*, uint64_t) override {}
  api::command_queue_type get_type() const override { return api::command_queue_type::graphics; }
  api::command_list* get_immediate_command_list() override { return list; }
  void wait_idle() const override { Unused(); }
  void flush_immediate_command_list() const override { Unused(); }
  void begin_debug_event(const char*, const float*) override {}
  void end_debug_event() override {}
  void insert_debug_marker(const char*, const float*) override {}
  bool wait(api::fence, uint64_t) override { return false; }
  bool signal(api::fence, uint64_t) override { return false; }
  uint64_t get_timestamp_frequency() const override { return 0; }
};

void Notify(api::command_queue* queue, ID3D11Resource* resource, ID3D11View*) noexcept {
  auto& q = *static_cast<Queue*>(queue);
  Check(events::Attached(queue), "observer callback is reentrant");
  q.last = resource;
  ++q.context.notified;
  if (q.detach) events::Detach(queue);
}

void Refusal(HMODULE host) {
  Queue queue;
  const auto reject = [&](const char* what) {
    Check(!events::Attach(host, &queue, Notify) && queue.context.table == COMMANDS
              && !events::Attached(&queue) && queue.Balanced(), what);
  };
  Check(!events::Attach(nullptr, &queue, Notify) && !events::Attach(host, nullptr, Notify)
            && !events::Attach(host, &queue, nullptr), "invalid arguments");
  ReShadeVersion = "6.9.2";
  reject("unknown host version");
  ReShadeVersion = "6.9.1";
  queue.device.type = api::device_api::d3d12;
  reject("not D3D11");
  queue.device.type = api::device_api::d3d11;
  queue.immediate.deferred = true;
  reject("native deferred");
  queue.immediate.deferred = false;
  queue.device.native.reverse = nullptr;
  reject("missing reverse");
  queue.device.native.reverse = &queue.owner;
  queue.owner.reject = true;
  reject("wrong proxy identity");
  queue.owner.reject = false;
  queue.owner.device = &queue.device.native;
  reject("video device native face");
  queue.owner.device = &queue.proxy;
  Check(queue.proxy.calls == 0, "no premature GetImmediateContext");
  queue.context.reject = true;
  reject("context private IID");
  queue.context.reject = false;
  queue.context.raw = &queue.device.native;
  reject("wrong native context");
  queue.context.raw = &queue.immediate;
  queue.context.device = &queue.device.native;
  reject("wrong context parent");
  queue.context.device = &queue.proxy;
  queue.context.deferred = true;
  reject("proxy deferred");
  queue.context.deferred = false;
  detail::Table foreign{};
  std::copy_n(COMMANDS, foreign.size(), foreign.begin());
  queue.context.table = foreign.data();
  Check(!events::Attach(host, &queue, Notify) && queue.context.table == foreign.data() && queue.Balanced(),
        "foreign context table left unchanged");
}

void Lifecycle(HMODULE host) {
  Queue a, b;
  Check(events::Attach(host, &a, Notify) && events::Attached(&a) && a.Balanced(), "verified context A");
  const auto reads = a.device.native.reads;
  Check(events::Attach(host, &a, Notify) && events::Attached(&a) && a.device.native.reads == reads
            && a.proxy.calls == 1, "idempotent cheap observation");
  Check(events::Attach(host, &b, Notify) && a.context.table != b.context.table && b.Balanced(), "independent context B");
  for (size_t i = 0; i < std::size(COMMANDS); ++i) {
    const bool changed = i == 117 || i == 118 || i == 131 || i == 133;
    Check((a.context.table[i] != COMMANDS[i]) == changed && a.immediate.table == COMMANDS, "only four proxy slots");
  }
  auto* cmd = a.Commands();
  cmd->DiscardResource(a.input.Resource());
  Check(a.context.slot == 117 && a.context.argument == a.input.Resource() && a.context.before == 1
            && a.last == a.input.Resource() && b.context.notified == 0, "discard resource");
  cmd->DiscardView(&a.input);
  Check(a.context.slot == 118 && a.context.argument == &a.input && a.context.before == 2
            && a.last == a.input.Resource() && a.input.reads == 1 && a.Balanced(), "discard view");
  const D3D11_RECT rects[]{{1, 2, 6, 8}, {7, 5, 9, 9}};
  cmd->DiscardView1(&a.input, rects, 2);
  Check(a.context.slot == 133 && a.context.argument == &a.input && a.context.before == 3 && a.context.rects == rects
            && a.context.count == 2 && a.last == a.input.Resource() && a.input.reads == 2 && a.Balanced(), "partial discard");
  auto* state = reinterpret_cast<ID3DDeviceContextState*>(&a);
  ID3DDeviceContextState* previous = nullptr;
  cmd->SwapDeviceContextState(state, &previous);
  Check(a.context.slot == 131 && a.context.argument == state && a.context.previous == &previous && previous == state
            && !a.last && a.context.before == 4 && a.context.calls == 4, "state exchange and previous out-param");
  const auto stale = std::bit_cast<decltype(&detail::DiscardView)>(a.context.table[118]);
  a.detach = true;
  cmd->DiscardResource(a.input.Resource());
  Check(a.context.before == 5 && a.context.calls == 5 && !events::Attached(&a) && a.context.table == COMMANDS,
        "reentrant detach before original");
  events::Detach(&a);
  stale(cmd, &a.input);
  Check(a.context.before == 5 && a.context.calls == 6 && a.input.reads == 2, "saved thunk still forwards");
  b.Commands()->DiscardView(&b.input);
  Check(b.context.notified == 1 && b.last == b.input.Resource(), "B remains independently attached");
  b.input.retire = &b;
  b.Commands()->DiscardView1(&b.input, rects, 2);
  Check(b.context.notified == 1 && b.context.calls == 2 && !events::Attached(&b)
            && b.context.table == COMMANDS, "view lookup retired the binding");
  events::Detach(&b);
  events::Shutdown();
  Check(a.Balanced() && b.Balanced() && detail::bindings.empty() && !detail::host_lease && !detail::owner_lease,
        "normal retirement and module leases");
}

void Takeover(HMODULE host) {
  Queue a, b, c;
  Check(events::Attach(host, &a, Notify) && events::Attach(host, &b, Notify) && events::Attach(host, &c, Notify),
        "reattach after clean shutdown");
  auto* slots = const_cast<void**>(c.context.table);
  slots[117] = COMMANDS[117];
  Check(!events::Attached(&c), "individual slot replaced");
  events::Detach(&c);
  c.Commands()->DiscardView(&c.input);
  Check(c.context.table == slots && !c.context.notified && c.context.calls == 1 && !c.input.reads,
        "do not overwrite a later owner of one slot");
  detail::Table foreign{};
  std::copy_n(a.context.table, foreign.size(), foreign.begin());
  a.context.table = foreign.data();
  Check(!events::Attached(&a) && !events::Attach(host, &a, Notify), "foreign table declined");
  a.Commands()->DiscardView1(&a.input, nullptr, 0);
  Check(!a.context.notified && a.context.calls == 1 && !a.input.reads, "foreign forward without notification");
  events::Detach(&a);
  Check(a.context.table == foreign.data(), "do not overwrite a later table");
  events::Shutdown();
  b.Commands()->DiscardResource(b.input.Resource());
  a.Commands()->DiscardView(&a.input);
  Check(!events::Attached(&b) && !b.context.notified && b.context.calls == 1
            && !a.context.notified && a.context.calls == 2 && !a.input.reads && a.Balanced() && b.Balanced()
            && detail::owner_lease && detail::host_lease, "early unload keeps only pass-through");
}
void CameraSearch() {
  namespace depth = renodx::addons::dlss5::bridge::depth11;
  namespace camera = renodx::addons::dlss5::bridge::camera_vs;
  struct List final : nr::test::vk::CommandListApiStubs {
    Face context{nullptr};
    uint64_t get_native() const override { return reinterpret_cast<uintptr_t>(&context); }
    static void STDMETHODCALLTYPE Constants(Face* face, UINT slot, UINT count, ID3D11Buffer** buffers) {
      Check(slot == 2 && count == 1, "only inspect the missing binding");
      ++face->reads;
      *buffers = nullptr;  // Stop at VSGetConstantBuffers, before any real GPU work.
    }
  } list;
  auto commands = std::to_array(COMMANDS);
  commands[72] = std::bit_cast<void*>(&List::Constants);
  list.context.table = commands.data();
  auto* chain = reinterpret_cast<api::swapchain*>(&list);
  constexpr api::resource cb{0x1000};
  constexpr api::viewport near_z{0, 0, 640, 360, 0, .98f}, far_z{0, 0, 640, 360, .98f, 1};
  depth::Observer owner;
  owner.immediate = &list;
  owner.InitView(1, 2, {.width = 640, .height = 360, .format = DXGI_FORMAT_R24G8_TYPELESS,
                       .samples = 1, .simple = true, .copy = true}, false);
  owner.Bind(2);
  owner.camera.Init(cb, {256, api::memory_heap::gpu_only, api::resource_usage::constant_buffer}, nullptr);
  std::array<api::buffer_range, camera::kSlots> slots{};
  const auto frame = [&](bool search) {
    auto prior = owner.Seal(640, 360, chain);
    owner.Take(chain, prior, nullptr, 0, true);
    depth::Receipt held;
    owner.Clear(2, 1, 0, nullptr, nullptr, &held);
    Check(held.resource == 1, "camera-only mock did not arm the depth interval");
    slots[2] = {search ? cb : api::resource{}, 0, 256};
    owner.camera.Bind({{}, 0, 0, camera::kSlots, api::descriptor_type::constant_buffer, slots.data()});
    owner.InvalidateCamera(cb, true);
    owner.Viewport(near_z);
    owner.Draw(3, 1, nullptr, &list);
    const auto first = list.context.reads;
    owner.Viewport(far_z);
    owner.Draw(3, 1, nullptr, &list);
    owner.Viewport(near_z);
    owner.Draw(3, 1, nullptr, &list);
    Check(list.context.reads == first, "partitioned range continued GPU camera search");
    owner.Clear(2, 1, 0);
  };
  for (uint32_t i = 0; i < camera::CameraOwners11::kSearchFrames; ++i) {
    frame(false);
    frame(true);
    Check(list.context.reads == i + 1, "empty frames advanced the search or a previous partition blocked this frame");
  }
  const auto before = list.context.reads;
  for (uint32_t i = 0; i < camera::policy::kCameraTurns; ++i) frame(true);
  Check(list.context.reads == before + 1, "no-Finish searches did not rotate over mapped buffers");
  (void)owner.Retire(chain);
}

void SceneCamera() {
  namespace camera = renodx::addons::dlss5::bridge::camera_vs;
  camera::Observer observer;
  const api::resource cb{0x1000};
  std::array<float, 128> bytes{};
  const api::resource_desc desc{sizeof(bytes), api::memory_heap::gpu_only, api::resource_usage::constant_buffer};
  const api::subresource_data initial{.data = bytes.data()};
  api::buffer_range range{cb, 256, 256};
  const api::descriptor_table_update vs{
      .binding = 1, .count = 1, .type = api::descriptor_type::constant_buffer, .descriptors = &range};
  const auto draw = [&] {
    camera::Tally draws{};
    observer.Draw(draws, 640, 360);
    return draws;
  };
  const auto empty = [&](const camera::Tally& draws) {
    return observer.Pick(draws).world_to_clip == std::array<double, 16>{};
  };

  // A different valid camera before the D3D11.1 bound range must not participate.
  constexpr float fx = 0.5625f;
  constexpr float jitter = 0.5f / 640;
  const std::array<float, 16> vp{fx, 0, jitter, -fx - jitter * 0.5f,
                                 0, 1, 0, 0, 0, 0, 0, 0.125f, 0, 0, 1, -0.5f};
  std::copy(vp.begin(), vp.end(), bytes.begin());
  bytes[3] -= fx;
  std::copy(vp.begin(), vp.end(), bytes.begin() + 64);
  observer.Init(cb, desc, &initial);
  Check(empty(draw()), "an uploaded camera alone did not draw");
  observer.Bind(vs);
  const auto first = draw();
  const auto sealed = observer.Pick(first);
  const auto& a = sealed.world_to_clip;
  Check(a[0] == fx && a[2] == 0 && std::abs(a[3] + fx) < 1e-6 && a[11] == 0.125 && a[14] == 1,
        "de-jittered row-major device-depth camera in the bound range");
  bytes[64 + 3] -= fx;
  observer.Update(cb, 256, 256, bytes.data() + 64);
  Check(empty(first) && std::abs(observer.Pick(draw()).world_to_clip[3] + 2 * fx) < 1e-6
            && std::abs(a[3] + fx) < 1e-6,
        "new upload updates the learned position without changing a pre-clear seal");
  const auto mapped = draw();
  observer.Invalidate(cb);
  Check(empty(mapped) && empty(draw()), "write mapping invalidates even a previously bound camera");

  // Production callbacks can preserve only the active depth interval. An
  // out-of-range camera and a later, less-used VP must not displace its winner.
  bytes[3] += 4 * fx;
  observer.Update(cb, 0, sizeof(bytes), bytes.data());
  auto dominant = draw();
  observer.Draw(dominant, 640, 360);
  bytes[64 + 3] -= fx;
  observer.Update(cb, 256, 256, bytes.data() + 64, &dominant);
  observer.Draw(dominant, 640, 360);
  Check(std::abs(observer.Pick(dominant).world_to_clip[3] + 2 * fx) < 1e-6
            && std::abs(observer.Pick(draw()).world_to_clip[3] + 3 * fx) < 1e-6,
        "the strongest displaced draw keeps just its bound upload range");
  auto before_map = draw();
  observer.Invalidate(cb, &before_map);
  Check(std::abs(observer.Pick(before_map).world_to_clip[3] + 3 * fx) < 1e-6 && empty(draw()),
        "mapping retires the live bytes without discarding a completed draw's camera");
  observer.Destroy(cb);
  observer.Init(cb, desc, &initial);
  Check(empty(before_map) && empty(draw()), "recreated buffer cannot resurrect a preserved VS sample");

  // A non-camera can occupy the same VS slot at the end of a depth interval.
  observer.Unknown();
  observer.Update(cb, 0, sizeof(bytes), bytes.data());
  observer.Bind(vs);
  auto tail = draw();
  const std::array<float, 128> unrelated{};
  observer.Update(cb, 0, sizeof(unrelated), unrelated.data(), &tail);
  observer.Draw(tail, 640, 360);
  Check(std::abs(observer.Pick(tail).world_to_clip[3] + 3 * fx) < 1e-6 && empty(draw()),
        "equal live non-camera cannot hide a displaced depth draw");
#if defined(NR_NEXUS_DEV_CONTROL)
  Check(tail.evidence.from_saved, "the fallback is attributed to the displaced range");
#endif

  const api::resource other{0x2000};
  observer.Init(other, desc, nullptr);
  observer.Update(other, 0, sizeof(unrelated), unrelated.data());
  observer.Update(cb, 0, sizeof(bytes), bytes.data());
  auto prior = draw();
  range.buffer = other;
  observer.Bind(vs);
  observer.Draw(prior, 640, 360);
  observer.Draw(prior, 640, 360);
  Check(std::abs(observer.Pick(prior).world_to_clip[3] + 3 * fx) < 1e-6,
        "a more frequent non-camera cannot hide a different live VS buffer");
  range.buffer = cb;
  observer.Bind(vs);
  auto tie = draw();
  bytes[64 + 3] -= fx;
  observer.Update(cb, 0, sizeof(bytes), bytes.data(), &tie);
  observer.Draw(tie, 640, 360);
  Check(std::abs(observer.Pick(tie).world_to_clip[3] + 4 * fx) < 1e-6,
        "equal valid VS runs keep the existing live preference");

  // A longer run on another live buffer must not block capture of this
  // buffer just before its only remaining copy is overwritten.
  range.buffer = other;
  observer.Bind(vs);
  auto displaced = draw();
  observer.Draw(displaced, 640, 360);
  range.buffer = cb;
  observer.Bind(vs);
  observer.Draw(displaced, 640, 360);
  observer.Update(cb, 0, sizeof(unrelated), unrelated.data(), &displaced);
  Check(std::abs(observer.Pick(displaced).world_to_clip[3] + 4 * fx) < 1e-6 && empty(draw()),
        "unrelated live VS run cannot block saving the displaced camera");
  observer.Destroy(cb);
  observer.Init(cb, desc, &initial);
  Check(empty(displaced) && empty(draw()), "recreated handle cannot supply the displaced run");

  // DX10/11 whole-buffer bindings and adjacent V + P in a single CPU upload.
  observer.Unknown();
  const std::array<float, 32> pair{1, 0, 0, 2, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1,
                                  fx, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1.1f, -0.9f, 0, 0, 1, 0};
  observer.Update(cb, 0, sizeof(pair), pair.data());
  Check(empty(draw()), "lost context clears bindings");
  range = {cb};
  observer.Bind(vs);
  const auto current = draw();
  Check(observer.Pick(current).world_to_clip[3] == 2 * fx, "known size survives context loss, V then P");
  observer.Destroy(cb);
  observer.Init(cb, desc, &initial);
  Check(empty(current) && empty(draw()), "reused resource identity cannot revive a binding or a draw");
}
}  // namespace

#include "depth_events_dx12.hpp"

int main() {
  CameraSearch();
  SceneCamera();
  depth_events_dx12::Exercise();
  depth_events_dx12::EmbeddedHotToggle();
  const auto host = GetModuleHandleW(nullptr);
  Refusal(host);
  Lifecycle(host);
  Takeover(host);
  std::printf("MOCK arch=%zu official DX11 depth events identity, forwarding, isolation and retirement passed\n",
              sizeof(void*) * 8);
  nr::test::cross_api::Receipt("depth-events");
}
