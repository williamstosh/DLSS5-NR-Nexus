/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <cstdint>

#include "render_size.hpp"

namespace renodx::addons::dlss5::sr {

struct QueryRatioRange {
  uint32_t first = 0;
  uint32_t last = 0;
  explicit constexpr operator bool() const noexcept { return first != 0; }
  bool operator==(const QueryRatioRange&) const = default;
};

// Project an attributed SDK size recommendation into the existing uniform
// ratio units. The caller must verify output/provider generation and mode.
inline constexpr QueryRatioRange ProjectQueryRatioRange(Source source, const QueryStatus& evidence,
                                                         RenderExtent output, bool matching_query) noexcept {
  const bool native_default = source == Source::NATIVE && evidence.native_default;
  if (!matching_query || !evidence.size_queries || evidence.output != output
      || (source != Source::NATIVE && source != Source::XESS)
      || (!native_default && GameModeFor(source, static_cast<uint32_t>(evidence.size_mode)) == GameMode::UNKNOWN)) return {};

  const auto& minimum = evidence.minimum;
  const auto& maximum = evidence.maximum;
  const auto& original = evidence.original;
  if (!minimum.width || !minimum.height || original.width < minimum.width || original.height < minimum.height
      || original.width > maximum.width || original.height > maximum.height
      || original.width > output.width || original.height > output.height
      || (source == Source::NATIVE && (maximum.width > output.width || maximum.height > output.height))) return {};

  const auto first_satisfying = [](const auto& condition) {
    uint32_t first = 3333, end = 10001;
    while (first < end) {
      const uint32_t middle = first + (end - first) / 2;
      if (condition(middle)) {
        end = middle;
      } else {
        first = middle + 1;
      }
    }
    return first;
  };
  const uint32_t first = first_satisfying([&](uint32_t points) {
    const auto size = TargetRenderSize(points, output);
    return size.width >= minimum.width && size.height >= minimum.height;
  });
  const uint32_t end = first_satisfying([&](uint32_t points) {
    const auto size = TargetRenderSize(points, output);
    return size.width > maximum.width || size.height > maximum.height;
  });
  if (first >= end || TargetRenderSize(first, output) == TargetRenderSize(end - 1, output)) return {};
  return {first, end - 1};
}

// A live FFX context declares its resource ceiling at Create. The size
// query may recommend any ratio within it, while Dispatch owns actual size.
inline constexpr QueryRatioRange ProjectFfxRatioRange(RenderExtent output, RenderExtent maximum) noexcept {
  constexpr uint32_t first = 3333;
  const auto smallest = FfxRenderSize(TargetUpscaleRatio(first), output);
  if (!smallest.width || !smallest.height || smallest.width > maximum.width || smallest.height > maximum.height) return {};
  uint32_t low = first, high = 10001;
  while (low < high) {
    const uint32_t middle = low + (high - low) / 2;
    const auto target = FfxRenderSize(TargetUpscaleRatio(middle), output);
    if (target.width > maximum.width || target.height > maximum.height) {
      high = middle;
    } else {
      low = middle + 1;
    }
  }
  const auto last = low - 1;
  if (smallest == FfxRenderSize(TargetUpscaleRatio(last), output)) return {};
  return {first, last};
}

}  // namespace renodx::addons::dlss5::sr
