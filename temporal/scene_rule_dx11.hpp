/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <cstdint>
#include <cstring>

#include "../third_party/mfg-unlocker/source/native/scene_feed/scene_graph.h"
#include "scene_inputs_dx11.hpp"
#include "scene_rule.hpp"

namespace renodx::addons::dlss5::scene_feed::dx11::discovery {

// The two hash namespaces name the same bytecode. Graph::Describe's shape
// also includes this frame's history, which is not a persistent binding.
struct BindingLayout {
  uint64_t primary = 0, upstream = 0;

  // The history tracker already visits every typed view. Fold both hash
  // namespaces into that walk, even when D and stencil share a resource.
  template <class Observe>
  static BindingLayout Visit(const Pass& pass, bool identify, Observe observe) noexcept {
    using ::scene_feed::graph::Mix;
    const auto seed = [&](uint32_t algorithm, uint32_t identity) {
      auto hash = Mix(1469598103934665603ull, algorithm);
      hash = Mix(hash, identity);
      hash = Mix(hash, pass.compute);
      hash = Mix(hash, pass.input_count);
      return Mix(hash, pass.output_count);
    };
    const bool crc = identify && pass.shader.reflected && pass.shader.crc32 && database::Ready();
    const bool fnv = crc && pass.shader.taa_fnv32;
    BindingLayout result{(crc ? seed(1, pass.shader.crc32) : 0), (fnv ? seed(2, pass.shader.taa_fnv32) : 0)};
    const auto add = [&](const Surface& surface) {
      const auto binding = (uint64_t{surface.slot} << 32) | uint32_t(surface.format);
      observe(surface, binding);
      if (crc) result.primary = Mix(result.primary, binding);
      if (fnv) result.upstream = Mix(result.upstream, binding);
    };
    for (uint32_t i = 0; i < pass.input_count; ++i) add(pass.inputs[i]);
    for (uint32_t i = 0; i < pass.output_count; ++i) add(pass.outputs[i]);
    return result;
  }

  static BindingLayout Of(const Pass& pass) noexcept {
    return Visit(pass, true, [](const Surface&, uint64_t) {});
  }
};

// A slot recipe knows only where to look. The graph still owns writes,
// the previous output, display association and the lifetime of each view.
struct BindingRule {
  database::Key key;
  uint64_t primary = 0;
  const char* name = nullptr;
  uint32_t slot = UINT32_MAX, output = UINT32_MAX, index = UINT32_MAX;
  uint32_t observed = UINT32_MAX, destination = UINT32_MAX;
  database::State state = database::State::UNKNOWN;
  database::Evidence sent = database::Evidence::LOOKUP;

  void Read(BindingLayout layout, const char* method, database::Field field, DXGI_FORMAT format,
            const char* value, uint32_t slots = D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT) noexcept {
    if (primary == layout.primary && key.format == uint32_t(format)) return;
    *this = {};
    if (!layout.primary || !format) return;
    primary = layout.primary;
    name = value;
    key = {.api = database::Api::DX11, .field = field, .format = uint32_t(format),
           .layout = primary, .method = method};
    const bool picture = field == database::Field::PASS;
    const auto read = [&](uint64_t fingerprint) {
      auto candidate = key;
      candidate.layout = fingerprint;
      const auto result = database::Lookup(candidate);
      const auto& recipe = result.recipe;
      if (!result.Known() || result.state <= state || recipe.count != (picture ? 2u : 1u)
          || std::memcmp(recipe.value, value, std::strlen(value) + 1) || recipe.words[0] >= slots
          || (picture && recipe.words[1] >= D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT)) return;
      key = candidate;
      state = result.state;
      slot = recipe.words[0];
      if (picture) {
        output = recipe.words[1];
      }
    };
    read(primary);
    if (layout.upstream && state != database::State::CONFIRMED) {
      read(layout.upstream);
    }
  }

  template <class Source>
  uint32_t Index(uint32_t count, const Source& input) noexcept {
    if (slot == UINT32_MAX) return count;
    if (index < count && input(index).slot == slot) return index;
    index = 0;
    while (index < count && input(index).slot != slot) ++index;
    return index;
  }

  bool Direct(uint32_t source) const noexcept {
    return state == database::State::CONFIRMED && source == slot;
  }

  void Select(uint32_t source, uint32_t target = UINT32_MAX) noexcept {
    if (source == observed && target == destination) return;
    observed = source;
    destination = target;
    sent = database::Evidence::LOOKUP;
  }

  void Report(database::Evidence evidence) noexcept {
    using enum database::Evidence;
    if (!primary || observed == UINT32_MAX || sent == PROVEN || sent == evidence) return;
    if (state == database::State::CONFIRMED && (evidence != PROVEN || (slot == observed && output == destination))) return;
    database::Recipe recipe;
    recipe.Set(name);
    recipe.count = (destination == UINT32_MAX ? 1u : 2u);
    if (state == database::State::CONFIRMED) {
      // Missing views are not contradictions. Only a different binding
      // proven on this exact layout can retire a confirmed reading.
      recipe.words[0] = slot;
      if (recipe.count == 2) {
        recipe.words[1] = output;
      }
      database::Record(key, recipe, CONTRADICTION);
      state = database::State::UNKNOWN;
      slot = output = UINT32_MAX;
    }
    recipe.words[0] = observed;
    if (recipe.count == 2) {
      recipe.words[1] = destination;
    }
    database::Record(key, recipe, evidence);
    sent = evidence;
    if (evidence == PROVEN) {
      // Local evidence may promote this slot immediately. Refresh on that
      // edge only; an old or differently shaped answer cannot replace it.
      const auto update = database::Lookup(key);
      if (update.Known() && update.recipe.count == recipe.count
          && !std::memcmp(update.recipe.value, name, std::strlen(name) + 1)
          && update.recipe.words[0] == observed && (recipe.count == 1 || update.recipe.words[1] == destination)) {
        state = update.state;
        slot = observed;
        output = destination;
      }
    }
  }
};

}  // namespace renodx::addons::dlss5::scene_feed::dx11::discovery
