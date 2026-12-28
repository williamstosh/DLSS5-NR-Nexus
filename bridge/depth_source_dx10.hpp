/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <d3d10_1.h>
#include <wrl/client.h>
#include <reshade.hpp>

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "depth_source_dx11.hpp"
#if defined(NR_NEXUS_DEV_CONTROL)
#include "dev_depth_dx10.hpp"
#endif

namespace renodx::addons::dlss5::bridge::depth10 {
namespace api = reshade::api;
namespace core = renodx::addons::dlss5::bridge::depth11;
inline bool enabled = false;
inline bool source_enabled = false;
#if defined(NR_NEXUS_DEV_CONTROL)
inline bool cpu_enabled = false;
#endif

namespace internal {
inline bool Supported(const DXGI_SAMPLE_DESC& samples, const D3D10_DEPTH_STENCIL_VIEW_DESC& view) {
  if (view.Format != DXGI_FORMAT_D24_UNORM_S8_UINT || samples.Quality) return false;
  if (samples.Count == 1) {
    return view.ViewDimension == D3D10_DSV_DIMENSION_TEXTURE2D && !view.Texture2D.MipSlice;
  }
  return (samples.Count == 2 || samples.Count == 4 || samples.Count == 8)
      && view.ViewDimension == D3D10_DSV_DIMENSION_TEXTURE2DMS;
}

inline core::Surface Describe(const D3D10_TEXTURE2D_DESC& desc, const D3D10_DEPTH_STENCIL_VIEW_DESC& view,
                              bool copy) {
  return {.width = desc.Width, .height = desc.Height, .format = static_cast<UINT>(desc.Format),
          .samples = desc.SampleDesc.Count,
          .simple = desc.MipLevels == 1 && desc.ArraySize == 1 && desc.Usage == D3D10_USAGE_DEFAULT
              && (desc.Format == DXGI_FORMAT_R24G8_TYPELESS || desc.Format == DXGI_FORMAT_D24_UNORM_S8_UINT)
              && (desc.BindFlags & D3D10_BIND_DEPTH_STENCIL)
              && Supported(desc.SampleDesc, view),
          .srv = (desc.BindFlags & D3D10_BIND_SHADER_RESOURCE) != 0, .copy = copy, .context10 = true};
}

// Only the application callback lends this native view. Match its *D3D10*
// resource identity before querying the same allocation's 11 interface.
inline Microsoft::WRL::ComPtr<ID3D11Texture2D> Borrow(ID3D10DepthStencilView* view, const core::Receipt& request) {
  Microsoft::WRL::ComPtr<ID3D10Resource> resource;
  Microsoft::WRL::ComPtr<ID3D10Texture2D> native;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
  view->GetResource(&resource);
  if (!resource || reinterpret_cast<uintptr_t>(resource.Get()) != request.resource
      || FAILED(resource.As(&native)) || FAILED(resource.As(&texture))) return {};
  D3D10_DEPTH_STENCIL_VIEW_DESC slice{};
  D3D10_TEXTURE2D_DESC original{};
  D3D11_TEXTURE2D_DESC desc{};
  view->GetDesc(&slice);
  native->GetDesc(&original);
  texture->GetDesc(&desc);
  if (!Describe(original, slice, true).simple || desc.Format != original.Format
      || desc.SampleDesc.Count != original.SampleDesc.Count || desc.SampleDesc.Quality != original.SampleDesc.Quality
      || desc.Width != original.Width || desc.Height != original.Height
      || desc.Width != request.width || desc.Height != request.height
      || desc.MipLevels != 1 || desc.ArraySize != 1 || desc.Usage != D3D11_USAGE_DEFAULT
      || !(desc.BindFlags & D3D11_BIND_DEPTH_STENCIL) || !Supported(desc.SampleDesc, slice)
      || (desc.MiscFlags & (D3D11_RESOURCE_MISC_RESTRICTED_CONTENT | D3D11_RESOURCE_MISC_HW_PROTECTED))) return {};
  return texture;
}

inline bool SameDevice(ID3D10Device* native, ID3D11Texture2D* texture) {
  Microsoft::WRL::ComPtr<ID3D11Device> expected, actual;
  if (!native || FAILED(native->QueryInterface(IID_PPV_ARGS(&expected)))) return false;
  texture->GetDevice(&actual);
  if (!actual) return false;
  if (actual.Get() == expected.Get()) return true;
  Microsoft::WRL::ComPtr<IUnknown> a, b;
  return SUCCEEDED(actual.As(&a)) && SUCCEEDED(expected.As(&b)) && a.Get() == b.Get();
}

struct Owner {
  api::command_queue* queue = nullptr;
  core::Observer events;
  std::unordered_set<api::swapchain*> chains;
  // A ticket protects the interval from Seal through Take, including cold
  // starts. Only a successful one-frame demand claim keeps recording after
  // the Present callback. All ticket transitions hold the registry mutex.
  inline static uint64_t next_ticket = 0;
  uint64_t ticket = 0;
  api::swapchain* active = nullptr;
  bool threaded = false;
  core::ImmediateHandoff handoff;
  bool sealed_handoff = false, overlap = false;

#if defined(NR_NEXUS_DEV_CONTROL)
  std::unique_ptr<dev::Trace> trace;

  // A telemetry allocation failure cannot change source admission.
  template <class Callback>
  void Trace(Callback callback) noexcept {
    if (!trace) return;
    try {
      callback(*trace);
    } catch (...) {
      trace.reset();
      events.diagnostics = false;
    }
  }
#endif

  bool Recording() const noexcept { return active != nullptr; }

  void Close(uint64_t pending) noexcept {
    if (pending && pending == ticket) {
      ticket = 0;
      active = nullptr;
      events.ObservingCamera();
    }
  }

  void Initialize(api::command_queue* owner, api::command_list* list, [[maybe_unused]] UINT feature,
                  bool multithreaded = false) {
    queue = owner;
    events.immediate = list;
    threaded = owner && list && multithreaded;
#if defined(NR_NEXUS_DEV_CONTROL)
    if (cpu_enabled) {
      trace.reset(new (std::nothrow) dev::Trace());
      if (trace) trace->feature = feature;
    }
    events.diagnostics = trace != nullptr;
#endif
  }

  void Chain(api::swapchain* chain, bool install, core::Retired& retired) {
    retired = events.Retire(chain);
    if (active == chain) {
      handoff = {};
      sealed_handoff = overlap = false;
#if defined(NR_NEXUS_DEV_CONTROL)
      if (trace) trace->demand_tid = 0;
#endif
      active = nullptr;
      ticket = 0;
    }
    if (chains.erase(chain)) ++events.current.missing;
    if (install) chains.insert(chain);
#if defined(NR_NEXUS_DEV_CONTROL)
    Trace([&](dev::Trace& log) {
      log.chains.erase(chain);
      if (install) log.chains.try_emplace(chain);
    });
#endif
  }

  void AddView(uint64_t id, uint64_t resource, const D3D10_TEXTURE2D_DESC& texture,
               const D3D10_DEPTH_STENCIL_VIEW_DESC& slice, bool copy) {
    events.InitView(resource, id, Describe(texture, slice, copy), false);
#if defined(NR_NEXUS_DEV_CONTROL)
    Trace([&](dev::Trace& log) { log.AddView(id, resource, texture, slice); });
#endif
  }
  void DestroyView(uint64_t id) {
    events.DestroyView(id);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (trace) {
      if (trace->bound == id) trace->Bind(0);
      trace->views.erase(id);
    }
#endif
  }
  void DestroyResource(uint64_t id) {
    events.DestroyResource(id);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (trace) trace->resources.erase(id);
#endif
  }
  // ReShade dispatches D3D10 clear/draw before the native call, but these
  // state callbacks after it. A later state callback from the same worker
  // proves its last write call returned. Never wait for that callback.
  void StateReturned() {
    handoff.Returned();
    if (ticket && sealed_handoff) overlap = true;
  }

  void Viewport(const api::viewport& viewport, uint32_t first = 0, uint32_t count = 1) {
    StateReturned();
    events.Viewport(viewport, first, count);
  }

  void Bind(uint64_t id) {
    StateReturned();
    events.Bind(id);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (trace) trace->Bind(id);
#endif
  }
  void Depth(const D3D10_DEPTH_STENCIL_DESC& desc) {
    StateReturned();
#if defined(NR_NEXUS_DEV_CONTROL)
    if (trace) trace->state = desc;
#endif
    D3D11_DEPTH_STENCIL_DESC cpu{};
    cpu.DepthEnable = desc.DepthEnable;
    cpu.DepthWriteMask = desc.DepthWriteMask == D3D10_DEPTH_WRITE_MASK_ALL
        ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
    static_assert(static_cast<unsigned>(D3D10_COMPARISON_NEVER) == static_cast<unsigned>(D3D11_COMPARISON_NEVER));
    static_assert(static_cast<unsigned>(D3D10_COMPARISON_ALWAYS) == static_cast<unsigned>(D3D11_COMPARISON_ALWAYS));
    cpu.DepthFunc = static_cast<D3D11_COMPARISON_FUNC>(desc.DepthFunc);
    events.DepthTest(cpu);
  }

  void Draw(uint32_t vertices, uint32_t instances) {
    if (!Recording()) return;
#if defined(NR_NEXUS_DEV_CONTROL)
    const auto n = events.current.write_draws;
#endif
    events.Draw(vertices, instances, threaded ? &handoff : nullptr);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (trace) trace->Draw(events.current, vertices, instances, n);
#endif
  }

  void Copy(uint64_t dest) {
    if (!Recording()) return;
    events.Overwrite(dest);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (trace) trace->Copy(dest);
#endif
  }

  core::Receipt Clear(uint64_t view, float depth, uint32_t count, const api::rect* rects) {
    core::Receipt request;
    if (!Recording()) return request;
    events.Clear(view, depth, count, rects, nullptr, &request, nullptr, threaded ? &handoff : nullptr);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (trace) {
      trace->Clear(view);
      trace->counts.requested |= request.resource != 0;
    }
#endif
    return request;
  }

  bool Owns(api::swapchain* chain) const { return chains.size() == 1 && chains.contains(chain); }

  core::Sample Seal(api::swapchain* chain, uint32_t width, uint32_t height) {
    auto sample = events.Seal(width, height, chain);
    const auto prior = std::exchange(handoff, {});
    sealed_handoff = prior.writer != 0;
    overlap = false;
    sample.shared = !Owns(chain);
    active = source_enabled && !sample.shared ? chain : nullptr;
    ticket = active ? ++next_ticket : 0;
    auto& a = sample.activity;
    // The clear, all qualified writes and the retained view must agree.
    if (a.mixed_views || a.opening_view != a.writer
        || (sample.receipt.resource && sample.receipt.view_generation != a.writer)) a.ambiguous = true;
    if (sealed_handoff && (prior.pending || prior.mixed || !sample.receipt.resource
        || sample.receipt.generation != sample.representative.birth)) a.ambiguous = true;
#if defined(NR_NEXUS_DEV_CONTROL)
    if (trace) trace->Seal(events, sample, width, height, prior);
#endif
    return sample;
  }

  core::Candidate Take(api::swapchain* chain, core::Sample& sample, bool motion = false) {
    if (!source_enabled || !ticket || sample.claimed || active != chain || !Owns(chain)) return {};
    if (sealed_handoff && overlap) sample.activity.ambiguous = true;
    auto result = events.Take(chain, sample, nullptr, 0, motion);
    // A cold frame or a rejected candidate may still arm the next clear.
    if (sample.claimed) ticket = 0;
#if defined(NR_NEXUS_DEV_CONTROL)
    // A claim, not a successful export, arms the next interval. Seal or
    // retirement clears this diagnostic mirror with the production demand.
    if (trace && sample.claimed) trace->demand_tid = sample.thread;
    if (trace && sample.claimed) {
      if (auto it = trace->chains.find(chain); it != trace->chains.end()) {
        it->second.current.counts.borrowed = static_cast<bool>(result);
        it->second.current.counts.camera_borrowed = static_cast<bool>(result.camera);
        it->second.current.overlap = sealed_handoff && overlap;
      }
    }
#endif
    return result;
  }
};

inline std::mutex mutex;
inline std::unordered_map<api::device*, Owner> devices;
inline Owner* recent = nullptr;
inline std::atomic<bool> recording = false;

// The atomic is only a negative fast path. The owner under the mutex
// remains authoritative, including when a second device is still active.
inline void RefreshRecording() noexcept {
  bool any = false;
  for (const auto& [device, owner] : devices) {
    if (owner.Recording()) {
      any = true;
      break;
    }
  }
  if (recording.load(std::memory_order_relaxed) != any) recording.store(any, std::memory_order_release);
}

template <typename F>
void Observe(api::device* device, api::command_list* list, F callback) noexcept {
  std::lock_guard lock(mutex);
  const auto it = devices.find(device);
  if (it == devices.end() || (list && it->second.events.immediate != list)) return;
  try {
    callback(it->second);
  } catch (...) {
    ++it->second.events.current.missing;
  }
}

inline constexpr auto CAMERA_OWNER = [](api::device* device, api::command_list* list, auto visit) {
  if (device->get_api() == api::device_api::d3d10) {
    Observe(device, list, [&](Owner& owner) { visit(owner.events); });
  }
};

// A new queue at a reused device address must never inherit a demand,
// a pending receipt, or an old reference. Destroy extracted nodes unlocked.
inline void Attach(api::device* device, api::command_queue* queue, api::command_list* list, UINT feature,
                   bool multithreaded = false) {
  decltype(devices)::node_type removed;
  std::lock_guard lock(mutex);
  removed = devices.extract(device);
  if (removed && recent == &removed.mapped()) recent = nullptr;
  auto& owner = devices[device];
  owner.Initialize(queue, list, feature, multithreaded);
  recent = &owner;
  RefreshRecording();
}

inline void Detach(api::device* device, api::command_queue* queue) {
  decltype(devices)::node_type removed;
  std::lock_guard lock(mutex);
  const auto it = devices.find(device);
  if (it == devices.end() || it->second.queue != queue) return;
  if (recent == &it->second) recent = nullptr;
  removed = devices.extract(it);
  RefreshRecording();
}

inline void Init(api::command_queue* queue) noexcept {
  auto* device = queue->get_device();
  if (device->get_api() != api::device_api::d3d10) return;
  auto* base = reinterpret_cast<ID3D10Device*>(static_cast<uintptr_t>(device->get_native()));
  const bool multithreaded = base && !(base->GetCreationFlags() & D3D10_CREATE_DEVICE_SINGLETHREADED);
  UINT feature = 0;
#if defined(NR_NEXUS_DEV_CONTROL)
  if (cpu_enabled) {
    Microsoft::WRL::ComPtr<ID3D10Device1> native;
    if (base && SUCCEEDED(base->QueryInterface(IID_PPV_ARGS(&native)))) feature = native->GetFeatureLevel();
  }
#endif
  try {
    Attach(device, queue, queue->get_immediate_command_list(), feature, multithreaded);
  } catch (...) {
    reshade::log::message(reshade::log::level::warning, "NR-BRIDGE depth10 observer unavailable");
  }
}

inline void Destroy(api::command_queue* queue) noexcept {
  Detach(queue->get_device(), queue);
}

inline void InitChain(api::swapchain* chain, bool) noexcept {
  core::Retired retired;
  Observe(chain->get_device(), nullptr, [&](Owner& owner) {
    owner.Chain(chain, true, retired);
    RefreshRecording();
  });
}
inline void DestroyChain(api::swapchain* chain, bool) noexcept {
  core::Retired retired;
  Observe(chain->get_device(), nullptr, [&](Owner& owner) {
    owner.Chain(chain, false, retired);
    RefreshRecording();
  });
}

inline void InitView(api::device* device, api::resource handle, api::resource_usage usage,
                     const api::resource_view_desc&, api::resource_view view) noexcept {
  if (!view.handle || (usage & api::resource_usage::depth_stencil) == 0
      || device->get_api() != api::device_api::d3d10) return;
  auto* dsv = reinterpret_cast<ID3D10DepthStencilView*>(static_cast<uintptr_t>(view.handle));
  Microsoft::WRL::ComPtr<ID3D10Resource> resource;
  Microsoft::WRL::ComPtr<ID3D10Texture2D> texture;
  dsv->GetResource(&resource);
  if (!resource || reinterpret_cast<uintptr_t>(resource.Get()) != handle.handle || FAILED(resource.As(&texture))) return;
  D3D10_DEPTH_STENCIL_VIEW_DESC slice{};
  D3D10_TEXTURE2D_DESC desc{};
  dsv->GetDesc(&slice);
  texture->GetDesc(&desc);
  const auto usage_flags = device->get_resource_desc(handle).usage;
  Observe(device, nullptr, [&](Owner& owner) {
    owner.AddView(view.handle, handle.handle, desc, slice, (usage_flags & api::resource_usage::copy_source) != 0);
  });
}

inline void DestroyView(api::device* device, api::resource_view view) noexcept {
  Observe(device, nullptr, [&](Owner& owner) { owner.DestroyView(view.handle); });
}

inline void DestroyResource(api::device* device, api::resource resource) noexcept {
  Observe(device, nullptr, [&](Owner& owner) { owner.DestroyResource(resource.handle); });
}

inline void Bind(api::command_list* list, uint32_t, const api::resource_view*, api::resource_view view) noexcept {
  Observe(list->get_device(), list, [&](Owner& owner) { owner.Bind(view.handle); });
}

inline void Pipeline(api::command_list* list, api::pipeline_stage stage, api::pipeline pipeline) noexcept {
  if (stage != api::pipeline_stage::depth_stencil && (stage != api::pipeline_stage::all || pipeline.handle)) return;
  auto* device = list->get_device();
  if (device->get_api() != api::device_api::d3d10) return;
  D3D10_DEPTH_STENCIL_DESC desc{TRUE, D3D10_DEPTH_WRITE_MASK_ALL, D3D10_COMPARISON_LESS};
  if (pipeline.handle) {
    reinterpret_cast<ID3D10DepthStencilState*>(static_cast<uintptr_t>(pipeline.handle))->GetDesc(&desc);
  }
  Observe(device, list, [&](Owner& owner) {
    if (stage == api::pipeline_stage::all) owner.events.camera.Unbind();
    owner.Depth(desc);
  });
}

inline void Viewport(api::command_list* list, uint32_t first, uint32_t count, const api::viewport* views) noexcept {
  Observe(list->get_device(), list, [&](Owner& owner) {
    owner.Viewport(count && views ? *views : api::viewport{}, first, count);
  });
}

inline bool Draw(api::command_list* list, uint32_t vertices, uint32_t instances, uint32_t, uint32_t) noexcept {
  if (!recording.load(std::memory_order_acquire)) return false;
  std::lock_guard lock(mutex);
  if (recent && recent->events.immediate == list) {
    recent->Draw(vertices, instances);
  } else {
    for (auto& [device, owner] : devices) {
      if (owner.events.immediate != list) continue;
      recent = &owner;
      owner.Draw(vertices, instances);
      break;
    }
  }
  return false;
}

inline bool Indexed(api::command_list* list, uint32_t count, uint32_t instances, uint32_t first, int32_t,
                    uint32_t start) noexcept {
  return Draw(list, count, instances, first, start);
}

inline bool Clear(api::command_list* list, api::resource_view view, const float* depth, const uint8_t*,
                  uint32_t count, const api::rect* rects) noexcept {
  if (!depth || !view.handle || !recording.load(std::memory_order_acquire)) return false;
  auto* device = list->get_device();
  core::Receipt request;
  Observe(device, list, [&](Owner& owner) { request = owner.Clear(view.handle, *depth, count, rects); });
  if (!request.resource) return false;

  // Do not call into the D3D runtime or release a COM object under mutex.
  auto* dsv = reinterpret_cast<ID3D10DepthStencilView*>(static_cast<uintptr_t>(view.handle));
  auto texture = Borrow(dsv, request);
  if (texture && SameDevice(reinterpret_cast<ID3D10Device*>(static_cast<uintptr_t>(device->get_native())), texture.Get())) {
    Observe(device, list, [&](Owner& owner) { owner.events.Hold(request, texture); });
  }
  return false;
}

inline bool Copy(api::command_list* list, api::resource, api::resource dest) noexcept {
  if (!recording.load(std::memory_order_acquire)) return false;
  Observe(list->get_device(), list, [&](Owner& owner) { owner.Copy(dest.handle); });
  return false;
}

inline bool Region(api::command_list* list, api::resource source, uint32_t, const api::subresource_box*,
                   api::resource dest, uint32_t, const api::subresource_box*, api::filter_mode) noexcept {
  return Copy(list, source, dest);
}

#if defined(NR_NEXUS_DEV_CONTROL)
inline void Finish(api::command_queue* queue, api::swapchain* chain) noexcept {
  if (!queue || !chain || queue->get_device()->get_api() != api::device_api::d3d10) return;
  dev::Interval report;
  bool ready = false;
  const auto now = GetTickCount64();
  Observe(queue->get_device(), queue->get_immediate_command_list(), [&](Owner& owner) {
    if (!owner.trace || owner.queue != queue) return;
    auto it = owner.trace->chains.find(chain);
    if (it != owner.trace->chains.end()) ready = it->second.Finish(report, now);
  });
  if (ready) report.Report();
}
#endif
inline core::Sample Begin(api::device* device, api::command_queue* queue, api::command_list* list,
                          api::swapchain* chain, uint32_t width, uint32_t height, uint64_t& ticket) noexcept {
  core::Sample sample;
  Observe(device, list, [&](Owner& owner) {
    if (owner.queue != queue) return;
    sample = owner.Seal(chain, width, height);
    ticket = owner.ticket;
    RefreshRecording();
  });
  return sample;
}

inline void End(api::device* device, uint64_t ticket) noexcept {
  if (!ticket) return;
  Observe(device, nullptr, [&](Owner& owner) {
    if (owner.ticket != ticket) return;
    owner.Close(ticket);
    RefreshRecording();
  });
}
}  // namespace internal

// The upload span is borrowed under the observer lock. Read only CPU
// values here, and defer all rendering until the visitor has returned.
template <typename Read>
void ReadCamera(api::command_list* list, Read read) noexcept {
  if (!list || !core::Observer::camera_users.load(std::memory_order_acquire)) return;
  internal::Observe(list->get_device(), list, [&](internal::Owner& owner) {
    if (owner.events.ObservingCamera()) read(std::as_const(owner.events.camera));
  });
}

// Bindings, depth state and viewport changes continue to arrive even when
// draw evidence is idle. The first request only arms the next full frame.
class PresentScope {
  api::device* device_ = nullptr;
  uint64_t ticket_ = 0;

 public:
  PresentScope() = default;
  PresentScope(const PresentScope&) = delete;
  PresentScope& operator=(const PresentScope&) = delete;
  ~PresentScope() { internal::End(device_, ticket_); }

  core::Sample Seal(api::command_queue* queue, api::swapchain* chain) noexcept {
    if (device_ || !enabled || !chain || !queue || chain->get_device() != queue->get_device()
        || queue->get_device()->get_api() != api::device_api::d3d10) return {};
    device_ = queue->get_device();
    const auto desc = device_->get_resource_desc(chain->get_current_back_buffer());
    return internal::Begin(device_, queue, queue->get_immediate_command_list(), chain,
                           desc.texture.width, desc.texture.height, ticket_);
  }
};

inline core::Candidate GetCandidate(api::command_queue* queue, api::swapchain* chain, core::Sample& sample,
                                    bool motion = false) noexcept {
  core::Candidate result;
  if (!source_enabled || !queue || !chain || chain->get_device() != queue->get_device()) return result;
  internal::Observe(queue->get_device(), queue->get_immediate_command_list(), [&](internal::Owner& owner) {
    if (owner.queue == queue) result = owner.Take(chain, sample, motion);
  });
  return result;
}

#if defined(NR_NEXUS_DEV_CONTROL)
inline void Associate(api::command_queue* queue, api::swapchain* chain, const Session& page,
                      const Dx10Source::Diagnostics& stats, bool accepted) noexcept {
  if (!cpu_enabled || !queue || !chain) return;
  internal::Observe(queue->get_device(), queue->get_immediate_command_list(), [&](internal::Owner& owner) {
    if (!owner.trace || owner.queue != queue) return;
    auto it = owner.trace->chains.find(chain);
    if (it != owner.trace->chains.end()) it->second.Associate(page, stats, accepted);
  });
}
#endif

inline void Events(bool install, bool source = false, [[maybe_unused]] bool diagnostics = false) {
  if (enabled == install) return;
#if defined(NR_NEXUS_DEV_CONTROL)
  if (install && !source && !diagnostics) return;
  if (install) cpu_enabled = diagnostics;
#else
  if (install && !source) return;
#endif
  if (install ? source : source_enabled) core::CameraEvents<internal::CAMERA_OWNER, true>::Events(install);
  enabled = install;
  source_enabled = install && source;
#define NR_DEPTH10_EVENT(event, callback) \
  if (install) reshade::register_event<reshade::addon_event::event>(&internal::callback); \
  else reshade::unregister_event<reshade::addon_event::event>(&internal::callback)
  NR_DEPTH10_EVENT(init_command_queue, Init);
  NR_DEPTH10_EVENT(destroy_command_queue, Destroy);
  NR_DEPTH10_EVENT(init_swapchain, InitChain);
  NR_DEPTH10_EVENT(destroy_swapchain, DestroyChain);
  NR_DEPTH10_EVENT(init_resource_view, InitView);
  NR_DEPTH10_EVENT(destroy_resource_view, DestroyView);
  NR_DEPTH10_EVENT(destroy_resource, DestroyResource);
  NR_DEPTH10_EVENT(bind_render_targets_and_depth_stencil, Bind);
  NR_DEPTH10_EVENT(bind_viewports, Viewport);
  NR_DEPTH10_EVENT(bind_pipeline, Pipeline);
  NR_DEPTH10_EVENT(draw, Draw);
  NR_DEPTH10_EVENT(draw_indexed, Indexed);
  NR_DEPTH10_EVENT(clear_depth_stencil_view, Clear);
  NR_DEPTH10_EVENT(copy_resource, Copy);
  NR_DEPTH10_EVENT(copy_texture_region, Region);
#if defined(NR_NEXUS_DEV_CONTROL)
  if (cpu_enabled) {
    NR_DEPTH10_EVENT(finish_present, Finish);
    if (!install) cpu_enabled = false;
  }
#endif
#undef NR_DEPTH10_EVENT
  if (!install) {
    decltype(internal::devices) removed;
    std::lock_guard lock(internal::mutex);
    internal::recent = nullptr;
    removed.swap(internal::devices);
    internal::RefreshRecording();
  }
}
}  // namespace renodx::addons::dlss5::bridge::depth10
