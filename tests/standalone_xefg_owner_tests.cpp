/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <iostream>
#include <string_view>

#include "standalone_xefg_owner_cases.hpp"
#include "standalone_xefg_pacing_cases.hpp"
#include "standalone_xefg_handoff_cases.hpp"

int main() {
#if defined(NR_NEXUS_DEV_CONTROL)
  std::cout << "Standalone XeFG fixture mode: DEV\n";
#else
  std::cout << "Standalone XeFG fixture mode: ordinary\n";
#endif
  unsigned checks = 0, failures = 0;
  const auto check = [&](bool passed, std::string_view message) {
    ++checks;
    if (!passed) {
      ++failures;
      std::cerr << "FAIL standalone XeFG: " << message << '\n';
    }
  };
  standalone_xefg_owner_cases::Run(check);
  const auto pacing_begin = failures;
  standalone_xefg_pacing_cases::Run(check);
  if (failures == pacing_begin) {
    std::cout << "PASS standalone XeFG bounded output pacing policy\n";
  }
  const bool handoff = standalone_xefg_handoff_cases::Run() == 0;
  check(handoff, "staged DX12 FG handoff under a held old fence");
  if (handoff) {
    std::cout << "PASS staged DX12 FG handoff evidence=WARP+MOCK\n";
  }
  std::cout << "Standalone XeFG owner contracts: " << checks << " checks, " << failures << " failures\n";
  return (failures == 0 ? 0 : 1);
}
