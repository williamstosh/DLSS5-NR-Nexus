/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <unknwn.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>

#include "dlss_mfg_present.hpp"

namespace renodx::addons::dlss5::temporal_backend::dlss_mfg::reflex_sync {

// Public R620 NV_SET_REFLEX_SYNC_PARAMS_V1 wire layout and entry point
// (NVIDIA/nvapi: nvapi.h, nvapi_interface.h). Keep unrelated fields opaque.
struct Parameters {
  uint32_t version;
  uint32_t flags;
  uint32_t pacing[3];
  uint8_t generation;
  uint8_t maximum;
  uint16_t reserved;
  uint32_t target_fps;
  std::array<uint32_t, 5> reserved_tail;
};
static_assert(sizeof(Parameters) == 48 && offsetof(Parameters, maximum) == 21 && offsetof(Parameters, target_fps) == 24);
inline constexpr uint32_t VERSION = (1u << 16) | sizeof(Parameters);
inline constexpr uint32_t SET_REFLEX_SYNC = 0xB9F6FAFFu;
using Set = int32_t(__cdecl*)(IUnknown*, Parameters*);

struct Accepted {
  uint32_t maximum = 0;
  uint32_t target_fps = 0;
  uint32_t rejected_maximum = 0;
  bool operator==(const Accepted&) const = default;
  bool RateChanged(const Accepted& previous) const noexcept {
    return target_fps && previous.target_fps && (maximum != previous.maximum || target_fps != previous.target_fps);
  }
};

// Streamline supplies the driver's final target and ceiling during Present.
// Bind just that call, including a null scope to mask an unrelated nested
// Present. The private host holds a device face; the game owns a canonical ID.
class Scope {
 public:
  explicit Scope(IUnknown* device = nullptr, uint32_t maximum = 0, Accepted prior = {}) noexcept
      : device_(device), maximum_(maximum), prior_(prior), previous_(std::exchange(current_, device ? this : nullptr)) {}
  Scope(uintptr_t identity, uint32_t maximum, Accepted prior = {}) noexcept
      : identity_(identity), maximum_(maximum), prior_(prior), previous_(std::exchange(current_, identity ? this : nullptr)) {}
  Scope(const Scope&) = delete;
  Scope& operator=(const Scope&) = delete;
  ~Scope() { current_ = previous_; }

  Accepted Result() const noexcept { return accepted_; }
  present::Ticket PresentTicket() const noexcept { return application_.Result(); }

  template <typename Identify, typename QueueDevice>
  static void ObserveApplication(uintptr_t queue, const present::Marker& marker, bool ok, Identify identify,
                                 QueueDevice queue_device) noexcept {
    auto* scope = current_;
    if (!scope) {
      // A second application using the same ID makes any outstanding
      // attribution ambiguous, even if this Present isn't ours.
      if (marker.type == present::START) present::Ticket::Register(marker.frame, 0);
      return;
    }
    auto device = scope->identity_;
    if (marker.type == present::START) {
      if (scope->device_) device = reinterpret_cast<uintptr_t>(identify(scope->device_));
      ok = ok && device && device == queue_device();
    }
    scope->application_.Observe(queue, marker, device, ok);
  }

  template <typename Identify>
  static int32_t Forward(Set original, IUnknown* device, Parameters* parameters, Identify identify) noexcept {
    auto* scope = current_;
    if (!scope || !device) return original(device, parameters);
    const Scope suspend;
    if (device != scope->device_ && reinterpret_cast<uintptr_t>(device) != scope->identity_) {
      const auto expected = scope->device_ ? reinterpret_cast<uintptr_t>(identify(scope->device_)) : scope->identity_;
      if (!expected || reinterpret_cast<uintptr_t>(identify(device)) != expected) return original(device, parameters);
    }
    scope->accepted_ = {};
    // bEnable may be clear on steady-state updates. A disable, reserved
    // bits or either missing dynamic field must reach the driver unchanged.
    if (!parameters || parameters->version != VERSION || (parameters->flags & ~1u) != 0
        || parameters->maximum < 2 || parameters->target_fps == 0 || parameters->reserved != 0
        || parameters->reserved_tail != std::array<uint32_t, 5>{}) return original(device, parameters);
    Accepted submitted{parameters->maximum, parameters->target_fps};
    if (scope->maximum_ >= 2 && scope->maximum_ <= 6 && scope->maximum_ < parameters->maximum) {
      submitted.rejected_maximum = scope->maximum_;
      if (scope->prior_ != submitted) {
        auto copy = *parameters;
        copy.maximum = static_cast<uint8_t>(scope->maximum_);
        const auto result = original(device, &copy);
        if (result == 0) scope->accepted_ = {scope->maximum_, submitted.target_fps};
        // Only NVAPI_INVALID_ARGUMENT unambiguously refused our change.
        // Preserve the original request, then leave this tuple alone.
        if (result != -5) return result;
      }
    }
    const auto status = original(device, parameters);
    if (status == 0) scope->accepted_ = submitted;
    return status;
  }

 private:
  static inline thread_local Scope* current_ = nullptr;
  IUnknown* device_ = nullptr;
  uintptr_t identity_ = 0;
  uint32_t maximum_;
  Accepted prior_;
  Scope* previous_;
  Accepted accepted_{};
  present::Application application_{};
};

}  // namespace renodx::addons::dlss5::temporal_backend::dlss_mfg::reflex_sync
