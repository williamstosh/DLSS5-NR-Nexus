/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include "../temporal/frayxel_roi_owner.hpp"

#if defined(ROI_OWNER_MOCK_DLL)
namespace roi = renodx::addons::dlss5::temporal_backend::frayxel::roi;
extern "C" __declspec(dllexport) bool Register(uintptr_t producer) { return roi::owners.Register(producer); }
extern "C" __declspec(dllexport) uintptr_t Unique() { return roi::owners.Unique(); }
extern "C" __declspec(dllexport) void Unregister(uintptr_t producer) { roi::owners.Unregister(producer); }
#else
#include <Windows.h>
#include <cstdio>
struct Module {
  HMODULE module;
  bool (*reg)(uintptr_t);
  uintptr_t (*unique)();
  void (*unreg)(uintptr_t);
};
static Module Load(const wchar_t* path) {
  const auto module = LoadLibraryW(path);
  if (!module) return {};
  return {module,
      reinterpret_cast<bool (*)(uintptr_t)>(GetProcAddress(module, "Register")),
      reinterpret_cast<uintptr_t (*)()>(GetProcAddress(module, "Unique")),
      reinterpret_cast<void (*)(uintptr_t)>(GetProcAddress(module, "Unregister"))};
}
int wmain(int argc, const wchar_t* argv[]) {
  if (argc != 3) return 2;
  const auto addon = Load(argv[1]), backend = Load(argv[2]);
  if (!addon.module || !backend.module || !addon.reg || !addon.unique || !addon.unreg
      || !backend.reg || !backend.unique || !backend.unreg) return 3;
  // Reproduce the original failure: separate DLL images own separate inline
  // state. A backend arm cannot see a Frayxel window registered in the add-on.
  if (!addon.reg(0x1111) || addon.unique() != 0x1111 || backend.unique() != 0) return 4;
  if (!backend.reg(0x2222) || backend.unique() != 0x2222 || addon.unique() != 0x1111) return 5;
  // Do not choose an arbitrary standalone window when there are two.
  if (!addon.reg(0x3333) || addon.unique() != 0 || addon.reg(0x3333)) return 6;
  addon.unreg(0x3333);
  if (addon.unique() != 0x1111) return 7;
  addon.unreg(0x1111);
  if (addon.unique() != 0 || backend.unique() != 0x2222) return 8;
  backend.unreg(0x2222);
  FreeLibrary(addon.module);
  FreeLibrary(backend.module);
  std::puts("PASS separate DLL module isolation, unique add-on owner and ambiguous owner rejection");
  return 0;
}
#endif
