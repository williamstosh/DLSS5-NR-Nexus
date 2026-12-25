// SPDX-License-Identifier: MIT
#pragma once

#include <atomic>
#include <cstdint>

namespace renodx::addons::dlss5::submission {

// A CPU observation of an actual, healthy ExecuteCommandLists forward.
// Unlike tracked GPU resource uses, this requires no fence or queue wait.
struct PassiveNativeForward {
  enum class State : uint8_t { PENDING, FORWARDING, SUBMITTED, REJECTED };
  inline static std::atomic_uint32_t pending_count{0};
  std::atomic<State> state{State::PENDING};

  PassiveNativeForward() noexcept { pending_count.fetch_add(1, std::memory_order_relaxed); }
  ~PassiveNativeForward() { Cancel(); }
  bool Reserve() noexcept {
    auto expected = State::PENDING;
    if (!state.compare_exchange_strong(expected, State::FORWARDING)) return false;
    pending_count.fetch_sub(1, std::memory_order_relaxed);
    return true;
  }
  void Complete(bool submitted) noexcept {
    auto expected = State::FORWARDING;
    state.compare_exchange_strong(expected, submitted ? State::SUBMITTED : State::REJECTED);
  }
  void Cancel() noexcept {
    auto expected = State::PENDING;
    if (state.compare_exchange_strong(expected, State::REJECTED)) pending_count.fetch_sub(1, std::memory_order_relaxed);
  }
  bool Submitted() const noexcept { return state.load(std::memory_order_acquire) == State::SUBMITTED; }
  bool Rejected() const noexcept { return state.load(std::memory_order_acquire) == State::REJECTED; }
};

}  // namespace renodx::addons::dlss5::submission

