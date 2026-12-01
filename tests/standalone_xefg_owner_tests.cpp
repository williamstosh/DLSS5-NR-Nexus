/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <iostream>
#include <string_view>

#include "standalone_xefg_owner_cases.hpp"

int main() {
#if defined(NR_NEXUS_DEV_CONTROL)
  std::cout << "Standalone XeFG fixture mode: DEV\n";
#else
  std::cout << "Standalone XeFG fixture mode: ordinary\n";
#endif
  unsigned checks = 0, failures = 0;
  standalone_xefg_owner_cases::Run([&](bool passed, std::string_view message) {
    ++checks;
    if (!passed) {
      ++failures;
      std::cerr << "FAIL standalone XeFG: " << message << '\n';
    }
  });
  std::cout << "Standalone XeFG owner contracts: " << checks << " checks, " << failures << " failures\n";
  return (failures == 0 ? 0 : 1);
}
