// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <cstdint>

namespace veyra::engine {
constexpr bool validVfgMediumFlowResolution(uint32_t resolution) {
  return resolution == 540 || resolution == 720 || resolution == 864 || resolution == 1080;
}
constexpr bool validVfgHighFlowResolution(uint32_t resolution) {
  return resolution == 540 || resolution == 480 || resolution == 448 || resolution == 416 || resolution == 384;
}
}
