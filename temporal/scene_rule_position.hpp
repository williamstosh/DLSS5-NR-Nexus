/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "scene_rule.hpp"

namespace renodx::addons::dlss5::scene_feed::database {

// The binding owns the lookup. A different positively identified reading
// can contradict a position. A gap, a camera cut or a late copy cannot.
template <size_t N>
struct Position {
  static_assert(N <= Recipe{}.words.size());
  using Words = std::array<uint32_t, N>;

  Key key;
  Words words{};
  State state = State::UNKNOWN;
  bool proven = false;
  bool Known() const noexcept { return state != State::UNKNOWN; }
  bool Direct() const noexcept { return state == State::CONFIRMED; }

  void Select(Key next) noexcept {
    if (key.layout == next.layout && key.format == next.format && key.api == next.api && key.route == next.route
        && key.field == next.field && key.method && std::strcmp(key.method, next.method) == 0) return;
    *this = {.key = next};
    const auto reading = Lookup(key);
    if (reading.Known() && reading.recipe.count == N
        && std::strncmp(reading.recipe.value, key.method, sizeof(reading.recipe.value)) == 0) {
      state = reading.state;
      std::copy_n(reading.recipe.words.begin(), N, words.begin());
    }
  }

  void Observe(Words actual, bool verified) noexcept {
    if (!key.method || (Known() && actual == words && (!verified || proven))) return;
    Recipe recipe{.count = N};
    recipe.Set(key.method);
    if (Known() && actual != words) {
      if (!verified) return;
      std::copy(words.begin(), words.end(), recipe.words.begin());
      Record(key, recipe, Evidence::CONTRADICTION);
      state = State::UNKNOWN;
      proven = false;
    }
    std::copy(actual.begin(), actual.end(), recipe.words.begin());
    if (!Known()) {
      words = actual;
      state = State::LEARNING;
      Record(key, recipe, Evidence::LOCATED);
    }
    if (verified && !proven) {
      proven = true;
      Record(key, recipe, Evidence::PROVEN);
      if (!Direct()) {
        // Only the catalog can promote a reader. A proof is a natural
        // synchronization point, even on a layout that never changes.
        const auto reading = Lookup(key);
        if (reading.Direct() && reading.recipe.count == N
            && std::strncmp(reading.recipe.value, key.method, sizeof(reading.recipe.value)) == 0
            && std::equal(words.begin(), words.end(), reading.recipe.words.begin())) {
          state = State::CONFIRMED;
        }
      }
    }
  }
};

}  // namespace renodx::addons::dlss5::scene_feed::database
