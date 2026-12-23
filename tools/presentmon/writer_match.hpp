// SPDX-License-Identifier: MIT
#pragma once
#include <cstdint>
#include <optional>
#include <utility>

namespace nexus {
struct WriterMarker {
  uint64_t chain{}, begin{}, end{}, epoch{}, sequence{};
  uint32_t tid{}, phase{};
  uint8_t role{}, backend{};
};

inline bool ValidWriter(const WriterMarker& marker) {
  return marker.chain && marker.tid && marker.begin && marker.begin < marker.end
      && ((marker.role == 1 && marker.phase == 0) || (marker.role == 2 && marker.phase != 0))
      && marker.backend >= 1 && marker.backend <= 3;
}

// The outer writer's actual chain and actual call bounds are both required.
// An extra incomplete, failed or nested call in that interval is ambiguity,
// not a reason to select the nearest successful call instead.
template<typename Calls>
std::optional<std::pair<uint64_t, uint64_t>> MatchWriter(const WriterMarker& marker, const Calls& calls) {
  if (!ValidWriter(marker)) return std::nullopt;
  std::optional<std::pair<uint64_t, uint64_t>> match;
  for (auto it = calls.lower_bound({marker.chain, marker.begin});
       it != calls.end() && it->first.first == marker.chain && it->first.second < marker.end; ++it) {
    const auto& r = it->second;
    if (r.call_tid != marker.tid) continue;
    if (match || r.call_ambiguous || !r.ok || r.end <= it->first.second || r.end > marker.end) return std::nullopt;
    match = it->first;
  }
  return match;
}
}  // namespace nexus
