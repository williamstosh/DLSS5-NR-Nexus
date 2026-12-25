/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>

namespace renodx::addons::dlss5::fg_route_recommendation {

enum class Algorithm : uint8_t { XESS, DLSS, VFG, FSR, FRAYXEL };
enum class Method : uint8_t { STREAMLINE, INTEL_SDK, NEXUS, FSR };
enum class Support : uint8_t { UNKNOWN, UNSUPPORTED, SUPPORTED };
// Capability observations belong to a concrete adapter. Unknown is not a
// permanent verdict, and another adapter's result cannot replace an owner.
class VfgAdapterAdmissions {
 public:
  Support Find(uint64_t adapter) const {
    const auto found = known_.find(adapter);
    return found == known_.end() ? Support::UNKNOWN : found->second;
  }
  void Remember(uint64_t adapter, Support support) {
    if (support != Support::UNKNOWN) known_[adapter] = support;
  }
 private:
  std::map<uint64_t, Support> known_;
};

struct ImplicitOutputModel {
  uint32_t model;
  bool vfg_fallback;
};
constexpr ImplicitOutputModel SelectImplicitOutputModel(bool implicit, uint32_t requested_model, Support vfg) {
  const bool fallback = implicit && requested_model == 2 && vfg == Support::UNSUPPORTED;
  return {fallback ? 1u : requested_model, fallback};
}

// Positive evidence must describe the guides of this output, not another
// resource pair on a different device or an estimated substitute.
struct NativeMdEvidence {
  uintptr_t motion = 0, depth = 0, color = 0;
  uintptr_t motion_device = 0, depth_device = 0, output_device = 0;
  bool matched_output = false, valid_motion = false, valid_depth = false;
  constexpr bool Confirmed() const noexcept {
    return matched_output && motion && depth && motion != depth && motion != color && depth != color
        && output_device && motion_device == output_device && depth_device == output_device
        && valid_motion && valid_depth;
  }
};

enum class Reason : uint8_t { NONE, PENDING, DEVICE_OR_RUNTIME, FORMAT, INPUT, WINDOW, MULTIPLIER, DYNAMIC };

struct RetiredStreamlineTrial {
  uint64_t revision = 0;
  Algorithm algorithm = Algorithm::XESS;
  Reason reason = Reason::NONE;

  constexpr bool Matches(uint64_t requested_revision, Algorithm requested_algorithm) const noexcept {
    return requested_revision != 0 && revision == requested_revision && algorithm == requested_algorithm
        && reason != Reason::NONE && reason != Reason::PENDING;
  }
};

struct Capability {
  Support support = Support::UNKNOWN;
  Reason reason = Reason::PENDING;
  uint32_t max_generated = 0;
  Support dynamic = Support::UNKNOWN;
};
// Each table describes one algorithm on one matched output; never share it across windows.
struct RouteCapabilities {
  Capability streamline, intel_sdk, nexus, fsr;
};
struct Demand {
  uint32_t multiplier = 0;  // 0: choose the default within confirmed limits
  bool dynamic = false;
  bool software_auto = false;
  bool implicit_dynamic = false;  // New-install intent, never a requirement to replace a valid fixed writer.
};
struct Recommendation {
  Method method;
  Support support;
  Reason reason;
  uint32_t multiplier;
};

// The effective capacity cannot exceed either the admitted model or the SDK.
// Streamline's public API supports at most five generated frames per base.
constexpr uint32_t StreamlineMaximumGenerated(uint32_t sdk_maximum, uint32_t model_maximum = 5u) {
  return (std::min)({5u, sdk_maximum, model_maximum});
}

constexpr bool Offers(Algorithm algorithm, Method method) {
  if (method == Method::FSR) return algorithm == Algorithm::FSR;
  if (algorithm == Algorithm::FSR) return false;
  if (method == Method::STREAMLINE) return true;
  return algorithm == Algorithm::XESS || (algorithm == Algorithm::VFG && method == Method::NEXUS);
}

constexpr Recommendation Check(Algorithm algorithm, Method method, const RouteCapabilities& table, Demand demand) {
  using enum Support;
  const auto& caps = method == Method::FSR ? table.fsr : method == Method::NEXUS ? table.nexus
      : method == Method::INTEL_SDK ? table.intel_sdk : table.streamline;
  if (!Offers(algorithm, method)) return {method, UNSUPPORTED, Reason::DEVICE_OR_RUNTIME, 0};
  if (demand.software_auto && method == Method::STREAMLINE) return {method, UNSUPPORTED, Reason::DYNAMIC, 0};
  if (method == Method::STREAMLINE && demand.multiplier > 6) return {method, UNSUPPORTED, Reason::MULTIPLIER, 0};
  if (caps.support != SUPPORTED) return {method, caps.support, caps.reason, 0};
  if (!caps.max_generated) return {method, UNKNOWN, Reason::PENDING, 0};
  if (demand.multiplier && (demand.multiplier < 2 || demand.multiplier - 1 > caps.max_generated))
    return {method, UNSUPPORTED, Reason::MULTIPLIER, 0};
  // Implicit Auto asks for native Dynamic when available. Its fixed capacity
  // remains usable, and it does not opt an independent writer into software Auto.
  if ((demand.dynamic || demand.software_auto) && !demand.implicit_dynamic && caps.dynamic != SUPPORTED)
    return {method, caps.dynamic, caps.dynamic == UNKNOWN ? Reason::PENDING : Reason::DYNAMIC, 0};
  const uint32_t normal = method == Method::STREAMLINE ? 3u : 2u;
  return {method, SUPPORTED, Reason::NONE, demand.multiplier ? demand.multiplier
      : (std::min)(normal - 1, caps.max_generated) + 1};
}

constexpr Recommendation Recommend(Algorithm algorithm, const RouteCapabilities& table, Demand demand) {
  constexpr std::array order{Method::STREAMLINE, Method::INTEL_SDK, Method::NEXUS, Method::FSR};
  Recommendation result{algorithm == Algorithm::FSR ? Method::FSR : Method::STREAMLINE,
                        Support::UNSUPPORTED, Reason::DEVICE_OR_RUNTIME, 0};
  for (auto method : order) {
    if (!Offers(algorithm, method)) continue;
    auto candidate = Check(algorithm, method, table, demand);
    if (candidate.support == Support::SUPPORTED) return candidate;
    // The target SL model may not own a window yet. A confirmed lower-priority
    // writer is not evidence that the requested SL model is unavailable.
    if (method == Method::STREAMLINE && candidate.support == Support::UNKNOWN) return candidate;
    if (candidate.support == Support::UNKNOWN && result.support != Support::UNKNOWN) result = candidate;
    else if (method == result.method) result = candidate;
  }
  return result;
}

// An explicit algorithm click may identify an unambiguous route even before
// that route owns a window. Saving that intent is not a capability receipt.
constexpr bool AlgorithmClickSelects(Algorithm algorithm, const RouteCapabilities& caps, Demand demand,
                                     Recommendation best) {
  if (algorithm == Algorithm::FSR || algorithm == Algorithm::DLSS || algorithm == Algorithm::FRAYXEL || best.support == Support::SUPPORTED) return true;
  if (best.support != Support::UNKNOWN) return false;
  unsigned candidates = 0;
  for (auto method : {Method::STREAMLINE, Method::INTEL_SDK, Method::NEXUS})
    if (Check(algorithm, method, caps, demand).support != Support::UNSUPPORTED) ++candidates;
  return candidates == 1;
}

}  // namespace renodx::addons::dlss5::fg_route_recommendation
