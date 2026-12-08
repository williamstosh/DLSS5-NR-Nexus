/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <windows.h>

#include <exception>
#include <iostream>
#include <memory>
#include <string_view>
#include <type_traits>

#define NR_NEXUS_TEMPORAL_DXGI_TEST_DIRECT 1
#include "../temporal_dxgi.hpp"
#include "standalone_vfg_window_cases.hpp"

int main(int argc, char** argv) {
  try {
    const bool pacing_only = argc == 2 && std::string_view(argv[1]) == "--pacing-only";
    if (argc != 1 && !pacing_only) {
      std::cerr << "Usage: standalone_vfg_window_tests [--pacing-only]\n";
      return 2;
    }
    standalone_vfg_window_cases::RunGamePacing();
    if (pacing_only) {
      std::cout << "PASS standalone NVIDIA VFG game pacing evidence=CPU\n";
      return 0;
    }
    d3d12_test::Gpu gpu;
    const std::unique_ptr<std::remove_pointer_t<HWND>, decltype(&DestroyWindow)> window(
        CreateWindowExW(0, L"STATIC", L"NVIDIA VFG fixture", WS_OVERLAPPEDWINDOW,
                        CW_USEDEFAULT, CW_USEDEFAULT, 160, 120, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr),
        &DestroyWindow);
    d3d12_test::Check(window != nullptr, "VFG fixture HWND");
    ShowWindow(window.get(), SW_SHOWNOACTIVATE);
    standalone_vfg_window_cases::Run(&gpu, window.get());
#if defined(NR_NEXUS_DEV_CONTROL)
    constexpr int dev = 1;
#else
    constexpr int dev = 0;
#endif
    std::cout << "PASS standalone NVIDIA VFG window evidence=WARP+MOCK dev=" << dev
              << " phase-admission base-retry generated-retry nonblocking gui-retirement resize"
                 " endpoint-duplicates media-midpoint late-phase-budget\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "FAIL " << error.what() << '\n';
    return 1;
  }
}
