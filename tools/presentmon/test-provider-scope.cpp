// SPDX-License-Identifier: MIT
#include "../../temporal/presentmon_writer.hpp"
#include <cstdio>
#include <iostream>
#include <string>
#include <string_view>

int wmain(int argc, wchar_t** argv) {
  namespace writer = renodx::addons::dlss5::temporal_backend::presentmon_writer;
  if (argc != 2) return 2;
  const std::wstring_view mode(argv[1]);
  if (mode != L"early" && mode != L"late") return 2;
  if (mode == L"early") {
    (void)writer::Provider();
  }
  std::puts("ready");
  std::fflush(stdout);
  std::string line;
  while (std::getline(std::cin, line)) {
    if (line != "check") return 3;
    const bool enabled = TraceLoggingProviderEnabled(writer::Provider(), 5, 0);
    std::printf("enabled %d\n", int(enabled));
    std::fflush(stdout);
  }
  return 0;
}
