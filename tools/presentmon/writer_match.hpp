// SPDX-License-Identifier: MIT
#pragma once
#include <cstdint>
#include <optional>
#include <utility>

namespace nexus {
inline constexpr uint8_t CARRIER_DIRECT = 5;
inline constexpr uint8_t CARRIER_TEMPORAL_BASE = 6;

inline constexpr bool CarrierBase(uint8_t backend) {
  return backend == CARRIER_DIRECT || backend == CARRIER_TEMPORAL_BASE;
}

struct WriterMarker {
  uint64_t chain{}, begin{}, end{}, epoch{}, sequence{};
  uint32_t tid{}, phase{};
  uint8_t role{}, backend{};
};

struct WriterAssignment {
  WriterMarker marker;
  bool ambiguous{};

  void Merge(const WriterMarker& next) {
    // A direct observer surrounds the host. Never let it mask a presenting
    // provider's own receipt, including a provider changing during a call.
    if (CarrierBase(marker.backend) == CarrierBase(next.backend)) {
      ambiguous = true;
    } else if (CarrierBase(marker.backend)) {
      *this = {.marker = next};
    }
  }
};

inline bool ValidWriter(const WriterMarker& marker) {
  if (!marker.chain || !marker.tid || !marker.begin || marker.begin >= marker.end) return false;
  if (CarrierBase(marker.backend)) {
    return marker.role == 1 && !marker.phase && marker.epoch && marker.sequence;
  }
  return ((marker.role == 1 && marker.phase == 0) || (marker.role == 2 && marker.phase != 0))
      && (marker.backend == 4 ? marker.epoch && marker.sequence && marker.phase <= 1
                             : marker.backend >= 1 && marker.backend <= 3);
}

// The outer writer's actual chain and actual call bounds are both required.
// An extra incomplete, failed or nested call in that interval is ambiguity,
// not a reason to select the nearest successful call instead.
template<typename Calls>
std::optional<std::pair<uint64_t, uint64_t>> MatchWriter(const WriterMarker& marker, const Calls& calls) {
  if (!ValidWriter(marker)) return std::nullopt;
  std::optional<std::pair<uint64_t, uint64_t>> match;
  const auto first = calls.lower_bound({marker.chain, marker.begin});
  for (auto it = first;
       it != calls.end() && it->first.first == marker.chain && it->first.second < marker.end; ++it) {
    const auto& r = it->second;
    if (r.call_tid != marker.tid) {
      if (CarrierBase(marker.backend)) return std::nullopt;
      continue;
    }
    if (match || r.call_ambiguous || !r.ok || r.end <= it->first.second || r.end > marker.end) return std::nullopt;
    match = it->first;
  }
  if (match && CarrierBase(marker.backend)) {
    // Include concurrent calls already in flight at the outer boundary.
    // The native map retains only the collector's bounded history.
    for (auto it = calls.lower_bound({marker.chain, 0}); it != first; ++it) {
      if (!it->second.end || it->second.end > marker.begin) return std::nullopt;
    }
  }
  return match;
}
}  // namespace nexus
