/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <array>
#include <algorithm>
#include <atomic>
#include <charconv>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace renodx::addons::dlss5::fg_route_config {

struct Route {
  uint32_t backend = 3;
  uint32_t model = 2;
  bool operator==(const Route&) const = default;
};

struct LegacyMfgCandidate {
  uint32_t multiplier = 2;
  bool dynamic = false;
  uint32_t dynamic_maximum = 4;
  uint32_t dynamic_target = 0;
  uint32_t limiter = 0;
  uint32_t limit_fps = 0;
  bool target_unrepresentable = false;
  bool limiter_present = false;
  bool limit_fps_present = false;
  // A linked software target may become a limit only when the actual output
  // owner confirms that the link was effective, with no competing limiter.
  std::optional<uint32_t> linked_limit_fps;
  bool operator==(const LegacyMfgCandidate&) const = default;
};

inline LegacyMfgCandidate WithVerifiedLinkedLimit(LegacyMfgCandidate candidate, uint32_t applied_output_fps,
                                                  bool linked_active, bool external_limit_excluded) {
  if (linked_active && external_limit_excluded && candidate.linked_limit_fps == applied_output_fps) {
    candidate.limit_fps = applied_output_fps;
  }
  return candidate;
}

struct Intent {
  Route route;
  bool explicit_route = false;
  std::optional<uint32_t> pending_algorithm;  // Unfinished menu transaction; never an adopted writer.
  bool legacy_xefg_streamline = false;
  uint64_t revision = 0;
  LegacyMfgCandidate candidate;

  constexpr bool ImplicitRoute() const noexcept { return !explicit_route && route.backend == 3; }
  constexpr bool ImplicitXeSS() const noexcept { return ImplicitRoute() && route.model == 1; }
  constexpr bool ImplicitVfg() const noexcept { return ImplicitRoute() && route.model == 2; }
};

using Raw = std::map<std::string, std::string, std::less<>>;
using Changes = std::map<std::string, std::optional<std::string>, std::less<>>;

enum Group : uint32_t { ROUTE = 1, INTEL = 2, VFG = 4, MFG = 8, SOFTWARE = 16, FSR = 32 };
struct Key {
  const char* name;
  uint32_t groups;
};
inline constexpr char PENDING_EDIT[] = "UIPendingFgSelection";
inline constexpr char AUTO_NATIVE_MD[] = "NRAutoFgNativeMd";
inline constexpr char XESS_TENSOR_VERSION[] = "NRXeFGTensorCoreConfigVersion";
inline constexpr std::array keys{
    Key{PENDING_EDIT, ROUTE}, Key{AUTO_NATIVE_MD, ROUTE},
    Key{"NRIndependentFG", ROUTE}, Key{"NRFrameGenerationInput", ROUTE}, Key{"NRIndependentFGBackend", ROUTE},
    Key{"NRDLSSMFGModel", ROUTE}, Key{"NRIndependentXeFGStreamline", ROUTE},
    Key{"NRIndependentXeFGFrames", INTEL}, Key{"NRIndependentXeFGDynamic", INTEL},
    Key{"NRIndependentXeFGDynamicMaxMultiplier", INTEL}, Key{"NRIndependentXeFGDynamicTargetLimit", INTEL},
    Key{"NRIndependentXeFGHighMultiplierPacing", INTEL}, Key{"NRIndependentXeLLOutputFps", INTEL},
    Key{"NRIndependentXeFGTensorCore", INTEL | MFG}, Key{XESS_TENSOR_VERSION, INTEL | MFG},
    Key{"NRIndependentVFGModel", VFG | MFG},
    Key{"NRIndependentFGFrayxelQuality", MFG}, Key{"NRIndependentFGFrayxelHudProtection", MFG},
    Key{"NRIndependentVFGPreferDriverPacing", VFG}, Key{"NRIndependentVFGMultiplier", VFG},
    Key{"NRIndependentVFGDynamic", VFG}, Key{"NRIndependentVFGDynamicMaxMultiplier", VFG},
    Key{"NRIndependentVFGDynamicTargetLimit", VFG}, Key{"NRDLSSMFGMultiplier", MFG},
    Key{"NRDLSSMFGDynamic", MFG}, Key{"NRDLSSMFGDynamicMaximum", MFG}, Key{"NRDLSSMFGDynamicTarget", MFG},
    Key{"NRStreamlineLimiter", MFG}, Key{"NRStreamlineLimitFps", MFG}, Key{"NRIndependentFGOutputFps", SOFTWARE},
    Key{"NRIndependentFGDynamicTargetFps", SOFTWARE}, Key{"NRIndependentXeFGPresentPacing", INTEL},
    Key{"NRIndependentXeFGDx11CopyOrder", INTEL}, Key{"NRIndependentXeFGDisplayQueuePriority", INTEL},
    Key{"NRNativeReflexToXeLL", INTEL}, Key{"NRTemporalGuideEstimation", ROUTE},
    Key{"NRPresentFrames", ROUTE}, Key{"NRPresentFgSource", ROUTE}, Key{"NRPresentBlockHudless", ROUTE},
    Key{"NRIndependentFfxSafetyMarginMs", FSR}, Key{"NRIndependentFfxVariance", FSR},
    Key{"NRIndependentFfxHybridSleep", FSR}, Key{"NRIndependentFfxHybridSpin", FSR}, Key{"NRIndependentFfxFenceEvent", FSR}};

inline std::string FloatValue(float value) {
  std::array<char, 32> buffer{};
  const auto result = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value);
  return std::string(buffer.data(), result.ptr);
}

inline constexpr std::array<std::string_view, 4> XESS_RATE_KEYS{"NRIndependentXeFGFrames", "NRIndependentXeFGDynamic",
    "NRIndependentXeFGDynamicMaxMultiplier", "NRIndependentFGDynamicTargetFps"};

constexpr std::optional<size_t> XeSSRateField(std::string_view key) {
  if (key == XESS_RATE_KEYS[0] || key == XESS_RATE_KEYS[1]) return 0;  // Fixed/Auto selection.
  if (key == XESS_RATE_KEYS[2]) return 1;
  if (key == XESS_RATE_KEYS[3]) return 2;
  return std::nullopt;
}

constexpr uint32_t Groups(std::string_view name) {
  for (const auto& key : keys) {
    if (key.name == name) return key.groups;
  }
  return 0;
}

// Preserve a route switch and its accompanying settings as one transaction. A
// partial preset can change unrelated algorithm families independently. A shared
// setting joins the families it actually touches.
inline std::vector<Changes> UndoGroups(const Changes& changes) {
  for (const auto& [key, value] : changes) {
    if (Groups(key) & ROUTE) return {changes};
  }
  std::vector<std::pair<uint32_t, Changes>> families;
  for (const auto& [key, value] : changes) {
    auto mask = Groups(key);
    Changes part{{key, value}};
    for (auto family = families.begin(); family != families.end();) {
      if (!(family->first & mask)) {
        ++family;
        continue;
      }
      mask |= family->first;
      part.merge(family->second);
      family = families.erase(family);
    }
    families.emplace_back(mask, std::move(part));
  }
  std::vector<Changes> result;
  for (auto& family : families) result.push_back(std::move(family.second));
  return result;
}

inline std::optional<std::string> Value(const Raw& raw, std::string_view key) {
  const auto found = raw.find(key);
  return (found == raw.end() ? std::nullopt : std::optional(found->second));
}

inline bool SameGroup(const Raw& lhs, const Raw& rhs, uint32_t groups) {
  for (const auto& key : keys) {
    if ((key.groups & groups) && Value(lhs, key.name) != Value(rhs, key.name)) return false;
  }
  return true;
}

inline std::optional<uint32_t> Number(const Raw& raw, std::string_view key, uint32_t minimum, uint32_t maximum) {
  const auto found = raw.find(key);
  if (found == raw.end() || found->second.empty()) return {};
  const auto& text = found->second;
  uint32_t number = 0;
  const auto end = text.data() + text.size();
  const auto parsed = std::from_chars(text.data(), end, number);
  if (parsed.ec != std::errc{} || parsed.ptr != end || number < minimum || number > maximum) return {};
  return number;
}

struct MfgRatePreference {
  bool dynamic = false;
  bool implicit_auto = false;
};

inline MfgRatePreference MfgRate(const Raw& raw) {
  // Absence is distinct from the old explicit fixed choice and from malformed
  // data. Never turn a historical saved rate into a newly opted-in Auto.
  constexpr std::array rate_keys{"NRDLSSMFGDynamic", "NRDLSSMFGMultiplier", "NRDLSSMFGDynamicTarget", "NRDLSSMFGDynamicMaximum"};
  const bool has_rate = std::ranges::any_of(rate_keys, [&](auto key) { return raw.contains(key); });
  const auto backend = Number(raw, "NRIndependentFGBackend", 0, 3);
  const bool legacy = backend == 1 && Number(raw, "NRIndependentXeFGStreamline", 0, 1) == 1;
  constexpr std::array local_rates{"NRIndependentXeFGFrames", "NRIndependentXeFGDynamic",
      "NRIndependentXeFGDynamicMaxMultiplier", "NRIndependentVFGMultiplier", "NRIndependentVFGDynamic",
      "NRIndependentVFGDynamicMaxMultiplier", "NRIndependentFGDynamicTargetFps"};
  const bool previously_independent = (backend ? *backend != 3 : !Number(raw, "NRDLSSMFGModel", 0, 3));
  const bool configured_other = previously_independent
      && std::ranges::any_of(local_rates, [&](auto key) { return raw.contains(key); });
  const bool implicit_auto = !has_rate && !legacy && !configured_other;
  return {.dynamic = Number(raw, "NRDLSSMFGDynamic", 0, 1).value_or(implicit_auto ? 1u : 0u) != 0,
          .implicit_auto = implicit_auto};
}

// Reserve one save while the existing profile worker owns its expected raw
// snapshot. Cancellation permits a later idle attempt, not a permanent
// success latch. A stable explicit/saved route needs no repeated checks.
class AutoNativeMdSaveState {
 public:
  bool Begin(uint64_t now, uint64_t revision) noexcept {
    if ((revision != 0 && skipped_revision_.load(std::memory_order_acquire) == revision)
        || now < retry_after_.load(std::memory_order_acquire)) return false;
    return !pending_.exchange(true, std::memory_order_acq_rel);
  }
  void Skip(uint64_t revision) noexcept {
    skipped_revision_.store(revision, std::memory_order_release);
    pending_.store(false, std::memory_order_release);
  }
  void Finish(bool applied, uint64_t now) noexcept {
    retry_after_.store(applied ? 0 : now + 1000, std::memory_order_release);
    pending_.store(false, std::memory_order_release);
  }
 private:
  std::atomic_bool pending_{false};
  std::atomic_uint64_t retry_after_{0}, skipped_revision_{0};
};

constexpr bool AllowsEstimatedFgRequest(uint32_t request) noexcept { return request == 1; }

inline bool UsesImplicitXeSSEstimation(const Raw& raw, const Intent& intent, bool vfg_unavailable) {
  return vfg_unavailable && intent.ImplicitXeSS() && !intent.pending_algorithm
      && Number(raw, "NRIndependentFG", 0, 2) == 1
      && !Number(raw, "NRFrameGenerationInput", 1, 4).has_value()
      && Number(raw, AUTO_NATIVE_MD, 0, 1) != 1 && !raw.contains("NRTemporalGuideEstimation");
}

constexpr bool ValidPacing(uint32_t value) { return value == 0 || value == 1 || value == 3; }

// Stamp the precise source settings; an RHI edit invalidates the unfinished
// operation instead of being overwritten after the game restarts.
inline std::string PendingEdit(const Raw& raw, uint32_t algorithm, std::string_view owner) {
  if ((algorithm != 0 && algorithm != 2) || owner.empty()) return {};
  std::string stamp = std::to_string(algorithm) + ":" + std::string(owner);
  for (const auto& key : keys) {
    const std::string_view field(key.name);
    if (field == PENDING_EDIT || field == AUTO_NATIVE_MD || field == XESS_TENSOR_VERSION || field == "NRIndependentFG"
        || field == "NRIndependentFGFrayxelQuality" || field == "NRIndependentFGFrayxelHudProtection") continue;
    const auto it = raw.find(key.name);
    if (it == raw.end()) { stamp += "|-"; continue; }
    // Preserve exact raw values, including invalid legacy scalars, without
    // copying INI separators into the private marker.
    if (stamp.size() + 1 + it->second.size() * 2 >= 4095) return {};
    constexpr char hex[] = "0123456789abcdef";
    stamp += '|';
    for (const unsigned char byte : it->second) { stamp += hex[byte >> 4]; stamp += hex[byte & 15]; }
  }
  return stamp;
}

inline bool SupersededPendingEdit(const Raw& raw, std::string_view owner) {
  const auto it = raw.find(PENDING_EDIT);
  if (it == raw.end() || owner.empty()) return false;
  const std::string_view stamp = it->second;
  if (stamp.size() <= owner.size() + 2 || (stamp[0] != '0' && stamp[0] != '2') || stamp[1] != ':'
      || stamp.substr(2, owner.size()) != owner || stamp[owner.size() + 2] != '|') return false;
  return stamp != PendingEdit(raw, static_cast<uint32_t>(stamp.front() - '0'), owner);
}

inline Intent Decode(const Raw& raw, std::string_view owner = {}, bool vfg_unavailable = false) {
  Intent intent;
  const auto backend = Number(raw, "NRIndependentFGBackend", 0, 3);
  const auto model = Number(raw, "NRDLSSMFGModel", 0, 3);
  if (const auto saved = raw.find(PENDING_EDIT); saved != raw.end() && !saved->second.empty() && !owner.empty()) {
    const uint32_t algorithm = saved->second.front() == '2' ? 2u : 0u;
    if (saved->second == PendingEdit(raw, algorithm, owner)) intent.pending_algorithm = algorithm;
  }
  intent.explicit_route = backend.has_value() || (!raw.contains("NRIndependentFGBackend") && model.has_value());
  // The prior explicit B=3 without M meant XeSS. Only an untouched route
  // participates in the new per-game recommendation. A chosen native input
  // cannot use the VFG color-only contract regardless of its current readiness.
  const bool native = Number(raw, AUTO_NATIVE_MD, 0, 1) == 1
      || Number(raw, "NRFrameGenerationInput", 1, 4).has_value();
  const uint32_t preferred = native || vfg_unavailable ? 1u : 2u;
  intent.route = {.backend = backend.value_or(3), .model = model.value_or(intent.explicit_route ? 1u : preferred)};
  intent.legacy_xefg_streamline = backend == 1 && Number(raw, "NRIndependentXeFGStreamline", 0, 1) == 1;
  if (!intent.legacy_xefg_streamline) return intent;

  auto& candidate = intent.candidate;
  candidate.multiplier = 1 + Number(raw, "NRIndependentXeFGFrames", 1, 5).value_or(1);
  candidate.dynamic = Number(raw, "NRIndependentXeFGDynamic", 0, 1) == 1;
  candidate.dynamic_maximum = Number(raw, "NRIndependentXeFGDynamicMaxMultiplier", 2, 6).value_or(4);
  const auto soft = Number(raw, "NRIndependentFGDynamicTargetFps", 0, 1'000'000);
  const auto representable = [](uint32_t fps) { return fps >= 20 && fps <= 1000; };
  if (soft && representable(*soft)) {
    candidate.dynamic_target = *soft;
  } else if (soft.value_or(0) != 0) {
    candidate.target_unrepresentable = true;
  }
  candidate.limiter_present = raw.contains("NRStreamlineLimiter");
  candidate.limit_fps_present = raw.contains("NRStreamlineLimitFps");
  candidate.limiter = Number(raw, "NRStreamlineLimiter", 0, 1).value_or(0);
  const auto sl_fps = Number(raw, "NRStreamlineLimitFps", 0, 1000).value_or(0);
  candidate.limit_fps = (representable(sl_fps) ? sl_fps : 0);
  if (!candidate.limiter_present && !candidate.limit_fps_present) {
    if (candidate.dynamic && Number(raw, "NRIndependentXeFGDynamicTargetLimit", 0, 1) == 1) {
      if (soft && representable(*soft)) candidate.linked_limit_fps = *soft;
    } else if (const auto cap = Number(raw, "NRIndependentFGOutputFps", 20, 1000)) {
      candidate.limit_fps = *cap;
    }
  }
  return intent;
}

}  // namespace renodx::addons::dlss5::fg_route_config
