/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <cstdint>
#include <type_traits>

namespace renodx::addons::dlss5::temporal_backend::vfg::portable {

// Little-endian, fixed-size records. Handles are valid in the receiving process;
// only GPU resources/fences cross the pipe, never game pixels or addresses.
inline constexpr uint32_t MAGIC = 0x31474656;  // VFG1
inline constexpr uint32_t VERSION = 2;
inline constexpr uint32_t DEFAULT_FLOW_SHORT_SIDE = 540;
constexpr bool IsFlowTarget(uint32_t model, uint64_t value) noexcept {
  if (model == 1) return value == 540 || value == 720 || value == 864 || value == 1080;
  if (model == 2) return value == 384 || value == 416 || value == 448 || value == 480 || value == 540;
  return false;
}
constexpr uint32_t FlowTarget(uint32_t model, uint32_t preference) noexcept {
  return IsFlowTarget(model, preference) ? preference : DEFAULT_FLOW_SHORT_SIDE;
}
enum class Op : uint32_t { INIT = 1, INPUT, OUTPUT, PAIR, PHASE, END_PAIR, CLOSE };
struct Request {
  uint32_t magic = MAGIC, version = VERSION;
  Op op = Op::INIT;
  uint32_t sequence = 0;
  uint32_t a = 0, b = 0, c = 0, d = 0, e = 0, f = 0;
  uint64_t x = 0, y = 0, z = 0;
};
struct Reply {
  uint32_t magic = MAGIC, version = VERSION, sequence = 0;
  int32_t status = 0;  // HRESULT; S_OK only after work was accepted.
};
// INIT: a/b=width/height, c=DXGI_FORMAT, d=model (1 medium, 2 high),
// e/f=adapter LUID LowPart/HighPart, x/y=imported input/output fence handles, z=flow short-side target (0=540).
// INPUT/OUTPUT: a=slot index, x=imported shared buffer handle. Ownership passes
// to worker on receipt; it closes the handle after OpenSharedHandle.
// PAIR: a/b=previous/current input slots, c=multiplier, d=allow reuse of
// previous endpoint if it equals the prior pair's current slot; x=input fence.
// PHASE: a=phase (1..multiplier-1), b=output slot, x=output fence to signal
// after the row-major output is fully written. END_PAIR drains all input uses
// before its successful reply; CLOSE shuts down and releases the device.
static_assert(sizeof(Request) == 64 && sizeof(Reply) == 16);
static_assert(std::is_trivially_copyable_v<Request> && std::is_trivially_copyable_v<Reply>);

}  // namespace renodx::addons::dlss5::temporal_backend::vfg::portable
