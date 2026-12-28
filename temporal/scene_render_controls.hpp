/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
// Viewport and material sampler handling adapted from MFG Unlocker's
// live_d3d11.cpp / live_d3d12.cpp. Copyright (c) 2026 Michael Robles (MIT).
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <memory>
#include <mutex>
#include <new>
#include <utility>

#include "scene_graph_dx11.hpp"
#include "scene_render_policy.hpp"
#include "../third_party/mfg-unlocker/source/native/scene_feed/census_policy.h"

namespace renodx::addons::dlss5::scene_feed::render {

namespace api = reshade::api;
namespace mip = ::scene_feed::mip_bias;
namespace census = ::scene_feed::census_policy;
using Microsoft::WRL::ComPtr;

// The selected attachment belongs to the engine raster, never a private
// normalized D copy. DX11 uses the graph's generation token. DX12 keeps the
// actual resource alive for the next recording.
struct Target {
  uint64_t depth = 0;
  uint32_t width = 0, height = 0;
  std::shared_ptr<void> owner;
};

struct Raster {
  uint64_t depth = 0;
  float u = 0.f, v = 0.f;
  bool mixed = false;

  void Merge(const Raster& other) noexcept {
    if (!other.depth) return;
    if (!depth) *this = other;
    else if (depth != other.depth || u != other.u || v != other.v || other.mixed) mixed = true;
  }

  explicit operator bool() const noexcept { return depth && !mixed; }
};

namespace internal {

inline std::atomic_uint running{0}, shifted_lists{0};

struct Run {
  const uint64_t generation = scene_feed::Generation();
  api::command_queue* queue;
  Target target;
  Plan plan;
  std::atomic_bool live{true};
  std::mutex mutex;
  Raster submitted;

  Run(api::command_queue* owner, Target scene, Plan next) : queue(owner), target(std::move(scene)), plan(next) {
    running.fetch_add(1, std::memory_order_release);
  }
  void Stop() noexcept {
    if (live.exchange(false)) running.fetch_sub(1, std::memory_order_release);
  }
  ~Run() { Stop(); }

  bool Active() const noexcept {
    return live.load(std::memory_order_acquire) && generation == scene_feed::Generation() && scene_feed::Enabled();
  }

  void Submit(const Raster& raster) {
    std::lock_guard lock(mutex);
    if (raster.depth == target.depth) submitted.Merge(raster);
  }
};

struct __declspec(uuid("2762f100-3d52-49d3-b806-ad2fe49c4b85")) Window {
  std::atomic<std::weak_ptr<Run>> current;
};

inline std::shared_ptr<Run> Current(api::device* device) noexcept {
  if (!running.load(std::memory_order_acquire) || !scene_feed::Enabled()) return {};
  if (auto* window = device->get_private_data<Window>()) {
    if (auto run = window->current.load().lock(); run && run->Active()) return run;
  }
  return {};
}

inline bool Move(const Run& run, uint32_t count, const api::viewport* game, api::viewport* shifted) noexcept {
  bool moved = false;
  for (uint32_t i = 0; i < count; ++i) {
    auto& view = shifted[i];
    view = game[i];
    if (std::abs(view.x) <= .5f && std::abs(view.y) <= .5f
        && std::abs(view.width - float(run.target.width)) <= 1.f
        && std::abs(view.height - float(run.target.height)) <= 1.f) {
      view.x += run.plan.x;
      view.y += run.plan.y;
      moved = true;
    }
  }
  return moved;
}

inline Raster Sample(const Run& run) noexcept {
  return {.depth = run.target.depth, .u = run.plan.x / run.target.width, .v = run.plan.y / run.target.height};
}

inline bool Picture11(ID3D11ShaderResourceView* view, const Target& target) {
  D3D11_SHADER_RESOURCE_VIEW_DESC desc;
  view->GetDesc(&desc);
  UINT mip_level = 0;
  switch (desc.ViewDimension) {
    case D3D11_SRV_DIMENSION_TEXTURE2D: mip_level = desc.Texture2D.MostDetailedMip; break;
    case D3D11_SRV_DIMENSION_TEXTURE2DARRAY: mip_level = desc.Texture2DArray.MostDetailedMip; break;
    case D3D11_SRV_DIMENSION_TEXTURE2DMS:
    case D3D11_SRV_DIMENSION_TEXTURE2DMSARRAY: break;
    default: return false;
  }
  ComPtr<ID3D11Resource> resource;
  ComPtr<ID3D11Texture2D> texture;
  view->GetResource(&resource);
  if (!resource || FAILED(resource.As(&texture)) || mip_level >= 16) return false;
  D3D11_TEXTURE2D_DESC size;
  texture->GetDesc(&size);
  const auto near_one = [](uint32_t a, uint32_t b) { return a <= b + 1 && b <= a + 1; };
  return (size.BindFlags & (D3D11_BIND_RENDER_TARGET | D3D11_BIND_UNORDERED_ACCESS))
      && census::PictureFormat(size.Format)
      && near_one(size.Width >> mip_level, target.width) && near_one(size.Height >> mip_level, target.height);
}

inline bool SceneQuad11(ID3D11DeviceContext* context, const Target& target) {
  ComPtr<ID3D11DepthStencilState> state;
  context->OMGetDepthStencilState(&state, nullptr);
  if (state) {
    D3D11_DEPTH_STENCIL_DESC desc;
    state->GetDesc(&desc);
    if (!desc.DepthEnable || desc.DepthFunc == D3D11_COMPARISON_NEVER || desc.DepthFunc == D3D11_COMPARISON_ALWAYS
        || desc.DepthFunc == D3D11_COMPARISON_NOT_EQUAL) return false;
  }
  ID3D11ShaderResourceView* views[16]{};
  context->PSGetShaderResources(0, UINT(std::size(views)), views);
  bool reads = false;
  for (auto* view : views) {
    if (!view) continue;
    reads = reads || Picture11(view, target);
    view->Release();
  }
  return census::SceneQuad(true, reads);
}

struct Samplers11 {
  struct Slot {
    ComPtr<ID3D11SamplerState> game, twin;
    int32_t bias = 0;

    void Refresh(ID3D11SamplerState* sampler, int32_t centi) {
      if (game.Get() == sampler && centi == bias) return;
      game = sampler;
      bias = centi;
      twin.Reset();
      if (!game) return;
      D3D11_SAMPLER_DESC desc;
      game->GetDesc(&desc);
      if (mip::Classify({.filter = uint32_t(desc.Filter),
                         .addressU = uint32_t(desc.AddressU), .addressV = uint32_t(desc.AddressV),
                         .addressW = uint32_t(desc.AddressW), .mipLodBias = desc.MipLODBias,
                         .minLod = desc.MinLOD, .maxLod = desc.MaxLOD}) != mip::Verdict::eBias) return;
      ComPtr<ID3D11Device> device;
      game->GetDevice(&device);
      desc.MipLODBias = mip::Biased(desc.MipLODBias, centi);
      if (FAILED(device->CreateSamplerState(&desc, &twin))) twin.Reset();
    }
  };
  std::array<Slot, D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT> slots;
  bool dirty = true;
  UINT first = 0, count = 0;
  ID3D11SamplerState* originals[D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT]{};
  ID3D11SamplerState* replacements[D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT]{};

  void Read(ID3D11DeviceContext* context, int32_t centi) {
    if (!std::exchange(dirty, false)) return;
    context->PSGetSamplers(0, UINT(slots.size()), originals);
    first = UINT(slots.size());
    count = 0;
    for (UINT i = 0; i < slots.size(); ++i) {
      auto& slot = slots[i];
      slot.Refresh(originals[i], centi);
      if (originals[i]) originals[i]->Release();
      replacements[i] = slot.twin ? slot.twin.Get() : slot.game.Get();
      if (slot.twin) {
        first = std::min(first, i);
        count = i + 1 - first;
      }
    }
  }
};

// Draw only through the original immediate context. Restore before returning
// so subsequent game, camera, graph, pass and UI callbacks see the game state.
struct __declspec(uuid("9c1a80a0-4784-409d-9f64-f277ff35d8b3")) Draw11 {
  Samplers11 samplers;
  std::weak_ptr<Run> run;
  uint64_t depth = 0;
  bool dirty = true;

  template <class Draw>
  bool Apply(api::command_list* list, const std::shared_ptr<Run>& frame, uint32_t vertices, uint32_t instances, Draw draw) {
    if (frame->queue->get_immediate_command_list() != list) return false;
    auto* context = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(list->get_native()));
    const auto& plan = frame->plan;
    if (frame != run.lock()) {
      run = frame;
      dirty = samplers.dirty = true;
    }
    if (plan.jitter && std::exchange(dirty, false)) {
      ComPtr<ID3D11DepthStencilView> view;
      context->OMGetRenderTargets(0, nullptr, &view);
      depth = 0;
      if (view) {
        dx11::discovery::ViewReader reader;
        reader.reuse = true;
        dx11::Surface surface;
        if (reader.Read<D3D11_DEPTH_STENCIL_VIEW_DESC>(view.Get(), D3D11_DSV_DIMENSION_TEXTURE2D,
                {.width = frame->target.width, .height = frame->target.height}, 0, &surface)) depth = surface.id;
      }
    }
    if (plan.bias) samplers.Read(context, plan.bias);
    const bool bias = plan.bias && samplers.count;
    api::viewport game[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{}, moved[std::size(game)]{};
    UINT count = UINT(std::size(game));
    bool shift = false;
    if (plan.jitter && depth == frame->target.depth
        && (!census::FullscreenDraw(vertices, instances) || SceneQuad11(context, frame->target))) {
      static_assert(sizeof(api::viewport) == sizeof(D3D11_VIEWPORT));
      context->RSGetViewports(&count, reinterpret_cast<D3D11_VIEWPORT*>(game));
      shift = count <= std::size(game) && Move(*frame, count, game, moved);
    }
    if (!shift && !bias) return false;
    if (shift) list->bind_viewports(0, count, moved);
    if (bias) context->PSSetSamplers(samplers.first, samplers.count, samplers.replacements + samplers.first);
    draw();
    if (bias) context->PSSetSamplers(samplers.first, samplers.count, samplers.originals + samplers.first);
    if (shift) {
      list->bind_viewports(0, count, game);
      frame->Submit(Sample(*frame));
    }
    return true;
  }
};

struct __declspec(uuid("0299c160-3ce7-471c-a149-e00c5daf5801")) List12 {
  std::array<api::viewport, D3D12_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> game{};
  uint32_t count = 0;
  uint64_t depth = 0;
  Raster applied, draws;
  std::weak_ptr<Run> active;

  void Release() noexcept {
    if (applied) shifted_lists.fetch_sub(1, std::memory_order_release);
    applied = {};
    active.reset();
  }

  ~List12() { Release(); }

  void Apply(api::command_list* list, const std::shared_ptr<Run>& run) {
    std::array<api::viewport, D3D12_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> moved;
    if (run && run->plan.jitter && depth == run->target.depth && Move(*run, count, game.data(), moved.data())) {
      const auto next = Sample(*run);
      if (!applied || applied.u != next.u || applied.v != next.v || applied.depth != next.depth) {
        list->bind_viewports(0, count, moved.data());
        if (!applied) shifted_lists.fetch_add(1, std::memory_order_release);
        applied = next;
      }
      active = run;
    } else if (applied) {
      list->bind_viewports(0, count, game.data());
      Release();
    }
  }
};

template <typename T>
inline T* Ensure(api::api_object* object) noexcept {
  if (auto* data = object->get_private_data<T>()) return data;
  try {
    return object->create_private_data<T>();
  } catch (const std::bad_alloc&) {
    return nullptr;
  }
}

inline void OnDescriptors(api::command_list* list, api::shader_stage stages, api::pipeline_layout,
                          uint32_t, const api::descriptor_table_update& update) noexcept {
  if (update.type == api::descriptor_type::sampler && (stages & api::shader_stage::pixel) != api::shader_stage{}
      && running.load(std::memory_order_relaxed) && list->get_device()->get_api() == api::device_api::d3d11) {
    if (auto* data = list->get_private_data<Draw11>()) data->samplers.dirty = true;
  }
}

inline void OnTargets(api::command_list* list, uint32_t, const api::resource_view*, api::resource_view dsv) noexcept {
  if (!running.load(std::memory_order_relaxed) && !shifted_lists.load(std::memory_order_relaxed)) return;
  auto* device = list->get_device();
  if (device->get_api() == api::device_api::d3d11) {
    if (auto* data = list->get_private_data<Draw11>()) data->dirty = true;
    return;
  }
  if (device->get_api() != api::device_api::d3d12) return;
  const auto run = Current(device);
  if (auto* data = run && run->plan.jitter ? Ensure<List12>(list) : list->get_private_data<List12>()) {
    data->depth = dsv.handle && run ? device->get_resource_from_view(dsv).handle : 0;
    data->Apply(list, run);
  }
}

inline void OnViewports(api::command_list* list, uint32_t first, uint32_t count, const api::viewport* views) noexcept {
  if ((!running.load(std::memory_order_relaxed) && !shifted_lists.load(std::memory_order_relaxed))
      || list->get_device()->get_api() != api::device_api::d3d12) return;
  const auto run = Current(list->get_device());
  if (auto* data = run && run->plan.jitter ? Ensure<List12>(list) : list->get_private_data<List12>()) {
    data->Release();
    data->count = !first && views && count <= data->game.size() ? count : 0;
    if (data->count) std::copy_n(views, count, data->game.begin());
    data->Apply(list, run);
  }
}

inline void OnBegin(api::command_list* list, uint32_t, const api::render_pass_render_target_desc*,
                    const api::render_pass_depth_stencil_desc* depth) noexcept {
  OnTargets(list, 0, nullptr, depth ? depth->view : api::resource_view{});
}

inline void OnEnd(api::command_list* list) noexcept { OnTargets(list, 0, nullptr, {}); }

template <class Draw>
inline bool Render(api::command_list* list, uint32_t vertices, uint32_t instances, Draw draw) noexcept {
  if ((!running.load(std::memory_order_relaxed) && !shifted_lists.load(std::memory_order_relaxed))
      || !vertices || !instances) return false;
  auto* device = list->get_device();
  if (device->get_api() == api::device_api::d3d11) {
    if (const auto run = Current(device)) {
      if (auto* data = Ensure<Draw11>(list)) return data->Apply(list, run, vertices, instances, draw);
    }
  } else if (device->get_api() == api::device_api::d3d12) {
    if (auto* data = list->get_private_data<List12>(); data && data->applied) {
      if (const auto active = data->active.lock(); !active || !active->Active()) data->Apply(list, Current(device));
      if (data->applied) data->draws.Merge(data->applied);
    }
  }
  return false;
}

inline bool OnDraw(api::command_list* list, uint32_t count, uint32_t instances, uint32_t first, uint32_t start) noexcept {
  return Render(list, count, instances, [&] { list->draw(count, instances, first, start); });
}

inline bool OnIndexed(api::command_list* list, uint32_t count, uint32_t instances, uint32_t first, int32_t base,
                      uint32_t start) noexcept {
  return Render(list, count, instances, [&] { list->draw_indexed(count, instances, first, base, start); });
}

inline bool OnIndirect(api::command_list* list, api::indirect_command command, api::resource args, uint64_t offset,
                       uint32_t count, uint32_t stride) noexcept {
  if (command != api::indirect_command::draw && command != api::indirect_command::draw_indexed) return false;
  return Render(list, UINT32_MAX, count, [&] { list->draw_or_dispatch_indirect(command, args, offset, count, stride); });
}

inline void OnExecute(api::command_queue* queue, api::command_list* list) noexcept {
  if (!running.load(std::memory_order_relaxed) || queue->get_device()->get_api() != api::device_api::d3d12) return;
  if (const auto* data = list->get_private_data<List12>(); data && data->draws.depth) {
    if (auto run = Current(queue->get_device()); run && queue == run->queue) run->Submit(data->draws);
  }
}

inline void OnClose(api::command_list* list) noexcept {
  if (auto* data = list->get_private_data<List12>()) data->Release();
}

inline void OnReset(api::command_list* list) noexcept {
  if (auto* data = list->get_private_data<List12>()) {
    data->Release();
    data->count = 0;
    data->depth = 0;
    data->draws = {};
  }
}

inline void OnDestroy(api::command_list* list) noexcept {
  if (list->get_private_data<List12>()) list->destroy_private_data<List12>();
  if (list->get_private_data<Draw11>()) list->destroy_private_data<Draw11>();
}

inline void OnDestroyDevice(api::device* device) noexcept {
  if (device->get_private_data<Window>()) device->destroy_private_data<Window>();
}

}  // namespace internal

class Control {
 public:
  // Called only for a new application base, never interpolated presents.
  void Begin(uint64_t generation) {
    previous_ = sample_;
    sample_ = {};
    game_taa = false;
    if (run_) {
      run_->Stop();
      if (run_->generation == generation && scene_feed::Enabled()) {
        std::lock_guard lock(run_->mutex);
        sample_ = run_->submitted;
      }
      run_.reset();
    }
    if (!scene_feed::Enabled() || generation_ != generation) {
      planner_ = {};
      previous_ = {};
    }
    generation_ = generation;
  }

  Raster Applied(uint64_t depth) const noexcept {
    return scene_feed::Enabled() && generation_ == scene_feed::Generation() && (!depth || depth == sample_.depth)
        ? sample_ : Raster{};
  }

  Raster Previous(uint64_t depth) const noexcept {
    return previous_.depth == depth && previous_ ? previous_ : Raster{};
  }

  void Delivered(api::command_queue* queue, Target target, Request request) noexcept {
    if (!scene_feed::Enabled() || generation_ != scene_feed::Generation() || run_) return;
    request.allow_jitter &= target.depth && target.width && target.height;
    request.game_taa |= game_taa;
    const auto plan = planner_.Next(request, sample_.mixed);
    if (!plan.jitter && !plan.bias) return;
    if (auto* window = internal::Ensure<internal::Window>(queue->get_device())) {
      try {
        run_ = std::make_shared<internal::Run>(queue, std::move(target), plan);
        window->current.store(run_);
      } catch (const std::bad_alloc&) {
        return;
      }
    }
  }

  bool game_taa = false;

 private:
  std::shared_ptr<internal::Run> run_;
  Planner planner_;
  uint64_t generation_ = 0;
  Raster sample_, previous_;
};

inline void Events(bool install) {
  using Event = reshade::addon_event;
#define NR_NEXUS_RENDER_EVENT(name, callback) \
  if (install) reshade::register_event<Event::name>(&internal::callback); \
  else reshade::unregister_event<Event::name>(&internal::callback)
  NR_NEXUS_RENDER_EVENT(bind_render_targets_and_depth_stencil, OnTargets);
  NR_NEXUS_RENDER_EVENT(bind_viewports, OnViewports);
  NR_NEXUS_RENDER_EVENT(begin_render_pass, OnBegin);
  NR_NEXUS_RENDER_EVENT(end_render_pass, OnEnd);
  NR_NEXUS_RENDER_EVENT(push_descriptors, OnDescriptors);
  NR_NEXUS_RENDER_EVENT(draw, OnDraw);
  NR_NEXUS_RENDER_EVENT(draw_indexed, OnIndexed);
  NR_NEXUS_RENDER_EVENT(draw_or_dispatch_indirect, OnIndirect);
  NR_NEXUS_RENDER_EVENT(execute_command_list, OnExecute);
  NR_NEXUS_RENDER_EVENT(close_command_list, OnClose);
  NR_NEXUS_RENDER_EVENT(reset_command_list, OnReset);
  NR_NEXUS_RENDER_EVENT(destroy_command_list, OnDestroy);
  NR_NEXUS_RENDER_EVENT(destroy_device, OnDestroyDevice);
#undef NR_NEXUS_RENDER_EVENT
}

}  // namespace renodx::addons::dlss5::scene_feed::render
