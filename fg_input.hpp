/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>

namespace renodx::addons::dlss5::fg::input {

// Stored values are independent of the engine IDs in existing profiles.
enum class Source : uint32_t { NEXUS = 0, DLSS_G = 1, FSR_FG = 2, FSR_30_FG = 3, XESS_FG = 4 };
enum class Request : uint32_t { NEXUS = 0, DLSS_G = 1, FSR_FG = 2, FSR_30_FG = 3, XESS_FG = 4, AUTO = 5 };
inline constexpr char kKey[] = "NRFrameGenerationInput";
inline constexpr auto kLastSource = static_cast<uint32_t>(Source::XESS_FG);
inline constexpr auto kLastRequest = static_cast<uint32_t>(Request::AUTO);

constexpr Request ReadRequest(uint32_t value) noexcept {
  return value <= kLastRequest ? static_cast<Request>(value) : Request::NEXUS;
}

constexpr Source InitialSource(Request request) noexcept {
  const auto value = static_cast<uint32_t>(request);
  return value <= kLastSource ? static_cast<Source>(value) : Source::NEXUS;
}

// The bridge delivers a final color image. SDK callbacks in the other
// process cannot supply a game protocol or its motion and depth here.
constexpr bool CarrierSupports(Source requested, bool color_only, bool estimation) noexcept {
  return requested == Source::NEXUS && (color_only || estimation);
}

constexpr bool CarrierSupports(Request requested, bool color_only, bool estimation) noexcept {
  return CarrierSupports(InitialSource(requested), color_only, estimation);
}

// Published only by live SDK adapters, not by the mere presence of a DLL.
inline std::atomic_uint32_t available = 1;
inline void Expose(Source source, bool ready = true) {
  const auto bit = 1u << static_cast<uint32_t>(source);
  if (ready) available.fetch_or(bit, std::memory_order_release);
  else available.fetch_and(~bit, std::memory_order_release);
}

// Only a frontend that actually took the application swap chain may ask the
// corresponding game SDK to yield interpolation. A settings change is a request
// for the next launch, never a transfer between two live swap chains.
struct Lease {
  Source source = Source::NEXUS;
  uintptr_t frontend = 0;
  uintptr_t context = 0;  // Zero is a valid Streamline viewport.
  uint64_t generation = 0;
  explicit operator bool() const { return generation != 0; }
  bool operator==(const Lease&) const = default;
};

// The output owner supplies this only after identifying the actual frontend.
// An existing game writer is observed in place and cannot yield through Begin.
struct AutomaticAdmission {
  Source source = Source::NEXUS;
  uintptr_t frontend = 0;
  uintptr_t window = 0;
  uintptr_t native_output = 0;
  std::optional<uintptr_t> context;
  bool game_owned = false;
};

class Router {
 public:
  void Configure(Request request) {
    std::lock_guard lock(mutex_);
    requested_.store(request, std::memory_order_release);
    selected_.store(InitialSource(request), std::memory_order_release);
    automatic_.reset();
    window_ = 0;
    Reset(0);
  }

  void Configure(Source source) { Configure(ReadRequest(static_cast<uint32_t>(source))); }

  Request Requested() const { return requested_.load(std::memory_order_acquire); }
  bool Automatic() const { return Requested() == Request::AUTO; }
  // Factory exceptions precede output ownership. Only an explicit protocol
  // request authorizes one, even if another frontend has a live handoff.
  Source FactorySource() const { return InitialSource(Requested()); }

  // SDK interception is allowed only for an input that may yield to Nexus.
  // A game-owned output remains visible to the UI without arming its SDK.
  Source Selected() const { return selected_.load(std::memory_order_acquire); }

  Source ForFrontend(uintptr_t frontend) const {
    const auto selected = Selected();
    if (selected == Source::NEXUS || !Automatic()) return selected;
    std::lock_guard lock(mutex_);
    return automatic_ && !automatic_->game_owned && automatic_->frontend == frontend
        ? automatic_->source : Source::NEXUS;
  }

  Source Adopted(uintptr_t native_output) const {
    if (!Automatic()) return Selected();
    std::lock_guard lock(mutex_);
    return automatic_ && native_output && native_output == automatic_->native_output
        ? automatic_->source : Source::NEXUS;
  }

  // Unscoped diagnostics only.
  Source Adopted() const {
    std::lock_guard lock(mutex_);
    return automatic_ ? automatic_->source : Selected();
  }

  bool AutomaticAdmitted() const {
    if (!Automatic()) return false;
    std::lock_guard lock(mutex_);
    return automatic_.has_value();
  }

  bool AutomaticGameOwner(uintptr_t frontend) const {
    if (!Automatic() || frontend == 0) return false;
    std::lock_guard lock(mutex_);
    return automatic_ && automatic_->game_owned && automatic_->frontend == frontend;
  }

  bool AdoptAutomatic(const AutomaticAdmission& admission) {
    if (!Automatic() || admission.frontend == 0 || admission.window == 0
        || static_cast<uint32_t>(admission.source) > kLastSource
        || (admission.source == Source::NEXUS && (admission.game_owned || admission.context))
        || (admission.source != Source::NEXUS
            && (admission.native_output == 0 || (!admission.game_owned && !admission.context)))) return false;
    std::lock_guard lock(mutex_);
    if (!Automatic() || automatic_ || lease_.frontend != 0) return false;
    automatic_ = admission;
    window_ = admission.window;
    selected_.store(admission.game_owned ? Source::NEXUS : admission.source, std::memory_order_release);
    Reset(admission.frontend);
    return true;
  }

  void Attach(uintptr_t frontend, uintptr_t window = 0) {
    if (Selected() == Source::NEXUS) return;
    std::lock_guard lock(mutex_);
    if (!Automatic() && lease_.frontend == 0) {
      window_ = window;
      Reset(frontend);
    }
  }

  void Detach(uintptr_t frontend, bool resize = false) {
    std::lock_guard lock(mutex_);
    if (frontend == 0 || lease_.frontend != frontend) return;
    if (resize) {
      lease_.generation = ++generation_;
    } else {
      if (automatic_) {
        automatic_.reset();
        selected_.store(Source::NEXUS, std::memory_order_release);
      }
      window_ = 0;
      Reset(0);
    }
  }

  // SDK calls run unlocked. An old result cannot claim a new swap chain
  // or revive the previous sequence after a viewport/context change.
  Lease Begin(Source source, uintptr_t context, uintptr_t window = 0, uintptr_t native_output = 0) {
    if (Selected() != source || source == Source::NEXUS) return {};
    std::lock_guard lock(mutex_);
    if (lease_.frontend == 0 || lease_.source != source || (claimed_ && lease_.context != context)
        || (window && window != window_)) return {};
    if (automatic_) {
      if (automatic_->game_owned || automatic_->context != context || native_output != automatic_->native_output) return {};
    } else if (native_output && native_output != lease_.frontend) {
      return {};
    }
    claimed_ = true;
    lease_.context = context;
    return lease_;
  }

  void Complete(const Lease& ticket, bool enabled, bool yielded) {
    if (!ticket) return;
    std::lock_guard lock(mutex_);
    if (ticket != lease_) return;
    if (!yielded || !enabled) {
      if (automatic_ && !yielded) {
        automatic_->context.reset();
      }
      Reset(ticket.frontend);
    } else {
      active_ = true;
    }
  }

  void Forget(Source source, uintptr_t context) {
    if (Selected() != source) return;
    std::lock_guard lock(mutex_);
    if (lease_.source != source) return;
    if (automatic_ && automatic_->context == context) {
      automatic_->context.reset();
    }
    if (lease_.context == context) {
      Reset(lease_.frontend);
    }
  }

  Lease Current() const {
    if (Selected() == Source::NEXUS) return {};
    std::lock_guard lock(mutex_);
    return active_ ? lease_ : Lease{};
  }

 private:
  void Reset(uintptr_t frontend) {
    lease_ = {.source = Selected(), .frontend = frontend, .generation = ++generation_};
    claimed_ = active_ = false;
  }

  mutable std::mutex mutex_;
  std::atomic<Request> requested_{Request::AUTO};
  std::atomic<Source> selected_{Source::NEXUS};
  std::optional<AutomaticAdmission> automatic_;
  Lease lease_;
  uintptr_t window_ = 0;
  uint64_t generation_ = 0;
  bool claimed_ = false;
  bool active_ = false;
};

inline Router route;

}  // namespace renodx::addons::dlss5::fg::input
