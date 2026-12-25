/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include "vfg_portable_client_dx12.hpp"

namespace renodx::addons::dlss5::temporal_backend::vfg {

// The pacing workers lease the same images and publication fences regardless
// of provider. Low retains the CUDA model: there is no matching portable graph.
inline bool UsesPortableBackend(uint32_t requested, uint32_t model) noexcept {
  return requested == 1 && (model == 1 || model == 2);
}

struct PairIdentity {
  uint64_t epoch = 0, previous = 0, current = 0, previous_color = 0, current_color = 0;
  bool clean = false;
};

class Inference {
 public:
  static std::unique_ptr<Inference> Create(const CreateInfo& info, uint32_t backend, Error* error, bool* graphics) {
    auto result = std::make_unique<Inference>();
    if (UsesPortableBackend(backend, info.model)) {
      *graphics = false;
      result->portable_ = std::make_unique<portable::Client>();
      *error = result->portable_->Initialize(info, portable::InstalledPaths(info));
      if (!error->Ok()) return nullptr;
    } else {
      result->cuda_ = Generator::Create(info, error, graphics);
      if (!result->cuda_) return nullptr;
    }
    return result;
  }
  uint32_t Backend() const noexcept { return portable_ ? 1u : 0u; }
  SlotView InputSlot(uint32_t i) const noexcept { return portable_ ? portable_->InputSlot(i) : cuda_->InputSlot(i); }
  SlotView OutputSlot(uint32_t i) const noexcept { return portable_ ? portable_->OutputSlot(i) : cuda_->OutputSlot(i); }
  ID3D12Fence* InputFence() const noexcept { return portable_ ? portable_->InputFence() : cuda_->InputFence(); }
  ID3D12Fence* OutputFence() const noexcept { return portable_ ? portable_->OutputFence() : cuda_->OutputFence(); }
  Error PrepareOutputSlot(uint32_t i) noexcept { return portable_ ? portable_->PrepareOutputSlot(i) : cuda_->PrepareOutputSlot(i); }
  Error BindPair(uint32_t prev, uint32_t next, uint64_t input, uint32_t multiplier, std::optional<uint32_t> last,
                 PairIdentity key) noexcept {
    if (!portable_) return cuda_->BindPair(prev, next, input, multiplier, last);
    // Slot numbers alone repeat after reuse/cancellation. The color and source
    // identities also have to prove that today's A is yesterday's B.
    const bool reuse = previous_input_ != 0 && input > previous_input_ && prev == previous_slot_ && key.epoch
        && key.clean == last_pair_.clean && key.epoch == last_pair_.epoch && key.previous == last_pair_.current
        && key.previous_color == last_pair_.current_color && key.previous_color;
    auto error = portable_->BindPair(prev, next, input, multiplier, reuse);
    last_pair_ = key;
    previous_input_ = error.Ok() ? input : 0;
    previous_slot_ = next;
    return error;
  }
  PhaseSubmission SubmitPhase(uint32_t phase, uint32_t output, const RunTraceContext* trace = nullptr) noexcept {
    return portable_ ? portable_->SubmitPhase(phase, output) : cuda_->SubmitPhase(phase, output, trace);
  }
  Error WaitForPhaseExport(const PhaseSubmission& phase, std::chrono::steady_clock::time_point* complete = nullptr,
                           uint64_t* qpc = nullptr) noexcept {
    return portable_ ? portable_->WaitForPhaseExport(phase, complete, qpc) : cuda_->WaitForPhaseExport(phase, complete, qpc);
  }
  Error EndPair(bool* retry, Error export_error) noexcept {
    if (!portable_) return cuda_->EndPair(retry, export_error);
    *retry = false;
    const auto error = portable_->EndPair();
    if (!error.Ok() || !export_error.Ok()) previous_input_ = 0;
    return error;
  }

 private:
  std::unique_ptr<Generator> cuda_;
  std::unique_ptr<portable::Client> portable_;
  PairIdentity last_pair_{};
  uint64_t previous_input_ = 0;
  uint32_t previous_slot_ = 0;
};

}  // namespace renodx::addons::dlss5::temporal_backend::vfg
