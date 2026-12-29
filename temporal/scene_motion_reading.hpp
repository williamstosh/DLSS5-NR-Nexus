/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
// Adapted from MFG Unlocker live.cpp, LearnedReading and KeepLearnedReading.
// Copyright (c) 2026 Michael Robles. See third_party/mfg-unlocker/LICENSE.
#pragma once

#include <dxgiformat.h>

#include <charconv>
#include <cstdint>
#include <cstdio>
#include <string_view>

#include "../third_party/mfg-unlocker/source/native/scene_feed/live_policy.h"

namespace renodx::addons::dlss5::scene_feed {

// One short screen-relative decoding per game. No texture keys, addresses,
// absolute resolutions, audit costs or proofs survive a process restart.
struct MotionReading {
  char text[96]{};
  bool operator==(const MotionReading&) const = default;
};

// The add-on owns ReShade's configuration, including in a Carrier process.
// The Carrier borrows this optional entry point while it retains the add-on.
using ExchangeMotionReading = void(__stdcall*)(uint32_t, MotionReading*, const MotionReading*) noexcept;
inline ExchangeMotionReading exchange_motion_reading = nullptr;

// Only accept a decoding offered by the current format and engine. The
// database and the older per-game hint share the same screen-relative names.
inline int ReadingIndex(std::string_view name, uint32_t count,
                        const ::scene_feed::live_policy::Hypothesis* readings) noexcept {
  for (uint32_t i = 0; i < count; ++i) {
    char reading[32]{};
    ::scene_feed::live_policy::DescribeHypothesis(readings[i], reading, sizeof(reading));
    if (name == reading) return static_cast<int>(i);
  }
  return -1;
}

inline int LearnedReading(DXGI_FORMAT format, uint64_t layout, uint32_t count,
                          const ::scene_feed::live_policy::Hypothesis* readings) noexcept {
  if (!exchange_motion_reading || !count || readings[0].declared) return -1;
  MotionReading saved;
  exchange_motion_reading(sizeof(saved), &saved, nullptr);
  if (!saved.text[0] || saved.text[sizeof(saved.text) - 1]) return -1;
  const std::string_view value(saved.text);
  const auto* end = value.data() + value.size();
  unsigned stored = 0;
  const auto parsed = std::from_chars(value.data(), end, stored);
  if (parsed.ec != std::errc{} || stored != unsigned(format) || parsed.ptr == end || *parsed.ptr != ':') return -1;
  char suffix[32]{};
  std::snprintf(suffix, sizeof(suffix), "@screen2/%016llx", static_cast<unsigned long long>(layout));
  std::string_view name(parsed.ptr + 1, end);
  if (!name.ends_with(suffix)) return -1;
  name.remove_suffix(std::string_view(suffix).size());
  return ReadingIndex(name, count, readings);
}

inline void KeepLearnedReading(DXGI_FORMAT format, uint64_t layout,
                               const ::scene_feed::live_policy::Hypothesis& screen) noexcept {
  if (!exchange_motion_reading || screen.declared) return;
  char reading[32]{};
  ::scene_feed::live_policy::DescribeHypothesis(screen, reading, sizeof(reading));
  MotionReading value;
  std::snprintf(value.text, sizeof(value.text), "%u:%s@screen2/%016llx",
                unsigned(format), reading, static_cast<unsigned long long>(layout));
  exchange_motion_reading(sizeof(value), nullptr, &value);
}

}  // namespace renodx::addons::dlss5::scene_feed
