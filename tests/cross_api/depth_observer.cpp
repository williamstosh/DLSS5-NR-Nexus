/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include "../../bridge/depth_source_dx11.hpp"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include "parity_receipt.hpp"

namespace {
using namespace renodx::addons::dlss5::bridge::depth11;

void Check(bool passed, const char* what) {
  if (passed) return;
  std::fprintf(stderr, "FAIL depth11 %s\n", what);
  std::exit(1);
}

// CPU-only COM objects. No runtime device, native GPU or shader is created.
template <typename Interface>
struct Child : Interface {
  ULONG references = 1;
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
    *out = nullptr;
    if (iid != __uuidof(Interface) && iid != __uuidof(IUnknown)) return E_NOINTERFACE;
    *out = static_cast<Interface*>(this);
    AddRef();
    return S_OK;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++references; }
  ULONG STDMETHODCALLTYPE Release() override { return --references; }
  void STDMETHODCALLTYPE GetDevice(ID3D11Device**) override {}
  HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
};

struct Texture final : Child<ID3D11Texture2D> {
  bool verify_unlock = false, released_unlocked = false;
  ULONG STDMETHODCALLTYPE Release() override {
    if (verify_unlock && references == 2) {
      // A different thread can safely try the mutex even on a regression
      // that releases the COM object while owning the observer lock.
      std::thread witness([&] {
        released_unlocked = internal::mutex.try_lock();
        if (released_unlocked) internal::mutex.unlock();
      });
      witness.join();
    }
    return Child<ID3D11Texture2D>::Release();
  }
  D3D11_TEXTURE2D_DESC desc{1920, 1080, 1, 1, DXGI_FORMAT_R24G8_TYPELESS, {1, 0},
                            D3D11_USAGE_DEFAULT, D3D11_BIND_DEPTH_STENCIL, 0, 0};
  void STDMETHODCALLTYPE GetDesc(D3D11_TEXTURE2D_DESC* out) override { *out = desc; }
  void STDMETHODCALLTYPE GetType(D3D11_RESOURCE_DIMENSION* out) override { *out = D3D11_RESOURCE_DIMENSION_TEXTURE2D; }
  void STDMETHODCALLTYPE SetEvictionPriority(UINT) override {}
  UINT STDMETHODCALLTYPE GetEvictionPriority() override { return 0; }
};

struct View final : Child<ID3D11DepthStencilView> {
  Texture texture;
  void STDMETHODCALLTYPE GetResource(ID3D11Resource** out) override {
    *out = &texture;
    texture.AddRef();
  }
  void STDMETHODCALLTYPE GetDesc(D3D11_DEPTH_STENCIL_VIEW_DESC* out) override {
    out->Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    out->ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
  }
};

struct Chain final : api::swapchain {
  explicit Chain(api::device* device) : parent(device) {}
  api::device* parent;
  uint64_t get_native() const override { return 0; }
  void get_private_data(const uint8_t*, uint64_t* value) const override { *value = 0; }
  void set_private_data(const uint8_t*, uint64_t) override {}
  api::device* get_device() override { return parent; }
  void* get_hwnd() const override { return nullptr; }
  api::resource get_back_buffer(uint32_t) override { return {}; }
  uint32_t get_back_buffer_count() const override { return 1; }
  uint32_t get_current_back_buffer_index() const override { return 0; }
  bool check_color_space_support(api::color_space) const override { return false; }
  api::color_space get_color_space() const override { return {}; }
};

void CheckRetirement() {
  View view;
  auto* key = reinterpret_cast<api::device*>(&view);
  Chain source(key), peer(key);
  constexpr Surface full{.width = 1920, .height = 1080, .format = 44, .samples = 1, .simple = true, .copy = true};
  const auto resource = reinterpret_cast<uintptr_t>(static_cast<ID3D11Resource*>(&view.texture));
  const auto dsv = reinterpret_cast<uintptr_t>(static_cast<ID3D11DepthStencilView*>(&view));
  // Exercise the actual retirement callback without registering a host.
  enabled = true;
  auto& observer = internal::devices[key];
  observer.InitView(resource, dsv, full, false);
  observer.Bind(dsv);
  const auto seal = [&] { return observer.Seal(1920, 1080, &source); };
  const auto arm = [&] {
    auto sample = seal();
    Check(!observer.Take(&source, sample) && sample.claimed, "cold chain renews demand");
  };
  const auto reserve = [&] {
    observer.Viewport({0, 0, 1920, 1080});
    Receipt ticket;
    observer.Clear(dsv, 1, 0, nullptr, nullptr, &ticket);
    return ticket;
  };
  const auto hold = [&] {
    const auto ticket = reserve();
    auto texture = internal::Retain(&view, ticket);
    observer.Hold(ticket, texture);
    Check(!texture && view.texture.references == 2, "source has an outstanding texture before Present");
  };
  const auto draw = [&] { internal::Draw(observer.immediate, 3, 1, 0, 0); };
  draw();
  Check(!observer.current.draws, "no DSV draw evidence before any scene demand");
  arm();
  observer.Record(true);
  draw();
  Check(observer.current.draws == 1, "armed source observes real draw events");
  {
    auto pending = seal();
    PresentScope scope{&pending};
    draw();
    Check(observer.current.draws == 1, "intervening draw before a claim is still visible");
  }
  Check(!observer.Recording() && !Observer::depth_users.load(), "an unclaimed Present closes the draw interval");
  (void)seal();
  draw();
  Check(!observer.current.draws, "stop collecting while inactive");
  arm();
  observer.Record(true);
  hold();
#if defined(NR_NEXUS_DEV_CONTROL)
  internal::active = std::make_shared<internal::Probe>(observer.immediate, &source);
  std::weak_ptr<internal::Probe> probe(internal::active);
#endif
  Retire(&peer);
  Check(view.texture.references == 2, "peer retirement does not unpin this chain");
#if defined(NR_NEXUS_DEV_CONTROL)
  Check(!probe.expired(), "peer retirement preserves active probe");
#endif
  view.texture.verify_unlock = true;
  Retire(&source);
  view.texture.verify_unlock = false;
  Check(view.texture.references == 1 && view.texture.released_unlocked && !reserve().resource,
        "no Present required to revoke interest and release outside the observer mutex");
#if defined(NR_NEXUS_DEV_CONTROL)
  Check(probe.expired(), "source retirement expires its active probe");
#endif
  Retire(&source);
  arm();
  const auto inflight = reserve();
  auto texture = internal::Retain(&view, inflight);
  Retire(&source);
  observer.Hold(inflight, texture);
  Check(texture.Get() == &view.texture, "retirement between GetResource and Hold revokes the reservation");
  texture.Reset();
  arm();
  hold();
  observer.Draw(3, 1);
  {
    auto stale = seal();
    Retire(&source);
    Check(!observer.Take(&source, stale) && !stale.claimed && !reserve().resource,
          "a sealed pre-resize ticket cannot renew demand at the same address");
  }
  arm();
  hold();
  observer.Draw(9, 1);
  auto fresh = seal();
  Check(static_cast<bool>(observer.Take(&source, fresh)),
        "same device and DSV remain usable by the rebuilt chain");
  Check(view.texture.references == 1, "rebuilt chain has no leaked lease");
  Retire(&source);
  internal::recent = nullptr;
  internal::devices.erase(key);
  enabled = false;
}

enum class Change {
  BASE, REVERSE, FULL_RANGE, SAME_CLEAR, LIVE, NO_DEMAND, NO_EPOCH, BAD_CHAIN, NO_OPEN, PARTIAL_OPEN, PARTIAL_CLOSE,
  BAD_CLOSE, MIXED_RANGE, PARTITION, PARTITION_REVERSE, PARTITION_OVERLAP, PARTITION_GAP,
  PARTITION_THIRD, PARTITION_FULL, PARTITION_CONFLICT, SHORT_THEN_FULL, BAD_MIN, FLAT, BAD_MAX, MIXED_XY, OTHER_VIEW, REPLACED_VIEW,
  STALE_VIEWPORT, OTHER_THREAD, SWAP_STATE, DISCARD, OTHER_TARGET, REWRITE, TWO_FULL, DISCARD_AFTER, LATE_RECT,
  SHARED, POST_SEAL, NEW_ROUTE, CALLBACK_FAIL, SAME_IMAGE, BAD_IMAGE, RETIRE, REUSE, END
};

struct CaptureMock {
  Texture image;
  View view;
  unsigned int copies = 0, reused = 0;
  Change change = Change::BASE;
  inline static CaptureMock* active = nullptr;

  static Microsoft::WRL::ComPtr<ID3D11Texture2D> Copy(api::command_list* list, ID3D11Texture2D* depth,
                                                       ID3D11Texture2D* reusable) noexcept {
    auto& self = *active;
    Check(list == reinterpret_cast<api::command_list*>(&self) && depth == &self.view.texture,
          "snapshot receives the original immediate context and the current DSV texture");
    ++self.copies;
    if (reusable) {
      Check(reusable == &self.image && self.change == Change::REUSE, "reuse only the same private image");
      ++self.reused;
    }
    if (self.change == Change::CALLBACK_FAIL) return {};
    if (self.change == Change::SAME_IMAGE) return depth;
    return &self.image;
  }
};

void CheckSnapshot(bool diagnostics, Change change) {
  CaptureMock mock;
  CaptureMock::active = &mock;
  mock.change = change;
  mock.image.desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  if (change == Change::BAD_IMAGE) mock.image.desc.Width = 960;
  Observer observer;
#if defined(NR_NEXUS_DEV_CONTROL)
  observer.diagnostics = diagnostics;
#else
  Check(!diagnostics, "snapshots must work in production without DEV evidence");
#endif
  observer.immediate = reinterpret_cast<api::command_list*>(&mock);
  Chain chain(nullptr), peer(nullptr);
  constexpr Surface full{.width = 1920, .height = 1080, .format = 44, .samples = 1, .simple = true, .copy = true};
  constexpr api::viewport screen{0, 0, 1920, 1080};
  const auto dsv = reinterpret_cast<uintptr_t>(static_cast<ID3D11DepthStencilView*>(&mock.view));
  const auto resource = reinterpret_cast<uintptr_t>(static_cast<ID3D11Resource*>(&mock.view.texture));
  observer.InitView(resource, dsv, full, false);
  observer.InitView(resource, dsv + 1, full, false);
  observer.Bind(dsv);
  const auto clear = [&](float value, uint32_t rects = 0) {
    Receipt request;
    PendingCopy copy;
    observer.Clear(dsv, value, rects, nullptr, nullptr, &request, &copy);
    if (copy.capture) {
      auto image = copy.Run(observer.immediate);
      if (change == Change::RETIRE) (void)observer.Retire(&chain);
      observer.Copied(copy, image);
    }
    if (request.resource) {
      auto texture = internal::Retain(&mock.view, request);
      observer.Hold(request, texture);
    }
  };
  auto seal = [&] { return observer.Seal(1920, 1080, &chain); };
  const bool partition = change == Change::PARTITION || change == Change::PARTITION_REVERSE;
  const bool reverse = change == Change::REVERSE || change == Change::PARTITION_REVERSE;
  const float clear_value = reverse ? 0.f : 1.f;
  const api::viewport vp{0, 0, 1920, 1080, reverse ? 0.1f : 0.f,
                         change == Change::FULL_RANGE || change == Change::PARTITION_REVERSE ? 1.f : 0.98f};
  observer.DepthTest({TRUE, D3D11_DEPTH_WRITE_MASK_ALL,
                      reverse ? D3D11_COMPARISON_GREATER_EQUAL : D3D11_COMPARISON_LESS});
  const uint64_t epoch = change == Change::NO_EPOCH ? 0 : 77;
  const auto whole = [&] {
    observer.Viewport(vp);
    clear(clear_value);
    clear(clear_value);
    observer.Draw(30, 1);
    observer.Draw(3, 1);
    clear(clear_value);
  };
  whole();
  auto cold = seal();
  Check(cold.Cleared() && !cold.Eligible() && !mock.copies, "learn a single cleared interval before capturing");
  if (change != Change::NO_DEMAND) {
    Check(!observer.Take(&chain, cold, CaptureMock::Copy, epoch, reverse), "learning cannot publish a snapshot");
  }
  if (change == Change::REPLACED_VIEW) {
    observer.DestroyView(dsv);
    observer.InitView(resource, dsv, full, false);
    observer.Bind(dsv);
  }
  auto draw_vp = change == Change::LIVE ? screen : vp;
  if (change == Change::BAD_MIN) draw_vp.min_depth = -0.01f;
  if (change == Change::FLAT) draw_vp.min_depth = draw_vp.max_depth;
  if (change == Change::BAD_MAX) draw_vp.max_depth = 1.01f;
  if (change != Change::STALE_VIEWPORT) observer.Viewport(draw_vp);
  if (change != Change::NO_OPEN) clear(clear_value, change == Change::PARTIAL_OPEN ? 1 : 0);
  const api::resource vs{77};
  constexpr float FX = 1080.f / 1920.f;
  std::array<float, 16> rows{FX, 0, 0, -FX, 0, 1, 0, 0, 0, 0, 0, .125f, 0, 0, 1, -.5f};
  if (reverse) {
    const api::resource_desc desc(sizeof(rows), api::memory_heap::gpu_only, api::resource_usage::constant_buffer);
    const api::subresource_data data{rows.data()};
    const api::buffer_range range{vs, 0, UINT64_MAX};
    observer.camera.Init(vs, desc, &data);
    observer.camera.Bind({{}, 1, 0, 1, api::descriptor_type::constant_buffer, &range});
  }
  if (change == Change::OTHER_VIEW) observer.Bind(dsv + 1);
  observer.Draw(30, 1);
  if (change == Change::MIXED_RANGE) observer.Viewport({0, 0, 1920, 1080, 0, 0.9f});
  if (change >= Change::PARTITION && change <= Change::PARTITION_CONFLICT) {
    const float split = change == Change::PARTITION_GAP ? 0.99f : change == Change::PARTITION_OVERLAP ? 0.97f : vp.max_depth;
    observer.Viewport({0, 0, 1920, 1080, reverse ? 0.f : split, reverse ? vp.min_depth : 1.f});
    observer.Draw(3, 1);
    observer.Viewport(vp);
    if (change == Change::PARTITION_FULL) observer.Viewport(screen);
    if (change == Change::PARTITION_THIRD) observer.Viewport({0, 0, 1920, 1080, 0.9f, 1.f});
    if (change == Change::PARTITION_CONFLICT) observer.DepthTest({TRUE, D3D11_DEPTH_WRITE_MASK_ALL, D3D11_COMPARISON_GREATER});
  }
  if (change == Change::SHORT_THEN_FULL) observer.Viewport(screen);
  if (change == Change::MIXED_XY) observer.Viewport({0, 0, 960, 540});
  observer.Draw(3, 1);
  if (change == Change::SWAP_STATE) observer.StateChanged();
  if (change == Change::DISCARD) observer.Overwrite(resource);
  if (change == Change::OTHER_TARGET) {
    observer.InitView(resource + 1, dsv + 2, full, false);
    observer.Bind(dsv + 2);
    observer.Draw(3, 1);
  }
  if (change == Change::OTHER_THREAD) {
    std::thread worker([&] { clear(clear_value); });
    worker.join();
  } else if (change != Change::LIVE) {
    clear(change == Change::BAD_CLOSE ? 0.f : clear_value, change == Change::PARTIAL_CLOSE ? 1 : 0);
  }
  if (reverse) {
    rows[3] = -2 * FX;
    observer.camera.Update(vs, 0, UINT64_MAX, rows.data());
  }
  if (change == Change::REWRITE || change == Change::TWO_FULL) {
    observer.Viewport(screen);
    observer.Draw(9, 1);
    if (change == Change::TWO_FULL) clear(clear_value);
  }
  if (change == Change::DISCARD_AFTER) {
    observer.Overwrite(resource);
    clear(clear_value);
  }
  if (change == Change::SAME_CLEAR || change == Change::LATE_RECT) {
    clear(clear_value, change == Change::LATE_RECT ? 1 : 0);
  }
  auto sample = seal();
  if (change == Change::CALLBACK_FAIL || change == Change::SAME_IMAGE || change == Change::BAD_IMAGE) {
    Retry delay;
    Check(sample.plan.failed && !delay.Ready(epoch, sample.plan, 100)
              && !delay.Ready(epoch, {}, 2099) && delay.Ready(epoch, {}, 2100),
          "allocation failure suppresses further pre-clear work until retry");
    delay.Failed(epoch, 2500);
    Check(!delay.Ready(epoch, {}, 2501) && delay.Ready(epoch + 1, sample.plan, 2501),
          "export failure only pauses the affected session");
  }
  if (change == Change::SHARED) sample.shared = true;
  if (change == Change::POST_SEAL) observer.Overwrite(resource);
  const bool success = change == Change::BASE || reverse || partition || change == Change::FULL_RANGE
      || change == Change::SAME_CLEAR || change == Change::REUSE || change == Change::BAD_CLOSE;
  const bool attempted = success || (change >= Change::REWRITE && change < Change::REUSE) || change == Change::BAD_CHAIN;
  {
    auto candidate = observer.Take(change == Change::BAD_CHAIN ? &peer : &chain, sample, CaptureMock::Copy,
                                   change == Change::NEW_ROUTE ? epoch + 1 : epoch, reverse);
    if (mock.copies != static_cast<unsigned int>(attempted)
        || static_cast<bool>(candidate) != (success || change == Change::LIVE)) {
      std::fprintf(stderr, "unexpected snapshot scenario=%d attempts=%u eligible=%d cleared=%d\n",
                   static_cast<int>(change), mock.copies, sample.Eligible(), sample.Cleared());
      Check(false, "snapshot action and result match the current interval only");
    }
    if (success) {
      Check(candidate.snapshot && candidate.texture.Get() == &mock.image && candidate.reversed == reverse
          && candidate.min_depth == (partition ? 0.f : vp.min_depth) && candidate.max_depth == (partition ? 1.f : vp.max_depth)
          && candidate.generation == cold.representative.birth, "snapshot carries the observed depth mapping");
      if (reverse) {
        Check(candidate.camera.world_to_clip[3] == (partition ? 0.0 : -FX),
              "pre-clear camera survives a later upload and never merges incompatible depth ranges");
      }
    }
    if (change == Change::LIVE) {
      Check(!candidate.snapshot && candidate.texture.Get() == &mock.view.texture
          && candidate.min_depth == 0 && candidate.max_depth == 1, "live Present performs no speculative copy");
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    if (success) {
      Window stats;
      stats.Add(sample, 2, true);
      Check(stats.preclear_strict == 1 && stats.preclear_attempts == 1 && stats.preclear_taken == 1
          && stats.preclear_copies == 1 && stats.preclear_armed == 1, "CPU attempt, copy and handoff counted separately");
    }
#endif
  }
  if (change == Change::REUSE) {
    whole();
    {
      auto next = seal();
      Check(observer.Take(&chain, next, CaptureMock::Copy, epoch).snapshot && mock.copies == 2 && mock.reused == 1,
            "one copy per frame into the same private image");
    }
    whole();
    (void)seal();
    Check(mock.image.references == 1, "without demand renewal the cached private image is retired");
    whole();
    Check(mock.copies == 3 && !seal().plan.attempted, "no speculative work after cancellation");
  }
  (void)observer.Retire(&chain);
  sample = {};
  Check(mock.image.references == 1 && mock.view.texture.references == 1, "retire both source and private snapshot");
  CaptureMock::active = nullptr;
}
void CheckLocalPrefix(bool diagnostics) {
  Observer observer;
#if defined(NR_NEXUS_DEV_CONTROL)
  observer.diagnostics = diagnostics;
#else
  Check(!diagnostics, "prefix admission has no DEV dependency");
#endif
  View view;
  const auto resource = reinterpret_cast<uintptr_t>(static_cast<ID3D11Resource*>(&view.texture));
  const auto dsv = reinterpret_cast<uintptr_t>(static_cast<ID3D11DepthStencilView*>(&view));
  const auto alias = dsv + 1;
  auto* chain = reinterpret_cast<api::swapchain*>(&view);
  constexpr Surface full{.width = 1920, .height = 1080, .format = 44, .samples = 1, .simple = true, .copy = true};
  constexpr api::viewport screen{0, 0, 1920, 1080}, local{0, 0, 256, 240};
  observer.InitView(resource, dsv, full, false);
  observer.InitView(resource, alias, full, false);
  observer.Bind(dsv);
  const auto seal = [&] { return observer.Seal(1920, 1080, chain); };
  const auto write = [&](api::viewport vp) {
    observer.Viewport(vp);
    observer.Draw(3, 1);
  };
  const auto tail = [&] {
    observer.Clear(dsv, 1, 0);
    write(screen);
    return seal();
  };
  auto cold = seal();
  Check(!observer.Take(chain, cold), "request after a cold frame");
  for (int i = 0; i < 3; ++i) write(local);
  Receipt receipt;
  observer.Clear(dsv, 1, 0, nullptr, nullptr, &receipt);
  auto texture = internal::Retain(&view, receipt);
  observer.Hold(receipt, texture);
  for (int i = 0; i < 911; ++i) write(screen);
  auto live = seal();
  Check(live.Eligible() && live.activity.reset_local && live.activity.writes == 914
      && live.activity.segment_writes == 911 && observer.Take(chain, live),
      "3 sub-rectangle writes, complete reset and 911 strict full-frame writes");
  Check(view.texture.references == 1, "admitted local prefix does not extend texture lifetime");
#if defined(NR_NEXUS_DEV_CONTROL)
  Window stats;
  stats.Add(live, 1, true);
  Check(stats.prior == 1 && stats.local_reset == 1 && !stats.rejected_prefix && stats.borrowed == 1,
        "window distinguishes the admitted local prefix from an ambiguous rewrite");
#endif
  write({32, 8, 512, 256});
  write({0, 0, 1920, 100});
  Check(tail().Eligible(), "distinct in-bounds proper subsets on one view");
  const auto unconditional = [&](api::viewport vp) {
    observer.DepthTest({TRUE, D3D11_DEPTH_WRITE_MASK_ALL, D3D11_COMPARISON_ALWAYS});
    write(vp);
    observer.DepthTest({TRUE, D3D11_DEPTH_WRITE_MASK_ALL, D3D11_COMPARISON_LESS});
  };
  unconditional(local);
  write(local);
  unconditional({0, 0, 256, 256});
  write(local);
  Check(tail().Eligible(), "discarded local writes may initialize their own depth before the whole-surface clear");
  unconditional(screen);
  write(local);
  Check(!tail().Eligible(), "full unconditional writes cannot be erased from the prefix evidence");
  unconditional(local);
  write(screen);
  Check(!seal().Eligible(), "unconditional subrect without a subsequent whole-surface clear");
  unconditional(local);
  write(local);
  observer.Clear(dsv, 1, 1);
  write(screen);
  Check(!seal().Eligible(), "partial clear does not retire local initialization");
  unconditional(local);
  observer.Overwrite(resource);
  write(local);
  Check(!tail().Eligible(), "local initialization does not hide a discarded or overwritten DSV");
  observer.DepthTest({TRUE, D3D11_DEPTH_WRITE_MASK_ALL, D3D11_COMPARISON_NOT_EQUAL});
  write(local);
  observer.DepthTest({TRUE, D3D11_DEPTH_WRITE_MASK_ALL, D3D11_COMPARISON_LESS});
  write(local);
  Check(!tail().Eligible(), "other unclassified comparisons remain ambiguous even on a subrect");
  observer.Clear(dsv, 1, 0);
  unconditional(screen);
  write(screen);
  Check(!seal().Eligible(), "an unconditional draw in the final full interval is not a valid depth direction");
  write(screen);
  write(local);
  Check(!tail().Eligible(), "any earlier full pass is disqualifying");
  write(screen);
  observer.Clear(dsv, 1, 0);
  write(local);
  Check(!tail().Eligible(), "an extra reset cannot hide a full pass");
  write({0, 0, 1920, 1080, 0, 0.98f});
  Check(!tail().Eligible(), "full XY with short Z range is not local");
  write({-1, 0, 100, 100});
  Check(!tail().Eligible(), "negative origin");
  write({1800, 0, 121, 100});
  Check(!tail().Eligible(), "overhang outside the texture");
  observer.Viewport(local, 0, 2);
  observer.Draw(3, 1);
  Check(!tail().Eligible(), "multiple viewports");
  observer.Viewport(local);
  seal();
  observer.Draw(3, 1);
  Check(!tail().Eligible(), "inherited local viewport");
  write(local);
  observer.Clear(dsv, 1, 1);
  write(screen);
  Check(!seal().Eligible(), "partial reset is not an overwrite");
  write(local);
  observer.Clear(alias, 1, 0);
  write(screen);
  Check(!seal().Eligible(), "reset through alias DSV");
  write(local);
  observer.Clear(dsv, 1, 0);
  observer.Bind(alias);
  write(screen);
  Check(!seal().Eligible(), "full pass through alias DSV");
  observer.Bind(dsv);
  write(local);
  observer.DestroyView(dsv);
  observer.InitView(resource, dsv, full, false);
  observer.Bind(dsv);
  Check(!tail().Eligible(), "same address after view retirement");
  write(local);
  observer.Overwrite(resource);
  Check(!tail().Eligible(), "unknown copied content in the preceding interval");
  write(local);
  observer.Clear(dsv, 0, 0);
  write(screen);
  Check(!seal().Eligible(), "a qualifying prefix cannot excuse a mismatched final direction");
  write(local);
  observer.Clear(dsv, 1, 0);
  write(local);
  Check(!seal().Eligible(), "strict full-frame tail remains mandatory");
}

void CheckSource(bool diagnostics) {
  Observer observer;
#if defined(NR_NEXUS_DEV_CONTROL)
  observer.diagnostics = diagnostics;
#else
  Check(!diagnostics, "normal build has no diagnostic dependency");
#endif
  View view;
  constexpr Surface full{.width = 1920, .height = 1080, .format = 44, .samples = 1, .simple = true, .copy = true};
  constexpr api::viewport screen{0, 0, 1920, 1080};
  const auto resource = reinterpret_cast<uintptr_t>(static_cast<ID3D11Resource*>(&view.texture));
  const auto dsv = reinterpret_cast<uintptr_t>(static_cast<ID3D11DepthStencilView*>(&view));
  // These opaque identities are never dereferenced.
  auto* chain = reinterpret_cast<api::swapchain*>(&view);
  auto* peer = reinterpret_cast<api::swapchain*>(&observer);
  observer.InitView(resource, dsv, full, false);
  observer.Bind(dsv);
  const auto seal = [&] { return observer.Seal(1920, 1080, chain); };
  const auto open = [&](bool expected, bool reverse = false) {
    observer.Viewport(screen);
    observer.DepthTest({TRUE, D3D11_DEPTH_WRITE_MASK_ALL,
                        reverse ? D3D11_COMPARISON_GREATER_EQUAL : D3D11_COMPARISON_LESS});
    Receipt receipt;
    observer.Clear(dsv, reverse ? 0.0f : 1.0f, 0, nullptr, nullptr, &receipt);
    Check((receipt.resource != 0) == expected, "demand must be renewed for the next Present");
    if (expected) {
      auto texture = internal::Retain(&view, receipt);
      Check(texture.Get() == &view.texture && view.texture.references == 2, "verified DSV borrowed without SRV");
      observer.Hold(receipt, texture);
      Check(!texture, "ownership transferred exactly once to the active frame");
      Receipt duplicate;
      observer.Clear(dsv, reverse ? 0.0f : 1.0f, 0, nullptr, nullptr, &duplicate);
      Check(!duplicate.resource, "recursive or duplicate request is not re-acquired");
    }
    observer.Draw(300, 1);
    return receipt;
  };
  open(false);
  auto cold = seal();
  Check(cold.Eligible() && !observer.Take(chain, cold), "first source request warms up without raw-handle recovery");
  const auto proof = open(true);
  {
    auto sample = seal();
    Check(sample.Eligible() && !observer.Take(peer, sample), "unrelated chain cannot use this receipt");
    auto duplicate = sample;
    auto candidate = observer.Take(chain, sample);
    Check(candidate.texture.Get() == &view.texture && candidate.generation == proof.generation && !candidate.reversed
        && !sample.texture && !observer.Take(chain, sample) && !observer.Take(chain, duplicate),
        "one normal candidate per source frame, including copied receipts");
    duplicate.texture.Reset();
#if defined(NR_NEXUS_DEV_CONTROL)
    Window stats;
    stats.Add(sample, 1, true);
    Check(view.texture.references == 2 && stats.eligible == 1 && stats.requests == 1 && stats.borrowed == 1,
          "diagnostic window records a borrow without retaining the texture");
#endif
  }
  Check(view.texture.references == 1, "Present releases its texture");
  open(true, true);
  {
    auto sample = seal();
    auto candidate = observer.Take(chain, sample);
    Check(candidate && candidate.reversed && candidate.generation == proof.generation, "reverse depth with clear zero");
  }
  open(true);
  {
    auto sample = seal();
    observer.DestroyView(dsv);
    observer.InitView(resource, dsv, full, false);
    observer.Bind(dsv);
    Check(!observer.Take(chain, sample), "view re-created at the same address after seal");
  }
  open(true);
  {
    auto sample = seal();
    observer.Overwrite(resource);
    Check(!observer.Take(chain, sample), "post-seal copy invalidates the lease");
  }
  open(true);
  {
    observer.Overwrite(resource, true);
    auto sample = seal();
    Check(!sample.Eligible() && !observer.Take(chain, sample), "discarded contents are not current depth");
#if defined(NR_NEXUS_DEV_CONTROL)
    Check(sample.discards == 1 && !sample.context_swaps, "only tracked discards count as depth discards");
#endif
  }
  open(true);
  {
    observer.Overwrite(resource + 1, true);
    auto sample = seal();
    Check(sample.Eligible() && observer.Take(chain, sample), "an unrelated discard does not affect this view");
#if defined(NR_NEXUS_DEV_CONTROL)
    Check(!sample.discards && !sample.context_swaps, "an unrelated discard does not inflate the count");
#endif
  }
  open(true);
  {
    observer.StateChanged();
    auto sample = seal();
    Check(!sample.Eligible() && !observer.Take(chain, sample), "context-state exchange invalidates the matching frame");
#if defined(NR_NEXUS_DEV_CONTROL)
    Check(!sample.discards && sample.context_swaps == 1, "context exchange counted on the observed frame");
#endif
    observer.Bind(dsv);
  }
  open(true);
  {
    auto sample = seal();
    Check(sample.Eligible() && observer.Take(chain, sample), "fresh bindings after a context change");
  }
  open(true);
  {
    auto sample = seal();
    sample.shared = true;
    Check(!observer.Take(chain, sample), "shared chain disallows borrowing and renewal");
  }
  open(false);
  auto warm = seal();
  Check(!observer.Take(chain, warm), "resumed demand warms up");
  open(true);
  {
    auto skipped = seal();
    auto empty = seal();
    Check(!observer.Take(chain, skipped) && !empty.Eligible(), "a skipped Present expires the lease");
  }
  open(false);
  Check(seal().Eligible() && view.texture.references == 1, "no source retained without demand");
  view.texture.desc.SampleDesc.Count = 4;
  Check(!internal::Retain(&view, proof), "actual multisampled texture rejected independently of the CPU description");
  view.texture.desc.SampleDesc.Count = 1;
  auto wrong = proof;
  ++wrong.resource;
  Check(!internal::Retain(&view, wrong) && view.texture.references == 1, "mismatched native resource and balanced release");

  observer.Viewport(screen);
  observer.Draw(9, 1);
  Check(!seal().Eligible(), "no current frame opening clear");
  open(false);
  observer.Clear(dsv, 1, 0);
  observer.Draw(6, 1);
  Check(!seal().Eligible(), "two writing intervals cannot be selected by draw count");
  open(false);
  observer.Viewport({0, 0, 1920, 1080, 0, 0.98f});
  observer.Draw(9, 1);
  Check(!seal().Eligible(), "full XY with partial Z is not full coverage");
  open(false);
  observer.DepthTest({TRUE, D3D11_DEPTH_WRITE_MASK_ALL, D3D11_COMPARISON_ALWAYS});
  observer.Draw(9, 1);
  Check(!seal().Eligible(), "unclassified comparison alongside LESS is ambiguous");
  open(false);
  observer.DepthTest({TRUE, D3D11_DEPTH_WRITE_MASK_ALL, D3D11_COMPARISON_GREATER});
  observer.Draw(9, 1);
  Check(!seal().Eligible(), "conflicting write direction");
  open(false);
  observer.Overwrite(resource);
  Check(!seal().Eligible(), "intervening depth copy is not a draw-produced surface");
  observer.Clear(dsv, 1, 0);
  observer.Draw(9, 1);
  Check(!seal().Eligible(), "previous-frame viewport not reused as current draw evidence");
  open(false);
  auto suspect = seal();
  ++suspect.deferred;
  Check(!suspect.Eligible(), "deferred command evidence disqualifies a source");
  --suspect.deferred;
  ++suspect.exact;
  Check(!suspect.Eligible(), "one live surface is not enough if another exact DSV was written");
  --suspect.exact;
  suspect.representative.copy = false;
  Check(!suspect.Eligible(), "copy support is required");
  observer.DestroyResource(resource);
  Check(!observer.Alive(proof), "retired resource cannot be borrowed");
}

#if defined(NR_NEXUS_DEV_CONTROL)
void CheckGrid(const Frame& frame) {
  using internal::Grid;
  Check(Grid::Fits(3840, 2160) && !Grid::Fits(4096, 2160) && !Grid::Fits(15, 9)
      && !Grid::Fits(UINT32_MAX, UINT32_MAX), "bounded D24 staging extent");
  Frame fixture = frame;
  fixture.width = Grid::COLS;
  fixture.height = Grid::ROWS;
  constexpr uint32_t stride = Grid::COLS + 2;
  std::array<uint32_t, stride * Grid::ROWS> memory{};
  D3D11_MAPPED_SUBRESOURCE mapped{memory.data(), stride * 4, 0};
  Check(Grid{}.Access(mapped, fixture, true) && !Grid{}.Access(mapped, fixture, false)
      && !memory[Grid::COLS], "rejected or stale copy fails marker check, row padding untouched");
  memory.fill(0x17000000u);
  memory[0] |= Grid::ONE;
  memory[1] |= 100;
  memory[stride * (Grid::ROWS - 1) + Grid::COLS - 1] |= 999;
  Grid first;
  Check(first.Access(mapped, fixture, false) && first.low == 0 && first.high == Grid::ONE
      && first.zero == Grid::ROWS * Grid::COLS - 3 && first.one == 1 && first.changed == 0,
      "D24 decode ignores stencil and handles padded rows");
  memory[1] ^= 0x12000000u;
  memory[stride] |= 7;
  Grid second;
  Check(second.Access(mapped, fixture, false, &first) && second.changed == 1,
        "sparse difference count excludes stencil");
  mapped.RowPitch = 4 * (Grid::COLS - 1);
  Check(!Grid{}.Access(mapped, fixture, false), "short row pitch");
  mapped.RowPitch = UINT32_MAX - 3;
  Check(!Grid{}.Access(mapped, fixture, false), "excessive native pitch");
}

uint32_t CheckPreclear(Surface full, api::viewport screen) {
  Observer observer;
  Window stats;
  observer.InitView(1, 10, full, false);
  observer.InitView(1, 11, full, false);
  observer.InitView(2, 20, full, false);
  observer.Viewport(screen);
  observer.Bind(10);
  const auto finish = [&] {
    auto sample = observer.Seal(full.width, full.height);
    stats.Add(sample, sample.ordinal + 100, sample.ordinal != 2);
    return sample;
  };
  Check(!observer.Clear(10, 1, false), "opening clear has no previous writes");
  observer.Draw(3, 1);
  observer.Draw(9, 1);
  Check(observer.Clear(11, 0, false) && !observer.Clear(10, 1, false), "one cut despite a second clear");
  const auto first = finish();
  const auto identity = first.Identify(42, 7, 101);
  Check(first.UniqueCut() && !first.Unique() && identity.point == CapturePoint::BEFORE_CLEAR
      && first.before.index == 2 && first.before.clears == 3 && first.before.interval.segment_writes == 2
      && first.Evidence().opening == 1 && first.Evidence().closing == 2 && first.Evidence().compare == 1
      && stats.cut_aligned == 1 && stats.cut_repeated_clear == 1 && stats.cut_normal == 1 && !stats.cut_conflict,
      "opening direction and closing clear belong to distinct segments");
  Check(observer.Match(11, identity.birth) == 1 && !observer.Match(20, identity.birth)
      && identity.Matches(first.Identify(42, 7, 101), true) && !identity.Matches(identity, false)
      && !identity.Matches(first.Identify(40, 7, 101), true) && !identity.Matches(first.Identify(42, 8, 101), true)
      && !identity.Matches(first.Identify(42, 7, 102), true), "ticket requires source lifetime and posted sequence");
  CheckGrid(identity);

  observer.DepthTest({TRUE, D3D11_DEPTH_WRITE_MASK_ALL, D3D11_COMPARISON_GREATER_EQUAL});
  observer.Clear(10, 0, false);
  observer.Draw(3, 1);
  observer.Clear(10, 1, false);
  auto second = finish();
  Check(second.UniqueCut() && !identity.Matches(second.Identify(42, 7, 101), true)
      && stats.cut_aligned == 2 && stats.cut_reversed == 1 && stats.cut_posted == 1,
      "different Present ordinal invalidates the same source sequence");
  second.shared = true;
  Check(!second.UniqueCut() && second.Point() == CapturePoint::NONE, "shared chain rejects pre-clear");

  observer.Clear(10, 1, false);
  observer.Draw(3, 1);
  observer.Clear(10, 0, false);
  Check(finish().UniqueCut() && stats.cut_conflict == 1 && stats.cut_aligned == 2,
        "pre-clear direction conflict remains observable");
  observer.Draw(3, 1);
  observer.Clear(10, 0, false);
  observer.Draw(6, 1);
  const auto rewritten = finish();
  Check(rewritten.Unique() && rewritten.rewritten && !rewritten.UniqueCut()
      && rewritten.Point() == CapturePoint::NONE, "later writes make the capture point ambiguous");
  observer.Draw(3, 1);
  observer.Clear(10, 0, false);
  observer.Draw(6, 1);
  observer.Clear(10, 0, false);
  const auto repeated = finish();
  Check(repeated.cut_intervals == 2 && repeated.cut_surfaces == 1 && !repeated.UniqueCut(),
        "two eligible draw spans on the same DSV");
  observer.Draw(3, 1);
  observer.Clear(10, 0, false);
  observer.Bind(20);
  observer.Draw(300, 1);
  observer.Clear(20, 0, false);
  const auto many = finish();
  Check(many.cut_intervals == 2 && many.cut_surfaces == 2 && many.Point() == CapturePoint::NONE
      && stats.cut_multi_surface == 1 && stats.cut_multiple == 2, "two exact surfaces cannot be ranked by draws");
  observer.Bind(10);
  observer.Draw(3, 1);
  observer.Viewport({0, 0, 960, 540});
  observer.Draw(3, 1);
  Check(!observer.Clear(10, 0, false) && !finish().UniqueCut() && stats.cut_incomplete == 1,
        "mixed viewport span excluded");
  observer.Viewport(screen);
  observer.Draw(3, 1);
  Check(!observer.Clear(10, 0, true) && !finish().UniqueCut() && stats.cut_incomplete == 2,
        "partial closing clear excluded");
  observer.Draw(3, 1);
  observer.Clear(10, 0, false);
  observer.DestroyResource(1);
  observer.InitView(1, 10, full, false);
  observer.Draw(3, 1);
  Check(!observer.Match(11, identity.birth) && !observer.Match(10, identity.birth)
      && finish().Point() == CapturePoint::NONE, "same handle after destruction cannot satisfy an old ticket");
  observer.Draw(3, 1);
  auto tail = finish();
  Check(tail.Identify(42, 7, 110).point == CapturePoint::PRESENT && tail.Evidence().writes == 1
      && !tail.Evidence().opening && !tail.Evidence().closing, "uncleared live DSV at Present");
  tail.representative.format = DXGI_FORMAT_R32_TYPELESS;
  Check(tail.Identify(42, 7, 110).point == CapturePoint::NONE, "unsupported packing is not D24");
  Check(stats.cut_unique == 3 && stats.rewritten == 2 && stats.cut_seen == 8 && stats.cuts == 6,
        "window counts complete, incomplete and rewritten pre-clear spans per frame");
  return stats.frames;
}

uint32_t CheckViewport(Surface full, api::viewport screen) {
  Observer observer;
  Window stats;
  observer.InitView(1, 10, full, false);
  observer.InitView(1, 11, full, false);
  observer.Bind(10);
  const auto finish = [&] {
    const auto sample = observer.Seal(full.width, full.height);
    stats.Add(sample, sample.ordinal, true);
    return sample;
  };
  observer.Clear(10, 1, 0);
  observer.Clear(10, 1, 0);
  observer.Viewport({0, 0, 1920, 1080, 0, 0.5f});
  observer.Draw(6, 1);
  observer.Draw(3, 1);
  observer.Bind(0);
  observer.Viewport(screen);
  bool written = false;
  Check(!observer.Clear(11, 1, 0, nullptr, &written) && written, "incomplete viewport has a written plane only");
  const auto half = finish();
  const auto& interval = half.before.interval;
  const auto plane = half.Identify(1, 2, 3);
  Check(!half.UniqueCut() && half.Point() == CapturePoint::NONE && half.PlaneOnly()
      && plane.point == CapturePoint::PLANE_ONLY && half.before.index == 3 && !half.before.bound
      && interval.full_xy == 2 && !interval.full_range && !interval.unknown && !interval.inherited
      && half.Evidence().last_write.area.max_depth == 0.5f && half.Evidence().at_clear.area.max_depth == 1
      && half.Evidence().writes == 2 && half.Evidence().opening == 1 && half.Evidence().closing == 1,
      "half-depth segment stays ineligible after a full viewport rebind and DSV unbind");

  observer.Bind(10);
  observer.Clear(10, 1, 0);
  observer.Draw(3, 1);
  observer.Clear(11, 1, 0);
  auto normal = finish();
  normal.ordinal = half.ordinal;
  Check(normal.UniqueCut() && normal.before.interval.inherited == 1 && normal.before.same_resource
      && !plane.Matches(normal.Identify(1, 2, 3), true), "inherited state and incompatible sample role");

  observer.Viewport({16, 8, 1280, 720});
  observer.Clear(10, 1, 0);
  observer.Draw(3, 1);
  observer.Clear(11, 1, 0);
  const auto crop = finish();
  Check(crop.PlaneOnly() && !crop.before.interval.full_xy && crop.before.interval.full_range == 1
      && crop.before.interval.first_view.area.x == 16 && crop.before.interval.last_view.area.y == 8,
      "XY subrange has full depth range and no strict eligibility");

  observer.Clear(10, 1, 0);
  observer.Viewport({}, 0, 0);
  observer.Draw(6, 1);
  observer.Viewport(screen, 0, 2);
  observer.Draw(6, 1);
  observer.Clear(11, 1, 0);
  const auto unknown = finish();
  Check(!unknown.UniqueCut() && unknown.before.interval.unknown == 2 && !unknown.before.interval.full_xy
      && !unknown.before.interval.first_view.count && unknown.before.interval.last_view.count == 2,
      "zero or multiple viewport bindings remain distinct from an XY crop");

  constexpr api::rect rect{16, 20, 80, 90};
  observer.Viewport(screen);
  observer.Clear(10, 1, 1, &rect);
  observer.Draw(3, 1);
  observer.Clear(11, 1, 0, nullptr, &written);
  const auto partial_open = finish();
  Check(!written && !partial_open.PlaneOnly() && !partial_open.UniqueCut()
      && partial_open.before.interval.opening_rects == 1 && partial_open.before.interval.opening_rect.right == 80,
      "partial opening clear disqualifies both strict and plane observations");
  observer.Clear(10, 1, 0);
  observer.Draw(3, 1);
  observer.Clear(11, 1, 1, &rect, &written);
  const auto partial_end = finish();
  Check(!written && !partial_end.PlaneOnly() && !partial_end.UniqueCut()
      && partial_end.before.closing_rects == 1 && partial_end.before.closing_rect.bottom == 90,
      "partial closing clear disqualifies both strict and plane observations");
  observer.Viewport({0, 0, 1920, 1080, 0.5f, 1});
  observer.Clear(10, 1, 0);
  observer.Draw(9, 1);
  observer.Clear(11, 1, 0);
  observer.Draw(3, 1);
  const auto overwritten = finish();
  Check(!overwritten.PlaneOnly() && overwritten.rewritten && stats.cut_unique == 1 && stats.plane_only == 3,
        "post-clear rewrite invalidates a plane-only attempt");
  return stats.frames;
}
#endif
}  // namespace

int main() {
  Events(true, false, false, false);
  Events(false);
  Check(!enabled && !source_enabled, "source events default to off");
  CheckRetirement();
  PlaneGeneration generation;
  Candidate source{.generation = 42};
  Check(generation.Update(source) == 1 && generation.Update(source) == 1, "stable depth mapping across export slots");
  source.max_depth = 0.98f;
  Check(generation.Update(source) == 2, "a changed viewport transform starts new history");
  source.max_depth = 1;
  Check(generation.Update(source) == 3, "returning to full device Z starts new history");
  source.generation = 43;
  Check(generation.Update(source) == 4, "a new source starts new history even with the same range");
  for (int i = 0; i < static_cast<int>(Change::END); ++i) {
    CheckSnapshot(false, static_cast<Change>(i));
#if defined(NR_NEXUS_DEV_CONTROL)
    CheckSnapshot(true, static_cast<Change>(i));
#endif
  }
  CheckLocalPrefix(false);
  CheckSource(false);
#if defined(NR_NEXUS_DEV_CONTROL)
  CheckLocalPrefix(true);
  CheckSource(true);
  constexpr Surface full{.width = 1920, .height = 1080, .format = 44, .samples = 1,
                         .simple = true, .srv = true, .copy = true};
  constexpr api::viewport screen{0, 0, 1920, 1080};
  Observer observer;
  Window histogram;
  uint64_t sequence = 0;
  const auto finish = [&] {
    const auto result = observer.Seal(1920, 1080);
    ++sequence;
    histogram.Add(result, sequence, sequence % 2 == 1);
    return result;
  };
  Check(!enabled && !internal::gpu_enabled && !internal::active, "observer and GPU probe must be opt-in");
  observer.InitView(1, 10, full, false);
  observer.InitView(1, 11, full, true);
  observer.InitView(1, 12, full, false);
  observer.Viewport(screen);
  observer.Bind(10);
  observer.Clear(10, 1, false);
  observer.Draw(0, 1);
  observer.Draw(12, 0);
  Check(!finish().draws, "bind, clear and empty draws do not imply activity");
  observer.Clear(10, 1, false);
  observer.Draw(300, 1);
  observer.Bind(11);
  observer.Draw(900, 1);
  observer.Bind(12);
  observer.Draw(600, 1);
  const auto normal = finish();
  Check(normal.Unique() && normal.draws == 3 && normal.write_draws == 2 && normal.exact == 1
      && normal.activity.comparisons == 1 && normal.activity.clears == 1 && normal.representative.birth
      && histogram.normal == 1 && histogram.posted == 1, "aliases share a surface, read-only draws are not writes");
  Check(!finish().live, "activity does not carry over across a skipped Present");
  observer.Draw(60, 1);
  observer.Clear(10, 0, false);
  const auto stale = finish();
  Check(stale.late == 1 && !stale.Unique() && !stale.live, "late clear through a different DSV");
  observer.DepthTest({TRUE, D3D11_DEPTH_WRITE_MASK_ALL, D3D11_COMPARISON_GREATER_EQUAL});
  observer.Draw(60, 1);
  observer.Clear(10, 0, false);
  observer.Draw(100, 1);
  Check(finish().Unique() && histogram.reversed == 1, "new full draw after clear, reverse hint");
  observer.Clear(10, 1, false);
  observer.Draw(60, 1);
  Check(finish().Unique() && histogram.conflict == 1, "clear and comparison disagree");
  observer.Viewport({0, 0, 960, 540});
  observer.Draw(300, 1);
  Check(!finish().live && histogram.cropped == 1, "sub-viewport alone is not a full render");
  observer.Viewport(screen);
  observer.Clear(10, 0, true);
  observer.Draw(3, 1);
  Check(!finish().Unique() && histogram.cropped == 2, "partial clear not treated as a full reset");
  observer.DepthTest({FALSE, D3D11_DEPTH_WRITE_MASK_ALL, D3D11_COMPARISON_LESS});
  observer.Draw(12, 1);
  observer.DepthTest({TRUE, D3D11_DEPTH_WRITE_MASK_ZERO, D3D11_COMPARISON_ALWAYS});
  observer.Draw(12, 1);
  observer.DepthTest({TRUE, D3D11_DEPTH_WRITE_MASK_ALL, D3D11_COMPARISON_NEVER});
  observer.Draw(12, 1);
  const auto masked = finish();
  Check(masked.dsv_draws == 3 && !masked.write_draws && !masked.Unique(), "disabled, masked and never");
  observer.DepthTest({TRUE, D3D11_DEPTH_WRITE_MASK_ALL, D3D11_COMPARISON_LESS});
  observer.InitView(2, 20, full, false);
  observer.Draw(3000, 1);
  observer.Bind(20);
  observer.Draw(3, 1);
  const auto different = finish();
  Check(!different.Unique() && different.live == 2 && histogram.multiple == 1, "two distinct full surfaces");
  auto reduced = full;
  reduced.width /= 2;
  reduced.height /= 2;
  observer.InitView(3, 30, reduced, false);
  observer.Bind(30);
  observer.Viewport({0, 0, 960, 540});
  observer.Draw(600, 1);
  const auto scaled = finish();
  Check(scaled.other == 1 && !scaled.Unique() && scaled.representative.width == 960, "different source extent");
  auto multi = full;
  multi.samples = 4;
  multi.srv = multi.simple = false;
  observer.InitView(4, 40, multi, false);
  observer.Bind(40);
  observer.Viewport(screen);
  observer.Draw(30, 1);
  const auto msaa = finish();
  Check(msaa.Unique() && !msaa.representative.simple && histogram.msaa == 1
      && histogram.srv < histogram.unique && histogram.copy == histogram.unique, "sample count and usage flags");
  observer.Bind(10);
  observer.Draw(300, 1);
  observer.DestroyView(10);
  observer.DestroyResource(1);
  observer.InitView(1, 10, full, false);
  observer.Bind(10);
  observer.Draw(600, 1);
  const auto retired = finish();
  Check(!retired.Unique() && retired.retired == 1 && retired.representative.birth != normal.representative.birth,
        "handle reuse within a frame does not join lifetimes");
  observer.Bind(12);
  observer.Draw(9, 1);
  Check(finish().missing == 1, "stale alias cannot find a new generation");
  observer.Bind(10);
  observer.Draw(300, 1);
  ++observer.current.deferred;
  Check(!finish().Unique() && histogram.deferred == 1, "secondary execution makes evidence incomplete");
  observer.Draw(300, 1);
  observer.Draw(0, 0);
  Check(!finish().Unique() && histogram.indirect == 1, "DrawAuto makes evidence incomplete");
  observer.Draw(300, 1);
  observer.current.shared = true;
  Check(!finish().Unique() && histogram.shared == 1, "shared device cannot identify scene owner");
  Check(histogram.frames == sequence && histogram.first == 1 && histogram.last == sequence
      && histogram.posted == (sequence + 1) / 2 && histogram.unique == 4,
      "counts distinguish source observations from posted frames");
  CheckPreclear(full, screen);
  CheckViewport(full, screen);
#endif
  std::printf("MOCK bits=%zu source=1 snapshot_cases=%d retirement=1 gpu_proven=0\n",
              sizeof(void*) * 8, static_cast<int>(Change::END));
  nr::test::cross_api::Receipt("depth-observer");
}
