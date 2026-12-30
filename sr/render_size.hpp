/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <shared_mutex>
#include <utility>

#include "source.hpp"

namespace renodx::addons::dlss5::sr {

inline std::atomic_bool enabled{false};

// These are game requests. The renderer may submit a different size, and a
// translated DLSS feature can have a different NGX PerfQualityValue.
enum class GameMode : uint8_t {
  PERFORMANCE,
  BALANCED,
  QUALITY,
  ULTRA_PERFORMANCE,
  ULTRA_QUALITY,
  NATIVE_AA,
  ULTRA_QUALITY_PLUS,
  COUNT,
  UNKNOWN = 255,
};
inline constexpr size_t GAME_MODE_COUNT = static_cast<size_t>(GameMode::COUNT);
inline constexpr uint32_t FIRST_XESS_MODE = 100;

inline constexpr GameMode GameModeFor(Source source, uint32_t raw_mode) noexcept {
  using enum GameMode;
  switch (source) {
    case Source::NATIVE:
      return raw_mode <= static_cast<uint32_t>(NATIVE_AA) ? static_cast<GameMode>(raw_mode) : UNKNOWN;
    case Source::FFX: {
      constexpr std::array modes{NATIVE_AA, QUALITY, BALANCED, PERFORMANCE, ULTRA_PERFORMANCE};
      return raw_mode < modes.size() ? modes[raw_mode] : UNKNOWN;
    }
    case Source::XESS: {
      constexpr std::array modes{ULTRA_PERFORMANCE, PERFORMANCE, BALANCED, QUALITY,
                                 ULTRA_QUALITY, ULTRA_QUALITY_PLUS, NATIVE_AA};
      return raw_mode >= FIRST_XESS_MODE && raw_mode - FIRST_XESS_MODE < modes.size()
          ? modes[raw_mode - FIRST_XESS_MODE] : UNKNOWN;
    }
    case Source::TEMPORAL:
      // A replaced temporal dispatch has no provider quality query.
      return UNKNOWN;
  }
  return UNKNOWN;
}

// Independent preferences in hundredths of a percent per axis. The common
// scale runs from 3:1 (Ultra Performance) to native. Zero uses the mode default.
inline std::array<std::atomic_uint32_t, GAME_MODE_COUNT> game_ratios{};
inline std::atomic_bool unified_ratio{false};
inline std::atomic_uint32_t global_ratio{0};
// Zero follows the game. The settings editor has its own independent index.
inline std::atomic_uint32_t requested_mode{0};

// A live official profile can suggest a fallback without changing the
// saved mode, the ratio editor, or the game's reported mode.
inline std::atomic<GameMode> profile_mode{GameMode::UNKNOWN};

inline GameMode RequestedMode(uint32_t value = requested_mode.load()) noexcept {
  return value && value <= GAME_MODE_COUNT ? static_cast<GameMode>(value - 1) : GameMode::UNKNOWN;
}

// A preset can change the active scope and both sets of values together.
// SDK queries must see one complete batch without taking the runtime lock.
inline std::shared_mutex ratio_batch_mutex;

inline constexpr bool ValidRenderRatio(uint32_t value) noexcept {
  return value == 0 || (value >= 3333 && value <= 10000);
}

// Map a requested or submitted render area to a legal NGX quality.
// This does not identify which mode the player selected in the game.
inline constexpr int QualityFromDimensions(uint32_t render_width, uint32_t render_height,
                                           uint32_t output_width, uint32_t output_height) noexcept {
  if (render_width == 0 || render_height == 0 || render_width > output_width || render_height > output_height) {
    return -1;
  }
  if (render_width == output_width && render_height == output_height) return 5;  // DLAA
  // Match the recommendation boundaries for a dimension-derived mode.
  const uint64_t input = render_width, output = output_width;
  if (input * 8 >= output * 5) return 2;     // Quality
  if (input * 50 >= output * 27) return 1;  // Balanced
  if (input * 12 >= output * 5) return 0;   // Performance
  return 3;                      // Ultra Performance
}

// NGX has no independent query object for a second mode. These are the
// existing engine scale choices, subject to both SDK resolution bounds.
inline constexpr uint32_t NativeModeRatio(GameMode mode) noexcept {
  switch (mode) {
    case GameMode::ULTRA_PERFORMANCE: return 3333;
    case GameMode::PERFORMANCE: return 5000;
    case GameMode::BALANCED: return 5800;
    case GameMode::QUALITY: return 6667;
    case GameMode::NATIVE_AA: return 10000;
    default: return 0;
  }
}

struct RatioSelection {
  GameMode mode = GameMode::UNKNOWN;
  uint32_t basis_points = 0;
  bool unified = false;
  GameMode requested = GameMode::UNKNOWN;
  GameMode profile = GameMode::UNKNOWN;
  bool native_default = false;

  bool Automatic() const noexcept { return !basis_points && requested == GameMode::UNKNOWN; }
  uint32_t EngineRatio() const noexcept {
    return basis_points ? basis_points : NativeModeRatio(Automatic() ? profile : requested);
  }

  bool WantsModeDefault() const noexcept {
    return !basis_points && requested < GameMode::COUNT && requested != mode;
  }
};

inline RatioSelection ResolveRatio(GameMode mode, bool native_default = false) noexcept {
  const std::shared_lock lock(ratio_batch_mutex);
  if (!enabled.load() || (mode >= GameMode::COUNT && !native_default)) return {.mode = mode};
  const auto index = requested_mode.load();
  if (index > GAME_MODE_COUNT) return {.mode = mode};
  const auto requested = RequestedMode(index);
  const auto target = (requested == GameMode::UNKNOWN ? mode : requested);
  const bool unified = unified_ratio.load();
  if (!unified && target >= GameMode::COUNT) return {.mode = mode};
  const auto value = (unified ? global_ratio.load() : game_ratios[static_cast<size_t>(target)].load());
  if (!ValidRenderRatio(value)) return {.mode = mode};
  // A known quality belongs to the game, including each mode of a menu
  // probe. Only a mode-less native callback can use an official fallback.
  const auto profile = native_default && !value && requested == GameMode::UNKNOWN
      ? profile_mode.load(std::memory_order_acquire) : GameMode::UNKNOWN;
  return {.mode = mode, .basis_points = value, .unified = unified, .requested = requested,
          .profile = profile, .native_default = native_default};
}

inline RatioSelection ResolveRatio(Source source, uint32_t raw_mode) noexcept {
  return ResolveRatio(GameModeFor(source, raw_mode));
}

struct LegacyDlaaSelection {
  uint32_t mode;
  bool unified;
};

// Old standalone DLAA did not consult dormant SR ratios. Leave active SR
// alone. Otherwise keep the scales saved and avoid activating a reduced size.
inline constexpr LegacyDlaaSelection MigrateLegacyDlaa(bool sr_active, bool unified,
                                                       uint32_t global, uint32_t native_aa) noexcept {
  if (sr_active) return {.mode = 0u, .unified = unified};
  const bool keep_global = unified && (global == 0u || global == 10000u);
  const bool use_native = keep_global || native_aa == 0u || native_aa == 10000u;
  return {.mode = use_native ? static_cast<uint32_t>(GameMode::NATIVE_AA) + 1u : 0u, .unified = keep_global};
}

// Neither a temporal pass nor a final image has an SDK quality query.
// Only the game can resize an existing view. Never substitute same-size
// antialiasing for requested upscaling, or upscaling for native AA.
inline bool AllowsTemporalInput(bool native_size) noexcept {
  const std::shared_lock lock(ratio_batch_mutex);
  const auto index = requested_mode.load();
  if (index > GAME_MODE_COUNT) return false;
  const auto requested = RequestedMode(index);
  const bool unified = unified_ratio.load();
  if (!unified && requested == GameMode::UNKNOWN) return true;
  const auto points = (unified ? global_ratio.load() : game_ratios[static_cast<size_t>(requested)].load());
  if (!ValidRenderRatio(points)) return false;
  if (points) return native_size == (points == 10000);
  return requested == GameMode::UNKNOWN || native_size == (requested == GameMode::NATIVE_AA);
}

inline bool AllowPresentDlaa() noexcept {
  return AllowsTemporalInput(true);
}

struct RenderExtent {
  uint32_t width = 0;
  uint32_t height = 0;
  bool operator==(const RenderExtent&) const = default;
};

namespace resolution {
// Keep the exact common fractions behind their rounded display values.
inline constexpr std::pair<uint32_t, uint32_t> Fraction(uint32_t basis_points) noexcept {
  switch (basis_points) {
    case 3333: return {1, 3};
    case 6667: return {2, 3};
    case 7692: return {10, 13};
    default: return {basis_points, 10000};
  }
}
}  // namespace resolution

inline constexpr float TargetUpscaleRatio(uint32_t basis_points) noexcept {
  if (!basis_points || !ValidRenderRatio(basis_points)) return 0.f;
  const auto [numerator, denominator] = resolution::Fraction(basis_points);
  return static_cast<float>(denominator) / static_cast<float>(numerator);
}

inline constexpr RenderExtent TargetRenderSize(uint32_t basis_points, RenderExtent output) noexcept {
  if (!output.width || !output.height || !basis_points || !ValidRenderRatio(basis_points)) return {};
  const auto [numerator, denominator] = resolution::Fraction(basis_points);
  const auto dimension = [=](uint32_t size) {
    return static_cast<uint32_t>((uint64_t{size} * numerator + denominator / 2) / denominator);
  };
  const RenderExtent result{dimension(output.width), dimension(output.height)};
  return result.width && result.height ? result : RenderExtent{};
}

// FidelityFX computes the quotient in float and truncates each axis.
inline constexpr RenderExtent FfxRenderSize(float ratio, RenderExtent output) noexcept {
  if (!(ratio >= 1.f && ratio <= 3.f) || output.width > INT32_MAX || output.height > INT32_MAX) return {};
  return {static_cast<uint32_t>(static_cast<float>(output.width) / ratio),
          static_cast<uint32_t>(static_cast<float>(output.height) / ratio)};
}

inline constexpr bool MatchesRenderSize(RenderExtent actual, RenderExtent target) noexcept {
  // The SDK and the engine can round a fractional result in opposite directions.
  const auto matches = [](uint32_t a, uint32_t b) {
    return a && b && (a > b ? a - b : b - a) <= 1;
  };
  return matches(actual.width, target.width) && matches(actual.height, target.height);
}

// Games can query every menu mode and query their dynamic limits each frame.
// A query describes an answer only, never the currently executing game mode.
struct QueryStatus {
  uint64_t size_queries = 0;
  uint64_t ratio_queries = 0;
  int size_mode = -1;
  int ratio_mode = -1;
  uint32_t size_basis_points = 0;
  uint32_t ratio_basis_points = 0;
  bool size_unified = false;
  bool ratio_unified = false;
  GameMode size_requested = GameMode::UNKNOWN;
  GameMode ratio_requested = GameMode::UNKNOWN;
  GameMode size_profile = GameMode::UNKNOWN;
  bool native_default = false;
  RenderExtent output{}, original{}, returned{}, minimum{}, maximum{};
  float original_ratio = 0.f;
  float returned_ratio = 0.f;
};

namespace resolution {
struct Queries {
  std::shared_mutex mutex;
  QueryStatus latest;
  std::array<QueryStatus, GAME_MODE_COUNT> modes{};
};
inline std::array<Queries, static_cast<unsigned>(Source::TEMPORAL) + 1> queries{};
}  // namespace resolution

inline QueryStatus RecordSizeQuery(Source source, uint32_t raw_mode, RatioSelection selection, RenderExtent output,
                            RenderExtent original, RenderExtent returned, RenderExtent minimum = {},
                            RenderExtent maximum = {}) noexcept {
  if (selection.mode >= GameMode::COUNT && !selection.native_default) return {};
  auto& queries = resolution::queries[static_cast<unsigned>(source)];
  std::unique_lock lock(queries.mutex);
  // A provider default has no game quality slot and must not overwrite
  // the last Performance / Balanced / Quality query made by the game.
  auto* mode = selection.native_default ? nullptr : &queries.modes[static_cast<size_t>(selection.mode)];
  for (auto* item : {&queries.latest, mode}) {
    if (!item) continue;
    ++item->size_queries;
    item->size_mode = selection.native_default ? -1 : static_cast<int>(raw_mode);
    item->size_profile = selection.profile;
    item->native_default = selection.native_default;
    item->size_basis_points = selection.basis_points;
    item->size_unified = selection.unified;
    item->size_requested = selection.requested;
    item->output = output;
    item->original = original;
    item->returned = returned;
    item->minimum = minimum;
    item->maximum = maximum;
  }
  return mode ? *mode : queries.latest;
}

inline void RecordRatioQuery(Source source, uint32_t raw_mode, RatioSelection selection,
                             float original, float returned) noexcept {
  if (selection.mode >= GameMode::COUNT) return;
  auto& queries = resolution::queries[static_cast<unsigned>(source)];
  std::unique_lock lock(queries.mutex);
  for (auto* item : {&queries.latest, &queries.modes[static_cast<size_t>(selection.mode)]}) {
    ++item->ratio_queries;
    item->ratio_mode = static_cast<int>(raw_mode);
    item->ratio_basis_points = selection.basis_points;
    item->ratio_unified = selection.unified;
    item->ratio_requested = selection.requested;
    item->original_ratio = original;
    item->returned_ratio = returned;
  }
}

inline QueryStatus SizeQuerySnapshot(Source source, GameMode mode = GameMode::UNKNOWN) noexcept {
  auto& queries = resolution::queries[static_cast<unsigned>(source)];
  std::shared_lock lock(queries.mutex);
  return mode < GameMode::COUNT ? queries.modes[static_cast<size_t>(mode)] : queries.latest;
}

inline QueryStatus SizeQuerySnapshot(Source source, std::array<QueryStatus, GAME_MODE_COUNT>* modes) noexcept {
  auto& queries = resolution::queries[static_cast<unsigned>(source)];
  std::shared_lock lock(queries.mutex);
  if (modes) {
    *modes = queries.modes;
  }
  return queries.latest;
}

}  // namespace renodx::addons::dlss5::sr
