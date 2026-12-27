/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <array>
#include <cstdint>

namespace renodx::addons::dlss5::stage_plan {

inline constexpr uint32_t kMaxPasses = 4;
enum class Stage : uint8_t { RENDER, UPSCALED, PRESENT };
enum class Reason : uint8_t {
  NONE, BACKWARD_STAGE, UNSUPPORTED_BACKEND, MIXED_PRESENT,
  FG_OWNS_INPUT, RR_AFTER, PRESENT_AFTER, INVALID_STAGE, LITE_PRESENT,
};

struct Configuration {
  uint32_t pass_count = 1;
  uint32_t hook_point = 0;  // Existing NRHookPoint: Upscaled, Render, Present.
  std::array<uint32_t, kMaxPasses - 1> stages{};
};
struct Capabilities {
  bool mixed_dx12 = true;
  bool mixed_dx11 = false;
  bool ray_reconstruction = false;
  bool present_available = true;
  bool fg_owns_input = false;
  bool mixed_present_dx12 = false;
  bool mixed_vulkan = false;
};

struct Group {
  Stage stage = Stage::UPSCALED;
  uint32_t begin = 0;
  uint32_t count = 0;
};
struct Plan {
  uint32_t pass_count = 1;
  std::array<Stage, kMaxPasses> requested{};
  std::array<Stage, kMaxPasses> effective{};
  std::array<Group, 3> groups{};
  uint32_t group_count = 0;
  bool valid = true;
  Reason reason = Reason::NONE;
  bool mixed = false;

  Group At(Stage stage) const {
    for (uint32_t i = 0; i < group_count; ++i) {
      if (groups[i].stage == stage) return groups[i];
    }
    return {.stage = stage};
  }
};

inline constexpr const char* Name(Stage stage) {
  switch (stage) {
    case Stage::RENDER: return "Render";
    case Stage::UPSCALED: return "Upscaled";
    case Stage::PRESENT: return "Present";
  }
  return "Unknown";
}
inline constexpr const char* ReasonText(Reason reason) {
  switch (reason) {
    case Reason::NONE: return "Requested stages available";
    case Reason::BACKWARD_STAGE: return "A later pass cannot run at an earlier stage";
    case Reason::UNSUPPORTED_BACKEND: return "Cross-stage passes require a compatible native SR path";
    case Reason::MIXED_PRESENT: return "Cross-stage Present execution is not validated";
    case Reason::FG_OWNS_INPUT: return "Frame generation owns the NR input path";
    case Reason::RR_AFTER: return "Ray Reconstruction runs Render passes after upscaling";
    case Reason::PRESENT_AFTER: return "Present is unavailable; using the existing Upscaled path";
    case Reason::INVALID_STAGE: return "Invalid stage selection";
    case Reason::LITE_PRESENT: return "Present fallback";
  }
  return "Unknown";
}

// No resource ownership or model policy here. Effective groups preserve the
// logical pass order; an unproven mixed path is rejected as a whole.
inline Plan Build(const Configuration& config, const Capabilities& caps = {}) {
  Plan plan;
  plan.pass_count = (config.pass_count < 1 ? 1 : (config.pass_count > kMaxPasses ? kMaxPasses : config.pass_count));
  plan.requested[0] = (config.hook_point == 1 ? Stage::RENDER
                        : (config.hook_point == 2 ? Stage::PRESENT : Stage::UPSCALED));
  for (uint32_t pass = 1; pass < plan.pass_count; ++pass) {
    const uint32_t choice = config.stages[pass - 1];
    plan.requested[pass] = (choice == 0 ? plan.requested[pass - 1]
                            : (choice == 1 ? Stage::RENDER
                               : (choice == 2 ? Stage::UPSCALED : Stage::PRESENT)));
    plan.mixed |= plan.requested[pass] != plan.requested[pass - 1];
    if (choice > 3) {
      plan.valid = false;
      plan.reason = Reason::INVALID_STAGE;
    } else if (plan.requested[pass] < plan.requested[pass - 1]) {
      plan.valid = false;
      plan.reason = Reason::BACKWARD_STAGE;
    }
  }
  plan.effective = plan.requested;
  if (config.hook_point > 2) {
    plan.valid = false;
    plan.reason = Reason::INVALID_STAGE;
  }
  if (!plan.valid) return plan;
  if (plan.mixed) {
    if (!caps.mixed_dx12 && !caps.mixed_dx11 && !caps.mixed_vulkan) {
      plan.reason = Reason::UNSUPPORTED_BACKEND;
    } else if (plan.requested[plan.pass_count - 1] == Stage::PRESENT) {
      // B1 is an opt-in two-pass SR/DLAA route. Per-frame source and queue
      // proofs belong to the executor, not to this configuration planner.
      const bool b1 = caps.mixed_present_dx12 && caps.mixed_dx12
          && caps.present_available && !caps.ray_reconstruction
          && plan.pass_count == 2 && plan.requested[0] == Stage::UPSCALED;
      const bool vulkan = caps.mixed_vulkan && caps.present_available && plan.requested[0] != Stage::PRESENT;
      if (b1 || vulkan) {
        if (caps.fg_owns_input) {
          plan.reason = Reason::FG_OWNS_INPUT;
        }
      } else {
        plan.reason = Reason::MIXED_PRESENT;
      }
    } else if (caps.fg_owns_input) {
      plan.reason = Reason::FG_OWNS_INPUT;
    }
    if (plan.reason != Reason::NONE) {
      plan.valid = false;
      return plan;
    }
  }
  for (uint32_t pass = 0; pass < plan.pass_count; ++pass) {
    if (caps.ray_reconstruction && plan.effective[pass] == Stage::RENDER) {
      plan.effective[pass] = Stage::UPSCALED;
      plan.reason = Reason::RR_AFTER;
    } else if (!caps.present_available && plan.effective[pass] == Stage::PRESENT) {
      plan.effective[pass] = Stage::UPSCALED;
      plan.reason = Reason::PRESENT_AFTER;
    }
    if (plan.group_count == 0 || plan.groups[plan.group_count - 1].stage != plan.effective[pass]) {
      plan.groups[plan.group_count++] = {.stage = plan.effective[pass], .begin = pass};
    }
    ++plan.groups[plan.group_count - 1].count;
  }
  return plan;
}

// The selected hook and pass order stay intact. Only an admitted base
// frame can use this alternative, never a second pass on the same image.
inline Plan LitePresent(Plan plan) {
  if (plan.valid && !plan.mixed && plan.pass_count == 1 && plan.group_count == 1
      && plan.requested[0] == Stage::RENDER) {
    plan.groups[0].stage = plan.effective[0] = Stage::PRESENT;
    plan.reason = Reason::LITE_PRESENT;
  }
  return plan;
}

inline bool UsesLitePresent(const Plan& plan) {
  return plan.valid && plan.reason == Reason::LITE_PRESENT && plan.effective[0] == Stage::PRESENT;
}

template <typename Resolution>
inline Resolution StageResolution(const Plan& plan, Resolution resolution) {
  if (UsesLitePresent(plan)) {
    resolution.follow_input = false;
    resolution.scale = .50f;
  }
  return resolution;
}

// Only the recording owner supplies these values. Pending work, its
// first execution and each replay reserve the corresponding interval.
struct LiteExecution {
  uint64_t observed = 0;
  bool Pending(uint64_t submitted, bool closed) {
    const bool reserved = (!closed && !submitted) || submitted != observed;
    observed = submitted;
    return reserved;
  }
};

// One application output. A new owner first has to observe a whole source
// interval. A Render reservation vetoes fallback even if its delivery fails.
struct LiteTurn {
  uint64_t generation = 0, configuration = 0, interval = 0, attempt = 0;
  bool render = false;

  void ReserveRender() {
    render = true;
    attempt = 0;
  }
  void Advance(uint64_t output, uint64_t settings, uint64_t serial, bool pending) {
    if (serial && interval == serial && generation == output && configuration == settings) return;
    interval = serial;
    attempt = (output && generation == output && configuration == settings && !render && !pending ? serial : 0);
    generation = output;
    configuration = settings;
    render = false;
  }
  bool Allows(uint64_t output, uint64_t settings, uint64_t serial) const {
    return serial && attempt == serial && output == generation && configuration == settings;
  }
  bool Take(uint64_t output, uint64_t settings, uint64_t serial) {
    if (!Allows(output, settings, serial)) return false;
    attempt = 0;
    return true;
  }
};

// Enumerate only the mutable tail, preserving the preceding and inactive fields.
// The caller checks the entire candidate against its actual backend, models and
// working sizes. An ordered chain alone cannot establish runtime eligibility.
template <typename Eligible>
inline Configuration ProposeStageTail(const Configuration& before, Configuration config, uint32_t first, Eligible eligible) {
  if (eligible(config)) return config;
  auto stored = before;
  stored.pass_count = config.pass_count;
  const auto old_plan = Build(stored);
  Configuration best = config;
  std::array<uint32_t, 3> best_score{UINT32_MAX, UINT32_MAX, UINT32_MAX};
  const uint32_t combinations = 1u << (2 * (config.pass_count - first));
  for (uint32_t code = 0; code < combinations; ++code) {
    auto candidate = config;
    uint32_t remaining = code;
    for (uint32_t index = first; index < config.pass_count; ++index) {
      candidate.stages[index - 1] = remaining % 4;
      remaining /= 4;
    }
    const auto plan = Build(candidate, {.mixed_present_dx12 = true, .mixed_vulkan = true});
    if (!plan.valid) continue;
    std::array<uint32_t, 3> score{};
    for (uint32_t index = first; index < config.pass_count; ++index) {
      const uint32_t old_value = before.stages[index - 1];
      const uint32_t new_value = candidate.stages[index - 1];
      score[0] += old_value != new_value;
      score[1] += (old_value == 0) != (new_value == 0);
      const auto old_stage = static_cast<uint32_t>(old_plan.requested[index]);
      const auto new_stage = static_cast<uint32_t>(plan.requested[index]);
      score[2] += (old_stage > new_stage ? old_stage - new_stage : new_stage - old_stage);
    }
    if (score >= best_score || !eligible(candidate)) continue;
    best = candidate;
    best_score = score;
  }
  // Retain the exact rejected request when no legal candidate exists so the
  // normal capability gate can explain the failure without changing settings.
  return best;
}

template <typename Eligible>
inline Configuration ProposeStageChange(Configuration config, uint32_t pass, uint32_t choice, Eligible eligible) {
  if (config.pass_count < 1 || config.pass_count > kMaxPasses || pass >= config.pass_count
      || choice > (pass == 0 ? 2u : 3u)) return config;
  if ((pass == 0 ? config.hook_point : config.stages[pass - 1]) == choice) return config;
  const auto before = config;
  if (pass == 0) config.hook_point = choice;
  else config.stages[pass - 1] = choice;
  return ProposeStageTail(before, config, pass + 1, eligible);
}

template <typename Eligible>
inline Configuration ProposePassCountChange(Configuration config, uint32_t count, Eligible eligible) {
  if (config.pass_count < 1 || config.pass_count > kMaxPasses || count < 1 || count > kMaxPasses
      || count == config.pass_count) return config;
  const auto before = config;
  config.pass_count = count;
  if (count < before.pass_count) return config;
  return ProposeStageTail(before, config, before.pass_count, eligible);
}

inline Configuration ProposeStageChange(Configuration config, uint32_t pass, uint32_t choice) {
  return ProposeStageChange(config, pass, choice, [](const Configuration& candidate) {
    const auto plan = Build(candidate);
    return plan.valid && plan.reason == Reason::NONE;
  });
}

// Inherited stages can change without a stored-value difference. Confirmation
// covers those effective requests as well as repaired explicit overrides.
inline bool RequiresConfirmation(const Configuration& before, const Configuration& after, uint32_t edited) {
  const auto old_plan = Build(before);
  const auto new_plan = Build(after);
  for (uint32_t pass = 0; pass < new_plan.pass_count; ++pass) {
    if (pass == edited) continue;
    if (old_plan.requested[pass] != new_plan.requested[pass]
        || (pass != 0 && before.stages[pass - 1] != after.stages[pass - 1])) return true;
  }
  return false;
}

}  // namespace renodx::addons::dlss5::stage_plan
