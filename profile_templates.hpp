/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include "look_accumulation_config.hpp"
#include "profile_store.hpp"

namespace renodx::addons::dlss5::profiles {

inline constexpr std::uint32_t TEMPLATE_VERSION = 4;
inline constexpr bool DEVELOPMENT_CANDIDATE = true;
inline constexpr std::uint32_t kBalancedHookPoint = 2u;
inline constexpr std::uint32_t kBalancedPreset = 2u;
inline constexpr float kBalancedResolutionScale = 0.67f;

constexpr bool ManagedField(const presets::FieldRule& rule) noexcept {
  return rule.category == presets::FieldRule::QUALITY || rule.category == presets::FieldRule::MULTIPASS;
}

// These settings used to be captured with the picture. Archived values stay
// in their original Slot, independent of the game's current Scene Feed.
inline constexpr const char* SHARED_MOTION_KEYS[] = {
    "NRMotionEstimator", "NRAmdFlowRefinement", "NRAmdAnalysisDetail", "NRAmdAnalysisSize",
    "NRAmdAnalysisWidth", "NRAmdAnalysisPercent", "NRNvofPreset", "NRNvofAnalysisSize",
    "NRNvofAnalysisWidth", "NRNvofSourcePercent"};

constexpr bool SlotMetadata(std::string_view key) noexcept {
  if (key == "NRPresentGuides" || key == "NRNativeDlaa") return true;
  for (const auto* field : SHARED_MOTION_KEYS) {
    if (key == field) return true;
  }
  return false;
}

inline void RemoveSlotMetadata(Json& settings) {
  settings.erase("NRPresentGuides");
  settings.erase("NRNativeDlaa");
  for (const auto* key : SHARED_MOTION_KEYS) settings.erase(key);
}

inline void KeepSlotMetadata(Json& target, const Json& saved) {
  for (const auto& [key, value] : saved.items()) {
    if (SlotMetadata(key)) target.emplace(key, value);
  }
}

inline void UpdatePicture(Slot& slot, Json settings) {
  RemoveSlotMetadata(settings);
  KeepSlotMetadata(settings, slot.snapshot);
  slot.snapshot = std::move(settings);
}

inline void ResetPictureOverrides(Slot& slot) {
  auto retained = Json::object();
  KeepSlotMetadata(retained, slot.overrides);
  slot.overrides = std::move(retained);
}

constexpr bool UsesBalancedPageReset(int target) noexcept {
  return target == 0 || target == 1;  // Quality and Multi-Pass share one picture reset.
}

// Development candidates, not a claim of measured image quality. Runtime supplies
// actual registered Setting fallbacks for the Slot-managed fields only.
inline Json Template(std::size_t index, const Json& registered_defaults) {
  if (index >= 3 || !registered_defaults.is_object()) throw std::invalid_argument("Invalid official template input.");
  for (const auto key : {"NRHookPoint", "NRPasses", "NRPreset", "NRPass2Preset", "NRFollowInputRes", "NRResolutionScale",
                         "NRStyle", "NRAutoMask", "NRSkinStructure", "NRPass2Stage", "NRPass2ResolutionMode",
                         "NRPass2ResolutionScale", "NRPass2FollowPass1", "NRPass2Style", "NRPass2AutoMask", "NRPass2Skin"}) {
    if (!registered_defaults.contains(key)) throw std::invalid_argument("Missing registered template setting.");
  }
  auto settings = registered_defaults;
  // dlssnr.hpp: Upscaled=0, Render=1, Present=2; requested model A=1, B=2.
  settings["NRHookPoint"] = (index == 0 ? 1u : kBalancedHookPoint);
  RemoveSlotMetadata(settings);
  settings["NRPasses"] = (index == 2 ? 2u : 1u);
  settings["NRPreset"] = (index == 2 ? 1u : kBalancedPreset);
  settings["NRFollowInputRes"] = false;
  settings["NRResolutionScale"] = (index == 0 ? .75f : index == 2 ? 1.f : kBalancedResolutionScale);
  settings["NRStyle"] = (index == 2 ? 2u : 0u);  // Default, Natural=1, Cinematic=2.
  if (index == 2) {
    settings["NRAutoMask"] = true;
    settings["NRSkinStructure"] = 0.80f;
    // Pass Stage uses Previous=0, Render=1, Upscaled=2, Present=3.
    settings["NRPass2Stage"] = 3u;
    settings["NRPass2Preset"] = 2u;
    settings["NRPass2ResolutionMode"] = 2u;  // Explicit scale, not follow-input.
    settings["NRPass2ResolutionScale"] = 1.f;
    settings["NRPass2FollowPass1"] = false;
    settings["NRPass2Style"] = 0u;
    settings["NRPass2AutoMask"] = true;
    settings["NRPass2Skin"] = 0.50f;
  }
  return settings;
}

// Validation is mandatory at the application boundary as well as at disk IO.
// Template version is provenance; explicit overrides win when defaults/templates change.
inline Json Resolve(std::size_t index, const Slot& slot, const Json& registered_defaults, const Validator& validator) {
  if (index >= SLOT_IDS.size() || !slot.populated) throw std::invalid_argument("Cannot resolve an invalid or empty Slot.");
  if (slot.template_version > TEMPLATE_VERSION) throw std::invalid_argument("This profile requires a newer template version.");
  std::string error;
  if (!internal::ValidateSettings(registered_defaults, validator, &error)
      || !internal::ValidateSettings(slot.overrides, validator, &error)
      || !internal::ValidateSettings(slot.snapshot, validator, &error)) throw std::invalid_argument(error);
  Json settings;
  if (index < 3) {
    settings = Template(index, registered_defaults);
    KeepSlotMetadata(settings, slot.snapshot);
    settings.update(slot.overrides);
  } else {
    settings = slot.snapshot;
  }
  if (!internal::ValidateSettings(settings, validator, &error)) throw std::invalid_argument(error);
  // Strict encoding also rejects malformed UTF-8 in caller-owned JSON values/keys.
  Json checked;
  if (!presets::ParseJson(settings.dump(), &checked, &error)) throw std::invalid_argument(error);
  return checked;
}

// Load has already checked the old scalar types. Reconstruct the old temporal
// settings (including the template defaults), then express just those settings
// as overrides to the current template. Unrelated template upgrades still use
// their current recipe plus explicit overrides.
inline bool MigrateEditAccumulation(State* state, const Json& registered_defaults, const Validator& validator) {
  State migrated = *state;
  bool changed = false;
  const auto normalize_snapshot = [](Json* settings, bool old_defaults) {
    if (settings->empty()) return false;
    auto migrated_settings = *settings;
    if (old_defaults) {
      for (const auto& keys : look::kAccumulationKeys) {
        migrated_settings.emplace(keys.old_detail, static_cast<uint32_t>(look::LegacyDetail::AUTO));
      }
    }
    look::MigrateAccumulationSettings(&migrated_settings, look::accumulation_migration::Input::COMPLETE);
    if (migrated_settings == *settings) return false;
    *settings = std::move(migrated_settings);
    return true;
  };

  const auto selected = std::find(SLOT_IDS.begin(), SLOT_IDS.end(), migrated.selected);
  const bool old_selection = selected != SLOT_IDS.end()
      && migrated.slots[static_cast<std::size_t>(selected - SLOT_IDS.begin())].template_version < TEMPLATE_VERSION;
  // Keep this before slot resolution: the last applied settings describe what
  // actually ran, not what the (possibly since edited) Slot would apply now.
  changed |= normalize_snapshot(&migrated.last_applied, old_selection);

  for (std::size_t index = 0; index < migrated.slots.size(); ++index) {
    auto& slot = migrated.slots[index];
    if (slot.template_version > TEMPLATE_VERSION) continue;
    const bool old_slot = slot.template_version < TEMPLATE_VERSION;
    if (index >= 3) {
      changed |= normalize_snapshot(&slot.snapshot, false);
      changed |= normalize_snapshot(&slot.overrides, false);
      if (slot.populated && old_slot) {
        slot.template_version = TEMPLATE_VERSION;
        changed = true;
      }
      continue;
    }

    if (slot.snapshot.empty() && slot.overrides.empty()) {
      // An unused official Slot has no old intent. Do not write a manifest
      // merely to make a new install look like it already used the Slots.
      slot.template_version = TEMPLATE_VERSION;
      continue;
    }

    Json old_effective = Json::object();
    for (const auto& keys : look::kAccumulationKeys) {
      if (!old_slot && !look::accumulation_migration::HasLegacy(slot.snapshot, keys)
          && !look::accumulation_migration::HasLegacy(slot.overrides, keys)) continue;
      // Keep the legacy response without turning an absent choice into an explicit Auto.
      old_effective.emplace(keys.old_time, look::LegacyAccumulation{}.manual_ms);
      for (const auto* key : {keys.result, keys.old_manual, keys.old_time, keys.old_manual_detail,
                              keys.old_detail, keys.mode, keys.time, keys.pre_sr}) {
        if (const auto value = slot.snapshot.find(key); value != slot.snapshot.end()) {
          old_effective[key] = *value;
        }
        if (const auto value = slot.overrides.find(key); value != slot.overrides.end()) {
          old_effective[key] = *value;
        }
      }
    }
    if (old_effective.empty()) continue;

    look::MigrateAccumulationSettings(&old_effective, look::accumulation_migration::Input::COMPLETE);
    const auto base = Template(index, registered_defaults);
    for (const auto& keys : look::kAccumulationKeys) {
      for (const auto* key : {keys.old_manual, keys.old_time, keys.old_manual_detail, keys.old_detail}) {
        slot.overrides.erase(key);
        slot.snapshot.erase(key);
      }
      for (const auto* key : {keys.mode, keys.time, keys.pre_sr}) {
        if (const auto value = old_effective.find(key); value != old_effective.end()
            && !slot.overrides.contains(key) && base.at(key) != *value) {
          slot.overrides[key] = *value;
        }
      }
    }
    UpdatePicture(slot, Resolve(index, slot, registered_defaults, validator));
    slot.template_version = TEMPLATE_VERSION;
    changed = true;
  }
  *state = std::move(migrated);
  return changed;
}

}  // namespace renodx::addons::dlss5::profiles
