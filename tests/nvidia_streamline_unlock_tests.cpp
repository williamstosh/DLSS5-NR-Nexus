/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <windows.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "nvidia_streamline_unlock_cases.hpp"

namespace {
uint32_t checks = 0;
uint32_t failures = 0;

void Check(bool condition, const char* message) {
  ++checks;
  if (condition) return;
  ++failures;
  std::fprintf(stderr, "FAIL: %s\n", message);
}

bool ReadAll(const std::filesystem::path& path, std::vector<uint8_t>& bytes) {
  std::ifstream file(path, std::ios::binary | std::ios::ate);
  if (!file) return false;
  const auto size = file.tellg();
  if (size <= 0) return false;
  bytes.resize(static_cast<size_t>(size));
  file.seekg(0);
  file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  return static_cast<bool>(file);
}
}  // namespace

int main(int argc, char** argv) {
  const std::filesystem::path sdk = argc > 1 ? std::filesystem::path(argv[1])
      : std::filesystem::path(".local/xefg-streamline");
  nvidia_streamline_unlock_cases::RunPolicy(Check);
  std::vector<uint8_t> provider, plugin;
  if (!ReadAll(sdk / "nvngx_dlssg.dll", provider) || !ReadAll(sdk / "sl.dlss_g.dll", plugin)) {
    std::fprintf(stderr, "unlock test requires the locked Streamline runtime at %s\n",
                 sdk.string().c_str());
    return 2;
  }
  nvidia_streamline_unlock_cases::RunLockedBinaries(Check, provider.data(), provider.size(),
                                                    plugin.data(), plugin.size());
  nvidia_streamline_unlock_cases::RunPreAdaPreparation(Check, (sdk / "nvngx_dlssg.dll").c_str());
  for (int index = 2; index < argc; ++index) {
    std::vector<uint8_t> extra;
    if (!ReadAll(std::filesystem::path(argv[index]), extra)) {
      std::fprintf(stderr, "unlock test cannot read the extra runtime at %s\n", argv[index]);
      return 2;
    }
    if (!nvidia_streamline_unlock_cases::RunExtraRuntimeImage(Check, extra.data(), extra.size())) {
      std::fprintf(stderr, "unlock test does not recognize the extra runtime %s\n", argv[index]);
      ++checks;
      ++failures;
      std::fprintf(stderr, "FAIL: extra runtime image identity matches a known fixture\n");
    }
  }
  std::printf("nvidia_unlock checks=%u failures=%u\n", checks, failures);
  return failures == 0 ? 0 : 1;
}
