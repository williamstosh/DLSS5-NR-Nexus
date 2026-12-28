/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <memory>

#include "../temporal_backend_api.hpp"

namespace scene_feed::live_policy {
struct Settings;
}

namespace renodx::addons::dlss5::temporal_backend::dx12 {

// Kept with the guide stream. The host may record several windows on
// one device, each with its own source history and queue retirement.
class SceneComposer {
 public:
  bool Record(ID3D12Device* device, const FrameDx12& frame, const SceneMotionDx12* scene,
              uint64_t discovery_generation, SceneCompositionDx12* output, const SparseMotionDx12* sparse = nullptr,
              CompositionSourceDx12 source = {}, const ::scene_feed::live_policy::Settings* options = nullptr,
              uint32_t flags = 0) noexcept;
  void Submitted(ID3D12CommandQueue* queue) noexcept;
  bool ReadGeneratorCamera(uint64_t generation, uint64_t sequence, SceneGeneratorCameraDx12* output) const noexcept;
  bool IsPictureInput(const FrameDx12& frame) const noexcept;

 private:
  struct State;
  std::shared_ptr<State> state_;
};

}  // namespace renodx::addons::dlss5::temporal_backend::dx12
