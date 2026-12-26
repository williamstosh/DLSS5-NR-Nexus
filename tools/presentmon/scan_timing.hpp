// SPDX-License-Identifier: MIT
#pragma once

#include "native_receipt.hpp"

#include <array>
#include <cstdio>

namespace nexus {

// Keep the DXGI return separate from deferred driver work. Missing events
// stay zero even when a later scan is known. Append to one diagnostic line.
inline auto ScanTimingFields(const NativeReceipt& r) noexcept {
  std::array<char, 320> text{};
  const auto length = std::snprintf(text.data(), text.size(),
      " end=%llu call_tid=%u call_ok=%u call_ambiguous=%u driver_tid=%u driver_completed=%llu"
      " packet_qpc=%llu window_qpc=%llu independent_qpc=%llu flip_qpc=%llu",
      r.end, r.call_tid, unsigned(r.ok), unsigned(r.call_ambiguous), r.driver_tid, r.driver_completed,
      r.packet_qpc, r.window_qpc, r.independent_qpc, r.flip_qpc);
  if (length < 0 || static_cast<size_t>(length) >= text.size()) text[0] = '\0';
  return text;
}

}  // namespace nexus
