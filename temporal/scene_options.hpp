/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <atomic>

namespace renodx::addons::dlss5::scene_feed {

// Shader registration can run before the first presentation or Bridge frame.
inline std::atomic_bool enabled{true};
inline bool Enabled() noexcept { return enabled.load(std::memory_order_acquire); }

// Independent refinements of the upstream solver and interface detector.
// Discovery owns their execution. Toggling discovery preserves both preferences.
inline std::atomic_bool picture_layers{false};
inline std::atomic_bool interface_stands{false};

inline bool PictureLayers() noexcept { return picture_layers.load(std::memory_order_relaxed); }
inline bool InterfaceStands() noexcept { return interface_stands.load(std::memory_order_relaxed); }

}  // namespace renodx::addons::dlss5::scene_feed
