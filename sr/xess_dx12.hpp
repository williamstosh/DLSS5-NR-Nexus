/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d12.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <new>
#include <shared_mutex>
#include <utility>

#include "../../utils/data.hpp"
#include "../third_party/mfg-unlocker/source/native/game_inputs/game_inputs_abi.h"
#include "frame_dx12.hpp"
#include "original_dx12.hpp"
#include "provider_activity.hpp"
#include "xess_common.hpp"

namespace renodx::addons::dlss5::sr::xess {
namespace internal {

struct Execution {
  ID3D12Resource* color;
  ID3D12Resource* motion;
  ID3D12Resource* depth;
  ID3D12Resource* exposure;
  ID3D12Resource* mask;
  ID3D12Resource* output;
  float jitter_x, jitter_y;
  float exposure_scale;
  uint32_t reset;
  Point render;
  Point color_base, motion_base, depth_base, mask_base, reserved, output_base;
  ID3D12DescriptorHeap* heap;
  uint32_t heap_offset;
};

static_assert(sizeof(Execution) == 136 && offsetof(Execution, output) == 40
              && offsetof(Execution, reset) == 60 && offsetof(Execution, output_base) == 112);

inline ModuleHooks<8, 2> hooks;
inline ModuleHooks<0, 1, std::nullptr_t> creation;
static_assert(JITTERED_MOTION == game_inputs::abi::xess::kJitteredMv);
struct Entry : History {
  std::shared_ptr<provider_activity::OriginalContext12> original12;
  HMODULE module = nullptr;
  RetireFn retire = nullptr;
  bool dispatched = false;
};
inline utils::data::ParallelFlatHashMap<uintptr_t, Entry, std::shared_mutex> history;

inline void Destroyed(HMODULE module, uintptr_t context) noexcept {
  RetireFn retire = nullptr;
  history.erase_if(context, [&](const auto& entry) {
    if (entry.second.module != module) return false;
    if (entry.second.dispatched) retire = entry.second.retire;
    return true;
  });
  if (retire) retire(Source::XESS, context);
}

// A game may ask for the render size before Init. The query belongs to
// the context, whereas translation history ends on each successful Init.
inline void Reset(const decltype(hooks)::Table& slot, void* context, bool created) noexcept {
  const auto key = reinterpret_cast<uintptr_t>(context);
  Entry next;
  next.generation = slot.generation;
  next.original12 = provider_activity::OriginalContext12::Create();
  next.module = slot.module;
  next.retire = slot.retire;
  Entry previous;
  try {
    history.lazy_emplace_l(key, [&](auto& pair) {
      previous = pair.second;
      if (!created && previous.module == slot.module && previous.generation == slot.generation) {
        next.sizing = previous.sizing;
      }
      if (!next.sizing) next.sizing = sizing::Register(Source::XESS, Api::DX12, slot.module, context);
      pair.second = next;
    }, [&](const auto& construct) {
      next.sizing = sizing::Register(Source::XESS, Api::DX12, slot.module, context);
      construct(key, next);
    });
  } catch (const std::bad_alloc&) {
    return;
  }
  if (previous.dispatched) previous.retire(Source::XESS, key);
}

template <size_t Index>
int32_t Create(ID3D12Device* device, void** context) noexcept {
  const auto call = creation.slots[Index].Enter();
  const auto original = reinterpret_cast<int32_t (*)(ID3D12Device*, void**)>(call.slot.real[0]);
  if (!original) return ERROR_UNKNOWN;
  const ProviderCallScope scope;
  const auto result = original(device, context);
  if (call.ready && !scope.nested && result >= 0 && device && context && *context) {
    const auto slot = hooks.Find(call.slot.module);
    if (slot.module) Reset(slot, *context, true);
  }
  return result;
}

template <size_t Index>
int32_t Init(void* context, const Configuration* config) noexcept {
  const auto call = hooks.slots[Index].Enter();
  const auto& slot = call.slot;
  const auto original = reinterpret_cast<int32_t (*)(void*, const Configuration*)>(slot.real[1]);
  if (!original) return ERROR_UNKNOWN;
  const ProviderCallScope scope;
  const auto result = original(context, config);
  if (call.ready && !scope.nested && result >= 0) {
    hooks.Count(&ProviderCounters::created);
    if (context) Reset(slot, context, false);
  }
  return result;
}

template <size_t Index>
int32_t Execute(void* context, ID3D12GraphicsCommandList* commands, const Execution* input) noexcept {
  const auto call = hooks.slots[Index].Enter();
  const auto& slot = call.slot;
  const auto original = reinterpret_cast<int32_t (*)(void*, ID3D12GraphicsCommandList*, const Execution*)>(slot.real[0]);
  if (!original) return ERROR_UNKNOWN;
  const ProviderCallScope scope;
  if (!call.ready || scope.nested) return original(context, commands, input);

  hooks.Count(&ProviderCounters::calls);
  if (!context || !commands || !input) {
    hooks.Count(&ProviderCounters::invalid_input);
    hooks.Count(&ProviderCounters::forwarded);
    return original(context, commands, input);
  }
  const uintptr_t key = reinterpret_cast<uintptr_t>(context);
  Entry previous;
  bool registered = history.if_contains(key, [&](const auto& entry) { previous = entry.second; });
  if (registered && (previous.module != slot.module || previous.generation != slot.generation)) {
    Destroyed(previous.module, key);
    previous = {};
    registered = false;
  }
  const bool tracked = previous.dispatched;
  Configuration config{.output = previous.output, .flags = previous.flags};
  bool configured = tracked;
  const ResourceDx12 output{input->output, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                            input->output_base.x, input->output_base.y};
  const auto ticket = provider_activity::BeginOriginal12(previous.original12);
  const auto get_config = reinterpret_cast<int32_t (*)(void*, Configuration*)>(slot.optional[0]);
  Scales scales;
  Scales original_scales;
  bool read_scales = false;
  constexpr auto READ = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  const auto describe = [&](const Execution* request, bool textured, bool masked) {
    return FrameDx12{
      .source = Source::XESS,
      .context = key,
      .command_list = commands,
      .color = {request->color, READ, request->color_base.x, request->color_base.y},
      .motion = {request->motion, READ, request->motion_base.x, request->motion_base.y},
      .depth = {request->depth, READ, request->depth_base.x, request->depth_base.y},
      .exposure = {(textured ? request->exposure : nullptr), READ},
      .bias = {(masked ? request->mask : nullptr), READ, request->mask_base.x, request->mask_base.y},
      .output = output,
      .render_width = request->render.x,
      .render_height = request->render.y,
      .output_width = config.output.x,
      .output_height = config.output.y,
      .jitter_x = request->jitter_x * scales.jitter_x,
      .jitter_y = request->jitter_y * scales.jitter_y,
      .mv_scale_x = scales.motion_x,
      .mv_scale_y = scales.motion_y,
      .exposure_scale = scales.Exposure(config.flags, request->exposure_scale),
      .game_mode = previous.game_mode,
      .hdr = (config.flags & LDR_COLOR) == 0,
      .auto_exposure = (config.flags & AUTO_EXPOSURE) != 0,
      .motion_low_res = (config.flags & HIGH_RES_MOTION) == 0,
      .motion_jittered = (config.flags & JITTERED_MOTION) != 0,
      .depth_inverted = (config.flags & INVERTED_DEPTH) != 0,
      .dynamic_resolution = previous.dynamic_resolution,
      .reset = request->reset != 0,
      .size_owner = previous.sizing ? previous.sizing->id : 0,
    };
  };
  const auto forward = [&](const Execution* request) {
    hooks.Count(&ProviderCounters::forwarded);
    const auto result = original(context, commands, request);
    if (result >= 0 && configured && output.resource && config.output.x && config.output.y) {
      const auto render = request->render;
      const bool known = request->color && render.x && render.y
          && render.x <= config.output.x && render.y <= config.output.y;
      if (render.x && render.y && render.x <= config.output.x && render.y <= config.output.y
          && ticket.configuration) {
        auto frame = describe(request, false, false);
        frame.jitter_x = request->jitter_x * original_scales.jitter_x;
        frame.jitter_y = request->jitter_y * original_scales.jitter_y;
        frame.mv_scale_x = original_scales.motion_x;
        frame.mv_scale_y = original_scales.motion_y;
        provider_activity::FilterOriginalMotion12(frame);
        if (provider_activity::ObserveOriginal12(frame, ticket)) return result;
      }
      provider_activity::Observe(FrameDx12{.source = Source::XESS, .context = key, .command_list = commands,
                                           .output = output, .render_width = known ? render.x : 0,
                                           .render_height = known ? render.y : 0, .output_width = config.output.x,
                                           .output_height = config.output.y});
    }
    return result;
  };
  const auto update = [&](DispatchResult result, bool retire = false) {
    bool retired = false;
    history.modify_if(key, [&](auto& entry) {
      if (entry.second.generation != slot.generation || entry.second.sizing != previous.sizing) return;
      entry.second.last = result;
      if (retire) retired = std::exchange(entry.second.dispatched, false);
    });
    if (retired) slot.retire(Source::XESS, key);
  };
  const auto fallback = [&] {
    if (previous.last == DispatchResult::BYPASS) return forward(input);
    auto restart = *input;
    restart.reset = 1;
    const auto result = forward(&restart);
    if (result < 0) {
      update(DispatchResult::FAILED);
    } else if (previous.last == DispatchResult::SUCCESS) {
      update(DispatchResult::BYPASS, true);
    } else {
      // The runtime remembers a failed evaluation for this feature key.
      // Retiring it on the recovery frame would retry the same failure.
      update(DispatchResult::BYPASS);
    }
    return result;
  };
  const bool requested = slot.enabled();
  if (requested || ticket.configuration) {
    if (!tracked) configured = get_config && get_config(context, &config) == 0;
    const auto* api = slot.optional.data() + 1;
    read_scales = requested && configured && scales.Read(context, api, config.flags, input->render, config.output);
    if (configured && ticket.configuration) {
      if (read_scales) {
        original_scales = scales;
      } else {
        using Pair = int32_t (*)(void*, float*, float*);
        const auto read = [&](size_t index, float& x, float& y) {
          const auto getter = reinterpret_cast<Pair>(api[index]);
          if (getter ? getter(context, &x, &y) != 0 : api[index + 3] != nullptr) {
            x = y = std::numeric_limits<float>::quiet_NaN();
          }
        };
        read(0, original_scales.jitter_x, original_scales.jitter_y);
        if (input->motion) {
          read(1, original_scales.motion_x, original_scales.motion_y);
          if ((config.flags & NDC_VELOCITY) != 0) {
            const auto grid = (config.flags & HIGH_RES_MOTION) ? config.output : input->render;
            original_scales.motion_x *= static_cast<float>(grid.x) * 0.5f;
            original_scales.motion_y *= static_cast<float>(grid.y) * -0.5f;
          }
        }
      }
    }
  }
  if (!requested) return fallback();

  // Initialization is fixed until a successful re-init. Scale setters can
  // change at any time, including after the first replacement.
  if (!configured || !read_scales) {
    hooks.Count(&ProviderCounters::unknown_context);
    return fallback();
  }
  const bool automatic = (config.flags & AUTO_EXPOSURE) != 0;
  const bool textured = !automatic && (config.flags & EXPOSURE_TEXTURE) != 0;
  const bool masked = (config.flags & RESPONSIVE_MASK) != 0;
  // XeSS accepts dilated full-resolution motion without a depth texture.
  // That invocation lacks the depth required by the DLSS/NR input path.
  if (!input->color || !input->motion || !input->depth || !input->output
      || (textured && !input->exposure) || (masked && !input->mask)
      || !std::isfinite(scales.multiplier) || scales.multiplier <= 0.f) {
    hooks.Count(&ProviderCounters::invalid_input);
    return fallback();
  }
  if (!tracked) {
    previous.generation = slot.generation;
    previous.module = slot.module;
    previous.retire = slot.retire;
    if (!registered) {
      previous.sizing = sizing::Register(Source::XESS, Api::DX12, slot.module, context);
      previous.original12 = provider_activity::OriginalContext12::Create();
    }
    previous.dispatched = true;
    previous.dynamic_resolution = true;
    Describe(previous, context, config, slot.optional[7]);
    if (registered) {
      bool updated = false;
      history.modify_if(key, [&](auto& entry) {
        if (entry.second.generation != slot.generation || entry.second.sizing != previous.sizing) return;
        entry.second = previous;
        updated = true;
      });
      if (!updated) return fallback();
    } else {
      try {
        history.try_emplace(key, previous);
      } catch (const std::bad_alloc&) {
        return fallback();
      }
    }
  }
  auto frame = describe(input, textured, masked);
  frame.reset |= previous.last != DispatchResult::SUCCESS;
  hooks.Count(&ProviderCounters::attempted);
  const auto result = slot.dispatch(frame);
  if (result == DispatchResult::BYPASS) return fallback();
  if (previous.last != result) update(result);
  if (result == DispatchResult::SUCCESS) {
    hooks.Count(&ProviderCounters::replaced);
    return 0;
  }
  hooks.Count(&ProviderCounters::failed);
  return ERROR_UNKNOWN;
}

}  // namespace internal

inline bool Install(HMODULE module, DispatchFn dispatch, RetireFn retire, EnabledFn requested) noexcept {
  if (!module || !dispatch || !retire || !GetProcAddress(module, "xessD3D12Init")
      || !GetProcAddress(module, "xessD3D12Execute")
      || !internal::destruction::Install(internal::destruction::Backend::DX12, module, internal::Destroyed, requested)) return false;
  constexpr auto queries = [] {
    std::array<const char*, 8> names{"xessD3D12GetInitParams"};
    for (size_t i = 0; i < internal::QUERIES.size(); ++i) names[i + 1] = internal::QUERIES[i];
    return names;
  }();
  const bool installed = internal::hooks.Install(module, dispatch, retire, requested,
      {"xessD3D12Execute", "xessD3D12Init"}, queries,
      []<size_t Index>() {
        return std::array{reinterpret_cast<void*>(&internal::Execute<Index>),
                          reinterpret_cast<void*>(&internal::Init<Index>)};
      });
  // Keep late attachment and SDK wrappers without the creation export usable.
  if (installed && GetProcAddress(module, "xessD3D12CreateContext")) {
    internal::creation.Install(module, nullptr, nullptr, requested, {"xessD3D12CreateContext"}, {},
        []<size_t Index>() { return std::array{reinterpret_cast<void*>(&internal::Create<Index>)}; });
  }
  return installed;
}

inline void Sweep() noexcept {
  internal::creation.Sweep();
  internal::destruction::hooks.Sweep();
  internal::hooks.Sweep(&internal::history, Source::XESS, [](const auto& entry) {
    return std::pair{entry.second.generation, entry.second.dispatched ? entry.first : uintptr_t{0}};
  });
}

inline void Uninstall() noexcept {
  internal::creation.Uninstall();
  internal::hooks.Uninstall();
  internal::destruction::Uninstall(internal::destruction::Backend::DX12);
  internal::history.clear();
}

}  // namespace renodx::addons::dlss5::sr::xess
