/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include "../../bridge/depth_source_dx10.hpp"
#include "parity_receipt.hpp"

#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <future>
#include <thread>

namespace {
namespace b = renodx::addons::dlss5::bridge;
namespace dx = b::depth10;
namespace d = dx::internal;
namespace c = b::depth11;
namespace api = reshade::api;

void Require(bool ok, const char* label) {
  if (!ok) {
    std::fprintf(stderr, "FAIL %s\n", label);
    std::exit(1);
  }
}

// Independent native identities for the DX10 resource and the DX11
// interface. No graphics device or context is created by these fixtures.
template <class Interface, class Device>
struct Child : Interface {
  ULONG refs = 1;
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
    *out = nullptr;
    if (iid != __uuidof(Interface) && iid != __uuidof(IUnknown)) return E_NOINTERFACE;
    *out = static_cast<Interface*>(this);
    AddRef();
    return S_OK;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
  ULONG STDMETHODCALLTYPE Release() override { return --refs; }
  void STDMETHODCALLTYPE GetDevice(Device**) override {}
  HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
};

struct Texture final : Child<ID3D11Texture2D, ID3D11Device> {
  bool check_lock = false, unlocked = false;
  D3D11_TEXTURE2D_DESC desc{1920, 1080, 1, 1, DXGI_FORMAT_R24G8_TYPELESS, {4, 0},
                             D3D11_USAGE_DEFAULT, D3D11_BIND_DEPTH_STENCIL, 0, 0};
  ULONG STDMETHODCALLTYPE Release() override {
    if (check_lock && refs == 2) {
      std::thread witness([&] {
        unlocked = d::mutex.try_lock();
        if (unlocked) d::mutex.unlock();
      });
      witness.join();
    }
    return --refs;
  }
  void STDMETHODCALLTYPE GetDesc(D3D11_TEXTURE2D_DESC* out) override { *out = desc; }
  void STDMETHODCALLTYPE GetType(D3D11_RESOURCE_DIMENSION* out) override { *out = D3D11_RESOURCE_DIMENSION_TEXTURE2D; }
  void STDMETHODCALLTYPE SetEvictionPriority(UINT) override {}
  UINT STDMETHODCALLTYPE GetEvictionPriority() override { return 0; }
};

struct Resource final : Child<ID3D10Texture2D, ID3D10Device> {
  Texture texture;
  D3D10_TEXTURE2D_DESC desc{1920, 1080, 1, 1, DXGI_FORMAT_R24G8_TYPELESS, {4, 0},
                           D3D10_USAGE_DEFAULT, D3D10_BIND_DEPTH_STENCIL, 0, 0};
  bool available = true;
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
    if (available && iid == __uuidof(ID3D11Texture2D)) return texture.QueryInterface(iid, out);
    return Child::QueryInterface(iid, out);
  }
  void STDMETHODCALLTYPE GetType(D3D10_RESOURCE_DIMENSION* out) override { *out = D3D10_RESOURCE_DIMENSION_TEXTURE2D; }
  void STDMETHODCALLTYPE SetEvictionPriority(UINT) override {}
  UINT STDMETHODCALLTYPE GetEvictionPriority() override { return 0; }
  HRESULT STDMETHODCALLTYPE Map(UINT, D3D10_MAP, UINT, D3D10_MAPPED_TEXTURE2D*) override { return E_NOTIMPL; }
  void STDMETHODCALLTYPE Unmap(UINT) override {}
  void STDMETHODCALLTYPE GetDesc(D3D10_TEXTURE2D_DESC* out) override { *out = desc; }
};

struct View final : Child<ID3D10DepthStencilView, ID3D10Device> {
  Resource resource;
  D3D10_DEPTH_STENCIL_VIEW_DESC slice{DXGI_FORMAT_D24_UNORM_S8_UINT, D3D10_DSV_DIMENSION_TEXTURE2DMS};
  D3D10_TEXTURE2D_DESC& desc = resource.desc;
  void STDMETHODCALLTYPE GetResource(ID3D10Resource** out) override {
    *out = &resource;
    resource.AddRef();
  }
  void STDMETHODCALLTYPE GetDesc(D3D10_DEPTH_STENCIL_VIEW_DESC* out) override { *out = slice; }
  uint64_t Key() { return reinterpret_cast<uintptr_t>(static_cast<ID3D10Resource*>(&resource)); }
  uint64_t Id() { return reinterpret_cast<uintptr_t>(static_cast<ID3D10DepthStencilView*>(this)); }
  void Samples(UINT n) {
    desc.SampleDesc.Count = resource.texture.desc.SampleDesc.Count = n;
    slice.ViewDimension = n == 1 ? D3D10_DSV_DIMENSION_TEXTURE2D : D3D10_DSV_DIMENSION_TEXTURE2DMS;
  }
};

constexpr api::viewport FULL{0, 0, 1920, 1080};

void CheckDescription() {
  View view;
  const auto allowed = [&] { return d::Describe(view.desc, view.slice, true).LiveD24(); };
  Require(allowed() && !d::Describe(view.desc, view.slice, false).LiveD24(), "copy capability");
  view.desc.SampleDesc.Quality = 1;
  Require(!allowed(), "unsupported quality");
  view.desc.SampleDesc.Quality = 0;
  view.desc.MipLevels = 2;
  Require(!allowed(), "mip chain");
  view.desc.MipLevels = 1;
  view.desc.ArraySize = 2;
  Require(!allowed(), "array texture");
  view.desc.ArraySize = 1;
  view.desc.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
  Require(allowed(), "typed DX10 depth texture");
  view.desc.Format = DXGI_FORMAT_D32_FLOAT;
  Require(!allowed(), "unrelated DX10 resource");
  view.desc.Format = DXGI_FORMAT_R24G8_TYPELESS;
  view.slice.Format = DXGI_FORMAT_D32_FLOAT;
  Require(!allowed(), "non-D24 view");
  view.slice.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
  view.Samples(16);
  Require(!allowed(), "unsupported count");
  view.Samples(1);
  view.slice.Texture2D.MipSlice = 1;
  Require(!allowed(), "nonzero mip");
  view.slice.Texture2D.MipSlice = 0;
  view.slice.ViewDimension = D3D10_DSV_DIMENSION_TEXTURE2DMS;
  Require(!allowed(), "wrong view dimension");
  view.Samples(4);
  auto desc = d::Describe(view.desc, view.slice, true);
  desc.context10 = false;
  Require(!desc.LiveD24(), "no DX11 MSAA admission");
  c::Receipt request{.resource = view.Key(), .width = 1920, .height = 1080};
  auto& resource = view.resource;
  auto& texture = resource.texture;
  ++request.resource;
  Require(!d::Borrow(&view, request), "DX10 identity mismatch");
  --request.resource;
  resource.available = false;
  Require(!d::Borrow(&view, request), "no DX11 interface");
  resource.available = true;
  texture.desc.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
  Require(!d::Borrow(&view, request), "DX11 typed, DX10 typeless");
  view.desc.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
  Require(d::Borrow(&view, request).Get() == &texture, "typed resource on both interfaces");
  texture.desc.Format = DXGI_FORMAT_R24G8_TYPELESS;
  Require(!d::Borrow(&view, request), "DX11 typeless, DX10 typed");
  view.desc.Format = DXGI_FORMAT_R24G8_TYPELESS;
  texture.desc.SampleDesc.Count = 2;
  Require(!d::Borrow(&view, request), "DX11 count mismatch");
  texture.desc.SampleDesc.Count = 4;
  texture.desc.SampleDesc.Quality = 1;
  Require(!d::Borrow(&view, request), "DX11 quality mismatch");
  texture.desc.SampleDesc.Quality = 0;
  texture.desc.MiscFlags = D3D11_RESOURCE_MISC_HW_PROTECTED;
  Require(!d::Borrow(&view, request), "protected content");
  texture.desc.MiscFlags = 0;
  Require(d::Borrow(&view, request).Get() == &texture, "correct interface pointer");
  Require(resource.refs == 1 && texture.refs == 1,
          "retain actual DX11 texture via DX10 view");
}

void Warm(d::Owner& owner, api::swapchain* chain, View& view) {
  c::Retired retired;
  owner.Chain(chain, true, retired);
  owner.AddView(view.Id(), view.Key(), view.desc, view.slice, true);
  owner.Bind(view.Id());
  auto cold = owner.Seal(chain, 1920, 1080);
  Require(!owner.Take(chain, cold) && cold.claimed, "warm demand");
}

c::Receipt Reserve(d::Owner& owner, View& view, bool reverse = true) {
  owner.events.Viewport(FULL);
  owner.Depth({TRUE, D3D10_DEPTH_WRITE_MASK_ALL, reverse ? D3D10_COMPARISON_GREATER_EQUAL : D3D10_COMPARISON_LESS});
  return owner.Clear(view.Id(), reverse ? 0.f : 1.f, 0, nullptr);
}

void Hold(d::Owner& owner, View& view, bool reverse = true) {
  const auto request = Reserve(owner, view, reverse);
  Require(request.resource == view.Key() && request.view == view.Id(), "same generation reservation");
  auto texture = d::Borrow(&view, request);
  Require(texture.Get() == &view.resource.texture && view.resource.refs == 1, "native DX11 interface");
  owner.events.Hold(request, texture);
  Require(!texture && view.resource.texture.refs == 2, "lease held by observer");
}

void CheckSource(UINT samples, bool reverse, bool typed = false) {
  View view;
  view.Samples(samples);
  if (typed) {
    view.desc.Format = view.resource.texture.desc.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    auto legacy = d::Describe(view.desc, view.slice, true);
    legacy.context10 = false;
    Require(!legacy.LiveD24() && !legacy.D24(), "no DX11 typed depth admission");
  } else if (reverse) {
    view.desc.BindFlags |= D3D10_BIND_SHADER_RESOURCE;
    view.resource.texture.desc.BindFlags |= D3D11_BIND_SHADER_RESOURCE;
  }
  d::Owner owner;
  owner.Initialize(nullptr, nullptr, 0xa100);
  auto* chain = reinterpret_cast<api::swapchain*>(&view);
  Warm(owner, chain, view);
  Hold(owner, view, reverse);
  Require(!Reserve(owner, view, reverse).resource, "one receipt per source frame");
  owner.Draw(3, 1);
  auto sample = owner.Seal(chain, 1920, 1080);
  const auto& s = sample.representative;
  Require(sample.Eligible() && s.context10 && s.samples == samples && s.srv == (!typed && reverse)
      && s.format == static_cast<UINT>(view.desc.Format), "single or multisample D24");
  {
    auto candidate = owner.Take(chain, sample);
    Require(candidate && candidate.texture.Get() == &view.resource.texture && candidate.reversed == reverse
        && candidate.generation == s.birth && !candidate.snapshot && sample.borrowed, "live same-frame selection");
    Require(!owner.Take(chain, sample), "consumed exactly once");
#if defined(NR_NEXUS_DEV_CONTROL)
    if (dx::cpu_enabled) {
      const auto& counts = owner.trace->chains.at(chain).current.counts;
      Require(counts.requested && counts.retained && counts.borrowed, "clear, seal and take are distinct telemetry");
    }
#endif
  }
  Require(view.resource.texture.refs == 1, "no extra lease");
  Hold(owner, view, reverse);
  owner.Draw(3, 1);
  owner.Clear(view.Id(), reverse ? 0.f : 1.f, 0, nullptr);
  {
    auto cleared = owner.Seal(chain, 1920, 1080);
    Require(!owner.Take(chain, cleared) && !cleared.plan.capture, "never predict a DX10 preclear");
  }
  Hold(owner, view);
  owner.Draw(3, 1);
  owner.Copy(view.Key());
  {
    auto copy = owner.Seal(chain, 1920, 1080);
    Require(!owner.Take(chain, copy), "copy rejects live depth");
  }
  Hold(owner, view);
  owner.AddView(45, view.Key(), view.desc, view.slice, true);
  owner.Bind(45);
  owner.Draw(3, 1);
  {
    auto alias = owner.Seal(chain, 1920, 1080);
    Require(!owner.Take(chain, alias), "different writing view");
  }
  owner.Bind(view.Id());
  Hold(owner, view);
  owner.Draw(3, 1);
  {
    auto late_copy = owner.Seal(chain, 1920, 1080);
    owner.Copy(view.Key());
    Require(!owner.Take(chain, late_copy), "post-seal mutation revokes the lease");
  }
  Hold(owner, view);
  owner.Draw(3, 1);
  owner.AddView(46, 2, view.desc, view.slice, true);
  owner.Bind(46);
  owner.Draw(6, 1);
  {
    auto ambiguous = owner.Seal(chain, 1920, 1080);
    Require(ambiguous.exact == 2 && !owner.Take(chain, ambiguous), "no ranking of multiple exact targets");
  }
  owner.Bind(view.Id());
  Hold(owner, view);
  owner.Draw(3, 1);
  {
    auto stale = owner.Seal(chain, 1920, 1080);
    owner.DestroyView(view.Id());
    owner.AddView(view.Id(), view.Key(), view.desc, view.slice, true);
    Require(!owner.Take(chain, stale), "reused view generation");
  }
  owner.Bind(view.Id());
  Hold(owner, view);
  owner.Draw(3, 1);
  {
    auto skipped = owner.Seal(chain, 1920, 1080);
    Require(skipped.Eligible() && !skipped.claimed, "skip request");
  }
  Require(!Reserve(owner, view).resource && view.resource.texture.refs == 1, "no demand, no reference");
  auto* peer = reinterpret_cast<api::swapchain*>(&owner);
  c::Retired retired;
  owner.Chain(peer, true, retired);
  owner.Draw(3, 1);
  auto shared = owner.Seal(chain, 1920, 1080);
  Require(shared.shared && !owner.Take(chain, shared) && !shared.claimed, "shared queue is ambiguous");
}

void CheckRetirement() {
  View view;
  auto* device = reinterpret_cast<api::device*>(&view);
  auto* queue = reinterpret_cast<api::command_queue*>(&view.resource);
  auto* next = reinterpret_cast<api::command_queue*>(&view.desc);
  auto* chain = reinterpret_cast<api::swapchain*>(&view.slice);
  auto& texture = view.resource.texture;
  d::Attach(device, queue, nullptr, 0);
  auto& owner = d::devices.at(device);
  Warm(owner, chain, view);
  Hold(owner, view);
  texture.check_lock = true;
  {
    c::Retired retired;
    d::Observe(device, nullptr, [&](d::Owner& live) { live.Chain(chain, false, retired); });
  }
  Require(texture.refs == 1 && texture.unlocked, "swapchain retirement releases unlocked");
  Warm(owner, chain, view);
  auto inflight = Reserve(owner, view);
  auto borrowed = d::Borrow(&view, inflight);
  c::Retired retired;
  owner.Chain(chain, true, retired);
  owner.events.Hold(inflight, borrowed);
  Require(borrowed && !Reserve(owner, view).resource, "resize revoked outstanding receipt");
  borrowed.Reset();
  Warm(owner, chain, view);
  Hold(owner, view);
  texture.unlocked = false;
  d::Attach(device, next, nullptr, 0);
  Require(texture.refs == 1 && texture.unlocked && d::recent == &d::devices.at(device)
      && d::recent->chains.empty(), "queue reuse retires the old observer unlocked");
  d::Detach(device, queue);
  Require(d::recent && d::recent->queue == next, "late old queue notification ignored");
  Warm(*d::recent, chain, view);
  Hold(*d::recent, view);
  texture.unlocked = false;
  d::Detach(device, next);
  Require(texture.refs == 1 && texture.unlocked && !d::recent && d::devices.empty(), "queue retired unlocked");
}

struct Stream {
  View view;
  api::device* device = reinterpret_cast<api::device*>(&view);
  api::command_queue* queue = reinterpret_cast<api::command_queue*>(&view.resource);
  api::command_list* list = reinterpret_cast<api::command_list*>(&view.resource.texture);
  api::swapchain* chain = reinterpret_cast<api::swapchain*>(&view.slice);
  uint64_t ticket = 0;

  explicit Stream(bool threaded = false) {
    d::Attach(device, queue, list, 0xa100, threaded);
    c::Retired retired;
    auto& owner = State();
    owner.Chain(chain, true, retired);
    owner.AddView(view.Id(), view.Key(), view.desc, view.slice, true);
  }
  ~Stream() { d::Detach(device, queue); }
  d::Owner& State() { return d::devices.at(device); }
  c::Sample Begin() { return d::Begin(device, queue, list, chain, 1920, 1080, ticket); }
  void End() { d::End(device, ticket); }
  void Draw() { Require(!d::Draw(list, 3, 1, 0, 0), "draw is never suppressed"); }
  void ReverseClear() {
    const auto request = State().Clear(view.Id(), 0.f, 0, nullptr);
    Require(request.resource == view.Key(), "renewed demand gets a fresh receipt");
    auto texture = d::Borrow(&view, request);
    State().events.Hold(request, texture);
    Require(!texture && view.resource.texture.refs == 2, "fresh reference belongs to the current frame");
  }
};

void CheckUnlockedDraw(api::command_list* list) {
  std::unique_lock lock(d::mutex);
  auto done = std::async(std::launch::async, [list] {
    return !d::Draw(list, 3, 1, 0, 0) && !d::Indexed(list, 3, 1, 0, 0, 0);
  });
  const bool skipped = done.wait_for(std::chrono::seconds(1)) == std::future_status::ready;
  lock.unlock();
  Require(done.get() && skipped, "idle draw callbacks do not wait for the registry mutex");
}

void CheckActivation() {
  Require(!d::recording.load(), "no active device");
  CheckUnlockedDraw(nullptr);
  Stream a;
  auto& owner = a.State();
  CheckUnlockedDraw(a.list);
  owner.Bind(a.view.Id());
  owner.Depth({TRUE, D3D10_DEPTH_WRITE_MASK_ALL, D3D10_COMPARISON_GREATER_EQUAL});
  owner.events.Viewport(FULL);
  a.Draw();
  auto cold = a.Begin();
  Require(!cold.draws && !owner.Take(a.chain, cold) && cold.claimed, "cold activation has no old draw evidence");
  a.End();
  Require(d::recording.load(), "claim survives end of Present");
  a.ReverseClear();
  a.Draw();
  {
    auto inherited = a.Begin();
    Require(inherited.activity.comparisons == 2 && inherited.write_draws == 1 && inherited.activity.ambiguous
        && !owner.Take(a.chain, inherited) && inherited.claimed, "keep depth binding and test, reject stale viewport");
    a.End();
  }
  owner.events.Viewport(FULL);
  a.ReverseClear();
  a.Draw();
  {
    auto fresh = a.Begin();
    auto candidate = owner.Take(a.chain, fresh);
    Require(candidate && candidate.reversed, "fresh viewport recovers without another bind or pipeline event");
    a.End();
  }
  owner.events.Viewport(FULL);
  a.ReverseClear();
  a.Draw();
  {
    auto pending = a.Begin();
    a.Draw();
    Require(pending.Eligible() && !owner.Take(a.chain, pending) && pending.claimed,
            "draw between Seal and Take revokes the sealed sample");
    a.End();
  }
  {
    auto skipped = a.Begin();
    a.End();
    Require(!owner.Take(a.chain, skipped) && !skipped.claimed && !d::recording.load(),
            "early exit disables capture and late claim");
  }
  Require(!owner.Clear(a.view.Id(), 0.f, 0, nullptr).resource && a.view.resource.texture.refs == 1,
          "idle clear does not retain a resource");
  a.Draw();
  auto old = a.Begin();
  const auto old_ticket = a.ticket;
  auto newer = a.Begin();
  d::End(a.device, old_ticket);
  Require(!owner.Take(a.chain, old) && !old.claimed && !owner.Take(a.chain, newer) && newer.claimed,
          "a stale guard cannot end the next interval at the same address");
  a.End();
  {
    Stream b;
    auto idle = b.Begin();
    b.End();
    Require(!b.State().Take(b.chain, idle) && d::recording.load(), "inactive queue leaves the first one armed");
    b.Draw();
    Require(!b.State().events.current.draws, "active peer does not enable unrelated draw accounting");
    auto warm = b.Begin();
    Require(!b.State().Take(b.chain, warm) && warm.claimed, "second device independently armed");
    b.End();
    (void)a.Begin();
    a.End();
    b.Draw();
    Require(d::recording.load() && b.State().events.current.draws == 1, "first queue cannot stop the second");
  }
  Require(!d::recording.load(), "destruction of last active queue closes draw gate");
  CheckUnlockedDraw(a.list);
}

void CheckCameraHandoff() {
  Stream stream(true);
  auto& owner = stream.State();
  // The mock device and list are opaque identities. Exercise the same
  // producer upload and Map callbacks without dispatching a device vtable.
  using Events = c::CameraEvents<[](api::device* device, api::command_list* list, auto visit) {
    d::Observe(device, list, [&](d::Owner& entry) { visit(entry.events); });
  }>;
  const api::resource buffer{77};
  constexpr float FX = 1080.f / 1920.f;
  std::array<float, 16> rows{FX, 0, 0, -FX, 0, 1, 0, 0, 0, 0, 0, .125f, 0, 0, 1, -.5f};
  const api::resource_desc desc(sizeof(rows), api::memory_heap::gpu_only, api::resource_usage::constant_buffer);
  const api::subresource_data initial{rows.data()};
  Events::Init(stream.device, desc, &initial, api::resource_usage::general, buffer);
  const auto upload = [&] {
    Require(!Events::Update(stream.device, rows.data(), buffer, 0, UINT64_MAX), "CB upload is never replaced");
  };
  upload();
  auto cold = stream.Begin();
  Require(!owner.Take(stream.chain, cold, true) && cold.claimed, "request the next camera with depth");
  stream.End();

  const api::buffer_range range{buffer, 0, UINT64_MAX};
  const auto render = [&](bool overwrite) {
    owner.Bind(stream.view.Id());
    Hold(owner, stream.view);
    owner.events.camera.Bind({{}, 1, 0, 1, api::descriptor_type::constant_buffer, &range});
    stream.Draw();
    owner.Bind(0);
    if (overwrite) {
      // Post-processing reuses the constant buffer without writing the held DSV.
      const std::array<float, 16> post{};
      Require(!Events::Update(stream.device, post.data(), buffer, 0, sizeof(post)), "post upload forwarded");
    }
  };
  const auto consume = [&](bool motion, bool overwrite = false) {
    std::thread(render, overwrite).join();
    auto sample = stream.Begin();
    auto depth = owner.Take(stream.chain, sample, motion);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (dx::cpu_enabled && overwrite) {
      const auto& frame = owner.trace->chains.at(stream.chain).current;
      dx::dev::Interval report;
      report.Add(frame);
      Require(report.camera_armed && report.camera_bound && report.camera_readable && report.camera_copied
                  && report.camera_bytes == sizeof(rows) && report.camera_selected && report.camera_saved
                  && report.camera_borrowed && frame.counts.camera.slot == 1 && !frame.counts.camera.offset,
              "DX10 telemetry identifies the selected overwritten VS range");
    }
#endif
    stream.End();
    Require(depth && depth.reversed && depth.texture.Get() == &stream.view.resource.texture,
            "worker-produced MSAA depth remains independent of camera availability");
    return depth.camera.world_to_clip;
  };

  const std::array<double, 16> none{};
  Require(consume(true) == none, "idle uploads do not seed an active camera");
  upload();
  Require(consume(true)[3] == -FX, "VS upload follows the retained worker interval");
  rows[3] = -FX * 1.5f;
  upload();
  Require(consume(true, true)[3] == rows[3], "worker camera survives a post-process overwrite before Present");
  Require(consume(true) == none, "the next depth interval sees only the post-process upload");
  rows[3] = -FX * 1.25f;
  upload();
  Events::Map(stream.device, buffer, 0, UINT64_MAX, api::map_access::write_discard, nullptr);
  Require(consume(true) == none, "write-only Map invalidates the preceding CPU camera");
  upload();
  Require(consume(true)[3] == rows[3], "a new upload restores camera motion");
  Require(consume(false) == none && !c::Observer::camera_users.load(), "depth-only demand retires camera reads");
  upload();
  Require(consume(true) == none && consume(true) == none, "resuming cannot resurrect an old camera");
}

void CheckImmediateHandoff() {
  View view;
  auto* chain = reinterpret_cast<api::swapchain*>(&view);
  auto* queue = reinterpret_cast<api::command_queue*>(&view.resource);
  auto* list = reinterpret_cast<api::command_list*>(&view.resource.texture);
  d::Owner owner;
  owner.Initialize(queue, list, 0xa100, true);
  Warm(owner, chain, view);
  const auto render = [&] {
    owner.Bind(view.Id());
    Hold(owner, view);
    owner.Draw(3, 1);
    owner.Bind(0);
  };
  const auto consume = [&] {
    auto sample = owner.Seal(chain, 1920, 1080);
    auto selected = owner.Take(chain, sample);
    Require(selected && selected.texture.Get() == &view.resource.texture && selected.reversed
                && selected.generation == sample.representative.birth && !selected.snapshot && sample.borrowed,
            "a closed D3D10 worker interval retains same-device depth");
  };
  // Keep the first thread alive so the OS cannot reuse its ID for the
  // second frame. Only the producer changes; Present remains on this thread.
  std::promise<void> done, release;
  auto released = release.get_future();
  std::thread first([&] {
    render();
    done.set_value();
    released.wait();
  });
  done.get_future().wait();
  consume();
  std::thread(render).join();
  consume();
  release.set_value();
  first.join();
  Require(view.resource.texture.refs == 1, "no worker lease leaked");

  enum class Trial { SINGLE, NO_QUEUE, NO_LIST, NO_RETURN, LATER_WRITE, OTHER_RETURN, SPLIT, MIXED,
                     OVERLAP_STATE, OVERLAP_DRAW, MISSING, REUSED_VIEW, TWO_TARGETS, RETIRED };
  for (const auto trial : {Trial::SINGLE, Trial::NO_QUEUE, Trial::NO_LIST, Trial::NO_RETURN, Trial::LATER_WRITE,
                           Trial::OTHER_RETURN, Trial::SPLIT, Trial::MIXED, Trial::OVERLAP_STATE, Trial::OVERLAP_DRAW,
                           Trial::MISSING, Trial::REUSED_VIEW, Trial::TWO_TARGETS, Trial::RETIRED}) {
    d::Owner test;
    test.Initialize(trial == Trial::NO_QUEUE ? nullptr : queue, trial == Trial::NO_LIST ? nullptr : list,
                    0xa100, trial != Trial::SINGLE);
    Warm(test, chain, view);
    std::thread producer([&] {
      if (!test.threaded) {
        Require(!Reserve(test, view).resource, "no foreign lease without threaded immediate queue");
      } else {
        Hold(test, view);
      }
      if (trial == Trial::SPLIT) return;
      test.Draw(6, 1);
      if (trial == Trial::NO_RETURN || trial == Trial::OTHER_RETURN) return;
      test.Viewport(FULL);
      if (trial == Trial::LATER_WRITE) test.Draw(6, 1);
      if (trial == Trial::MISSING || trial == Trial::TWO_TARGETS) {
        if (trial == Trial::TWO_TARGETS) test.AddView(102, 103, view.desc, view.slice, true);
        test.Bind(102);
        test.Draw(3, 1);
      }
    });
    producer.join();
    if (trial == Trial::SPLIT || trial == Trial::MIXED) test.Draw(3, 1);
    if (trial == Trial::SPLIT || trial == Trial::MIXED || trial == Trial::OTHER_RETURN) test.Bind(0);
    auto sample = test.Seal(chain, 1920, 1080);
    if (trial == Trial::OVERLAP_STATE) test.Bind(0);
    if (trial == Trial::OVERLAP_DRAW) test.Draw(3, 1);
    if (trial == Trial::REUSED_VIEW) {
      test.DestroyView(view.Id());
      test.AddView(view.Id(), view.Key(), view.desc, view.slice, true);
    }
    if (trial == Trial::RETIRED) {
      c::Retired old;
      test.Chain(chain, false, old);
      test.Chain(chain, true, old);
    }
    Require(!test.Take(chain, sample) && !sample.borrowed, "unsafe D3D10 worker handoff accepted");
  }
  Require(view.resource.texture.refs == 1, "rejected worker leases retired");
}

#if defined(NR_NEXUS_DEV_CONTROL)
void CheckThreadTrace() {
  d::Owner owner;
  owner.Initialize(nullptr, nullptr, 0xa100);
  auto* chain = reinterpret_cast<api::swapchain*>(&owner);
  c::Retired retired;
  owner.Chain(chain, true, retired);
  View view;
  owner.AddView(100, 1, view.desc, view.slice, true);
  auto smaller_desc = view.desc;
  smaller_desc.Width /= 2;
  owner.AddView(101, 2, smaller_desc, view.slice, true);
  const DWORD present = GetCurrentThreadId();
  DWORD worker = 0;
  const auto draw = [&](uint64_t id) {
    owner.Bind(id);
    owner.events.Viewport(FULL);
    owner.Clear(id, 1.f, 0, nullptr);
    owner.Draw(6, 1);
  };
  const auto frame = [&] {
    std::thread render([&] {
      worker = GetCurrentThreadId();
      draw(101);
      draw(100);
    });
    render.join();
    return owner.Seal(chain, 1920, 1080);
  };
  const auto current = [&]() -> const dx::dev::Frame& { return owner.trace->chains.at(chain).current; };
  (void)owner.Seal(chain, 1920, 1080);  // Pending claim, no prior writer thread.
  auto idle = frame();
  Require(worker != present && current().present_tid == present && !current().demand_tid
              && current().resource.clear.first == worker && !current().resource.clear.wrong
              && current().resource.draw.first == worker && !current().resource.draw.wrong,
          "a different callback thread without demand is not a mismatch");
  Require(!owner.Take(chain, idle) && idle.claimed, "cold demand armed for diagnostics");
  auto demanded = frame();
  dx::dev::Interval stats;
  stats.Add(current());
  Require(current().demand_tid == present && current().present_tid == present
              && current().resource.clear.first == worker && current().resource.draw.first == worker
              && stats.armed == 1 && stats.wrong_clear_frames == 1 && stats.wrong_draw_frames == 1
              && stats.wrong_clears == 1 && stats.wrong_draws == 1 && !stats.split_frames,
          "only the selected resource contributes to thread counters");
  Require(!owner.Take(chain, demanded) && demanded.claimed, "demand rearmed after rejection");
  draw(100);
  std::thread other([&] { owner.Draw(6, 1); });
  other.join();
  auto mixed = owner.Seal(chain, 1920, 1080);
  stats.Add(current());
  Require(current().resource.draw.calls == 2 && current().resource.draw.first == present
              && current().resource.draw.last != present && stats.mixed_draw_frames == 1
              && stats.wrong_clear_frames == 1 && stats.wrong_draw_frames == 2 && stats.wrong_draws == 2,
          "mixed writer threads distinguish wrong call and affected frame counts");
  Require(!owner.Take(chain, mixed) && mixed.claimed, "demand before retirement");
  owner.Chain(chain, false, retired);
  owner.Chain(chain, true, retired);
  (void)frame();
  Require(!current().demand_tid && !current().resource.clear.wrong && !current().resource.draw.wrong,
          "retirement clears stale thread demand");
}

void CheckDiagnostics() {
  {
    Stream idle;
    (void)idle.Begin();
    idle.End();
    idle.Draw();
    Require(!d::recording.load() && !idle.State().events.current.draws,
            "diagnostics cannot renew a scene request");
  }
  Require(!d::recording.load(), "diagnostic queue removed");
  namespace log = b::depth10::dev;
  d::Owner owner;
  owner.Initialize(nullptr, nullptr, 0xa100);
  auto* chain = reinterpret_cast<api::swapchain*>(&owner);
  c::Retired retired;
  owner.Chain(chain, true, retired);
  View view;
  view.Samples(1);
  view.desc.BindFlags |= D3D10_BIND_SHADER_RESOURCE;
  owner.AddView(100, 1, view.desc, view.slice, true);
  auto cold = owner.Seal(chain, 1920, 1080);
  Require(!owner.Take(chain, cold) && cold.claimed, "request a depth interval with diagnostics");
  owner.Bind(100);
  owner.events.Viewport(FULL);
  const auto seal = [&] {
    auto sample = owner.Seal(chain, 1920, 1080);
    Require(!owner.Take(chain, sample) && sample.claimed && !sample.texture, "diagnostics cannot supply a missing texture");
    return owner.trace->chains.at(chain).current;
  };
  owner.Clear(100, 1, 0, nullptr);
  owner.Draw(6, 1);
  owner.Draw(12, 2);
  const auto live = seal();
  Require(live.events.Eligible() && live.view.first_write == 1 && live.view.last_write == 2
      && live.view.last_func == D3D10_COMPARISON_LESS && live.view.dsv == 45
      && live.events.representative.format == 44, "resource and DSV formats and order");
  owner.events.Viewport({0, 0, 1920, 1080, 0, .98f});
  owner.Depth({TRUE, D3D10_DEPTH_WRITE_MASK_ALL, D3D10_COMPARISON_GREATER_EQUAL});
  owner.Clear(100, 0, 0, nullptr);
  owner.Draw(45, 1);
  owner.Clear(100, 0, 0, nullptr);
  const auto cut = seal();
  Require(cut.events.Cleared() && cut.events.cleared.reversed && cut.events.before.interval.full_xy == 1
      && cut.events.before.interval.last_view.area.max_depth == .98f, "cleared reverse segment");
  owner.events.Viewport(FULL);
  owner.Clear(100, 0, 0, nullptr);
  owner.Draw(3, 1);
  owner.Clear(100, 0, 0, nullptr);
  owner.Draw(5, 1);
  owner.Copy(1);
  owner.Copy(2);
  const auto replaced = seal();
  Require(replaced.counts.copies == 1 && replaced.view.copies == 1 && replaced.events.rewritten
      && replaced.events.activity.ambiguous,
          "rewrite and copy to the selected depth resource");
  owner.Depth({FALSE, D3D10_DEPTH_WRITE_MASK_ALL, D3D10_COMPARISON_LESS});
  owner.Draw(3, 1);
  owner.Depth({TRUE, D3D10_DEPTH_WRITE_MASK_ZERO, D3D10_COMPARISON_LESS});
  owner.Draw(3, 1);
  owner.Depth({TRUE, D3D10_DEPTH_WRITE_MASK_ALL, D3D10_COMPARISON_NEVER});
  owner.Draw(3, 1);
  owner.Draw(0, 0);
  const auto masked = seal();
  Require(masked.counts.off == 1 && masked.counts.masked == 1 && masked.counts.never == 1
      && !masked.events.write_draws && masked.events.indirect == 1, "depth disabled, masked, NEVER and DrawAuto");
  owner.DestroyView(100);
  owner.DestroyResource(1);
  view.Samples(4);
  view.desc.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
  view.desc.BindFlags = D3D10_BIND_DEPTH_STENCIL;
  owner.AddView(100, 1, view.desc, view.slice, true);
  owner.Bind(100);
  owner.events.Viewport(FULL);
  owner.Depth({TRUE, D3D10_DEPTH_WRITE_MASK_ALL, D3D10_COMPARISON_LESS});
  owner.Clear(100, 1, 0, nullptr);
  owner.Draw(6, 1);
  const auto multi = seal();
  Require(multi.events.representative.samples == 4 && !multi.events.representative.srv
      && multi.view.dimension == D3D10_DSV_DIMENSION_TEXTURE2DMS && multi.events.Eligible()
      && multi.events.representative.birth != live.events.representative.birth, "typed MSAA and generation reuse");

  log::Chain flow;
  log::Interval summary;
  b::Session page;
  page.route.generation = 1;
  page.route.source_window = 7;
  page.source_sequence = 101;
  b::Dx10Source::Diagnostics stats;
  stats.route = b::Dx10Source::Route::EVENT_QUERY;
  stats.presents = 8;
  flow.Begin(live);
  flow.Associate(page, stats, false);
  Require(!flow.Finish(summary, flow.since), "collection interval");
  flow.Begin(cut);
  page.source_sequence = 106;
  stats.presents = 9;
  stats.frames_late = 1;
  flow.Associate(page, stats, true);
  Require(flow.Finish(summary, flow.since + 1000) && summary.delivered.sequence == 101
      && summary.finished == 2 && summary.posted_live == 1 && !summary.posted_clear
      && summary.delayed == 1 && !summary.unmatched, "prior submitted color cannot use current depth events");
  Require(!flow.Finish(summary, flow.since + 2000), "duplicate finish callback");
  page.route.generation = 2;
  flow.Begin(cut);
  stats.presents = 10;
  flow.Associate(page, stats, true);
  Require(flow.Finish(summary, flow.since + 1000) && summary.unmatched == 1 && !summary.delivered.birth,
          "old generation ignored");
  flow.Begin(cut);
  stats.route = b::Dx10Source::Route::CONTEXT;
  stats.presents = 11;
  stats.frames_late = 0;
  flow.Associate(page, stats, true);
  Require(flow.Finish(summary, flow.since + 1000) && summary.same_post == 1 && summary.posted_clear == 1,
          "same-frame submission");
  flow.Begin(live);
  stats.route = b::Dx10Source::Route::EVENT_QUERY;
  stats.presents = 19;
  stats.frames_late = 8;
  flow.Associate(page, stats, true);
  Require(flow.Finish(summary, flow.since + 1000) && summary.unmatched == 1 && !summary.delivered.birth,
          "expired serial cannot alias a new capture at the same ring index");
}
#endif
}  // namespace

int main() {
  Require(!dx::enabled && !dx::source_enabled, "no default hooks");
  CheckDescription();
  dx::source_enabled = true;
  for (UINT count : {1u, 2u, 4u, 8u}) {
    CheckSource(count, false);
    CheckSource(count, true);
    CheckSource(count, false, true);
    CheckSource(count, true, true);
  }
  CheckRetirement();
  CheckActivation();
  CheckCameraHandoff();
  CheckImmediateHandoff();
  dx::source_enabled = false;
#if defined(NR_NEXUS_DEV_CONTROL)
  dx::cpu_enabled = true;
  dx::source_enabled = true;
  CheckDiagnostics();
  CheckThreadTrace();
  CheckCameraHandoff();
  CheckImmediateHandoff();
  CheckSource(4, true);
  CheckRetirement();
  dx::source_enabled = dx::cpu_enabled = false;
#endif
  nr::test::cross_api::Receipt("depth-observer-dx10");
}
