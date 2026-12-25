/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <cstdint>
#include <unordered_set>

namespace renodx::addons::dlss5::temporal_backend::frayxel::roi {

// Access is serialized by the caller. Only a uniquely registered standalone
// Frayxel window may receive an arm; game-native or unrelated streams cannot
// steal a request. Module-local by design.
class Owners {
 public:
  bool Register(uintptr_t producer) {
    return producer && owners_.insert(producer).second;
  }
  void Unregister(uintptr_t producer) noexcept { owners_.erase(producer); }
  uintptr_t Unique() const noexcept { return owners_.size() == 1 ? *owners_.begin() : 0; }

 private:
  std::unordered_set<uintptr_t> owners_;
};

inline Owners owners;
}  // namespace renodx::addons::dlss5::temporal_backend::frayxel::roi
