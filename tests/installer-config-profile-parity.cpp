// SPDX-License-Identifier: MIT
#include "profile_store.hpp"

#include <cmath>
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
  if (!state.slots[3].populated || state.slots[3].name != "My renamed quality"
      || std::abs(state.slots[3].snapshot["NRIntensity"].get<double>() - 1.4) > 0.00001
      || state.slots[3].snapshot.contains("NRHdrBackend") || !state.slots[4].populated
      || state.slots[4].name != "Other quality" || state.slots[5].populated) return 4;
  std::cout << "Production profile reader accepted Manager's Max and custom slots, independent HDR, resource strategy and ownership.\n";
}
