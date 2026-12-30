/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <cstdio>
#include <cstring>
#include <vector>
#include "scene_feed/census_policy.h"

int main() {
  namespace census = scene_feed::census_policy;
  constexpr auto format = DXGI_FORMAT_R16G16B16A16_UNORM;
  constexpr auto kind = census::DumpKind::eRg;
  // The original geometry/MRT selection and budget priority remain unchanged.
  if (!census::IsVelocityCandidate(format, 4, 738)
      || !census::IsVelocityCandidate(format, 1, 60)
      || census::IsVelocityCandidate(format, 0, 738)
      || census::IsVelocityCandidate(format, 4, 1)
      || census::IsVelocityCandidate(DXGI_FORMAT_R16G16B16A16_TYPELESS, 4, 738)
      || census::VelocityCandidateRank(DXGI_FORMAT_R16G16_FLOAT) >= census::VelocityCandidateRank(DXGI_FORMAT_R16G16B16A16_FLOAT)
      || census::VelocityCandidateRank(DXGI_FORMAT_R16G16B16A16_FLOAT) >= census::VelocityCandidateRank(format)
      || census::TexelBytes(format) != 8 || !census::SupportsKind(kind, format)) return 1;

  // Padded staging rows, secondary BA data and skipped texels must not affect the native RG normalized values.
  const uint16_t texels[20] = {0, 65535, 1234, 4321, 1, 2, 3, 4, 5, 6, 32768, 16384, 50000, 60000, 8, 9, 10, 11, 12, 13};
  std::vector<uint8_t> pixels;
  uint32_t width = 0, height = 0;
  if (!census::Decimate(kind, reinterpret_cast<const uint8_t*>(texels), 20, 2, 2, format, 1, pixels, width, height)
      || width != 2 || height != 2 || pixels.size() != 32) return 2;
  float rg[8]{};
  std::memcpy(rg, pixels.data(), sizeof(rg));
  if (rg[0] != 0.0f || rg[1] != 1.0f || rg[2] != 1.0f / 65535.0f || rg[3] != 2.0f / 65535.0f
      || rg[4] != 32768.0f / 65535.0f || rg[5] != 16384.0f / 65535.0f
      || rg[6] != 8.0f / 65535.0f || rg[7] != 9.0f / 65535.0f) return 3;
  const auto dump = census::BuildDump(kind, width, height, 2, 2, format, 1, 7, 10, 42, pixels);
  uint32_t recorded_format = 0;
  std::memcpy(&recorded_format, dump.data() + 28, sizeof(recorded_format));
  if (recorded_format != format || std::memcmp(dump.data() + census::kDumpHeaderBytes, pixels.data(), pixels.size())) return 4;
  std::puts("Nexus census RGBA16 UNORM: all passed");
  return 0;
}
