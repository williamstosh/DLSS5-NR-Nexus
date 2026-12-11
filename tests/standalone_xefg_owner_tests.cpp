/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <iostream>
#include <array>
#include <cstdint>
#include <string_view>

#include "standalone_xefg_owner_cases.hpp"
#include "standalone_xefg_pacing_cases.hpp"
#include "standalone_xefg_handoff_cases.hpp"
#include "standalone_xefg_direct_cases.hpp"
#include "standalone_xefg_relay_lifetime_cases.hpp"
#include "standalone_xefg_sdk_relay_cases.hpp"
#include "standalone_xefg_selection_cases.hpp"

int main(int argc, char** argv) {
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
  namespace compatibility = renodx::addons::dlss5::temporal_backend::standalone_xefg::compatibility;
  const auto compatibility_begin = failures;
  constexpr std::array<uint8_t, 3> bytes{'a', 'b', 'c'};
  check(compatibility::MatchesHash(bytes, "BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD"),
        "the compatibility fingerprint matches known SHA-256 bytes");
  check(!compatibility::MatchesHash(bytes, compatibility::XEFG_IMAGE.sha256),
        "a different file cannot satisfy the locked XeFG fingerprint");
  if (failures == compatibility_begin) {
    std::cout << "PASS standalone XeFG locked image fingerprints evidence=CPU\n";
  }
  const auto physical_clock_begin = failures;
  standalone_xefg_owner_cases::RunDynamicExternalLimit(check);
  standalone_xefg_owner_cases::RunDynamicWorkload(check);
  standalone_xefg_owner_cases::RunDynamicStability(check);
  if (failures == physical_clock_begin) {
    std::cout << "PASS XeFG Auto clock, workload and trial stability evidence=CPU\n";
  }
  if (argc == 2 && std::string_view(argv[1]) == "--dynamic-only") {
    std::cout << "Standalone XeFG Auto contracts: " << checks << " checks, " << failures << " failures\n";
    return (failures == 0 ? 0 : 1);
  }
  standalone_xefg_owner_cases::Run(check);
  standalone_xefg_owner_cases::RunOutputLimit(check);
  standalone_xefg_relay_lifetime_cases::Run(check);
  const auto pacing_begin = failures;
  standalone_xefg_pacing_cases::Run(check);
  if (failures == pacing_begin) {
    std::cout << "PASS standalone XeFG bounded output pacing policy\n";
  }
  const auto first_present_begin = failures;
  standalone_xefg_direct_cases::RunFirstPresentOwnership(check);
  if (failures == first_present_begin) {
    std::cout << "PASS SDK direct first-I submit ownership and Intel fallback evidence=CPU+MOCK\n";
  }
  const auto first_gate_begin = failures;
  standalone_xefg_direct_cases::RunFirstGateFeedback(check);
  if (failures == first_gate_begin) {
    std::cout << "PASS SDK direct first-I readiness feedback and generation isolation evidence=CPU\n";
  }
  const auto relay_begin = failures;
  standalone_xefg_sdk_relay_cases::Run(check);
  if (failures == relay_begin) {
    std::cout << "PASS SDK queue relay retains one writer and forwards DXGI results evidence=WARP+MOCK\n";
  }
  if (standalone_xefg_selection_cases::Run(check)) {
    std::cout << "PASS standalone XeFG five-state directed selections (20) evidence=WARP+MOCK\n";
  }
  const auto auto_selection_begin = failures;
  standalone_xefg_selection_cases::RunDynamic(check);
  if (failures == auto_selection_begin) {
    std::cout << "PASS standalone XeFG Auto 2x physical apply, base-only and recovery evidence=WARP+MOCK\n";
  }
  const auto software_selection_begin = failures;
  standalone_xefg_selection_cases::RunSoftware(check);
  if (failures == software_selection_begin) {
    std::cout << "PASS standalone XeFG software pacing selection, gate and pending base handoff evidence=WARP+MOCK\n";
  }
  const bool handoff = standalone_xefg_handoff_cases::Run() == 0;
  check(handoff, "staged DX12 FG handoff under a held old fence");
  if (handoff) {
    std::cout << "PASS staged DX12 FG handoff evidence=WARP+MOCK\n";
  }
  std::cout << "Standalone XeFG owner contracts: " << checks << " checks, " << failures << " failures\n";
  return (failures == 0 ? 0 : 1);
}
