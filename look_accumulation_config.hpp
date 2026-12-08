/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string_view>

#include <nlohmann/json.hpp>

#include "look_accumulation.hpp"

namespace renodx::addons::dlss5::look {

struct AccumulationSettings {
  AccumulationMode mode = kAccumulationDefaultMode;
  float response_ms = kAccumulationDefaultMs;
  bool pre_sr = false;
};

enum class LegacyDetail : uint32_t { AUTO = 0, OFF = 1, ALWAYS = 2 };

struct LegacyAccumulation {
  bool adjust_results = false;
  uint32_t manual_mode = 0;
  float manual_ms = 60.f;
  std::optional<LegacyDetail> detail;
};

inline constexpr float kLegacyAutoResponseMs = 103.f;  // -1/(60 * log(0.85))

inline AccumulationSettings MigrateLegacyAccumulation(LegacyAccumulation old) {
  if (old.adjust_results && old.manual_mode != 0) {
    const auto time = (std::isfinite(old.manual_ms)
                           ? std::clamp(old.manual_ms, kAccumulationMinMs, kAccumulationMaxMs) : 60.f);
    return {AccumulationMode::OPTICAL_FLOW, time, true};
  }
  if (old.detail == LegacyDetail::OFF) return {AccumulationMode::OFF, kAccumulationDefaultMs, false};
  if (old.detail == LegacyDetail::ALWAYS) return {AccumulationMode::OPTICAL_FLOW, kLegacyAutoResponseMs, true};
  return {(old.detail.has_value() ? AccumulationMode::AUTO : kAccumulationDefaultMode), kLegacyAutoResponseMs, false};
}

struct AccumulationKeys {
  const char* result;
  const char* old_manual;
  const char* old_time;
  const char* old_manual_detail;
  const char* old_detail;
  const char* mode;
  const char* time;
  const char* pre_sr;
};

inline constexpr std::array kAccumulationKeys = {
    AccumulationKeys{"NRLookMode", "NRLookStabilize", "NRLookStabilizeMs", "NRLookStabilizeDetail",
                     "NRDetailStability", "NREditAccumulationMode", "NREditAccumulationMs", "NREditAccumulationPreSR"},
    AccumulationKeys{"NRPass2LookMode", "NRPass2LookStabilize", "NRPass2LookStabilizeMs", "NRPass2LookStabilizeDetail",
                     "NRPass2DetailStability", "NRPass2EditAccumulationMode", "NRPass2EditAccumulationMs", "NRPass2EditAccumulationPreSR"},
    AccumulationKeys{"NRPass3LookMode", "NRPass3LookStabilize", "NRPass3LookStabilizeMs", "NRPass3LookStabilizeDetail",
                     "NRPass3DetailStability", "NRPass3EditAccumulationMode", "NRPass3EditAccumulationMs", "NRPass3EditAccumulationPreSR"},
    AccumulationKeys{"NRPass4LookMode", "NRPass4LookStabilize", "NRPass4LookStabilizeMs", "NRPass4LookStabilizeDetail",
                     "NRPass4DetailStability", "NRPass4EditAccumulationMode", "NRPass4EditAccumulationMs", "NRPass4EditAccumulationPreSR"},
};

inline bool IsRetiredAccumulationKey(std::string_view key) {
  for (const auto& f : kAccumulationKeys) {
    if (key == f.old_manual || key == f.old_time || key == f.old_manual_detail || key == f.old_detail) return true;
  }
  return false;
}

// Quick profiles are strict, just as they were before these fields retired.
inline bool ValidateRetiredAccumulationKey(std::string_view key, const nlohmann::json& value) {
  for (const auto& f : kAccumulationKeys) {
    if (key == f.old_manual_detail) return value.is_boolean();
    if (key == f.old_manual || key == f.old_detail) {
      if (!value.is_number()) return false;
      const double numeric = value.get<double>();
      return std::isfinite(numeric) && numeric >= 0. && numeric <= 2. && std::floor(numeric) == numeric;
    }
    if (key == f.old_time) {
      if (!value.is_number()) return false;
      const double numeric = value.get<double>();
      return std::isfinite(numeric) && numeric >= kAccumulationMinMs && numeric <= kAccumulationMaxMs;
    }
  }
  return false;
}

namespace accumulation_migration {
using Json = nlohmann::json;
enum class Input { PARTIAL, COMPLETE };

inline std::optional<bool> Bool(const Json& from, const char* key) {
  const auto at = from.find(key);
  if (at == from.end() || !at->is_boolean()) return std::nullopt;
  return at->get<bool>();
}

inline std::optional<uint32_t> Enum(const Json& from, const char* key) {
  const auto at = from.find(key);
  if (at == from.end() || !ValidateRetiredAccumulationKey(key, *at)) return std::nullopt;
  return at->get<uint32_t>();
}

inline std::optional<float> Time(const Json& from, const char* key) {
  const auto at = from.find(key);
  if (at == from.end() || !ValidateRetiredAccumulationKey(key, *at)) return std::nullopt;
  return at->get<float>();
}

inline bool HasLegacy(const Json& from, const AccumulationKeys& f) {
  return from.contains(f.old_manual) || from.contains(f.old_time)
      || from.contains(f.old_manual_detail) || from.contains(f.old_detail);
}

inline void SetMissing(Json* to, const char* key, const Json& value) {
  if (!to->contains(key)) (*to)[key] = value;
}

inline void SetStrategy(Json* to, const AccumulationKeys& f, AccumulationSettings config) {
  SetMissing(to, f.mode, static_cast<uint32_t>(config.mode));
  SetMissing(to, f.pre_sr, config.pre_sr);
}
}  // namespace accumulation_migration

// Shared presets carry partial intent. Old installed INIs and persisted Quick
// snapshots instead describe a whole prior configuration and use old defaults.
inline std::array<bool, kAccumulationKeys.size()> MigrateAccumulationSettings(
    nlohmann::json* settings, accumulation_migration::Input input) {
  using namespace accumulation_migration;
  std::array<bool, kAccumulationKeys.size()> preserved_mode{};
  if (settings == nullptr || !settings->is_object()) return preserved_mode;
  for (size_t index = 0; index < kAccumulationKeys.size(); ++index) {
    const auto& f = kAccumulationKeys[index];
    if (!HasLegacy(*settings, f)) continue;
    const auto adjust = Bool(*settings, f.result);
    const auto manual = Enum(*settings, f.old_manual);
    const auto time = Time(*settings, f.old_time);
    const auto detail = Enum(*settings, f.old_detail);

    if (input == Input::COMPLETE) {
      const auto config = MigrateLegacyAccumulation({adjust.value_or(false), manual.value_or(0),
          time.value_or(60.f), detail.has_value() ? std::optional{static_cast<LegacyDetail>(*detail)} : std::nullopt});
      SetStrategy(settings, f, config);
      SetMissing(settings, f.time, config.response_ms);
    } else {
      const bool enables_manual = adjust == true && manual.has_value() && *manual != 0;
      const bool disables_manual = adjust == false || manual == 0u;
      if (enables_manual) {
        SetStrategy(settings, f, {AccumulationMode::OPTICAL_FLOW, kAccumulationDefaultMs, true});
        if (time.has_value()) SetMissing(settings, f.time, *time);
      } else if (disables_manual && detail.has_value()) {
        const auto config = MigrateLegacyAccumulation({false, 0, 60.f, static_cast<LegacyDetail>(*detail)});
        SetStrategy(settings, f, config);
        if (config.mode != AccumulationMode::OFF) {
          SetMissing(settings, f.time, config.response_ms);
        } else if (time.has_value()) {
          SetMissing(settings, f.time, *time);
        }
      } else {
        preserved_mode[index] = (manual.has_value() || detail.has_value())
            && (!settings->contains(f.mode) || !settings->contains(f.pre_sr));
        if (time.has_value()) SetMissing(settings, f.time, *time);
      }
    }

    settings->erase(f.old_manual);
    settings->erase(f.old_time);
    settings->erase(f.old_manual_detail);
    settings->erase(f.old_detail);
  }
  return preserved_mode;
}
}  // namespace renodx::addons::dlss5::look
