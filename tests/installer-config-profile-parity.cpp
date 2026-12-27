// SPDX-License-Identifier: MIT
#include "profile_store.hpp"

#include <iostream>

int main(int argc, char** argv) {
  if (argc != 2) return 1;
  namespace profiles = renodx::addons::dlss5::profiles;
  namespace presets = renodx::addons::dlss5::presets;
  profiles::State state;
  std::string error;
  const auto validate = [](std::string_view key, const profiles::Json& value) {
    const auto* rule = presets::FindRule(key);
    return rule != nullptr && (value.is_boolean() || value.is_number() || value.is_string());
  };
  if (!profiles::Read(argv[1], validate, &state, &error)) {
    std::cerr << error << '\n';
    return 2;
  }
  if (state.selected != "official_max" || state.last_applied["NRPasses"] != 2
      || state.last_applied["NRResolutionScale"] != 1.0
      || state.last_applied.contains("NRHdrBackend")
      || !state.slots[2].populated || state.last_applied["NRAdaptiveResourceStrategy"] != 0) return 3;
  std::cout << "Production profile reader accepted Manager's Max slot, independent HDR, resource strategy and ownership.\n";
}

