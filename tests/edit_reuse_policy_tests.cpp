/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#include <array>
#include <cstdint>
#include <iostream>
#include <span>
#include <string_view>

#include <edit_reuse_policy.hpp>

int main() {
  namespace policy = renodx::addons::dlss5::internal::edit_reuse_policy;
  using Block = renodx::addons::dlss5::internal::EditReuseBlock;
  using policy::Anchors;
  constexpr policy::Layer full_layer{.transfer_strength = 1.f, .color_strength = 1.f,
      .working_width = 16, .working_height = 16, .full_width = 16, .full_height = 16};
  uint32_t cases = 0;
  uint32_t failures = 0;
  const auto check = [&](std::string_view name, std::span<const policy::Layer> layers, uint32_t encoding,
                         Anchors anchors, Block reason = Block::NONE, bool suspended = false) {
    ++cases;
    const auto decision = policy::DecideGroup(layers, encoding);
    if (decision.anchors != anchors || decision.reason != reason || decision.suspend_accumulation != suspended) {
      ++failures;
      std::cerr << "FAIL edit reuse policy: " << name << '\n';
    }
  };

  std::array layers{full_layer, full_layer, full_layer, full_layer};
  check("spatial full group", std::span{layers}.first(2), 1, Anchors::TERMINAL);
  layers[1].working_width = layers[1].working_height = 12;
  check("spatial unequal grids", std::span{layers}.first(2), 1, Anchors::TERMINAL);
  for (uint32_t temporal_pass = 0; temporal_pass < 2; ++temporal_pass) {
    layers.fill(full_layer);
    layers[temporal_pass].temporal_look = true;
    check("one full temporal layer", std::span{layers}.first(2), 1, Anchors::PER_LAYER);
    for (uint32_t smaller_pass = 0; smaller_pass < 2; ++smaller_pass) {
      layers[smaller_pass].working_width = 12;
      check("mixed grid retains terminal reuse and suspends accumulation for the group", std::span{layers}.first(2), 1,
            Anchors::TERMINAL, Block::NONE, true);
      layers[smaller_pass].working_width = 16;
    }
  }
  layers.fill(full_layer);
  layers[0].temporal_look = layers[1].temporal_look = true;
  check("both temporal layers", std::span{layers}.first(2), 1, Anchors::PER_LAYER);
  layers[1].working_height = 12;
  check("a smaller height alone selects terminal reuse with accumulation suspended",
        std::span{layers}.first(2), 1, Anchors::TERMINAL, Block::NONE, true);
  layers.fill(full_layer);
  layers[0].transfer_strength = 0.f;
  layers[1].color_strength = 0.f;
  check("either real execution strength activates a layer", std::span{layers}.first(2), 1, Anchors::TERMINAL);
  layers[0].color_strength = 0.f;
  check("inactive first layer", std::span{layers}.first(2), 1, Anchors::NONE, Block::PASSES);
  layers.fill(full_layer);
  layers[1].transfer_strength = layers[1].color_strength = 0.f;
  check("inactive tail layer", std::span{layers}.first(2), 1, Anchors::NONE, Block::PASSES);
  check("inactive reason precedes encoding", std::span{layers}.first(2), 4, Anchors::NONE, Block::PASSES);
  layers.fill(full_layer);
  check("PQ group retains per-frame fallback", std::span{layers}.first(2), 4, Anchors::NONE, Block::GEOMETRY);
  check("SDR group retains per-frame fallback", std::span{layers}.first(2), 3, Anchors::NONE, Block::GEOMETRY);
  layers[2] = {.temporal_look = true, .working_width = 12, .full_width = 16};
  layers[3] = {};
  check("dormant layers are outside the active group", std::span{layers}.first(2), 1, Anchors::TERMINAL);
  layers[0].temporal_look = true;
  check("dormant layers do not affect temporal anchors", std::span{layers}.first(2), 1, Anchors::PER_LAYER);

  const auto check_source = [&](const policy::Source& source, bool expected, std::string_view name) {
    ++cases;
    if (policy::CanUseHistory(source) != expected) {
      ++failures;
      std::cerr << "FAIL edit reuse source: " << name << '\n';
    }
  };
  constexpr policy::Source current_source{.generation = 3, .sequence = 8, .current_color = true, .ordered = true};
  check_source(current_source, true, "current ordered producer can share the history rule");
  auto source = current_source;
  source.generation = 0;
  check_source(source, false, "unregistered generation cannot acquire history");
  source = current_source;
  source.sequence = 0;
  check_source(source, false, "missing producer frame cannot acquire history");
  source = current_source;
  source.current_color = false;
  check_source(source, false, "stale or unrelated color cannot acquire history");
  source = current_source;
  source.ordered = false;
  check_source(source, false, "a routing decision cannot replace producer order");

  if (failures != 0) return 1;
  std::cout << "PASS edit reuse policy evidence=CPU cases=" << cases << '\n';
  return 0;
}
